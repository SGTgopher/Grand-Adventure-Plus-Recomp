/* Direct3D 11 for gpu.c, behind card.h.  Everything here comes with Windows 10 and 11 (d3d11.dll, dxgi.dll, d3dcompiler_47.dll).
   Textures are made on the thread that decodes them and never change afterwards; everything else belongs to the thread that draws.
   The window is a flip-model swap chain: Windows says when it takes the next picture (`ready`), so a picture is only begun when it can be
   shown, and shows the moment it was begun for. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "card.h"
#include "card_shaders.h"
#include "xxh64.h"

static ID3D11Device* dev;
static ID3D11DeviceContext* ctx;
static IDXGISwapChain2* chain;
static HANDLE turn;                              /* set when the screen takes another picture */
static int have_turn;
#define CHAIN_FLAGS DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT
#define FREE(p) do { if (p) { IUnknown_Release((IUnknown*)(p)); (p) = 0; } } while (0)

static void stop(const char* what, HRESULT hr) {
    printf("STOPPED: Direct3D: %s (%#lx)\n", what, (unsigned long)hr);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) printf("the graphics driver was restarted: %#lx\n", (unsigned long)ID3D11Device_GetDeviceRemovedReason(dev));
    fflush(stdout);
    exit(1);
}
#define MUST(call, what) do { HRESULT hr_ = (call); if (FAILED(hr_)) stop(what, hr_); } while (0)

/* ---------------------------------------------------------------- textures */
typedef struct { ID3D11Texture2D* tex; ID3D11ShaderResourceView* srv; ID3D11RenderTargetView* rtv; int w, h, mips; } Tx;
#define NTX 65536
static Tx tx[NTX];
static unsigned tx_free[NTX], tx_nfree, tx_top = 1;
static struct { unsigned id, number; } gone[NTX];                      /* dropped, still in use by recorded frames */
static int ngone;
typedef struct Later { struct Later* next; int kind; unsigned at, n; void* data; } Later;      /* work that needs the context */
static Later *later, **later_end = &later;
static CRITICAL_SECTION mu;

static void add_later(int kind, unsigned at, unsigned n, void* data) {
    Later* l = malloc(sizeof *l);
    *l = (Later){0, kind, at, n, data};
    EnterCriticalSection(&mu);
    *later_end = l, later_end = &l->next;
    LeaveCriticalSection(&mu);
}

static unsigned texture(int w, int h, void* px, int mips) {
    D3D11_TEXTURE2D_DESC d = {w, h, mips ? 0 : 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, px && !mips ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE | (px && !mips ? 0 : D3D11_BIND_RENDER_TARGET), 0, mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0};
    D3D11_SUBRESOURCE_DATA data = {px, (UINT)w * 4, 0};
    Tx t = {.w = w, .h = h, .mips = mips};
    MUST(ID3D11Device_CreateTexture2D(dev, &d, px && !mips ? &data : 0, &t.tex), "no memory for a texture");
    MUST(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)t.tex, 0, &t.srv), "texture view");
    if (!px) MUST(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)t.tex, 0, &t.rtv), "texture target");
    EnterCriticalSection(&mu);
    unsigned id = tx_nfree ? tx_free[--tx_nfree] : tx_top < NTX ? tx_top++ : 0;
    if (id) tx[id] = t;
    LeaveCriticalSection(&mu);
    if (!id) stop("too many textures", 0);
    if (mips) add_later(0, id, 0, px);
    return id;
}
static void drop(unsigned id, unsigned number) {
    if (!id) return;
    EnterCriticalSection(&mu);
    gone[ngone].id = id, gone[ngone++].number = number;
    LeaveCriticalSection(&mu);
}

/* ---------------------------------------------------------------- shaders */
static ID3D11VertexShader *vs, *vs_mesh, *vs_flat;
static ID3D11PixelShader *ps_any[2], *ps_fill, *ps_copy, *ps_solid;
static ID3D11InputLayout* verts;

static ID3DBlob* compile(const char* const* defs, const char* front, int pixel, int optimise) {
    D3D_SHADER_MACRO m[8] = {{0}};
    for (int i = 0; defs[i]; i += 2) m[i / 2].Name = defs[i], m[i / 2].Definition = defs[i + 1];
    size_t a = strlen(front), b = strlen(HLSL);
    char* all = malloc(a + b + 1);
    memcpy(all, front, a), memcpy(all + a, HLSL, b + 1);
    ID3DBlob *code = 0, *err = 0;
    HRESULT hr = D3DCompile(all, a + b, "ga", m, 0, "main", pixel ? "ps_4_0" : "vs_4_0", optimise ? D3DCOMPILE_OPTIMIZATION_LEVEL3 : D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err);
    if (FAILED(hr)) {
        printf("[host] shader error (%s): %s\n", defs[0], err ? (char*)ID3D10Blob_GetBufferPointer(err) : "?");
        code = 0;
    }
    FREE(err);
    free(all);
    return code;
}
#define DEFS(...) (const char* const[]){__VA_ARGS__, 0}
static ID3D11VertexShader* vertex_shader(const char* const* defs, const D3D11_INPUT_ELEMENT_DESC* in, int n, ID3D11InputLayout** layout) {
    ID3DBlob* b = compile(defs, "", 0, 1);
    ID3D11VertexShader* v = 0;
    if (!b) return 0;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), 0, &v);
    if (v && in) ID3D11Device_CreateInputLayout(dev, in, n, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), layout);
    FREE(b);
    return v;
}
static ID3D11PixelShader* pixel_shader(const char* const* defs, const char* front, int need) {
    ID3DBlob* b = compile(defs, front, 1, 1);
    ID3D11PixelShader* p = 0;
    if (b) ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), 0, &p);
    if (!p && need) stop("a shader was refused", 0);
    FREE(b);
    return p;
}

