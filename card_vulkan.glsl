// The shaders of card_vulkan.c: those of gpu.c and mesh.h for Vulkan.  devtests/renderer/mkspirv.py compiles them into card_spirv.h; run it after a change.
// Differences from OpenGL: depth runs 0..1 (place), what stood in single uniforms is packed, and the colour stages are two words each.
#version 460
#if defined(VS) || defined(VS_MESH)
layout(push_constant) uniform Push { ivec4 now, was, kind; vec4 view; };         // view.w: how far between the two frames
layout(location = 0) centroid out vec4 c0; layout(location = 1) centroid out vec4 c1; layout(location = 2) centroid out vec2 t0;
layout(location = 3) centroid out vec2 t1; layout(location = 4) centroid out vec2 t2; layout(location = 5) centroid out vec2 t3;
vec4 place(vec4 p) { return vec4(p.xy, (p.z + p.w) * 0.5, p.w); }
vec4 between(vec4 u, vec4 q) { vec4 d = u - q; return mix(u, q + d * view.w, vec4(lessThan(abs(d), vec4(0.25)))); }     // scrolling textures
#endif
#ifdef VS
layout(set = 0, binding = 0, std430) readonly buffer Before { vec4 before[]; };
layout(location = 0) in vec4 pos; layout(location = 1) in vec4 col0; layout(location = 2) in vec4 col1; layout(location = 3) in vec4 ta; layout(location = 4) in vec4 tb;
layout(location = 5) in float from;
void main() {
  vec4 p = pos, a = col0, b = col1, u = ta, w = tb;
  if (view.w < 1.0 && from > 0.5) {
    int i = (int(from + 0.5) - 1) * 5;
    p = before[i] + (p - before[i]) * view.w;
    a = before[i + 1] + (a - before[i + 1]) * view.w;
    b = before[i + 2] + (b - before[i + 2]) * view.w;
    u = between(u, before[i + 3]); w = between(w, before[i + 4]);
  }
  gl_Position = place(p); c0 = a; c1 = b; t0 = u.xy; t1 = u.zw; t2 = w.xy; t3 = w.zw;
}
#endif
#ifdef VS_MESH
layout(set = 0, binding = 1, std430) readonly buffer Arena { uvec4 arena[]; };
layout(set = 0, binding = 2, std430) readonly buffer Dyn0 { uvec4 dyn0[]; };
layout(set = 0, binding = 3, std430) readonly buffer Dyn1 { uvec4 dyn1[]; };
layout(set = 0, binding = 4, std430) readonly buffer Xf0 { uvec4 xf0[]; };
layout(set = 0, binding = 5, std430) readonly buffer Xf1 { uvec4 xf1[]; };
invariant gl_Position;
int src, xb, which;
@MESH@
void main() {
  vec4 p, a, b, u, v; run(now, 0, p, a, b, u, v);
  if (view.w < 1.0 && kind.z != 0) {
    vec4 q, c, d, s, w; run(was, 1, q, c, d, s, w);
    p = q + (p - q) * view.w; a = c + (a - c) * view.w; b = d + (b - d) * view.w; u = between(u, s); v = between(v, w);
  }
  gl_Position = place(p); c0 = a; c1 = b; t0 = u.xy; t1 = u.zw; t2 = v.xy; t3 = v.zw;
}
#endif
#ifdef PS
layout(location = 0) centroid in vec4 c0; layout(location = 1) centroid in vec4 c1; layout(location = 2) centroid in vec2 t0;
layout(location = 3) centroid in vec2 t1; layout(location = 4) centroid in vec2 t2; layout(location = 5) centroid in vec2 t3;
layout(location = 0) out vec4 frag;
layout(set = 1, binding = 0) uniform sampler2D tex[8];
layout(set = 2, binding = 0, std140) uniform Pixel { vec4 kc[16]; vec4 creg[4]; ivec4 aref; vec4 ztex, zw; uvec4 head; uvec4 words[8]; };
// head: number of stages | how the two alpha tests combine << 5 | first test << 8 | second << 12.  A stage: word A = colour inputs (4 x 4 bits), alpha inputs
// (4 x 3 bits); word B = colour bias 2, subtract 1, target and clamp 3, scale 2 | the same for alpha << 8 | texture 3, coordinate 3, has one 1, colour 3 << 16
#ifdef FIXED                                    // one setting: the words are constants the driver builds into the program
layout(constant_id = 0) const uint HEAD = 1;
#define W(n) layout(constant_id = 1 + n) const uint W##n = 0;
W(0) W(1) W(2) W(3) W(4) W(5) W(6) W(7) W(8) W(9) W(10) W(11) W(12) W(13) W(14) W(15)
W(16) W(17) W(18) W(19) W(20) W(21) W(22) W(23) W(24) W(25) W(26) W(27) W(28) W(29) W(30) W(31)
#else
#define HEAD head.x
#endif
vec2 gx[4], gy[4];
vec4 samp(uint m, uint n) {
  vec2 u = n == 0 ? t0 : n == 1 ? t1 : n == 2 ? t2 : t3;
#ifdef FIXED
#define TX(k) texture(tex[k], u)
#else
#define TX(k) textureGrad(tex[k], u, gx[min(n, 3)], gy[min(n, 3)])
#endif
  if (m == 0) return TX(0); if (m == 1) return TX(1); if (m == 2) return TX(2); if (m == 3) return TX(3);
  if (m == 4) return TX(4); if (m == 5) return TX(5); if (m == 6) return TX(6); return TX(7); }
