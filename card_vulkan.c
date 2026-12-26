/* Vulkan 1.3 for gpu.c, behind card.h.  vulkan-1.dll comes with the graphics driver and is only looked for when this is chosen.  The shaders are
   ready-made (card_spirv.h, from card_vulkan.glsl).  Textures are made on the thread that decodes them; all commands belong to the thread that draws.
   Every picture is one command buffer (`cb`), with a few of them under way at the card at a time (`Slot`). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "card_vk.h"
#include "card.h"
#include "card_spirv.h"
#include "xxh64.h"
typedef struct { VkStructureType sType; const void* pNext; VkFlags flags; HINSTANCE hinstance; HWND hwnd; } Win32Surface;

#define FN(F) \
    F(vkDestroyInstance) F(vkEnumeratePhysicalDevices) F(vkGetPhysicalDeviceProperties) F(vkGetPhysicalDeviceQueueFamilyProperties) F(vkGetPhysicalDeviceMemoryProperties) \
    F(vkGetPhysicalDeviceFeatures2) F(vkGetPhysicalDeviceFormatProperties) F(vkEnumerateDeviceExtensionProperties) F(vkCreateDevice) F(vkGetDeviceProcAddr) \
    F(vkGetPhysicalDeviceSurfaceSupportKHR) F(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) F(vkGetPhysicalDeviceSurfaceFormatsKHR) F(vkGetDeviceQueue) F(vkDeviceWaitIdle) \
    F(vkCreateBuffer) F(vkDestroyBuffer) F(vkGetBufferMemoryRequirements) F(vkBindBufferMemory) F(vkCreateImage) F(vkDestroyImage) F(vkGetImageMemoryRequirements) F(vkBindImageMemory) \
    F(vkCreateImageView) F(vkDestroyImageView) F(vkAllocateMemory) F(vkFreeMemory) F(vkMapMemory) F(vkCreateSampler) F(vkCreateShaderModule) F(vkCreateDescriptorSetLayout) \
    F(vkCreatePipelineLayout) F(vkCreatePipelineCache) F(vkCreateGraphicsPipelines) F(vkCreateDescriptorPool) F(vkResetDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) \
    F(vkCreateCommandPool) F(vkResetCommandPool) F(vkAllocateCommandBuffers) F(vkBeginCommandBuffer) F(vkEndCommandBuffer) F(vkCreateFence) F(vkWaitForFences) F(vkResetFences) \
    F(vkCreateSemaphore) F(vkDestroySemaphore) F(vkQueueSubmit) F(vkCreateQueryPool) F(vkGetQueryPoolResults) F(vkCmdResetQueryPool) F(vkCmdWriteTimestamp) \
    F(vkCreateSwapchainKHR) F(vkDestroySwapchainKHR) F(vkGetSwapchainImagesKHR) F(vkAcquireNextImageKHR) F(vkQueuePresentKHR) \
    F(vkCmdBeginRendering) F(vkCmdEndRendering) F(vkCmdPipelineBarrier2) F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdBindVertexBuffers) F(vkCmdBindIndexBuffer) \
    F(vkCmdPushConstants) F(vkCmdDraw) F(vkCmdDrawIndexed) F(vkCmdSetViewport) F(vkCmdSetScissor) F(vkCmdSetCullMode) F(vkCmdSetDepthTestEnable) F(vkCmdSetDepthWriteEnable) \
    F(vkCmdSetDepthCompareOp) F(vkCmdCopyBuffer) F(vkCmdCopyBufferToImage) F(vkCmdCopyImageToBuffer) F(vkCmdBlitImage) F(vkCmdResolveImage) F(vkCmdClearAttachments)
#define DECLARE(n) static PFN_##n n;
FN(DECLARE)
static PFN_vkWaitForPresentKHR vkWaitForPresentKHR;
static VkInstance inst;
static VkPhysicalDevice phys;
static VkDevice dev;
static VkQueue queue;
static uint32_t family;
static VkPhysicalDeviceMemoryProperties memory;
static float tick_ns;
static LARGE_INTEGER ticks;

static void stop(const char* what, int r) {
    printf("STOPPED: Vulkan: %s (%d)\n", what, r);
    if (r == VK_ERROR_DEVICE_LOST) puts("the graphics driver gave up on the program");
    fflush(stdout);
    exit(1);
}
#define MUST(call, what) do { int r_ = (call); if (r_ < 0) stop(what, r_); } while (0)

/* ---------------------------------------------------------------- memory: a few large blocks, handed out in pieces */
typedef struct { VkDeviceMemory mem; uint8_t* map; VkDeviceSize size; int type, kind, n, cap; struct { VkDeviceSize at, len; } *hole; } Block;
typedef struct { int block; VkDeviceSize at, len; } Piece;
static Block blocks[1024];
static int nblocks;
static CRITICAL_SECTION mu;

static int memory_type(uint32_t bits, VkFlags want) {
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++)
        if (bits >> i & 1 && (memory.memoryTypes[i].propertyFlags & want) == want) return i;
    return -1;
}
/* kind: buffers and pictures are kept apart, they may not lie side by side */
static Piece take(VkMemoryRequirements r, VkFlags want, int kind) {
    int type = memory_type(r.memoryTypeBits, want);
    if (type < 0) type = memory_type(r.memoryTypeBits, want & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (type < 0) stop("no fitting memory", 0);
    EnterCriticalSection(&mu);
    for (int b = 0;; b++) {
        if (b == nblocks) {
            if (nblocks == 1024) stop("out of memory", 0);
            Block* k = &blocks[nblocks++];
            *k = (Block){.size = r.size > 32 << 20 ? r.size : 64 << 20, .type = type, .kind = kind, .n = 1, .cap = 64};
            VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, k->size, type};
            MUST(vkAllocateMemory(dev, &a, 0, &k->mem), "out of graphics memory (try a lower Resolution or Edge smoothing)");
            if (want & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) MUST(vkMapMemory(dev, k->mem, 0, VK_WHOLE_SIZE, 0, (void**)&k->map), "memory");
            k->hole = malloc(k->cap * sizeof *k->hole);
            k->hole[0].at = 0, k->hole[0].len = k->size;
        }
        Block* k = &blocks[b];
        if (!k->mem || k->type != type || k->kind != kind) continue;
        for (int i = 0; i < k->n; i++) {
            VkDeviceSize at = (k->hole[i].at + r.alignment - 1) / r.alignment * r.alignment, end = k->hole[i].at + k->hole[i].len;
            if (at + r.size > end) continue;
            Piece p = {b, k->hole[i].at, at + r.size - k->hole[i].at};         /* with what the alignment skipped */
            k->hole[i].at += p.len, k->hole[i].len -= p.len;
            if (!k->hole[i].len) memmove(&k->hole[i], &k->hole[i + 1], (--k->n - i) * sizeof *k->hole);
            LeaveCriticalSection(&mu);
            return p;
        }
    }
}
static VkDeviceSize start_of(Piece p, VkDeviceSize align) { return (p.at + align - 1) / align * align; }
static void give_back(Piece p) {
    if (!p.len) return;
    EnterCriticalSection(&mu);
    Block* k = &blocks[p.block];
    int i = 0;
    while (i < k->n && k->hole[i].at < p.at) i++;
    int left = i && k->hole[i - 1].at + k->hole[i - 1].len == p.at, right = i < k->n && p.at + p.len == k->hole[i].at;
    if (left && right) k->hole[i - 1].len += p.len + k->hole[i].len, memmove(&k->hole[i], &k->hole[i + 1], (--k->n - i) * sizeof *k->hole);
    else if (left) k->hole[i - 1].len += p.len;
    else if (right) k->hole[i].at = p.at, k->hole[i].len += p.len;
    else {
        if (k->n == k->cap) k->hole = realloc(k->hole, (k->cap *= 2) * sizeof *k->hole);
        memmove(&k->hole[i + 1], &k->hole[i], (k->n++ - i) * sizeof *k->hole);
        k->hole[i].at = p.at, k->hole[i].len = p.len;
    }
    if (k->n == 1 && k->hole[0].len == k->size && k->size > 64 << 20) {        /* a large one that is empty goes back to the card */
        vkFreeMemory(dev, k->mem, 0);
        free(k->hole);
        k->mem = 0;
    }
    LeaveCriticalSection(&mu);
}