/* One shader that can do every setting of the game's colour stages reads them as numbers and is slow; so every setting met gets a shader
   of its own, made by a thread in the background.  Until it is there the slow one draws the same. */
typedef struct { int nstage, alogic, at0, at1, ztex, cin[16][4], ain[16][4], cop[16][4], aop[16][4], ord[16][4]; } Stages;
typedef struct { uint64_t key; Stages s; ID3D11PixelShader* volatile ps; } Own;
#define NOWN 1024
static Own own[NOWN];
static int nown, own_todo[NOWN];
static volatile LONG own_asked, own_made;
static HANDLE own_wake;
static int own_on = 1;

static void print_table(char** o, const char* name, const int (*v)[4], int n) {
    *o += sprintf(*o, "static const int4 %s[%d] = {", name, n);
    for (int i = 0; i < n; i++) *o += sprintf(*o, "%sint4(%d,%d,%d,%d)", i ? "," : "", v[i][0], v[i][1], v[i][2], v[i][3]);
    *o += sprintf(*o, "};\n");
}
static DWORD WINAPI own_maker(void* unused) {
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        while (own_made >= own_asked) WaitForSingleObject(own_wake, INFINITE);
        Own* w = &own[own_todo[own_made]];
        const Stages* s = &w->s;
        static char front[8192];
        char* o = front;
        o += sprintf(o, "static const int nstage = %d, alogic = %d, atf0 = %d, atf1 = %d;\n", s->nstage, s->alogic, s->at0, s->at1);
        print_table(&o, "cin", s->cin, s->nstage), print_table(&o, "ain", s->ain, s->nstage), print_table(&o, "cop", s->cop, s->nstage);
        print_table(&o, "aop", s->aop, s->nstage), print_table(&o, "ord", s->ord, s->nstage);
        w->ps = pixel_shader(s->ztex ? DEFS("PS", "1", "FIXED", "1", "ZTEX", "1") : DEFS("PS", "1", "FIXED", "1"), front, 0);
        InterlockedIncrement(&own_made);
    }
    return 0;
}
static ID3D11PixelShader* own_shader(const State* s) {
    if (!own_on) return 0;
    Stages k;
    memset(&k, 0, sizeof k);
    k.nstage = s->nstage, k.alogic = s->alogic, k.at0 = s->atest[0], k.at1 = s->atest[2], k.ztex = s->ztype != 0;
    size_t n = (size_t)s->nstage * 16;
    memcpy(k.cin, s->cin, n), memcpy(k.ain, s->ain, n), memcpy(k.cop, s->cop, n), memcpy(k.aop, s->aop, n), memcpy(k.ord, s->ord, n);
    uint64_t key = xxh64((const uint8_t*)&k, sizeof k) | 1;
    unsigned i = key >> 32 & (NOWN - 1);
    while (own[i].key && own[i].key != key) i = (i + 1) & (NOWN - 1);
    if (!own[i].key) {
        if (nown > NOWN * 3 / 4) return 0;
        own[i].s = k, own[i].key = key;
        own_todo[nown++] = i;
        InterlockedIncrement(&own_asked);
        SetEvent(own_wake);
    }
    return own[i].ps;
}

/* ---------------------------------------------------------------- buffers */
static ID3D11Buffer *cb_frame, *cb_mesh, *cb_pixel, *cb_flat, *arena_buf, *numbers_buf;
static ID3D11ShaderResourceView* arena_view;
typedef struct { ID3D11Buffer* b; ID3D11ShaderResourceView* view; UINT size; } Buf;
enum { B_VERTS, B_FROM, B_DYN, B_XF, B_NUM, B_KINDS };
static struct { Buf b[B_KINDS]; unsigned serial; } sent[8];
#define ARENA_BYTES ((4u << 20) * 16)
#define NUMBERS_BYTES ((6u << 20) * 4)