vec4 r0, r1, r2, r3, tc, rc, k;
vec4 rr(uint i) { return i == 0 ? r0 : i == 1 ? r1 : i == 2 ? r2 : r3; }
vec3 carg(uint i) {
  if (i < 8) { vec4 v = rr(i >> 1); return (i & 1) == 0 ? v.rgb : v.aaa; }
  if (i == 8) return tc.rgb; if (i == 9) return tc.aaa; if (i == 10) return rc.rgb; if (i == 11) return rc.aaa;
  if (i == 12) return vec3(255.0); if (i == 13) return vec3(128.0); if (i == 14) return k.rgb; return vec3(0.0); }
float aarg(uint i) {
  if (i < 4) return rr(i).a; if (i == 4) return tc.a; if (i == 5) return rc.a; if (i == 6) return k.a; return 0.0; }
bool cmpf(uint f, int a, int b) {
  if (f == 0) return false; if (f == 1) return a < b; if (f == 2) return a == b; if (f == 3) return a <= b;
  if (f == 4) return a > b; if (f == 5) return a != b; if (f == 6) return a >= b; return true; }
float bias(uint i) { return i == 1 ? 128.0 : i == 2 ? -128.0 : 0.0; }
float scale(uint i) { return i == 1 ? 2.0 : i == 2 ? 4.0 : i == 3 ? 0.5 : 1.0; }
void stage(vec4 konst, uint A, uint B) {
  uint co = B & 255, ao = B >> 8 & 255, o = B >> 16, ch = o >> 7 & 7;
  tc = vec4(255.0);
  if ((o >> 6 & 1) != 0) tc = samp(o & 7, o >> 3 & 7) * 255.0;
  rc = ch == 0 ? c0 : ch == 1 ? c1 : vec4(0.0);
  k = konst;
  vec3 a = carg(A & 15), b = carg(A >> 4 & 15), c = carg(A >> 8 & 15), d = carg(A >> 12 & 15), col;
  float aa = aarg(A >> 16 & 7), ab = aarg(A >> 19 & 7), ac = aarg(A >> 22 & 7), ad = aarg(A >> 25 & 7), alp;
  if ((co & 3) == 3) col = d + mix(vec3(0.0), c, vec3(greaterThan(a, b)));
  else { vec3 m = a + (b - a) * c / 255.0; col = (co >> 2 & 1) != 0 ? d - m : d + m; col = (col + bias(co & 3)) * scale(co >> 6); }
  if ((ao & 3) == 3) alp = ad + (aa > ab ? ac : 0.0);
  else { float m = aa + (ab - aa) * ac / 255.0; alp = (ao >> 2 & 1) != 0 ? ad - m : ad + m; alp = (alp + bias(ao & 3)) * scale(ao >> 6); }
  col = (co >> 3 & 1) != 0 ? clamp(col, 0.0, 255.0) : clamp(col, -1024.0, 1023.0);
  alp = (ao >> 3 & 1) != 0 ? clamp(alp, 0.0, 255.0) : clamp(alp, -1024.0, 1023.0);
  uint dc = co >> 4 & 3, da = ao >> 4 & 3;
  if (dc == 0) r0.rgb = col; else if (dc == 1) r1.rgb = col; else if (dc == 2) r2.rgb = col; else r3.rgb = col;
  if (da == 0) r0.a = alp; else if (da == 1) r1.a = alp; else if (da == 2) r2.a = alp; else r3.a = alp; }