typedef struct { VkBuffer b; VkDeviceSize size; Piece mem; uint8_t* map; } Buf;
static Buf buffer(VkDeviceSize size, VkFlags use, int host) {
    Buf o = {0, size};
    VkBufferCreateInfo c = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    VkMemoryRequirements r;
    MUST(vkCreateBuffer(dev, &c, 0, &o.b), "buffer");
    vkGetBufferMemoryRequirements(dev, o.b, &r);
    o.mem = take(r, host == 2 ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT :
                 host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, host);
    VkDeviceSize at = start_of(o.mem, r.alignment);
    MUST(vkBindBufferMemory(dev, o.b, blocks[o.mem.block].mem, at), "buffer memory");
    if (host) o.map = blocks[o.mem.block].map + at;
    return o;
}

/* a picture, and what was last done to it: the next use waits for that */
typedef struct { VkImage im; VkImageView view; Piece mem; int w, h, mips; VkImageLayout layout; VkPipelineStageFlags2 stage; VkAccessFlags2 access; VkImageAspectFlags aspect; } Img;
static Img image(int w, int h, int mips, int samples, VkFormat f, VkFlags use, VkImageAspectFlags aspect) {
    Img o = {.w = w, .h = h, .mips = mips, .aspect = aspect};
    VkImageCreateInfo c = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = mips, .arrayLayers = 1, .samples = samples, .usage = use};
    VkMemoryRequirements r;
    MUST(vkCreateImage(dev, &c, 0, &o.im), "the picture cannot be made (try Edge smoothing: Off)");
    vkGetImageMemoryRequirements(dev, o.im, &r);
    o.mem = take(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 3);
    MUST(vkBindImageMemory(dev, o.im, blocks[o.mem.block].mem, start_of(o.mem, r.alignment)), "picture memory");
    VkImageViewCreateInfo v = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = o.im, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = {aspect, 0, mips, 0, 1}};
    if (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) v.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    MUST(vkCreateImageView(dev, &v, 0, &o.view), "picture view");
    return o;
}
static void unmake(Img* i) {
    if (!i->im) return;
    vkDestroyImageView(dev, i->view, 0);
    vkDestroyImage(dev, i->im, 0);
    give_back(i->mem);
    memset(i, 0, sizeof *i);
}

/* ---------------------------------------------------------------- pictures under way */
#define NSLOT 3
typedef struct {
    VkCommandPool pool; VkCommandBuffer cb; VkFence done; VkSemaphore got;
    VkDescriptorPool sets[32]; int nsets, set_at;
    Buf room[64]; int nroom, room_at; VkDeviceSize room_used;       /* what goes to the card with it: textures, vertices, numbers */
    Buf dead[64]; int ndead;                                         /* outgrown buffers earlier pictures may still use */
    VkQueryPool times; int timed, busy;
} Slot;
static Slot slots[NSLOT], *slot = &slots[0];
static VkCommandBuffer cb;                       /* being written, or 0 */
static int rendering;                            /* between BeginRendering and EndRendering into the picture */
static double gpu_ms, gpu_max;
static unsigned gpu_count, long_draws, long_states, long_slow;

static void reset_bindings(void);
static void open_cb(void) {
    if (cb) return;
    slot = &slots[(slot - slots + 1) % NSLOT];
    if (slot->busy) {
        MUST(vkWaitForFences(dev, 1, &slot->done, 1, ~0ull), "waiting for the card");
        uint64_t t[2];
        if (slot->timed && vkGetQueryPoolResults(dev, slot->times, 0, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            double ms = (double)(t[1] - t[0]) * tick_ns / 1e6;
            gpu_ms += ms, gpu_count++;
            if (ms > gpu_max) gpu_max = ms;
        }
    }
    MUST(vkResetFences(dev, 1, &slot->done), "fence");
    for (int i = 0; i < slot->ndead; i++) vkDestroyBuffer(dev, slot->dead[i].b, 0), give_back(slot->dead[i].mem);
    slot->ndead = slot->busy = slot->timed = slot->room_at = 0, slot->room_used = 0;
    for (int i = 0; i <= slot->nsets && i < 32; i++) if (slot->sets[i]) vkResetDescriptorPool(dev, slot->sets[i], 0);
    slot->nsets = slot->set_at = 0;
    vkResetCommandPool(dev, slot->pool, 0);
    VkCommandBufferBeginInfo b = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    cb = slot->cb;
    MUST(vkBeginCommandBuffer(cb, &b), "commands");
    vkCmdResetQueryPool(cb, slot->times, 0, 2);
    vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, slot->times, 0);
    reset_bindings();
}
static void end_rendering(void) { if (rendering) vkCmdEndRendering(cb), rendering = 0; }
static void submit(VkSemaphore wait, VkSemaphore signal) {
    if (!cb) return;
    end_rendering();
    vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slot->times, 1);
    slot->timed = 1;
    MUST(vkEndCommandBuffer(cb), "commands");
    VkPipelineStageFlags at = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = wait != 0, .pWaitSemaphores = &wait, .pWaitDstStageMask = &at, .commandBufferCount = 1, .pCommandBuffers = &cb,
                      .signalSemaphoreCount = signal != 0, .pSignalSemaphores = &signal};
    MUST(vkQueueSubmit(queue, 1, &s, slot->done), "giving work to the card");
    slot->busy = 1;
    cb = 0;
}
static void finish(void) { submit(0, 0); }

/* room the processor writes and the card reads, for this picture only */
static void* room(size_t n, size_t align, VkBuffer* b, VkDeviceSize* at) {
    for (;; slot->room_at++, slot->room_used = 0) {
        if (slot->room_at == slot->nroom) {
            if (slot->nroom == 64) stop("out of memory", 0);
            slot->room[slot->nroom++] = buffer(n > 8 << 20 ? n : 8 << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 1);
        }
        Buf* r = &slot->room[slot->room_at];
        VkDeviceSize from = (slot->room_used + align - 1) / align * align;
        if (from + n > r->size) continue;
        slot->room_used = from + n;
        *b = r->b, *at = from;
        return r->map + from;
    }
}

static void to(Img* i, VkImageLayout layout, VkPipelineStageFlags2 stage, VkAccessFlags2 access) {
    VkAccessFlags2 writes = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    if (i->layout == layout && !(i->access & writes) && !(access & writes)) { i->stage |= stage, i->access |= access; return; }
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = i->stage, .srcAccessMask = i->access & writes, .dstStageMask = stage, .dstAccessMask = access,
                               .oldLayout = i->layout, .newLayout = layout, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = i->im, .subresourceRange = {i->aspect, 0, i->mips, 0, 1}};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &d);
    i->layout = layout, i->stage = stage, i->access = access;
}
#define READ_IT VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT
#define DRAW_IT VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT
#define COPY_FROM VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT
#define COPY_TO VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT
#define DEPTH_STAGES (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT)

static void buffers_wait(int before_copy) {      /* all earlier pictures have read, or: the copies have arrived */
    VkPipelineStageFlags2 use = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, tr = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = before_copy ? use | tr : tr, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = before_copy ? tr : use,
                          .dstAccessMask = before_copy ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT};
    VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &d);
}
static void put(VkBuffer b, VkDeviceSize at, const void* data, size_t n) {
    VkBuffer from;
    VkBufferCopy c = {0, at, n};
    memcpy(room(n, 16, &from, &c.srcOffset), data, n);
    vkCmdCopyBuffer(cb, from, b, 1, &c);
}