static ID3D11Buffer* buffer(UINT size, UINT bind, int dynamic) {
    D3D11_BUFFER_DESC d = {size, dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT, bind, dynamic ? D3D11_CPU_ACCESS_WRITE : 0, 0, 0};
    ID3D11Buffer* b = 0;
    MUST(ID3D11Device_CreateBuffer(dev, &d, 0, &b), "no memory for a buffer");
    return b;
}
static ID3D11ShaderResourceView* texels(ID3D11Buffer* b, UINT size, DXGI_FORMAT f) {
    D3D11_SHADER_RESOURCE_VIEW_DESC d = {.Format = f, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER};
    d.Buffer.FirstElement = 0, d.Buffer.NumElements = size / 16;
    ID3D11ShaderResourceView* v = 0;
    MUST(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)b, &d, &v), "buffer view");
    return v;
}
static void fill(ID3D11Buffer* b, const void* data, size_t n) {
    D3D11_MAPPED_SUBRESOURCE m;
    MUST(ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m), "buffer");
    memcpy(m.pData, data, n);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)b, 0);
}
static void send(const CardList* l) {
    static const UINT bind[B_KINDS] = {D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE, D3D11_BIND_VERTEX_BUFFER, D3D11_BIND_SHADER_RESOURCE, D3D11_BIND_SHADER_RESOURCE, D3D11_BIND_INDEX_BUFFER};
    if (sent[l->slot].serial == l->serial && sent[l->slot].b[0].b) return;
    const void* data[B_KINDS] = {l->v, l->from, l->dyn, l->xf, l->num};
    size_t n[B_KINDS] = {l->nv * sizeof(Out), l->nv * sizeof(float), l->ndyn * 4u, l->nxf * 4u, l->nnum * 4u};
    for (int k = 0; k < B_KINDS; k++) {
        Buf* b = &sent[l->slot].b[k];
        if (!b->b || n[k] > b->size) {
            FREE(b->view); FREE(b->b);
            b->size = ((UINT)(n[k] + n[k] / 2) | 65535) + 1;
            b->b = buffer(b->size, bind[k], 1);
            if (bind[k] & D3D11_BIND_SHADER_RESOURCE) b->view = texels(b->b, b->size, k == B_VERTS ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32B32A32_UINT);
        }
        if (n[k]) fill(b->b, data[k], n[k]);
    }
    sent[l->slot].serial = l->serial;
}
static void put(ID3D11Buffer* b, unsigned at, unsigned n, const void* data) {
    D3D11_BOX box = {at, 0, 0, at + n, 1, 1};
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)b, 0, &box, data, 0, 0);
}
static void* copy_of(const void* p, size_t n) { void* c = malloc(n); if (!c) stop("out of memory", 0); return memcpy(c, p, n); }
static void arena(unsigned at, unsigned n, const void* data) { add_later(1, at * 16, n * 16, copy_of(data, n * 16)); }
static void numbers(unsigned at, unsigned n, const void* data) { add_later(2, at * 4, n * 4, copy_of(data, n * 4)); }
static void do_later(void) {
    EnterCriticalSection(&mu);
    Later* l = later;
    later = 0, later_end = &later;
    LeaveCriticalSection(&mu);
    while (l) {
        Later* next = l->next;
        if (l->kind == 0) {
            ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)tx[l->at].tex, 0, 0, l->data, tx[l->at].w * 4, 0);
            ID3D11DeviceContext_GenerateMips(ctx, tx[l->at].srv);
        } else put(l->kind == 1 ? arena_buf : numbers_buf, l->at, l->n, l->data);
        free(l->data);
        free(l);
        l = next;
    }
}

/* ---------------------------------------------------------------- the picture */
static int pic_w, pic_h, samples, win_w, win_h;
static ID3D11Texture2D *color, *zbuf, *solid, *front;                  /* solid: one sample a pixel, = color without edge smoothing */
static ID3D11RenderTargetView *color_v, *solid_v, *front_v;
static ID3D11DepthStencilView* z_v;
static ID3D11ShaderResourceView *color_s, *solid_s, *front_s;

static ID3D11Texture2D* target(int w, int h, int n, DXGI_FORMAT f, UINT bind) {
    D3D11_TEXTURE2D_DESC d = {w, h, 1, 1, f, {n, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0};
    ID3D11Texture2D* t = 0;
    HRESULT hr = ID3D11Device_CreateTexture2D(dev, &d, 0, &t);
    if (FAILED(hr)) stop("the picture cannot be made (try Edge smoothing: Off)", hr);
    return t;
}
static void targets(int w, int h, int n, int ww, int wh) {
    UINT levels = 0;
    n = n < 2 ? 1 : n;
    while (n > 1 && (FAILED(ID3D11Device_CheckMultisampleQualityLevels(dev, DXGI_FORMAT_R8G8B8A8_UNORM, n, &levels)) || !levels)) n /= 2;
    ID3D11DeviceContext_ClearState(ctx);
    FREE(color_v); FREE(color_s); FREE(solid_v); FREE(solid_s); FREE(z_v); FREE(front_v); FREE(front_s);
    if (solid != color) FREE(solid);
    solid = 0;
    FREE(color); FREE(zbuf); FREE(front);
    if (n != samples) FREE(ps_solid);
    pic_w = w, pic_h = h, samples = n, win_w = ww, win_h = wh;
    color = target(w, h, n, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    zbuf = target(w, h, n, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_BIND_DEPTH_STENCIL);
    solid = n > 1 ? target(w, h, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE) : color;
    front = target(ww, wh, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    MUST(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)color, 0, &color_v), "picture");
    MUST(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)color, 0, &color_s), "picture");
    MUST(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)solid, 0, &solid_v), "picture");
    MUST(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)solid, 0, &solid_s), "picture");
    MUST(ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource*)zbuf, 0, &z_v), "depth");
    MUST(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)front, 0, &front_v), "picture");
    MUST(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)front, 0, &front_s), "picture");
    if (n > 1 && !ps_solid) {
        char num[8];
        sprintf(num, "%d", n);
        ps_solid = pixel_shader(DEFS("FLAT", "1", "FLAT_SOLID", "1", "SAMPLES", num), "", 1);
    }
}

/* ---------------------------------------------------------------- settings of the card, made once each */
static ID3D11BlendState* blends[1 << 12];
static ID3D11DepthStencilState* depths[32];
static ID3D11RasterizerState* rasters[3];
static ID3D11SamplerState* samplers[2][64];