void main() {
  r0 = creg[0]; r1 = creg[1]; r2 = creg[2]; r3 = creg[3]; tc = vec4(255.0);
  uint n = HEAD & 31;
#ifdef FIXED
#define S(i, a, b) if (n > i) stage(kc[i], W##a, W##b);
  S(0, 0, 1) S(1, 2, 3) S(2, 4, 5) S(3, 6, 7) S(4, 8, 9) S(5, 10, 11) S(6, 12, 13) S(7, 14, 15)
  S(8, 16, 17) S(9, 18, 19) S(10, 20, 21) S(11, 22, 23) S(12, 24, 25) S(13, 26, 27) S(14, 28, 29) S(15, 30, 31)
#else
  gx[0] = dFdx(t0); gx[1] = dFdx(t1); gx[2] = dFdx(t2); gx[3] = dFdx(t3); gy[0] = dFdy(t0); gy[1] = dFdy(t1); gy[2] = dFdy(t2); gy[3] = dFdy(t3);
  for (uint i = 0; i < n; i++) { uvec4 w = words[i >> 1]; stage(kc[i], (i & 1) == 0 ? w.x : w.z, (i & 1) == 0 ? w.y : w.w); }
#endif
  vec4 res = clamp(r0, 0.0, 255.0);
  int al = int(res.a + 0.5);
  bool p = cmpf(HEAD >> 8 & 7, al, aref.x), q = cmpf(HEAD >> 12 & 7, al, aref.y);
  uint how = HEAD >> 5 & 3;
  bool keep = how == 0 ? p && q : how == 1 ? p || q : how == 2 ? p != q : p == q;
  if (!keep) discard;
  frag = res / 255.0;
#ifdef ZTEX                                     // depth from the last stage's texture (ztex: operation, bias; zw: weights)
  float z = dot(floor(tc + 0.5), zw) + ztex.y + (ztex.x == 1.0 ? floor(gl_FragCoord.z * 16777215.0 + 0.5) : 0.0);
  gl_FragDepth = mod(z, 16777216.0) / 16777215.0;
#endif
}
#endif
// flat work: copies, clears, the way to the window
#if defined(FLAT_VS) || defined(FLAT_FILL) || defined(FLAT_COPY)
layout(push_constant) uniform Flat { vec4 dst, uv, fill; ivec4 swz; vec4 depth; };
#endif
#ifdef FLAT_VS
layout(location = 0) out vec2 at;
void main() { vec2 c = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1); gl_Position = vec4(mix(dst.xy, dst.zw, c), depth.x, 1.0); at = mix(uv.xy, uv.zw, c); }
#endif
#ifdef FLAT_FILL
layout(location = 0) in vec2 at; layout(location = 0) out vec4 frag;
void main() { frag = fill; }
#endif
#ifdef FLAT_COPY
layout(location = 0) in vec2 at; layout(location = 0) out vec4 frag;
layout(set = 0, binding = 0) uniform sampler2D picture;
float one(vec4 c, int k) { return k == 0 ? c.r : k == 1 ? c.g : k == 2 ? c.b : k == 3 ? c.a : 1.0; }
void main() { vec4 c = texture(picture, at); frag = vec4(one(c, swz.x), one(c, swz.y), one(c, swz.z), one(c, swz.w)); }
#endif