/* ---------------------------------------------------------------- textures */
#define NTX 65536
static Img tx[NTX];
static unsigned tx_free[NTX], tx_nfree, tx_top = 1;
static struct { unsigned id, number; } gone[NTX];                      /* dropped, still in use by recorded frames */
static struct { Img im; unsigned long at; } dying[NTX];                /* no recorded frame uses them, the card may */
static int ngone, ndying;
static unsigned long begun;
typedef struct Later { struct Later* next; int kind; unsigned at, n; void* data; } Later;
static Later *later, **later_end = &later;
static Img nothing;                              /* 1 x 1, for textures a draw does not have */

static void add_later(int kind, unsigned at, unsigned n, void* data) {
    Later* l = malloc(sizeof *l);
    if (!l || !data) stop("out of memory", 0);
    *l = (Later){0, kind, at, n, data};
    EnterCriticalSection(&mu);
    *later_end = l, later_end = &l->next;
    LeaveCriticalSection(&mu);
}
static void* copy_of(const void* p, size_t n) { void* c = malloc(n); if (!c) stop("out of memory", 0); return memcpy(c, p, n); }
static unsigned texture(int w, int h, void* px, int mips) {
    int levels = 1;
    if (mips) while ((w > h ? w : h) >> levels) levels++;
    Img t = image(w, h, levels, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | (px ? VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT), VK_IMAGE_ASPECT_COLOR_BIT);
    EnterCriticalSection(&mu);
    unsigned id = tx_nfree ? tx_free[--tx_nfree] : tx_top < NTX ? tx_top++ : 0;
    if (id) tx[id] = t;
    LeaveCriticalSection(&mu);
    if (!id) stop("too many textures", 0);
    if (px) add_later(0, id, 0, mips ? px : copy_of(px, (size_t)w * h * 4));
    return id;
}
static void drop(unsigned id, unsigned number) {
    if (!id) return;
    EnterCriticalSection(&mu);
    gone[ngone].id = id, gone[ngone++].number = number;
    LeaveCriticalSection(&mu);
}
static void arena(unsigned at, unsigned n, const void* data) { add_later(1, at * 16, n * 16, copy_of(data, n * 16)); }
static void numbers(unsigned at, unsigned n, const void* data) { add_later(2, at * 4, n * 4, copy_of(data, n * 4)); }

static Buf arena_buf, numbers_buf;
static void fill_texture(Img* t, const void* px) {
    VkBuffer from;
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {t->w, t->h, 1}};
    size_t n = (size_t)t->w * t->h * 4;
    memcpy(room(n, 16, &from, &c.bufferOffset), px, n);
    to(t, COPY_TO);
    vkCmdCopyBufferToImage(cb, from, t->im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    if (t->mips > 1) {
        int w = t->w, h = t->h;
        VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                                   .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = t->im, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
        for (int k = 1; k <= t->mips; k++) {     /* each from the one before; at the end all of them can be read from */
            b.subresourceRange.baseMipLevel = k - 1;
            vkCmdPipelineBarrier2(cb, &d);
            if (k == t->mips) break;
            int w2 = w > 1 ? w / 2 : 1, h2 = h > 1 ? h / 2 : 1;
            VkImageBlit l = {{VK_IMAGE_ASPECT_COLOR_BIT, k - 1, 0, 1}, {{0, 0, 0}, {w, h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, k, 0, 1}, {{0, 0, 0}, {w2, h2, 1}}};
            vkCmdBlitImage(cb, t->im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &l, VK_FILTER_LINEAR);
            w = w2, h = h2;
        }
        t->layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    to(t, READ_IT);
}
static void do_later(void) {
    EnterCriticalSection(&mu);
    Later* l = later;
    later = 0, later_end = &later;
    LeaveCriticalSection(&mu);
    while (l) {
        Later* next = l->next;
        if (l->kind == 0) { if (tx[l->at].im) fill_texture(&tx[l->at], l->data); }
        else put(l->kind == 1 ? arena_buf.b : numbers_buf.b, l->at, l->data, l->n);
        free(l->data);
        free(l);
        l = next;
    }
}

/* ---------------------------------------------------------------- the picture */
static int pic_w, pic_h, samples, win_w, win_h;
static Img color, zbuf, solid, front;            /* solid: one sample a pixel; without edge smoothing not there, color is used */
static VkFormat z_format;
#define SOLID (samples > 1 ? &solid : &color)
static int most_samples;
static void targets(int w, int h, int n, int ww, int wh) {
    submit(0, 0);
    vkDeviceWaitIdle(dev);
    unmake(&color), unmake(&zbuf), unmake(&solid), unmake(&front);
    n = n < 2 ? 1 : n;
    while (n > 1 && !(most_samples & n)) n /= 2;
    pic_w = w, pic_h = h, samples = n, win_w = ww, win_h = wh;
    VkFlags use = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    color = image(w, h, 1, n, VK_FORMAT_R8G8B8A8_UNORM, use | (n > 1 ? 0 : VK_IMAGE_USAGE_SAMPLED_BIT), VK_IMAGE_ASPECT_COLOR_BIT);
    zbuf = image(w, h, 1, n, z_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT | (z_format == VK_FORMAT_D24_UNORM_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : 0));
    if (n > 1) solid = image(w, h, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, use | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    front = image(ww, wh, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, use | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
}

/* ---------------------------------------------------------------- pipelines */
static VkDescriptorSetLayout l_lists, l_textures, l_pixel, l_flat;
static VkPipelineLayout layout_game, layout_flat;
static VkPipelineCache cache;
static VkShaderModule m_vs, m_mesh, m_any[2], m_own[2], m_flat, m_fill, m_copy;
typedef struct { int now[4], was[4], kind[4]; float view[4]; } Push;
typedef struct { float dst[4], uv[4], fill[4]; int swz[4]; float depth[4]; } FlatPush;

static VkShaderModule module(const uint32_t* code, size_t n) {
    VkShaderModuleCreateInfo c = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = code};
    VkShaderModule m = 0;
    MUST(vkCreateShaderModule(dev, &c, 0, &m), "shader");
    return m;
}
/* the colour stages, packed as card_vulkan.glsl reads them */
typedef struct { uint32_t head, word[32]; } Stages;
static Stages pack(const State* s) {
    Stages k;
    memset(&k, 0, sizeof k);
    k.head = s->nstage | s->alogic << 5 | s->atest[0] << 8 | s->atest[2] << 12;
    for (int i = 0; i < s->nstage; i++) {
        const int *c = s->cin[i], *a = s->ain[i], *x = s->cop[i], *y = s->aop[i], *o = s->ord[i];
        k.word[2 * i] = c[0] | c[1] << 4 | c[2] << 8 | c[3] << 12 | a[0] << 16 | a[1] << 19 | a[2] << 22 | a[3] << 25;
        k.word[2 * i + 1] = x[0] | x[1] << 2 | x[2] << 3 | x[3] << 6 | (y[0] | y[1] << 2 | y[2] << 3 | y[3] << 6) << 8 | (uint32_t)(o[0] | o[1] << 3 | o[2] << 6 | o[3] << 7) << 16;
    }
    return k;
}
/* what cannot be switched while drawing: the vertices' kind, blending, depth from a texture, samples */
typedef struct { int mesh, ztex, samples; uint32_t blend; } Fixed;
static VkPipeline pipeline(const Fixed* f, const Stages* own, VkShaderModule flat_ps, VkFormat format, int has_depth) {
    static const VkBlendFactor src[8] = {0, 1, 4, 5, 6, 7, 8, 9}, dst[8] = {0, 1, 2, 3, 6, 7, 8, 9};
    VkSpecializationMapEntry e[33];
    for (int i = 0; i < 33; i++) e[i] = (VkSpecializationMapEntry){i, i * 4, 4};
    VkSpecializationInfo spec = {33, e, sizeof *own, own};
    int flat = flat_ps != 0;
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = flat ? m_flat : f->mesh ? m_mesh : m_vs, .pName = "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = flat ? flat_ps : own ? m_own[f->ztex] : m_any[f->ztex], .pName = "main", .pSpecializationInfo = own ? &spec : 0}};
    VkVertexInputBindingDescription vb[2] = {{0, sizeof(Out), 0}, {1, 4, 0}};
    VkVertexInputAttributeDescription va[6] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16}, {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32}, {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 48},
                                               {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 64}, {5, 1, VK_FORMAT_R32_SFLOAT, 0}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (!flat && !f->mesh) vi.vertexBindingDescriptionCount = 2, vi.pVertexBindingDescriptions = vb, vi.vertexAttributeDescriptionCount = 6, vi.pVertexAttributeDescriptions = va;
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = flat ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    /* rows run downwards: what OpenGL calls anticlockwise is clockwise here */
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = f->samples};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    uint32_t b = f->blend;
    int sub = b >> 11 & 1;
    VkPipelineColorBlendAttachmentState ba = {(b & 0x801) != 0, sub ? 1 : src[b >> 8 & 7], sub ? 1 : dst[b >> 5 & 7], sub ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD, sub ? 1 : src[b >> 8 & 7], sub ? 1 : dst[b >> 5 & 7],
                                              sub ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD, (b >> 3 & 1 ? 7 : 0) | (b >> 4 & 1 ? 8 : 0)};
    VkPipelineColorBlendStateCreateInfo bs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dy[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP};
    VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 6, .pDynamicStates = dy};
    VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &format, .depthAttachmentFormat = has_depth ? z_format : 0};
    VkGraphicsPipelineCreateInfo c = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vi, &ia, 0, &vp, &rs, &ms, &ds, &bs, &dyn, flat ? layout_flat : layout_game};
    VkPipeline p = 0;
    int r = vkCreateGraphicsPipelines(dev, cache, 1, &c, 0, &p);
    if (r) printf("[host] a pipeline was refused (%d)\n", r);
    return p;
}