static void set_blend(uint32_t cm) {             /* bits of the game's register: 0 on, 3 colour, 4 alpha, 5-7 and 8-10 factors, 11 subtract */
    static const D3D11_BLEND src[8] = {1, 2, 9, 10, 5, 6, 7, 8}, dst[8] = {1, 2, 3, 4, 5, 6, 7, 8};    /* 7, 8: the picture's alpha */
    static const D3D11_BLEND srca[8] = {1, 2, 7, 8, 5, 6, 7, 8}, dsta[8] = {1, 2, 5, 6, 5, 6, 7, 8};
    unsigned i = cm & 0xff9;
    if (!(i & 0x801)) i &= 0x18;
    if (i & 0x800) i &= 0x818;
    if (!blends[i]) {
        D3D11_BLEND_DESC d = {0};
        D3D11_RENDER_TARGET_BLEND_DESC* r = &d.RenderTarget[0];
        int s = i >> 8 & 7, t = i >> 5 & 7;
        r->BlendEnable = (i & 0x801) != 0;
        r->BlendOp = r->BlendOpAlpha = i & 0x800 ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;
        r->SrcBlend = i & 0x800 ? D3D11_BLEND_ONE : src[s], r->DestBlend = i & 0x800 ? D3D11_BLEND_ONE : dst[t];
        r->SrcBlendAlpha = i & 0x800 ? D3D11_BLEND_ONE : srca[s], r->DestBlendAlpha = i & 0x800 ? D3D11_BLEND_ONE : dsta[t];
        r->RenderTargetWriteMask = (i >> 3 & 1 ? 7 : 0) | (i >> 4 & 1 ? 8 : 0);
        MUST(ID3D11Device_CreateBlendState(dev, &d, &blends[i]), "blend state");
    }
    ID3D11DeviceContext_OMSetBlendState(ctx, blends[i], 0, ~0u);
}
static void set_depth(uint32_t z) {              /* bits: 0 on, 1-3 comparison, 4 write */
    unsigned i = z & 1 ? z & 31 : 0;
    if (!depths[i]) {
        D3D11_DEPTH_STENCIL_DESC d = {0};
        d.DepthEnable = i & 1;
        d.DepthWriteMask = i >> 4 & 1 ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = (i >> 1 & 7) + 1;
        MUST(ID3D11Device_CreateDepthStencilState(dev, &d, &depths[i]), "depth state");
    }
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, depths[i], 0);
}
static void set_raster(int cull) {               /* rows run downwards: what OpenGL calls anticlockwise is clockwise here */
    if (!rasters[cull]) {
        D3D11_RASTERIZER_DESC d = {.FillMode = D3D11_FILL_SOLID, .CullMode = cull == 1 ? D3D11_CULL_BACK : cull == 2 ? D3D11_CULL_FRONT : D3D11_CULL_NONE,
                                   .DepthClipEnable = TRUE, .ScissorEnable = TRUE, .MultisampleEnable = TRUE};
        MUST(ID3D11Device_CreateRasterizerState(dev, &d, &rasters[cull]), "raster state");
    }
    ID3D11DeviceContext_RSSetState(ctx, rasters[cull]);
}
static ID3D11SamplerState* sampler(uint32_t mode, int mips) {          /* bits: 0-1 and 2-3 repeat, 4 and 7 smooth when larger, smaller */
    unsigned i = (mode & 31) | (mode >> 7 & 1) << 5;
    if (!samplers[mips][i]) {
        static const D3D11_TEXTURE_ADDRESS_MODE wrap[4] = {D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_CLAMP};
        D3D11_SAMPLER_DESC d = {0};
        int large = i >> 4 & 1, small = i >> 5 & 1;
        d.Filter = (small ? 0x10 : 0) | (large ? 4 : 0) | (mips && small ? 1 : 0);
        d.AddressU = wrap[i & 3], d.AddressV = wrap[i >> 2 & 3], d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        d.MaxAnisotropy = 1, d.ComparisonFunc = D3D11_COMPARISON_NEVER;
        d.MaxLOD = mips && small ? D3D11_FLOAT32_MAX : 0;
        MUST(ID3D11Device_CreateSamplerState(dev, &d, &samplers[mips][i]), "sampler");
    }
    return samplers[mips][i];
}

/* ---------------------------------------------------------------- drawing */
static int in_flat = 1, skip, mesh_dyn = -1;
static const CardList* cur;
static unsigned bound[8], long_draws, long_states, long_slow;

static void view_all(int w, int h) {
    D3D11_VIEWPORT v = {0, 0, w, h, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &v);
}
static void unbind(void) {
    static ID3D11ShaderResourceView* none[8];
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 8, none);
    memset(bound, 0, sizeof bound);
}
static void begin(const CardList* now, const CardList* before, float part) {
    EnterCriticalSection(&mu);                   /* textures no list from this one on uses */
    int left = 0;
    for (int i = 0; i < ngone; i++)
        if ((int)(now->number - gone[i].number) > 0) {
            Tx* t = &tx[gone[i].id];
            FREE(t->rtv); FREE(t->srv); FREE(t->tex);
            tx_free[tx_nfree++] = gone[i].id;
        } else gone[left++] = gone[i];
    ngone = left;
    LeaveCriticalSection(&mu);
    do_later();
    send(before);
    send(now);
    cur = now;
    float frame[4] = {part, 0, 0, 0};
    fill(cb_frame, frame, sizeof frame);
    ID3D11ShaderResourceView* v[6] = {sent[before->slot].b[B_VERTS].view, arena_view, sent[now->slot].b[B_DYN].view, sent[before->slot].b[B_DYN].view,
                                      sent[now->slot].b[B_XF].view, sent[before->slot].b[B_XF].view};
    ID3D11DeviceContext_VSSetShaderResources(ctx, 0, 6, v);
    ID3D11Buffer* vb[2] = {sent[now->slot].b[B_VERTS].b, sent[now->slot].b[B_FROM].b};
    UINT stride[2] = {sizeof(Out), 4}, offset[2] = {0, 0};
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 2, vb, stride, offset);
    ID3D11Buffer* cb[4] = {cb_frame, cb_mesh, cb_pixel, cb_flat};
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 4, cb);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 4, cb);
    unbind();
    in_flat = 1;
    mesh_dyn = -1;
}
/* from flat work back to the game's drawing */
static void into_picture(void) {
    if (!in_flat) return;
    unbind();
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &color_v, z_v);
    view_all(pic_w, pic_h);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    in_flat = 0;
}
static void state(const State* s, int mesh) {
    into_picture();
    long_states++;
    struct { float kc[16][4], creg[4][4]; int aref[4]; float ztex[4], zw[4]; int stages[4], cin[16][4], ain[16][4], cop[16][4], aop[16][4], ord[16][4]; } p;
    static const float weights[4][4] = {{0, 0, 0, 1}, {1, 0, 0, 256}, {65536, 256, 1, 0}, {0}};      /* Z8, Z16, Z24X8 */
    ID3D11PixelShader* ps = own_shader(s);
    size_t n = (size_t)s->nstage * 16;
    memcpy(p.kc, s->kc, n), memcpy(p.creg, s->creg, sizeof p.creg);
    p.aref[0] = s->atest[1], p.aref[1] = s->atest[3], p.aref[2] = p.aref[3] = 0;
    p.ztex[0] = (float)(s->ztype >> 2), p.ztex[1] = s->zbias, p.ztex[2] = p.ztex[3] = 0;
    memcpy(p.zw, weights[s->ztype & 3], sizeof p.zw);
    if (!ps) {
        p.stages[0] = s->nstage, p.stages[1] = s->alogic, p.stages[2] = s->atest[0], p.stages[3] = s->atest[2];
        memcpy(p.cin, s->cin, n), memcpy(p.ain, s->ain, n), memcpy(p.cop, s->cop, n), memcpy(p.aop, s->aop, n), memcpy(p.ord, s->ord, n);
        long_slow++;
    }
    fill(cb_pixel, &p, ps ? offsetof(__typeof__(p), stages) : sizeof p);
    ID3D11DeviceContext_PSSetShader(ctx, ps ? ps : ps_any[s->ztype != 0], 0, 0);
    ID3D11DeviceContext_VSSetShader(ctx, mesh ? vs_mesh : vs, 0, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, mesh ? 0 : verts);
    for (int m = 0; m < 8; m++)
        if (s->tex[m]) {
            const Tx* t = &tx[s->tex[m]];
            ID3D11SamplerState* q = sampler(s->mode[m], t->mips);
            if (bound[m] != s->tex[m]) ID3D11DeviceContext_PSSetShaderResources(ctx, m, 1, &t->srv), bound[m] = s->tex[m];
            ID3D11DeviceContext_PSSetSamplers(ctx, m, 1, &q);
        }
    set_depth(s->z);
    set_blend(s->cm);
    skip = s->cull == 3;
    set_raster(skip ? 0 : s->cull);
    D3D11_RECT r = {s->sc[0], s->sc[1], s->sc[0] + s->sc[2], s->sc[1] + s->sc[3]};
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &r);
}
static void draw(int first, int count) {
    if (skip) return;
    ID3D11DeviceContext_Draw(ctx, count, first);
    long_draws++;
}
static void mesh(const int* at, const int* was, const int* kind, const float* view, int first, int count) {
    if (skip) return;
    struct { int now[4], was[4], kind[4]; float view[4]; } c = {{at[0], at[1], at[2], at[3]}, {was[0], was[1], was[2], was[3]}, {kind[0], kind[1], kind[2], 0}, {view[0], view[1], view[2], 0}};
    fill(cb_mesh, &c, sizeof c);
    if (mesh_dyn != at[3]) {
        mesh_dyn = at[3];
        ID3D11DeviceContext_IASetIndexBuffer(ctx, mesh_dyn ? sent[cur->slot].b[B_NUM].b : numbers_buf, DXGI_FORMAT_R32_UINT, 0);
    }
    ID3D11DeviceContext_DrawIndexed(ctx, count, first, 0);
    long_draws++;
}