/* As with Direct3D: a program of its own for every setting met, made in the background, and one that can do all of them until then */
typedef struct { uint64_t key; Fixed f; Stages s; volatile VkPipeline p; } Own;
#define NOWN 4096
static Own own[NOWN], any[256];
static int nown, own_todo[NOWN], own_on = 1;
static volatile LONG own_asked, own_made;
static HANDLE own_wake;
static DWORD WINAPI own_maker(void* unused) {
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        while (own_made >= own_asked) WaitForSingleObject(own_wake, INFINITE);
        Own* w = &own[own_todo[own_made]];
        VkPipeline p = pipeline(&w->f, &w->s, 0, VK_FORMAT_R8G8B8A8_UNORM, 1);
        MemoryBarrier();
        w->p = p;
        InterlockedIncrement(&own_made);
    }
    return 0;
}
static VkPipeline find_pipeline(const State* s, int mesh, const Stages* k, int* slow) {
    uint32_t b = s->cm & 0xff9;
    if (!(b & 0x801)) b &= 0x18;
    if (b & 0x800) b &= 0x818;
    Fixed f = {mesh, s->ztype != 0, samples, b};
    uint64_t base = xxh64((const uint8_t*)&f, sizeof f), key = (base ^ xxh64((const uint8_t*)k, sizeof *k)) | 1;
    unsigned i = key >> 32 & (NOWN - 1);
    while (own[i].key && own[i].key != key) i = (i + 1) & (NOWN - 1);
    if (!own[i].key && own_on && nown < NOWN * 3 / 4) {
        own[i].f = f, own[i].s = *k, own[i].key = key;
        own_todo[nown++] = i;
        InterlockedIncrement(&own_asked);
        SetEvent(own_wake);
    }
    if (own[i].p) return own[i].p;
    *slow = 1;
    base |= 1;
    for (i = base >> 32 & 255; any[i].key && any[i].key != base; i = (i + 1) & 255) ;
    if (!any[i].key) any[i].p = pipeline(&f, 0, 0, VK_FORMAT_R8G8B8A8_UNORM, 1), any[i].key = base;
    if (!any[i].p) stop("a shader was refused", 0);
    return any[i].p;
}
static VkPipeline flat_pipeline(int fill, VkFormat format, int n, uint32_t blend, int depth) {
    static struct { int fill, n, depth; VkFormat format; uint32_t blend; VkPipeline p; } have[32];
    int i = 0;
    for (; have[i].p; i++) if (have[i].fill == fill && have[i].n == n && have[i].format == format && have[i].blend == blend && have[i].depth == depth) return have[i].p;
    Fixed f = {0, 0, n, blend};
    have[i].fill = fill, have[i].n = n, have[i].format = format, have[i].blend = blend, have[i].depth = depth;
    if (i >= 31 || !(have[i].p = pipeline(&f, 0, fill ? m_fill : m_copy, format, depth))) stop("a shader was refused", 0);
    return have[i].p;
}

/* ---------------------------------------------------------------- descriptors */
static VkDescriptorSet new_set(VkDescriptorSetLayout l) {
    if (slot->set_at == 1024) slot->nsets++, slot->set_at = 0;
    if (slot->nsets == 32) stop("too many draws", 0);
    if (!slot->sets[slot->nsets]) {
        VkDescriptorPoolSize z[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 512}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 256}};
        VkDescriptorPoolCreateInfo c = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = 3, .pPoolSizes = z};
        MUST(vkCreateDescriptorPool(dev, &c, 0, &slot->sets[slot->nsets]), "descriptors");
    }
    slot->set_at++;
    VkDescriptorSetAllocateInfo a = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = slot->sets[slot->nsets], .descriptorSetCount = 1, .pSetLayouts = &l};
    VkDescriptorSet s;
    MUST(vkAllocateDescriptorSets(dev, &a, &s), "descriptors");
    return s;
}
static VkSampler sampler(uint32_t mode, int mips) {          /* bits: 0-1 and 2-3 repeat, 4 and 7 smooth when larger, smaller */
    static VkSampler have[2][64];
    unsigned i = (mode & 31) | (mode >> 7 & 1) << 5;
    if (!have[mips][i]) {
        static const VkSamplerAddressMode wrap[4] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        int large = i >> 4 & 1, small = i >> 5 & 1;
        /* without mipmaps 0.25: Vulkan tells larger from smaller by the level, which 0 would hide */
        VkSamplerCreateInfo c = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = large, .minFilter = small, .mipmapMode = mips && small ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                 .addressModeU = wrap[i & 3], .addressModeV = wrap[i >> 2 & 3], .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = mips && small ? VK_LOD_CLAMP_NONE : 0.25f};
        MUST(vkCreateSampler(dev, &c, 0, &have[mips][i]), "sampler");
    }
    return have[mips][i];
}

/* ---------------------------------------------------------------- a frame's lists */
enum { B_VERTS, B_FROM, B_DYN, B_XF, B_NUM, B_KINDS };
static struct { Buf b[B_KINDS]; unsigned serial; } sent[8];
static const CardList* cur;
static VkPipeline bound_pipe;
static VkDescriptorSet lists_set;
static unsigned bound_tex[8];
static uint32_t bound_mode[8];
static int skip, bound_num, have_tex, bound_verts;
static float part;