/* one rectangle: dst in pixels of the target (w x h), src in pixels of the texture `from` (fw x fh) or 0 */
static void flat(ID3D11PixelShader* ps, ID3D11RenderTargetView* to, ID3D11DepthStencilView* z, int w, int h, const float* dst, ID3D11ShaderResourceView* from,
                 int fw, int fh, const float* src, int smooth, const int* swizzle, const float* rgba, float depth) {
    struct { float dst[4], uv[4], fill[4]; int swz[4]; float depth[4]; } c = {{dst[0] / w * 2 - 1, 1 - dst[1] / h * 2, dst[2] / w * 2 - 1, 1 - dst[3] / h * 2}, {0}, {0}, {0, 1, 2, 3}, {depth}};
    if (src) c.uv[0] = src[0] / fw, c.uv[1] = src[1] / fh, c.uv[2] = src[2] / fw, c.uv[3] = src[3] / fh;
    if (swizzle) for (int i = 0; i < 4; i++) c.swz[i] = swizzle[i] == 1 ? 4 : swizzle[i] - 0x1903;
    if (rgba) memcpy(c.fill, rgba, 16);
    fill(cb_flat, &c, sizeof c);
    in_flat = 1;
    unbind();
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &to, z);
    view_all(w, h);
    if (from) {
        ID3D11SamplerState* q = sampler(smooth ? 0x90 : 0, 0);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &from);
        ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &q);
    }
    ID3D11DeviceContext_IASetInputLayout(ctx, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(ctx, vs_flat, 0, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, 0, 0);
    ID3D11DeviceContext_Draw(ctx, 4, 0);
}
static void all_of(int w, int h) {               /* scissor off */
    D3D11_RECT r = {0, 0, w, h};
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &r);
    set_raster(0);
}
/* the average of the samples of this part, in `solid` */
static void make_solid(int x0, int y0, int x1, int y1) {
    if (samples < 2) return;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0, x1 = x1 > pic_w ? pic_w : x1, y1 = y1 > pic_h ? pic_h : y1;
    if (x1 <= x0 || y1 <= y0) return;
    if ((int64_t)(x1 - x0) * (y1 - y0) * 2 > (int64_t)pic_w * pic_h) {
        ID3D11DeviceContext_ResolveSubresource(ctx, (ID3D11Resource*)solid, 0, (ID3D11Resource*)color, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        return;
    }
    float d[4] = {x0, y0, x1, y1};
    set_depth(0), set_blend(0x18), all_of(pic_w, pic_h);
    flat(ps_solid, solid_v, 0, pic_w, pic_h, d, color_s, 1, 1, 0, 0, 0, 0, 0);
}
static void copy(unsigned id, const int* swizzle, const int* r, int pw, int ph) {
    float s[4] = {r[0], r[1], r[2], r[3]}, d[4] = {0, 0, pw, ph};
    unbind();
    make_solid(r[0], r[1], r[2], r[3]);
    set_depth(0), set_blend(0x18), all_of(pw, ph);
    flat(ps_copy, tx[id].rtv, 0, pw, ph, d, solid_s, pic_w, pic_h, s, 1, swizzle, 0, 0);
}
static void clear(const int* r, const float* rgba, float depth) {
    if (r[0] <= 0 && r[1] <= 0 && r[2] >= pic_w && r[3] >= pic_h) {
        ID3D11DeviceContext_ClearRenderTargetView(ctx, color_v, rgba);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, z_v, D3D11_CLEAR_DEPTH, depth, 0);
        return;
    }
    float d[4] = {r[0], r[1], r[2], r[3]};
    set_depth(1 | 7 << 1 | 1 << 4), set_blend(0x18), all_of(pic_w, pic_h);
    flat(ps_fill, color_v, z_v, pic_w, pic_h, d, 0, 1, 1, 0, 0, 0, rgba, depth);
}
static void rescale(unsigned from, unsigned to, int w, int h) {
    float s[4] = {0, 0, tx[from].w, tx[from].h}, d[4] = {0, 0, w, h};
    ID3D11Buffer* cb[4] = {cb_frame, cb_mesh, cb_pixel, cb_flat};
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 4, cb);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 4, cb);
    set_depth(0), set_blend(0x18), all_of(w, h);
    flat(ps_copy, tx[to].rtv, 0, w, h, d, tx[from].srv, tx[from].w, tx[from].h, s, 1, 0, 0, 0);
}

/* ---------------------------------------------------------------- to the window */
static ID3D11RenderTargetView* back;
static int chain_w, chain_h;
static double step_least, step_most;
static LARGE_INTEGER shown_at, ticks;
static unsigned long_shown, long_late;
static UINT refresh_was, present_was;
static ID3D11Query* gpu_q[4][3];
static int gpu_n;
static double gpu_ms, gpu_max;
static unsigned gpu_count;

static void compose(const int* src, const int* dst, int sides) {
    static const float black[4] = {0, 0, 0, 1};
    float s[4] = {src[0], src[1], src[2], src[3]}, d[4] = {dst[0], dst[1], dst[2], dst[3]};
    unbind();
    make_solid(src[0], src[1], src[2], src[3]);
    set_depth(0), set_blend(0x18), all_of(win_w, win_h);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, front_v, black);
    flat(ps_copy, front_v, 0, win_w, win_h, d, solid_s, pic_w, pic_h, s, 1, 0, 0, 0);
    if (sides)
        for (int k = 0; k < 2; k++) {
            float x = k ? src[2] - 3 : src[0] + 2;
            float s2[4] = {x + 0.5f, src[1], x + 0.5f, src[3]}, d2[4] = {k ? dst[2] : 0, dst[1], k ? win_w : dst[0], dst[3]};
            flat(ps_copy, front_v, 0, win_w, win_h, d2, solid_s, pic_w, pic_h, s2, 0, 0, 0, 0);
        }
}
static void read_front(uint8_t* rgb) {
    D3D11_TEXTURE2D_DESC d = {win_w, win_h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    ID3D11Texture2D* t = 0;
    D3D11_MAPPED_SUBRESOURCE m;
    MUST(ID3D11Device_CreateTexture2D(dev, &d, 0, &t), "screenshot");
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource*)t, (ID3D11Resource*)front);
    MUST(ID3D11DeviceContext_Map(ctx, (ID3D11Resource*)t, 0, D3D11_MAP_READ, 0, &m), "screenshot");
    for (int y = win_h - 1; y >= 0; y--) {
        const uint8_t* p = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
        for (int x = 0; x < win_w; x++, p += 4) *rgb++ = p[0], *rgb++ = p[1], *rgb++ = p[2];
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource*)t, 0);
    FREE(t);
}
static void open_back(void) {
    ID3D11Texture2D* t = 0;
    MUST(IDXGISwapChain2_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void**)&t), "window");
    MUST(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)t, 0, &back), "window");
    FREE(t);
}
static int ready(int ms) {
    if (!have_turn && WaitForSingleObjectEx(turn, ms, FALSE) == WAIT_OBJECT_0) have_turn = 1;
    return have_turn;
}
/* how long the card worked on a picture: asked for a few pictures later, never waited for */
static void time_card(int end) {
    int i = gpu_n & 3;
    if (!gpu_q[0][0])
        for (int k = 0; k < 12; k++) {
            D3D11_QUERY_DESC d = {k % 3 ? D3D11_QUERY_TIMESTAMP : D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            if (FAILED(ID3D11Device_CreateQuery(dev, &d, &gpu_q[k / 3][k % 3]))) stop("query", 0);
        }
    if (end) {
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous*)gpu_q[i][2]);
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous*)gpu_q[i][0]);
        gpu_n++;
        return;
    }
    if (gpu_n >= 4) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT f;
        UINT64 a, b;
        if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)gpu_q[i][0], &f, sizeof f, 1) == S_OK && !f.Disjoint &&
            ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)gpu_q[i][1], &a, 8, 1) == S_OK && ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)gpu_q[i][2], &b, 8, 1) == S_OK) {
            double ms = (double)(b - a) * 1000 / f.Frequency;
            gpu_ms += ms, gpu_count++;
            if (ms > gpu_max) gpu_max = ms;
        }
    }
    ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous*)gpu_q[i][0]);
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous*)gpu_q[i][1]);
}
static int timing;
static void begin_timed(const CardList* now, const CardList* before, float part) {
    if (timing) time_card(1);
    timing = 1;
    time_card(0);
    begin(now, before, part);
}