static void reset_bindings(void) { bound_pipe = 0, have_tex = 0, bound_num = -1, bound_verts = 0; }
static int needs_sending(const CardList* l) { return sent[l->slot].serial != l->serial || !sent[l->slot].b[0].b; }
static void send(const CardList* l) {
    if (!needs_sending(l)) return;
    static const VkFlags use[B_KINDS] = {VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_BUFFER_USAGE_INDEX_BUFFER_BIT};
    const void* data[B_KINDS] = {l->v, l->from, l->dyn, l->xf, l->num};
    size_t n[B_KINDS] = {l->nv * sizeof(Out), l->nv * sizeof(float), l->ndyn * 4u, l->nxf * 4u, l->nnum * 4u};
    for (int k = 0; k < B_KINDS; k++) {
        Buf* b = &sent[l->slot].b[k];
        if (!b->b || n[k] > b->size) {
            if (b->b) { if (slot->ndead == 64) stop("buffers", 0); slot->dead[slot->ndead++] = *b; }
            *b = buffer(((n[k] + n[k] / 2) | 65535) + 1, use[k] | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
        }
        if (n[k]) put(b->b, 0, data[k], n[k]);
    }
    sent[l->slot].serial = l->serial;
}
static void begin(const CardList* now, const CardList* before, float a) {
    submit(0, 0);                                /* one that was not shown */
    open_cb();
    begun++;
    int left = 0;
    for (int i = 0; i < ndying; i++) if (begun - dying[i].at > NSLOT) unmake(&dying[i].im); else dying[left++] = dying[i];
    ndying = left, left = 0;
    EnterCriticalSection(&mu);                   /* textures no list from this one on uses; the card may still draw with them */
    for (int i = 0; i < ngone; i++)
        if ((int)(now->number - gone[i].number) > 0 && ndying < NTX) {
            dying[ndying].im = tx[gone[i].id], dying[ndying++].at = begun;
            memset(&tx[gone[i].id], 0, sizeof(Img));
            tx_free[tx_nfree++] = gone[i].id;
        } else gone[left++] = gone[i];
    ngone = left;
    LeaveCriticalSection(&mu);
    if (later || needs_sending(now) || needs_sending(before)) {
        buffers_wait(1);
        do_later();
        send(before);
        send(now);
        buffers_wait(0);
    }
    cur = now, part = a;
    lists_set = new_set(l_lists);
    VkBuffer b[6] = {sent[before->slot].b[B_VERTS].b, arena_buf.b, sent[now->slot].b[B_DYN].b, sent[before->slot].b[B_DYN].b, sent[now->slot].b[B_XF].b, sent[before->slot].b[B_XF].b};
    VkDescriptorBufferInfo bi[6];
    VkWriteDescriptorSet w[6];
    for (int i = 0; i < 6; i++) {
        bi[i] = (VkDescriptorBufferInfo){b[i], 0, VK_WHOLE_SIZE};
        w[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = lists_set, .dstBinding = i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[i]};
    }
    vkUpdateDescriptorSets(dev, 6, w, 0, 0);
    reset_bindings();
}

/* ---------------------------------------------------------------- drawing */
static void view_all(int w, int h) {
    VkViewport v = {0, 0, w, h, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &v);
}
static void scissor(int x0, int y0, int x1, int y1, int w, int h) {
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0, x1 = x1 > w ? w : x1, y1 = y1 > h ? h : y1;
    VkRect2D r = {{x0 > w ? w : x0, y0 > h ? h : y0}, {x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0}};
    vkCmdSetScissor(cb, 0, 1, &r);
}
static void render_to(Img* i, Img* z, int w, int h, int clear_first) {
    end_rendering();
    to(i, DRAW_IT);
    if (z) to(z, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, DEPTH_STAGES, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo c = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = i->view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = clear_first ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                                   .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = {{{0, 0, 0, 1}}}};
    VkRenderingAttachmentInfo d = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = z ? z->view : 0, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo r = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &c, .pDepthAttachment = z ? &d : 0};
    vkCmdBeginRendering(cb, &r);
    view_all(w, h);
    rendering = z ? 1 : 2;                       /* 1: the game's picture */
}
static void state(const State* s, int mesh) {
    static VkDeviceSize pixel_align = 256;
    static const float weights[4][4] = {{0, 0, 0, 1}, {1, 0, 0, 256}, {65536, 256, 1, 0}, {0}};      /* Z8, Z16, Z24X8 */
    long_states++;
    for (int m = 0; m < 8; m++)                  /* pictures copied from the screen must have arrived, which cannot be asked while drawing */
        if (s->tex[m] && tx[s->tex[m]].layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && tx[s->tex[m]].im) { end_rendering(); to(&tx[s->tex[m]], READ_IT); }
    if (rendering != 1) render_to(&color, &zbuf, pic_w, pic_h, 0);
    Stages k = pack(s);
    int slow = 0;
    VkPipeline p = find_pipeline(s, mesh, &k, &slow);
    long_slow += slow;
    if (p != bound_pipe) vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, bound_pipe = p);
    struct { float kc[16][4], creg[4][4]; int aref[4]; float ztex[4], zw[4]; uint32_t head[4], words[32]; } *u;
    VkBuffer ub;
    VkDeviceSize at;
    u = room(sizeof *u, pixel_align, &ub, &at);
    memcpy(u->kc, s->kc, (size_t)s->nstage * 16), memcpy(u->creg, s->creg, sizeof u->creg);
    u->aref[0] = s->atest[1], u->aref[1] = s->atest[3];
    u->ztex[0] = (float)(s->ztype >> 2), u->ztex[1] = s->zbias;
    memcpy(u->zw, weights[s->ztype & 3], 16);
    u->head[0] = k.head;
    memcpy(u->words, k.word, sizeof u->words);
    static VkBuffer pixel_of[NSLOT];             /* the set names the buffer, the place in it comes with the binding */
    static VkDescriptorSet pixel_set[NSLOT];
    static unsigned long pixel_when[NSLOT];
    int me = slot - slots;
    int fresh = !have_tex;
    if (pixel_of[me] != ub || pixel_when[me] != begun) {
        pixel_of[me] = ub, pixel_when[me] = begun, pixel_set[me] = new_set(l_pixel);
        VkDescriptorBufferInfo bi = {ub, 0, sizeof *u};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = pixel_set[me], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &bi};
        vkUpdateDescriptorSets(dev, 1, &w, 0, 0);
    }
    if (fresh || memcmp(bound_tex, s->tex, sizeof bound_tex) || memcmp(bound_mode, s->mode, sizeof bound_mode)) {
        VkDescriptorSet set = new_set(l_textures);
        VkDescriptorImageInfo ii[8];
        for (int m = 0; m < 8; m++) {
            const Img* t = s->tex[m] && tx[s->tex[m]].im ? &tx[s->tex[m]] : &nothing;
            ii[m] = (VkDescriptorImageInfo){sampler(t == &nothing ? 0 : s->mode[m], t->mips > 1), t->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        }
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 8, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = ii};
        vkUpdateDescriptorSets(dev, 1, &w, 0, 0);
        VkDescriptorSet two[2] = {lists_set, set};
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_game, 0, 2, two, 0, 0);
        memcpy(bound_tex, s->tex, sizeof bound_tex), memcpy(bound_mode, s->mode, sizeof bound_mode);
        have_tex = 1;
    }
    uint32_t off = (uint32_t)at;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_game, 2, 1, &pixel_set[me], 1, &off);
    if (!mesh) {
        Push c = {.view = {0, 0, 0, part}};
        vkCmdPushConstants(cb, layout_game, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof c, &c);
        if (!bound_verts) {
            VkBuffer vb[2] = {sent[cur->slot].b[B_VERTS].b, sent[cur->slot].b[B_FROM].b};
            VkDeviceSize zero[2] = {0, 0};
            vkCmdBindVertexBuffers(cb, 0, 2, vb, zero);
            bound_verts = 1;
        }
    }
    vkCmdSetDepthTestEnable(cb, s->z & 1);
    vkCmdSetDepthWriteEnable(cb, (s->z & 1) && s->z >> 4 & 1);
    vkCmdSetDepthCompareOp(cb, s->z >> 1 & 7);
    vkCmdSetCullMode(cb, s->cull == 1 ? VK_CULL_MODE_BACK_BIT : s->cull == 2 ? VK_CULL_MODE_FRONT_BIT : 0);
    skip = s->cull == 3 || !s->sc[2] || !s->sc[3];
    scissor(s->sc[0], s->sc[1], s->sc[0] + s->sc[2], s->sc[1] + s->sc[3], pic_w, pic_h);
}
static void draw(int first, int count) {
    if (skip) return;
    vkCmdDraw(cb, count, 1, first, 0);
    long_draws++;
}
static void mesh(const int* at, const int* was, const int* kind, const float* view, int first, int count) {
    if (skip) return;
    Push c = {{at[0], at[1], at[2], at[3]}, {was[0], was[1], was[2], was[3]}, {kind[0], kind[1], kind[2], 0}, {view[0], view[1], view[2], part}};
    vkCmdPushConstants(cb, layout_game, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof c, &c);
    if (bound_num != at[3]) vkCmdBindIndexBuffer(cb, (bound_num = at[3]) ? sent[cur->slot].b[B_NUM].b : numbers_buf.b, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cb, count, 1, first, 0, 0);
    long_draws++;
}