static ID3D11Texture2D* label_tex;
static ID3D11ShaderResourceView* label_view;
static int show(int cw, int ch, const CardLabel* label) {
    static const float black[4] = {0, 0, 0, 1};
    if (!have_turn) return 0;
    cw = cw > 0 ? cw : win_w, ch = ch > 0 ? ch : win_h;
    if (cw != chain_w || ch != chain_h) {
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, 0, 0);
        in_flat = 1;
        FREE(back);
        MUST(IDXGISwapChain2_ResizeBuffers(chain, 0, cw, ch, DXGI_FORMAT_UNKNOWN, CHAIN_FLAGS), "window size");
        chain_w = cw, chain_h = ch;
        open_back();
    }
    int w = cw, h = ch;
    if ((int64_t)cw * win_h > (int64_t)ch * win_w) w = (int)((int64_t)ch * win_w / win_h);
    else h = (int)((int64_t)cw * win_h / win_w);
    int x = (cw - w) / 2, y = (ch - h) / 2;
    float s[4] = {0, 0, win_w, win_h}, d[4] = {x, y, x + w, y + h};
    ID3D11DeviceContext_ClearRenderTargetView(ctx, back, black);
    set_depth(0), set_blend(0x18), all_of(cw, ch);
    flat(ps_copy, back, 0, cw, ch, d, front_s, win_w, win_h, s, w != win_w || h != win_h, 0, 0, 0);
    if (label && label->px && label->pw) {
        if (!label_tex) {
            D3D11_TEXTURE2D_DESC t = {label->w, label->h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
            MUST(ID3D11Device_CreateTexture2D(dev, &t, 0, &label_tex), "counter");
            MUST(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource*)label_tex, 0, &label_view), "counter");
        }
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource*)label_tex, 0, 0, label->px, label->w * 4, 0);
        float s2[4] = {0, 0, label->u * label->w, label->v * label->h}, d2[4] = {label->x, label->y, label->x + label->pw, label->y + label->ph};
        set_blend(1 | 0x18 | 4 << 8 | 5 << 5);
        flat(ps_copy, back, 0, cw, ch, d2, label_view, label->w, label->h, s2, 0, 0, 0, 0);
    }
    unbind();
    if (timing) time_card(1), timing = 0;
    HRESULT hr = IDXGISwapChain2_Present(chain, 1, DXGI_PRESENT_DO_NOT_WAIT);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return 0;                  /* busy after all (a new size, a sleeping monitor): never wait, the game would */
    if (FAILED(hr)) stop("showing a picture", hr);
    have_turn = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (shown_at.QuadPart) {
        double ms = (now.QuadPart - shown_at.QuadPart) * 1000.0 / ticks.QuadPart;
        if (!long_shown || ms < step_least) step_least = ms;
        if (!long_shown || ms > step_most) step_most = ms;
        long_shown++;
    }
    shown_at = now;
    DXGI_FRAME_STATISTICS f;
    if (IDXGISwapChain2_GetFrameStatistics(chain, &f) == S_OK) {       /* a picture that stayed for more than one refresh */
        if (present_was && f.PresentCount > present_was && f.PresentRefreshCount - refresh_was > f.PresentCount - present_was)
            long_late += f.PresentRefreshCount - refresh_was - (f.PresentCount - present_was);
        present_was = f.PresentCount, refresh_was = f.PresentRefreshCount;
    }
    return 1;
}
static void finish(void) { ID3D11DeviceContext_Flush(ctx); }
static void report(char* t, int max) {
    snprintf(t, max, "[card] %u pictures, %.1f to %.1f ms apart, %u refreshes missed; the card worked %.1f ms on one (most %.1f); %u draws, %u states (%u by the slow shader), %ld shaders made, %d waiting",
             long_shown, step_least, step_most, long_late, gpu_count ? gpu_ms / gpu_count : 0, gpu_max, long_draws / (long_shown + 1), long_states / (long_shown + 1), long_slow / (long_shown + 1),
             (long)own_made, (int)(own_asked - own_made));
    long_shown = long_late = long_draws = long_states = long_slow = gpu_count = 0;
    gpu_ms = gpu_max = 0;
}