/* one rectangle into what is being rendered to: dst in pixels of the target (w x h), src in pixels of `from` or 0 */
static void flat(VkFormat format, int n, int depth_there, int w, int h, const float* dst, Img* from, const float* src, int smooth, const int* swizzle, const float* rgba, float depth, uint32_t blend) {
    FlatPush c = {{dst[0] / w * 2 - 1, dst[1] / h * 2 - 1, dst[2] / w * 2 - 1, dst[3] / h * 2 - 1}, {0}, {0}, {0, 1, 2, 3}, {depth}};
    if (src) c.uv[0] = src[0] / from->w, c.uv[1] = src[1] / from->h, c.uv[2] = src[2] / from->w, c.uv[3] = src[3] / from->h;
    if (swizzle) for (int i = 0; i < 4; i++) c.swz[i] = swizzle[i] == 1 ? 4 : swizzle[i] - 0x1903;
    if (rgba) memcpy(c.fill, rgba, 16);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, flat_pipeline(!from, format, n, blend, depth_there));
    if (from) {
        VkDescriptorSet set = new_set(l_flat);
        VkDescriptorImageInfo ii = {sampler(smooth ? 0x90 : 0, 0), from->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet s = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
        vkUpdateDescriptorSets(dev, 1, &s, 0, 0);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_flat, 0, 1, &set, 0, 0);
    }
    vkCmdPushConstants(cb, layout_flat, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof c, &c);
    vkCmdSetCullMode(cb, 0);
    vkCmdSetDepthTestEnable(cb, depth_there), vkCmdSetDepthWriteEnable(cb, depth_there), vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
    scissor(0, 0, w, h, w, h);
    vkCmdDraw(cb, 4, 1, 0, 0);
    reset_bindings();
}
#define RGBA8 VK_FORMAT_R8G8B8A8_UNORM
/* the average of the samples of this part, in `solid` */
static void make_solid(int x0, int y0, int x1, int y1) {
    end_rendering();
    if (samples < 2) return;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0, x1 = x1 > pic_w ? pic_w : x1, y1 = y1 > pic_h ? pic_h : y1;
    if (x1 <= x0 || y1 <= y0) return;
    to(&color, COPY_FROM), to(&solid, COPY_TO);
    VkImageResolve r = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {x0, y0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {x0, y0, 0}, {x1 - x0, y1 - y0, 1}};
    vkCmdResolveImage(cb, color.im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, solid.im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
}
static void copy(unsigned id, const int* swizzle, const int* r, int pw, int ph) {
    float s[4] = {r[0], r[1], r[2], r[3]}, d[4] = {0, 0, pw, ph};
    make_solid(r[0], r[1], r[2], r[3]);
    to(SOLID, READ_IT);
    render_to(&tx[id], 0, pw, ph, 0);
    flat(RGBA8, 1, 0, pw, ph, d, SOLID, s, 1, swizzle, 0, 0, 0x18);
}
static void clear(const int* r, const float* rgba, float depth) {
    open_cb();
    if (rendering != 1) render_to(&color, &zbuf, pic_w, pic_h, 0);
    int x0 = r[0] < 0 ? 0 : r[0], y0 = r[1] < 0 ? 0 : r[1], x1 = r[2] > pic_w ? pic_w : r[2], y1 = r[3] > pic_h ? pic_h : r[3];
    if (x1 <= x0 || y1 <= y0) return;
    VkClearAttachment a[2] = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, {{{rgba[0], rgba[1], rgba[2], rgba[3]}}}}, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, {.depthStencil = {depth, 0}}}};
    VkClearRect c = {{{x0, y0}, {x1 - x0, y1 - y0}}, 0, 1};
    vkCmdClearAttachments(cb, 2, a, 1, &c);
}
static void rescale(unsigned from, unsigned to_, int w, int h) {
    float s[4] = {0, 0, tx[from].w, tx[from].h}, d[4] = {0, 0, w, h};
    open_cb();
    end_rendering();
    to(&tx[from], READ_IT);
    render_to(&tx[to_], 0, w, h, 0);
    flat(RGBA8, 1, 0, w, h, d, &tx[from], s, 1, 0, 0, 0, 0x18);
    end_rendering();
}

/* ---------------------------------------------------------------- to the window */
static VkSurfaceKHR surface;
static VkSwapchainKHR chain;
static VkFormat chain_format;
static VkColorSpaceKHR chain_space;
static Img back[8];
static VkSemaphore drawn[8], spare;
static uint32_t nback, turn;
static int have_turn, chain_w, chain_h, chain_old;
static uint64_t shown_id;
static LARGE_INTEGER shown_at;
static double step_least, step_most;
static unsigned long_shown, long_late, long_skipped;

/* a new one: the window has another size.  0 = there is nothing to show in (minimised) */
static int make_chain(void) {
    VkSurfaceCapabilitiesKHR c;
    submit(0, 0);
    vkDeviceWaitIdle(dev);
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &c) < 0 || !c.currentExtent.width || !c.currentExtent.height) return 0;
    VkSwapchainKHR old = chain;
    VkSwapchainCreateInfoKHR s = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface, .minImageCount = c.minImageCount < 2 ? 2 : c.minImageCount, .imageFormat = chain_format, .imageColorSpace = chain_space,
                                  .imageExtent = c.currentExtent, .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .preTransform = c.currentTransform, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                                  .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = 1, .oldSwapchain = old};
    if (s.minImageCount < 3 && (!c.maxImageCount || c.maxImageCount >= 3)) s.minImageCount = 3;
    chain = 0;
    int r = vkCreateSwapchainKHR(dev, &s, 0, &chain);
    for (uint32_t i = 0; i < nback; i++) vkDestroyImageView(dev, back[i].view, 0);
    if (old) vkDestroySwapchainKHR(dev, old, 0);
    nback = 0, have_turn = 0, shown_id = 0;
    if (spare) vkDestroySemaphore(dev, spare, 0);                      /* a turn that was never used has set it */
    VkSemaphoreCreateInfo sc = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    MUST(vkCreateSemaphore(dev, &sc, 0, &spare), "semaphore");
    if (r < 0) { chain = 0; return 0; }
    VkImage im[8];
    nback = 8;
    MUST(vkGetSwapchainImagesKHR(dev, chain, &nback, im), "window");
    for (uint32_t i = 0; i < nback; i++) {
        back[i] = (Img){.im = im[i], .w = s.imageExtent.width, .h = s.imageExtent.height, .mips = 1, .aspect = VK_IMAGE_ASPECT_COLOR_BIT};
        VkImageViewCreateInfo v = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = chain_format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        MUST(vkCreateImageView(dev, &v, 0, &back[i].view), "window");
        if (!drawn[i]) MUST(vkCreateSemaphore(dev, &sc, 0, &drawn[i]), "semaphore");
    }
    chain_w = s.imageExtent.width, chain_h = s.imageExtent.height, chain_old = 0;
    return 1;
}
/* the picture before this one is on the screen, and there is a place for the next */
static int ready(int ms) {
    if (have_turn) return 1;
    if ((!chain || chain_old) && !make_chain()) { if (ms) Sleep(ms); return 0; }
    if (vkWaitForPresentKHR && shown_id) {
        int r = vkWaitForPresentKHR(dev, chain, shown_id, ms * 1000000ull);
        if (r == VK_TIMEOUT) return 0;
        if (r < 0) { chain_old = 1; return 0; }
    }
    int r = vkAcquireNextImageKHR(dev, chain, ms * 1000000ull, spare, 0, &turn);
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return 0;
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { chain_old = 1; return 0; }
    if (r < 0) stop("the window", r);
    return have_turn = 1;
}
static void compose(const int* src, const int* dst, int sides) {
    float s[4] = {src[0], src[1], src[2], src[3]}, d[4] = {dst[0], dst[1], dst[2], dst[3]};
    open_cb();
    make_solid(src[0], src[1], src[2], src[3]);
    to(SOLID, READ_IT);
    render_to(&front, 0, win_w, win_h, 1);
    flat(RGBA8, 1, 0, win_w, win_h, d, SOLID, s, 1, 0, 0, 0, 0x18);
    if (sides)
        for (int k = 0; k < 2; k++) {
            float x = (k ? src[2] - 3 : src[0] + 2) + 0.5f, s2[4] = {x, src[1], x, src[3]}, d2[4] = {k ? dst[2] : 0, dst[1], k ? win_w : dst[0], dst[3]};
            flat(RGBA8, 1, 0, win_w, win_h, d2, SOLID, s2, 0, 0, 0, 0, 0x18);
        }
    end_rendering();
}
static void read_front(uint8_t* rgb) {
    size_t n = (size_t)win_w * win_h * 4;
    Buf b = buffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, 2);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {win_w, win_h, 1}};
    end_rendering();
    to(&front, COPY_FROM);
    vkCmdCopyImageToBuffer(cb, front.im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.b, 1, &c);
    submit(0, 0);
    vkDeviceWaitIdle(dev);
    for (int y = win_h - 1; y >= 0; y--) {
        const uint8_t* p = b.map + (size_t)y * win_w * 4;
        for (int x = 0; x < win_w; x++, p += 4) *rgb++ = p[0], *rgb++ = p[1], *rgb++ = p[2];
    }
    vkDestroyBuffer(dev, b.b, 0);
    give_back(b.mem);
    open_cb();
}
static Img label_img;
static int show(int cw, int ch, const CardLabel* label) {
    if (!have_turn) { long_skipped++; submit(0, 0); return 0; }
    cw = chain_w, ch = chain_h;                  /* what the window was when this place was made */
    int w = cw, h = ch;
    if ((int64_t)cw * win_h > (int64_t)ch * win_w) w = (int)((int64_t)ch * win_w / win_h);
    else h = (int)((int64_t)cw * win_h / win_w);
    int x = (cw - w) / 2, y = (ch - h) / 2, counter = label && label->px && label->pw;
    float s[4] = {0, 0, win_w, win_h}, d[4] = {x, y, x + w, y + h};
    Img* b = &back[turn];
    open_cb();                                   /* a new window size has sent the picture off already */
    end_rendering();
    if (counter) {
        if (!label_img.im) label_img = image(label->w, label->h, 1, 1, RGBA8, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        fill_texture(&label_img, label->px);
    }
    to(&front, READ_IT);
    b->layout = VK_IMAGE_LAYOUT_UNDEFINED, b->stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, b->access = 0;
    render_to(b, 0, cw, ch, 1);
    flat(chain_format, 1, 0, cw, ch, d, &front, s, w != win_w || h != win_h, 0, 0, 0, 0x18);
    if (counter) {
        float s2[4] = {0, 0, label->u * label->w, label->v * label->h}, d2[4] = {label->x, label->y, label->x + label->pw, label->y + label->ph};
        flat(chain_format, 1, 0, cw, ch, d2, &label_img, s2, 0, 0, 0, 0, 1 | 0x18 | 4 << 8 | 5 << 5);
    }
    end_rendering();
    to(b, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0);
    VkSemaphore wait = spare;                    /* the slot's own is free again: its last picture is done */
    spare = slot->got, slot->got = wait;
    submit(wait, drawn[turn]);
    uint64_t id = shown_id + 1;
    VkPresentIdKHR pid = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR, 0, 1, &id};
    VkPresentInfoKHR p = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, vkWaitForPresentKHR ? &pid : 0, 1, &drawn[turn], 1, &chain, &turn};
    int r = vkQueuePresentKHR(queue, &p);
    have_turn = 0;
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) chain_old = 1;
    else if (r < 0) stop("showing a picture", r);
    if (r >= 0) shown_id = id;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (shown_at.QuadPart) {
        double ms = (now.QuadPart - shown_at.QuadPart) * 1000.0 / ticks.QuadPart;
        if (!long_shown || ms < step_least) step_least = ms;
        if (!long_shown || ms > step_most) step_most = ms;
        long_shown++;
    }
    shown_at = now;
    return 1;
}
static void report(char* t, int max) {
    snprintf(t, max, "[card] %u pictures, %.1f to %.1f ms apart, %u not shown; the card worked %.1f ms on one (most %.1f); %u draws, %u states (%u by the slow shader), %ld shaders made, %d waiting",
             long_shown, step_least, step_most, long_skipped, gpu_count ? gpu_ms / gpu_count : 0, gpu_max, long_draws / (long_shown + 1), long_states / (long_shown + 1), long_slow / (long_shown + 1),
             (long)own_made, (int)(own_asked - own_made));
    long_shown = long_skipped = long_draws = long_states = long_slow = gpu_count = 0;
    gpu_ms = gpu_max = 0;
}

/* ---------------------------------------------------------------- start */
static PFN_vkGetInstanceProcAddr get;
static VkDescriptorSetLayout set_layout(int n, VkDescriptorType t, int each, VkFlags stages) {
    VkDescriptorSetLayoutBinding b[8];
    for (int i = 0; i < n; i++) b[i] = (VkDescriptorSetLayoutBinding){i, t, each, stages};
    VkDescriptorSetLayoutCreateInfo c = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n, .pBindings = b};
    VkDescriptorSetLayout l = 0;
    MUST(vkCreateDescriptorSetLayout(dev, &c, 0, &l), "layout");
    return l;
}
static VkPipelineLayout pipe_layout(int n, const VkDescriptorSetLayout* l, VkFlags stages, int size) {
    VkPushConstantRange r = {stages, 0, size};
    VkPipelineLayoutCreateInfo c = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = n, .pSetLayouts = l, .pushConstantRangeCount = 1, .pPushConstantRanges = &r};
    VkPipelineLayout o = 0;
    MUST(vkCreatePipelineLayout(dev, &c, 0, &o), "layout");
    return o;
}
static int cannot(const char* why) { printf("[host] Vulkan: %s\n", why); return 0; }
static int has(const VkExtensionProperties* e, uint32_t n, const char* name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1; return 0; }

static int open_card(void) {
    HMODULE dll = LoadLibraryA("vulkan-1.dll");
    if (!dll) return cannot("the graphics driver has none");
    get = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(dll, "vkGetInstanceProcAddr");
    InitializeCriticalSection(&mu);
    QueryPerformanceFrequency(&ticks);
    PFN_vkCreateInstance make = get ? (PFN_vkCreateInstance)get(0, "vkCreateInstance") : 0;
    static const char* ie[2] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "GA+ Recomp", .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app, .enabledExtensionCount = 2, .ppEnabledExtensionNames = ie};
    if (!make || make(&ic, 0, &inst) != VK_SUCCESS) return cannot("it does not start");