/* ---------------------------------------------------------------- start */
static int open_card(void) {
    static const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    InitializeCriticalSection(&mu);
    QueryPerformanceFrequency(&ticks);
    HRESULT hr = D3D11CreateDevice(0, getenv("CARD_WARP") ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, 0, getenv("CARD_DEBUG") ? D3D11_CREATE_DEVICE_DEBUG : 0, want, 3, D3D11_SDK_VERSION, &dev, &got, &ctx);
    if (FAILED(hr)) { printf("[host] Direct3D 11 is not there (%#lx)\n", (unsigned long)hr); return 0; }
    IDXGIDevice* dx = 0;
    IDXGIAdapter* ad = 0;
    DXGI_ADAPTER_DESC info = {0};
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void**)&dx)) && SUCCEEDED(IDXGIDevice_GetAdapter(dx, &ad))) IDXGIAdapter_GetDesc(ad, &info);
    FREE(ad); FREE(dx);
    static const D3D11_INPUT_ELEMENT_DESC in[] = {{"POS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, 0, 0}, {"COLA", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, 0, 0}, {"COLB", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, 0, 0},
        {"UA", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, 0, 0}, {"UB", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 64, 0, 0}, {"FROM", 0, DXGI_FORMAT_R32_FLOAT, 1, 0, 0, 0}};
    vs = vertex_shader(DEFS("VS", "1"), in, 6, &verts), vs_mesh = vertex_shader(DEFS("VS_MESH", "1"), 0, 0, 0), vs_flat = vertex_shader(DEFS("FLAT", "1", "FLAT_VS", "1"), 0, 0, 0);
    if (!vs || !verts || !vs_mesh || !vs_flat) return 0;
    if (!(ps_any[0] = pixel_shader(DEFS("PS", "1"), "", 0)) || !(ps_any[1] = pixel_shader(DEFS("PS", "1", "ZTEX", "1"), "", 0)) ||
        !(ps_fill = pixel_shader(DEFS("FLAT", "1", "FLAT_FILL", "1"), "", 0)) || !(ps_copy = pixel_shader(DEFS("FLAT", "1", "FLAT_COPY", "1"), "", 0))) return 0;
    cb_frame = buffer(16, D3D11_BIND_CONSTANT_BUFFER, 1), cb_mesh = buffer(64, D3D11_BIND_CONSTANT_BUFFER, 1);
    cb_pixel = buffer(2048, D3D11_BIND_CONSTANT_BUFFER, 1), cb_flat = buffer(80, D3D11_BIND_CONSTANT_BUFFER, 1);
    arena_buf = buffer(ARENA_BYTES, D3D11_BIND_SHADER_RESOURCE, 0), arena_view = texels(arena_buf, ARENA_BYTES, DXGI_FORMAT_R32G32B32A32_UINT);
    numbers_buf = buffer(NUMBERS_BYTES, D3D11_BIND_INDEX_BUFFER, 0);
    own_on = !getenv("CARD_SLOW");
    own_wake = CreateEventA(0, FALSE, FALSE, 0);
    CloseHandle(CreateThread(0, 1 << 20, own_maker, 0, 0, 0));
    printf("[host] graphics: Direct3D 11 (level %x), %ls\n", got, info.Description);
    return 1;
}
static void window(void* hwnd) {
    IDXGIFactory2* f = 0;
    IDXGISwapChain1* c = 0;
    IDXGIDevice* dx = 0;
    IDXGIAdapter* ad = 0;
    RECT r;
    GetClientRect(hwnd, &r);
    chain_w = r.right > 0 ? r.right : win_w, chain_h = r.bottom > 0 ? r.bottom : win_h;
    DXGI_SWAP_CHAIN_DESC1 d = {chain_w, chain_h, DXGI_FORMAT_R8G8B8A8_UNORM, FALSE, {1, 0}, DXGI_USAGE_RENDER_TARGET_OUTPUT, 3, DXGI_SCALING_STRETCH, DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_ALPHA_MODE_IGNORE, CHAIN_FLAGS};
    MUST(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void**)&dx), "window");
    MUST(IDXGIDevice_GetAdapter(dx, &ad), "window");
    MUST(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory2, (void**)&f), "window");
    MUST(IDXGIFactory2_CreateSwapChainForHwnd(f, (IUnknown*)dev, hwnd, &d, 0, 0, &c), "window");
    IDXGIFactory2_MakeWindowAssociation(f, hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    MUST(IDXGISwapChain1_QueryInterface(c, &IID_IDXGISwapChain2, (void**)&chain), "window");
    FREE(c); FREE(f); FREE(ad); FREE(dx);
    IDXGISwapChain2_SetMaximumFrameLatency(chain, 1);      /* never changed later: Windows would hand out more turns than there is room for, and Present waits */
    turn = IDXGISwapChain2_GetFrameLatencyWaitableObject(chain);
    open_back();
    static const float black[4] = {0, 0, 0, 1};
    ready(1000);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, back, black);
    IDXGISwapChain2_Present(chain, 1, 0);
    have_turn = 0;
}
const Card card_d3d11 = {"Direct3D 11", open_card, window, targets, texture, drop, arena, numbers, begin_timed, state, draw, mesh, copy, clear, rescale, ready, compose, read_front, show, finish, report};