#define LOAD(n) n = (PFN_##n)get(inst, #n);
    FN(LOAD)
    VkPhysicalDevice all[16];
    uint32_t n = 16;
    VkPhysicalDeviceProperties pr = {0}, q;
    vkEnumeratePhysicalDevices(inst, &n, all);
    for (uint32_t i = 0; i < n; i++) {           /* one with 1.3; a card of its own before one inside the processor */
        vkGetPhysicalDeviceProperties(all[i], &q);
        if (q.apiVersion < VK_API_VERSION_1_3 || q.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;
        if (!phys || (q.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU && pr.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) phys = all[i], pr = q;
    }
    if (!phys) return cannot("no graphics card with version 1.3");
    static VkExtensionProperties ext[512];
    n = 512;
    vkEnumerateDeviceExtensionProperties(phys, 0, &n, ext);
    if (!has(ext, n, "VK_KHR_swapchain")) return cannot("it cannot show pictures");
    int wait = has(ext, n, "VK_KHR_present_id") && has(ext, n, "VK_KHR_present_wait") && !getenv("CARD_NOWAIT");
    VkPhysicalDevicePresentWaitFeaturesKHR fw = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    VkPhysicalDevicePresentIdFeaturesKHR fi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, &fw};
    VkPhysicalDeviceVulkan13Features f3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, wait ? &fi : 0};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f3};
    vkGetPhysicalDeviceFeatures2(phys, &f2);
    if (!f3.dynamicRendering || !f3.synchronization2) return cannot("the card lacks something needed");
    if (wait && (!fw.presentWait || !fi.presentId)) wait = 0;
    fw = (VkPhysicalDevicePresentWaitFeaturesKHR){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR, 0, 1};
    fi = (VkPhysicalDevicePresentIdFeaturesKHR){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, &fw, 1};
    f3 = (VkPhysicalDeviceVulkan13Features){VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, wait ? &fi : 0, .dynamicRendering = 1, .synchronization2 = 1};
    VkQueueFamilyProperties fam[16];
    n = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, fam);
    for (family = 0; family < n && !(fam[family].queueFlags & VK_QUEUE_GRAPHICS_BIT); family++) ;
    if (family == n) return cannot("the card does not draw");
    static const char* de[3] = {"VK_KHR_swapchain", "VK_KHR_present_id", "VK_KHR_present_wait"};
    float one = 1;
    VkDeviceQueueCreateInfo qc = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &one};
    VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f3, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc, .enabledExtensionCount = wait ? 3 : 1, .ppEnabledExtensionNames = de};
    if (vkCreateDevice(phys, &dc, 0, &dev) != VK_SUCCESS) return cannot("the card refuses");
    if (wait) vkWaitForPresentKHR = (PFN_vkWaitForPresentKHR)vkGetDeviceProcAddr(dev, "vkWaitForPresentKHR");
#define FAST(n) { void* f_ = (void*)vkGetDeviceProcAddr(dev, #n); if (f_ && strncmp(#n, "vkGetPhysical", 13)) n = (PFN_##n)f_; }
    PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr_ = vkGetDeviceProcAddr;
    FN(FAST)
    vkGetDeviceProcAddr = vkGetDeviceProcAddr_;
    vkGetDeviceQueue(dev, family, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(phys, &memory);
    tick_ns = pr.limits.timestampPeriod;
    most_samples = pr.limits.framebufferColorSampleCounts & pr.limits.framebufferDepthSampleCounts;
    static const VkFormat zf[3] = {VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D32_SFLOAT};
    for (int i = 0; i < 3 && !z_format; i++) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(phys, zf[i], &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) z_format = zf[i];
    }
    for (int i = 0; i < NSLOT; i++) {
        Slot* s = &slots[i];
        VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = family};
        MUST(vkCreateCommandPool(dev, &pc, 0, &s->pool), "commands");
        VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->pool, .commandBufferCount = 1};
        MUST(vkAllocateCommandBuffers(dev, &ca, &s->cb), "commands");
        VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkSemaphoreCreateInfo sc = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkQueryPoolCreateInfo tc = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2};
        MUST(vkCreateFence(dev, &fc, 0, &s->done), "fence");
        MUST(vkCreateSemaphore(dev, &sc, 0, &s->got), "semaphore");
        MUST(vkCreateQueryPool(dev, &tc, 0, &s->times), "timer");
    }
    l_lists = set_layout(6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT);
    l_textures = set_layout(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, VK_SHADER_STAGE_FRAGMENT_BIT);
    l_pixel = set_layout(1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    l_flat = set_layout(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    VkDescriptorSetLayout three[3] = {l_lists, l_textures, l_pixel};
    layout_game = pipe_layout(3, three, VK_SHADER_STAGE_VERTEX_BIT, sizeof(Push));
    layout_flat = pipe_layout(1, &l_flat, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(FlatPush));
#define MODULE(n) module(spv_##n, sizeof spv_##n)
    m_vs = MODULE(vs), m_mesh = MODULE(mesh), m_any[0] = MODULE(any), m_any[1] = MODULE(any_z), m_own[0] = MODULE(own), m_own[1] = MODULE(own_z), m_flat = MODULE(flat), m_fill = MODULE(fill), m_copy = MODULE(copy);
    VkPipelineCacheCreateInfo cc = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    MUST(vkCreatePipelineCache(dev, &cc, 0, &cache), "cache");
    arena_buf = buffer((VkDeviceSize)(4 << 20) * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    numbers_buf = buffer((VkDeviceSize)(6 << 20) * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    nothing = image(1, 1, 1, 1, RGBA8, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    open_cb();
    fill_texture(&nothing, &(uint32_t){0xff000000u});
    submit(0, 0);
    own_on = !getenv("CARD_SLOW");
    own_wake = CreateEventA(0, FALSE, FALSE, 0);
    CloseHandle(CreateThread(0, 1 << 22, own_maker, 0, 0, 0));
    printf("[host] graphics: Vulkan %u.%u, %s%s\n", VK_API_VERSION_MAJOR(pr.apiVersion), VK_API_VERSION_MINOR(pr.apiVersion), pr.deviceName, wait ? "" : " (cannot tell when a picture shows)");
    return 1;
}
static void window(void* hwnd) {
    Win32Surface s = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, 0, 0, GetModuleHandleA(0), hwnd};
    VkResult (VKAPI_PTR* make)(VkInstance, const Win32Surface*, const VkAllocationCallbacks*, VkSurfaceKHR*) = (void*)get(inst, "vkCreateWin32SurfaceKHR");
    MUST(make(inst, &s, 0, &surface), "window");
    VkBool32 can = 0;
    vkGetPhysicalDeviceSurfaceSupportKHR(phys, family, surface, &can);
    if (!can) stop("the card cannot show pictures in this window", 0);
    VkSurfaceFormatKHR f[64];
    uint32_t n = 64;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, f);
    chain_format = f[0].format, chain_space = f[0].colorSpace;
    for (uint32_t i = 0; i < n; i++)
        if ((f[i].format == VK_FORMAT_B8G8R8A8_UNORM || f[i].format == RGBA8) && f[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chain_format = f[i].format, chain_space = f[i].colorSpace; break; }
    if (ready(1000)) {                           /* black, before the game starts to play */
        open_cb();
        render_to(&front, 0, win_w, win_h, 1);
        end_rendering();
        show(0, 0, 0);
    }
}
const Card card_vulkan = {"Vulkan", open_card, window, targets, texture, drop, arena, numbers, begin, state, draw, mesh, copy, clear, rescale, ready, compose, read_front, show, finish, report};
