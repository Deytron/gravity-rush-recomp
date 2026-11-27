/* gxm_vk_draw.cpp - scenes, render targets, textures, pipelines and draw recording. */
#include "gxm_vk_internal.h"
#include <unordered_set>
#include <deque>
#include <thread>
#include <condition_variable>

namespace {

/* ---------------------------------------------------------------------------------------------- */
/* per-slot deferred destruction + descriptor caches                                                */
std::vector<RetireItem> s_retire[NUM_SLOTS];
std::unordered_map<uint64_t, VkDescriptorSet> s_desc[NUM_SLOTS];
std::unordered_map<uint64_t, VkDescriptorSet> s_dq[NUM_SLOTS];   /* quick cache: raw texture words + pass id -> set (skips resolve/hash/sampler lookups for repeated draws) */

struct RpKey { uint64_t v; };
std::unordered_map<uint64_t, VkRenderPass> s_rps;
std::unordered_map<uint32_t, VkSampler> s_samplers_unused;
std::unordered_map<uint64_t, VkSampler> s_samplers;

struct PipeKey {
    uint64_t w[10];
    bool operator==(const PipeKey &o) const { return memcmp(w, o.w, sizeof w) == 0; }
};
struct PipeKeyHash { size_t operator()(const PipeKey &k) const { uint64_t h = 1469598103934665603ull; for (int i = 0; i < 10; i++) { h ^= k.w[i]; h *= 1099511628211ull; h ^= h >> 29; } return (size_t)h; } };
std::unordered_map<PipeKey, VkPipeline, PipeKeyHash> s_pipes;
size_t s_pipes_saved = 0;
/* async pipeline creation: on drivers where a pipeline compile is slow (Adreno: 50-300 ms) the render thread would stall for every new state combination.
 * Mode: GXM_ASYNC_PIPELINES=0 never, =1 always, unset = automatic (switches on when the running average of synchronous compiles exceeds 25 ms).
 * While a pipeline is being built the draw is skipped (objects appear a few frames late on a cold pipeline cache only). */
struct PipeJob {
    PipeKey key; VkPipelineShaderStageCreateInfo stg[2]; std::vector<VkVertexInputBindingDescription> binds; std::vector<VkVertexInputAttributeDescription> attrs;
    VkPipelineVertexInputStateCreateInfo vi; VkPipelineInputAssemblyStateCreateInfo ia; VkPipelineViewportStateCreateInfo vs; VkPipelineRasterizationStateCreateInfo rs;
    VkPipelineMultisampleStateCreateInfo ms; VkPipelineDepthStencilStateCreateInfo ds; VkPipelineColorBlendAttachmentState ba; VkPipelineColorBlendStateCreateInfo cb;
    VkDynamicState dyn[6]; VkPipelineDynamicStateCreateInfo dy; VkGraphicsPipelineCreateInfo gi; VkPipeline result = VK_NULL_HANDLE;
};
int g_pipe_async_mode = -1;      /* -1 auto, 0 off, 1 on */
bool g_pipe_async = false; double g_pipe_ema_ms = 0; int g_pipe_samples = 0;
std::unordered_set<PipeKey, PipeKeyHash> s_pending;
std::mutex s_pj_mu; std::condition_variable s_pj_cv; std::deque<PipeJob *> s_pj_queue; std::vector<PipeJob *> s_pj_ready; std::thread *s_pj_thread = nullptr;

struct UbCache { uint32_t ptr = 0, size = 0; uint64_t hash = 0, off = ~0ull; };

struct PC { uint32_t base[16]; float fb[4]; float zv[4]; };
static_assert(sizeof(PC) == 96, "push constants");

struct Scene {
    bool active = false;
    Ctx *ctx = nullptr;
    RImg *col = nullptr, *dep = nullptr; SurfaceDesc cd; DepthDesc ds;
    VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE; VkFormat cfmt = VK_FORMAT_UNDEFINED, dfmt = VK_FORMAT_UNDEFINED;
    bool has_stencil = false;
    uint32_t vw = 0, vh = 0; float scale = 2.0f;
    SyncObj *vsync = nullptr, *fsync = nullptr;
    bool dstore = false; bool fbf = false; VkImageView att_view = VK_NULL_HANDLE;
    uint64_t scene_id = 0; uint64_t pass_id = 0; int pass_draws = 0;
    /* bound state tracking */
    VkPipeline pipe = VK_NULL_HANDLE; VkDescriptorSet tset = VK_NULL_HANDLE; bool dset0 = false;
    bool vp_valid = false; VkViewport vp{}; VkRect2D sc{}; bool sc_valid = false;
    uint32_t st_ref = ~0u, st_cm = ~0u, st_wm = ~0u; float bias_c = 1e30f, bias_s = 1e30f;
    UbCache ub[2][8];
    /* visibility */
    std::vector<WbJob> wb;
    struct Rc { int32_t x0, y0, x1, y1; }; std::vector<Rc> written;   /* scaled-pixel rects drawn in the current pass (for self-sampling hazard checks) */
    int vis_cur = -1; std::vector<SubmitRec::VisRec> vis; uint32_t vis_buf = 0, vis_stride = 0; uint32_t vis_op = 0;
    int draws = 0;
    struct UbRec { uint32_t gp, bytes; uint64_t off; }; std::vector<UbRec> ub_recs;   /* ring copies made in this pass (debug: GXM_UB_LATE) */
    bool area_full = true; struct Rc2 { int32_t x0, y0, x1, y1; } area{ 0, 0, 0, 0 };   /* render area of the current pass (scaled pixels) when not the whole target */
    std::vector<Notification> pending_notifs;
};
thread_local Scene S;

uint64_t fnv(const void *p, size_t n, uint64_t h = 1469598103934665603ull) {
    const uint8_t *b = (const uint8_t *)p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; } return h;
}
uint64_t hash_words(const uint8_t *p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull; size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t v; memcpy(&v, p + i, 8); h ^= v; h *= 0xff51afd7ed558ccdull; h ^= h >> 32; }
    for (; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ull; }
    return h;
}

bool env_flag(const char *n, bool def) { const char *e = getenv(n); return e ? atoi(e) != 0 : def; }
bool g_color_load = true, g_skip_missing = true; int g_trace = 0;
int g_ub_late = 0;   /* GXM_UB_LATE=1: count uniform buffers whose guest memory changed between the draw and the end of the pass; =2: also re-upload them (GPU-time read, as on the Vita) */
bool g_render_area = false;   /* GXM_RENDER_AREA=1: passes started by a self-sampling split only cover the rectangle of the draw that caused it (cheaper load/store on tilers) */
#define TRACE(...) do { if (g_trace) rt_log(RT_LOG_INFO, "GXMT: " __VA_ARGS__); } while (0)

}  // namespace

/* ================================================================================================ */
/* hooks used by gxm_vk_core.cpp                                                                     */
void vkd_init() {
    g_color_load = env_flag("GXM_COLOR_LOAD", true);
    g_render_area = env_flag("GXM_RENDER_AREA", false); g_ub_late = getenv("GXM_UB_LATE") ? atoi(getenv("GXM_UB_LATE")) : 0;
    { const char *e = getenv("GXM_ASYNC_PIPELINES"); g_pipe_async_mode = e ? atoi(e) : -1; g_pipe_async = g_pipe_async_mode == 1; }
    g_skip_missing = env_flag("GXM_SKIP_MISSING", true); g_trace = getenv("GXM_TRACE") ? atoi(getenv("GXM_TRACE")) : 0;
}
void vkd_retire_to_slot(int slot, VkImage img, VkImageView v0, VkImageView v1, const Alloc &mem, VkBuffer buf, VkFramebuffer fb) {
    RetireItem it{}; it.img = img; it.v0 = v0; it.v1 = v1; it.mem = mem; it.buf = buf; it.fb = fb; s_retire[slot].push_back(it);
}
void vkd_slot_reset(int slot) {
    for (auto &it : s_retire[slot]) {
        if (it.fb) vkDestroyFramebuffer(V.dev, it.fb, nullptr);
        if (it.v0) vkDestroyImageView(V.dev, it.v0, nullptr);
        if (it.v1) vkDestroyImageView(V.dev, it.v1, nullptr);
        if (it.img) vkDestroyImage(V.dev, it.img, nullptr);
        if (it.buf) vkDestroyBuffer(V.dev, it.buf, nullptr);
        if (it.mem.blk) gpu_free(it.mem);
    }
    s_retire[slot].clear();
    s_desc[slot].clear(); s_dq[slot].clear();
}
void vkd_prepare_rec(SubmitRec &rec) {
    rec.wb = std::move(S.wb); S.wb.clear();
    rec.vis = std::move(S.vis); S.vis.clear(); rec.vis_buf = S.vis_buf; rec.vis_stride = S.vis_stride; rec.vis_slot = rec.slot;
}
static uint32_t fmt_bpp(VkFormat f);
static uint16_t f2h_wb(float f) {
    uint32_t x; memcpy(&x, &f, 4); uint32_t s = (x >> 16) & 0x8000, e = (x >> 23) & 0xFF, m = x & 0x7FFFFF;
    if (e == 255) return (uint16_t)(s | 0x7C00 | (m ? 0x200 : 0)); int ne = (int)e - 127 + 15; if (ne >= 31) return (uint16_t)(s | 0x7C00);
    if (ne <= 0) return (uint16_t)s; return (uint16_t)(s | (ne << 10) | (m >> 13));
}
static void do_writeback(const WbJob &j) {
    const uint8_t *src = V.ring_ptr + j.ring_off; uint32_t bpp = fmt_bpp(j.fmt), pitch = j.vstride * bpp;
    uint32_t sw = (j.gfmt >> 20) & 3;   /* color swizzle4: 0 ABGR 1 ARGB 2 RGBA 3 BGRA (for the 4-component formats) */
    for (uint32_t y = 0; y < j.vh; y++) {
        uint32_t sy = std::min<uint32_t>((uint32_t)(y * j.scale), j.h - 1);
        uint8_t *dst = g_gmem + j.addr + (uint64_t)y * pitch;
        for (uint32_t x = 0; x < j.vw; x++) {
            uint32_t sx = std::min<uint32_t>((uint32_t)(x * j.scale), j.w - 1);
            const uint8_t *p = src + ((uint64_t)sy * j.w + sx) * bpp; uint8_t *d = dst + (uint64_t)x * bpp;
            switch (j.fmt) {
            case VK_FORMAT_R8G8B8A8_UNORM: {
                uint8_t R = p[0], G = p[1], B = p[2], A = p[3];
                if (sw == 0) { d[0] = R; d[1] = G; d[2] = B; d[3] = A; } else if (sw == 1) { d[0] = B; d[1] = G; d[2] = R; d[3] = A; } else if (sw == 2) { d[0] = A; d[1] = B; d[2] = G; d[3] = R; } else { d[0] = A; d[1] = R; d[2] = G; d[3] = B; }
                break; }
            case VK_FORMAT_R16G16B16A16_SFLOAT: {
                uint16_t h4[4]; memcpy(h4, p, 8); uint16_t o[4];
                if (sw == 0) { o[0] = h4[0]; o[1] = h4[1]; o[2] = h4[2]; o[3] = h4[3]; } else if (sw == 1) { o[0] = h4[2]; o[1] = h4[1]; o[2] = h4[0]; o[3] = h4[3]; } else if (sw == 2) { o[0] = h4[3]; o[1] = h4[2]; o[2] = h4[1]; o[3] = h4[0]; } else { o[0] = h4[3]; o[1] = h4[0]; o[2] = h4[1]; o[3] = h4[2]; }
                memcpy(d, o, 8); break; }
            default: memcpy(d, p, bpp); break;   /* R8, RG8, R16F, R32F, A2B10G10R10 (ABGR): same layout */
            }
        }
    }
}
void vkd_complete_rec(SubmitRec &rec) {
    { uint64_t t0 = rt_time_us(); for (auto &j : rec.wb) do_writeback(j); g_prof.wb_us += rt_time_us() - t0; }
    if (rec.vis.empty() || rec.vis_slot < 0 || !rec.vis_buf) return;
    VkQueryPool qp = V.slots[rec.vis_slot].qpool;
    for (auto &v : rec.vis) {
        uint32_t r = 1;
        if (v.q != ~0u && vkGetQueryPoolResults(V.dev, qp, v.q, 1, 4, &r, 4, VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS) r = 1;
        g_prof.vis_total++; if (!r) g_prof.vis_zero++;
        uint32_t *dst = (uint32_t *)(g_gmem + rec.vis_buf + v.idx * 4);
        if (v.op == 0x00040000u) *dst = r; else *dst = *dst + r;
    }
}
void vk_set_notification(uint32_t addr, uint32_t value) { if (addr) memcpy(g_gmem + addr, &value, 4); }

/* ================================================================================================ */
/* formats / render passes / images                                                                  */
/* ================================================================================================ */
static VkFormat color_format_for(uint32_t f) {
    VkFormat r = VK_FORMAT_R8G8B8A8_UNORM;
    switch (f & 0xF1800000u) {
    case 0xF0000000u: r = VK_FORMAT_R16_SFLOAT; break;
    case 0x00800000u: r = VK_FORMAT_R16G16_SFLOAT; break;
    case 0x10800000u: r = VK_FORMAT_R32_SFLOAT; break;
    case 0x60800000u: r = VK_FORMAT_A2B10G10R10_UNORM_PACK32; break;
    case 0x80800000u: r = VK_FORMAT_R8_UNORM; break;
    case 0xB0800000u: r = VK_FORMAT_R8G8_UNORM; break;
    case 0x01000000u: r = VK_FORMAT_R16G16B16A16_SFLOAT; break;
    case 0x11000000u: r = VK_FORMAT_R32G32_SFLOAT; break;
    default: break;
    }
    if (!vkc_format_ok(r, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT))
        r = VK_FORMAT_R8G8B8A8_UNORM;
    return r;
}
static VkFormat depth_format_for(uint32_t f, bool *stencil) {
    switch (f) {
    case 0x02444000u: *stencil = false; return VK_FORMAT_D16_UNORM;
    case 0x00044000u: case 0x000CC000u: *stencil = false; return VK_FORMAT_D32_SFLOAT;
    default: *stencil = true;
        if (vkc_format_ok(VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) return VK_FORMAT_D32_SFLOAT_S8_UINT;
        return VK_FORMAT_D24_UNORM_S8_UINT;
    }
}

enum { LOP_DONT_CARE = 0, LOP_LOAD = 1, LOP_CLEAR = 2 };
static VkRenderPass get_rp(VkFormat c, VkFormat d, int cl, int dl, bool dstore, bool cinit, bool dinit, bool fbf, bool cdiscard = false) {
    uint64_t key = ((uint64_t)cdiscard << 40) | (uint64_t)c | ((uint64_t)d << 16) | ((uint64_t)cl << 32) | ((uint64_t)dl << 34) | ((uint64_t)dstore << 36) | ((uint64_t)cinit << 37) | ((uint64_t)dinit << 38) | ((uint64_t)fbf << 39);
    auto it = s_rps.find(key); if (it != s_rps.end()) return it->second;
    auto lop = [](int l) { return l == LOP_LOAD ? VK_ATTACHMENT_LOAD_OP_LOAD : l == LOP_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE; };
    VkAttachmentDescription at[2]{};
    at[0].format = c; at[0].samples = VK_SAMPLE_COUNT_1_BIT; at[0].loadOp = lop(cl); at[0].storeOp = cdiscard ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
    at[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at[0].initialLayout = cinit ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED; at[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    uint32_t na = 1;
    if (d != VK_FORMAT_UNDEFINED) {
        at[1].format = d; at[1].samples = VK_SAMPLE_COUNT_1_BIT; at[1].loadOp = lop(dl); at[1].stencilLoadOp = lop(dl);
        at[1].storeOp = dstore ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE; at[1].stencilStoreOp = at[1].storeOp;
        at[1].initialLayout = dinit ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED; at[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        na = 2;
    }
    VkAttachmentReference cr{ 0, fbf ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }, dr{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkAttachmentReference ir{ 0, VK_IMAGE_LAYOUT_GENERAL };
    VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &cr; sp.pDepthStencilAttachment = d != VK_FORMAT_UNDEFINED ? &dr : nullptr;
    if (fbf) { sp.inputAttachmentCount = 1; sp.pInputAttachments = &ir; if (V.fbf_mode == 1) sp.flags = 0x1u /* VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT */; }
    const VkPipelineStageFlags all = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    const VkAccessFlags acc = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    VkSubpassDependency dep[3]{};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; dep[0].dstSubpass = 0; dep[0].srcStageMask = all; dep[0].srcAccessMask = acc; dep[0].dstStageMask = all; dep[0].dstAccessMask = acc;
    dep[1].srcSubpass = 0; dep[1].dstSubpass = VK_SUBPASS_EXTERNAL; dep[1].srcStageMask = all; dep[1].srcAccessMask = acc; dep[1].dstStageMask = all; dep[1].dstAccessMask = acc;
    VkRenderPassCreateInfo ci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO }; ci.attachmentCount = na; ci.pAttachments = at; ci.subpassCount = 1; ci.pSubpasses = &sp; ci.dependencyCount = 2; ci.pDependencies = dep;
    if (fbf && V.fbf_mode == 2) {   /* self-dependency allowing a by-region barrier before each fetch draw */
        dep[2].srcSubpass = dep[2].dstSubpass = 0;
        dep[2].srcStageMask = dep[2].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dep[2].srcAccessMask = dep[2].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        dep[2].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT; ci.dependencyCount = 3;
    }
    VkRenderPass rp = VK_NULL_HANDLE; VKCHK(vkCreateRenderPass(V.dev, &ci, nullptr, &rp));
    s_rps[key] = rp; return rp;
}

static void retire_rimg(RImg *r) {
    for (auto &c : r->crops) vkc_retire_image(c.img, c.view, VK_NULL_HANDLE, c.mem, VK_NULL_HANDLE, VK_NULL_HANDLE);
    vkc_retire_image(r->img, r->view, r->view_srgb, r->mem, VK_NULL_HANDLE, VK_NULL_HANDLE); delete r;
}
static uint32_t fmt_bpp(VkFormat f) {
    switch (f) { case VK_FORMAT_R8_UNORM: return 1; case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R16_SFLOAT: return 2; case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32G32_SFLOAT: return 8; default: return 4; }
}
/* find the render target containing guest address addr (the game may sample a sub-rectangle of a surface).
 * Deterministic (independent of hash-map iteration order, which differs between libstdc++ and libc++): an exact base address wins, otherwise the surface
 * with the greatest base address below addr whose extent covers it. Surfaces not rendered for ~10 s are ignored: the game reuses their memory for real textures. */
static RImg *find_rt(uint32_t addr, uint32_t *x0, uint32_t *y0) {
    *x0 = *y0 = 0;
    auto it = V.colors.find(addr); if (it != V.colors.end()) return it->second;
    RImg *best = nullptr; uint32_t best_base = 0;
    for (auto &kv : V.colors) {
        RImg *r = kv.second; if (!r->vstride) continue;
        uint32_t bpp = fmt_bpp(r->fmt), pitch = r->vstride * bpp; uint64_t size = (uint64_t)pitch * r->vh;
        if (!(addr > kv.first && addr < kv.first + size)) continue;
        if (r->valid && V.frame > r->rendered_frame + 600) continue;
        if (!best || kv.first > best_base) { best = r; best_base = kv.first; }
    }
    if (!best) return nullptr;
    uint32_t bpp = fmt_bpp(best->fmt), pitch = best->vstride * bpp, off = addr - best_base;
    *y0 = off / pitch; *x0 = (off % pitch) / bpp; return best;
}
/* copy [x0,y0,w,h] (Vita pixels) of r into a standalone image; the copy is refreshed once per scene (recorded in the upload command buffer) */
static VkImageView get_crop(RImg *r, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
    const float sc = V.scale;
    uint32_t sx = (uint32_t)(x0 * sc), sy = (uint32_t)(y0 * sc), sw = std::min<uint32_t>((uint32_t)ceilf(w * sc), r->w - std::min(sx, r->w)), sh = std::min<uint32_t>((uint32_t)ceilf(h * sc), r->h - std::min(sy, r->h));
    if (!sw || !sh) return VK_NULL_HANDLE;
    Crop *cp = nullptr;
    for (auto &c : r->crops) if (c.x0 == x0 && c.y0 == y0 && c.w == w && c.h == h) cp = &c;
    Slot &sl = V.slots[g_cur_slot];
    if (!cp) {
        Crop c; c.x0 = x0; c.y0 = y0; c.w = w; c.h = h;
        VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = r->fmt; ci.extent = { sw, sh, 1 }; ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(V.dev, &ci, nullptr, &c.img) != VK_SUCCESS) return VK_NULL_HANDLE;
        VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, c.img, &rq); c.mem = gpu_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false);
        if (!c.mem.mem) { vkDestroyImage(V.dev, c.img, nullptr); return VK_NULL_HANDLE; }
        vkBindImageMemory(V.dev, c.img, c.mem.mem, c.mem.off);
        c.view = vkc_make_view(c.img, r->fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, VkComponentMapping{});
        r->crops.push_back(c); cp = &r->crops.back();
        GXM_LOGD("crop of 0x%08x: %u,%u %ux%u (scaled %ux%u)", r->key, x0, y0, w, h, sw, sh);
    }
    if (cp->scene != S.pass_id) {
        cp->scene = S.pass_id; g_prof.crop_n++; g_prof.crop_kb += (uint64_t)sw * sh * fmt_bpp(r->fmt) / 1024;
        const VkAccessFlags all_w = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        VkImageMemoryBarrier b[2];
        vkc_fill_image_barrier(b[0], r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, all_w, VK_ACCESS_TRANSFER_READ_BIT);
        vkc_fill_image_barrier(b[1], cp->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, all_w, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(vkc_ucb(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
        VkImageCopy rg{}; rg.srcSubresource = rg.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; rg.srcOffset = { (int32_t)sx, (int32_t)sy, 0 }; rg.extent = { sw, sh, 1 };
        vkCmdCopyImage(vkc_ucb(), r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
        vkc_fill_image_barrier(b[0], r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        vkc_fill_image_barrier(b[1], cp->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        vkCmdPipelineBarrier(vkc_ucb(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    }
    return cp->view;
}
static RImg *get_color_img(const SurfaceDesc &cd) {
    uint32_t w = (uint32_t)ceilf(cd.width * V.scale), h = (uint32_t)ceilf(cd.height * V.scale);
    VkFormat fmt = color_format_for(cd.format);
    uint32_t want_gamma = (cd.gamma && fmt == VK_FORMAT_R8G8B8A8_UNORM && vkc_format_ok(VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) ? 1u : 0u;
    auto it = V.colors.find(cd.data);
    if (it != V.colors.end()) {
        RImg *r = it->second;
        if (r->w == w && r->h == h && r->fmt == fmt && r->ggamma == want_gamma) return r;
        retire_rimg(r); V.colors.erase(it);
    }
    RImg *r = vkc_create_rimg(cd.data, w, h, fmt, false, false, fmt == VK_FORMAT_R8G8B8A8_UNORM && vkc_format_ok(VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT));
    if (!r) return nullptr;
    r->ggamma = want_gamma;
    r->vw = cd.width; r->vh = cd.height; r->vstride = cd.stride ? cd.stride : cd.width; r->gfmt = cd.format; r->gtype = cd.type; V.colors[cd.data] = r;
    GXM_LOGD("color target 0x%08x %ux%u (scaled %ux%u) fmt %d", cd.data, cd.width, cd.height, w, h, (int)fmt);
    return r;
}
static RImg *get_depth_img(const DepthDesc &ds, uint32_t vw, uint32_t vh, bool *stencil) {
    uint32_t w = (uint32_t)ceilf(vw * V.scale), h = (uint32_t)ceilf(vh * V.scale);
    VkFormat fmt = depth_format_for(ds.format, stencil);
    uint32_t addr = ds.depth_data ? ds.depth_data : ds.stencil_data;
    uint32_t key = addr ^ (w * 2654435761u) ^ (h * 40503u) ^ (uint32_t)fmt;
    auto it = V.depths.find(key);
    if (it != V.depths.end()) return it->second;
    RImg *r = vkc_create_rimg(key, w, h, fmt, true, *stencil);
    if (!r) return nullptr;
    r->vw = vw; r->vh = vh; V.depths[key] = r;
    if (ds.depth_data) V.depth_by_addr[ds.depth_data] = { r, 0 };
    if (ds.stencil_data && *stencil && ds.stencil_data != ds.depth_data) V.depth_by_addr[ds.stencil_data] = { r, 1 };
    return r;
}

/* ================================================================================================ */
/* scenes                                                                                            */
/* ================================================================================================ */
static void wait_sync(SyncObj *s) {
    if (!s) return; struct T { uint64_t t0 = rt_time_us(); ~T() { g_prof.sync_us += rt_time_us() - t0; } } tt;
    std::unique_lock<std::mutex> lk(s->mu);
    if (!s->linked) return;
    if (!s->cv.wait_for(lk, std::chrono::milliseconds(250), [&] { return s->released; })) {
        static int n = 0; if (n++ < 5) GXM_LOGW("sync object wait timed out (display queue stalled?)");
    }
}

static void begin_pass(bool continued, const Scene::Rc *area = nullptr) {
    RImg *col = S.col, *dep = S.dep;
    int cl; bool cinit = col->valid;
    /* depth-only scenes (shadow maps) render into a hidden colour target nobody reads: no load/store traffic */
    const bool hidden = (S.cd.data >> 28) == 0xFu;
    if (hidden) { cl = LOP_DONT_CARE; cinit = false; }
    else if (continued) { cl = LOP_LOAD; cinit = true; } else cl = col->valid ? (g_color_load ? LOP_LOAD : LOP_DONT_CARE) : LOP_CLEAR;
    int dl = LOP_DONT_CARE; bool dinit = false; VkClearValue clears[2]{};
    clears[0].color = { { 0, 0, 0, 1 } };
    if (dep) {
        if (continued || ((S.ds.flags & 2) && dep->valid)) { dl = LOP_LOAD; dinit = true; }
        else { dl = LOP_CLEAR; clears[1].depthStencil = { S.ds.bg_depth, (uint32_t)S.ds.bg_stencil }; }
    }
    S.pass_id = ++V.epoch; S.pass_draws = 0; S.written.clear();
    S.fbf = col->fbf_hint;
    S.rp = get_rp(S.cfmt, dep ? S.dfmt : VK_FORMAT_UNDEFINED, cl, dl, S.dstore, cinit, dinit, S.fbf, hidden);
    S.att_view = col->ggamma ? col->view_srgb : col->view;
    VkImageView views[2] = { S.att_view, dep ? dep->view : VK_NULL_HANDLE };
    VkFramebufferCreateInfo fi{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO }; fi.renderPass = S.rp; fi.attachmentCount = dep ? 2 : 1; fi.pAttachments = views; fi.width = col->w; fi.height = col->h; fi.layers = 1;
    VKCHK(vkCreateFramebuffer(V.dev, &fi, nullptr, &S.fb));
    vkd_retire_to_slot(g_cur_slot, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, Alloc{}, VK_NULL_HANDLE, S.fb);
    Slot &sl = V.slots[g_cur_slot];
    vkCmdResetQueryPool(sl.cb, sl.qpool, 0, QUERY_MAX);
    VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO }; bi.renderPass = S.rp; bi.framebuffer = S.fb; bi.renderArea = { { 0, 0 }, { col->w, col->h } };
    S.area_full = true;
    if (area && g_render_area) {
        int32_t x0 = std::max<int32_t>(0, area->x0), y0 = std::max<int32_t>(0, area->y0), x1 = std::min<int32_t>((int32_t)col->w, area->x1), y1 = std::min<int32_t>((int32_t)col->h, area->y1);
        if (x1 > x0 && y1 > y0 && (x1 - x0 < (int32_t)col->w || y1 - y0 < (int32_t)col->h)) { bi.renderArea = { { x0, y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }; S.area_full = false; g_prof.area_passes++; S.area = { x0, y0, x1, y1 }; }
    }
    bi.clearValueCount = dep ? 2 : 1; bi.pClearValues = clears;
    vkCmdBeginRenderPass(sl.cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    S.pipe = VK_NULL_HANDLE; S.tset = VK_NULL_HANDLE; S.dset0 = false; S.vp_valid = false; S.sc_valid = false; S.st_ref = S.st_cm = S.st_wm = ~0u; S.bias_c = S.bias_s = 1e30f;
    for (auto &u : S.ub) for (auto &e : u) e = UbCache();
    S.vis_cur = -1;
}

bool vk_begin_scene_impl(Ctx &c, const RenderTargetObj *rt, const SurfaceDesc &cd, const DepthDesc &ds, SyncObj *vsync, SyncObj *fsync);
bool vk_begin_scene(Ctx &c, const RenderTargetObj *rt, const SurfaceDesc &cd, const DepthDesc &ds, SyncObj *vsync, SyncObj *fsync) {
    wait_sync(vsync); if (fsync != vsync) wait_sync(fsync);
    std::lock_guard<std::recursive_mutex> lk(g_be_mu);
    uint64_t t0 = rt_time_us(); bool r = vk_begin_scene_impl(c, rt, cd, ds, vsync, fsync); g_prof.begin_us += rt_time_us() - t0; return r;
}
/* The game renders from several threads (DrawThread, Gfx::VisibilityTestThread) with different contexts. The backend keeps one global scene state and one recording
 * slot, so scenes are serialised: BeginScene takes this lock, EndScene releases it (the GPU executes scenes serially on the Vita anyway). */
bool vk_begin_scene_impl(Ctx &c, const RenderTargetObj *rt, const SurfaceDesc &cd, const DepthDesc &ds, SyncObj *vsync, SyncObj *fsync) {
    (void)rt;
    if (!V.dev) return false;
    if (cd.data == 0x70000000u || cd.data == 0x70140000u || cd.data == 0x70280000u) { extern void gxm_debug_dump_targets(uint64_t); gxm_debug_dump_targets(V.frame); }   /* debug: dump when the final (display) scene starts */
    S = Scene();
    S.ctx = &c; S.cd = cd; S.ds = ds; S.vsync = vsync; S.fsync = fsync; S.vw = cd.width; S.vh = cd.height; S.scale = V.scale; S.scene_id = ++V.epoch;
    S.col = get_color_img(cd);
    if (!S.col) { GXM_LOGE("cannot create color target"); return false; }
    S.cfmt = S.col->ggamma ? VK_FORMAT_R8G8B8A8_SRGB : S.col->fmt;
    if (ds.valid) {
        bool st = false; S.dep = get_depth_img(ds, cd.width, cd.height, &st); S.has_stencil = st;
        if (S.dep) S.dfmt = S.dep->fmt;
    }
    S.dstore = (ds.flags & 4) != 0;
    if (g_cur_slot < 0) vkc_acquire_slot();
    /* GXM: BeginScene resets viewport and region clip to the full surface */
    c.viewport_set = false; c.rc_mode = GXM_REGION_NONE;
    begin_pass(false);
    S.active = true; c.in_scene = true; g_prof.scenes++;
    TRACE("BeginScene %llu target 0x%08x %ux%u fmt=0x%x img=%ux%u depth=%d zdata=0x%08x sdata=0x%08x dfmt=0x%x flags=%x", (unsigned long long)S.scene_id, cd.data, cd.width, cd.height, cd.format, S.col->w, S.col->h, ds.valid, ds.depth_data, ds.stencil_data, ds.format, ds.flags);
    return true;
}

static int wb_mode() { static int m = [] { const char *e = getenv("GXM_WRITEBACK"); return !e ? 0 : !strcmp(e, "all") ? 2 : atoi(e);   /* default OFF: no evidence the game reads render targets on the CPU, and it changes timing */ }(); return m; }
static bool wb_supported(RImg *r) {
    if (r->gtype != 0) return false;   /* only LINEAR surfaces */
    switch (r->fmt) { case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R32_SFLOAT: return true; default: return false; }
}
static void end_pass_and_submit(std::vector<Notification> &&notifs, bool final_scene) {
    Slot &sl = V.slots[g_cur_slot];
    if (S.vis_cur >= 0) { if (S.vis.back().q != ~0u) vkCmdEndQuery(sl.cb, sl.qpool, (uint32_t)(S.vis.back().q)); S.vis_cur = -1; }
    vkCmdEndRenderPass(sl.cb);
    if (final_scene && wb_mode() && (S.cd.data >> 28) != 0xFu && wb_supported(S.col) && (wb_mode() == 2 || (!S.col->is_display && (uint64_t)S.col->vw * S.col->vh <= 400000))) {
        RImg *r = S.col; uint32_t bpp = fmt_bpp(r->fmt); uint64_t off;
        if (vkc_ring_alloc((uint64_t)r->w * r->h * bpp, 16, &off)) {
            VkImageMemoryBarrier b; vkc_fill_image_barrier(b, r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            vkCmdPipelineBarrier(sl.cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            VkBufferImageCopy rg{}; rg.bufferOffset = off; rg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; rg.imageExtent = { r->w, r->h, 1 };
            vkCmdCopyImageToBuffer(sl.cb, r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, V.ring, 1, &rg);
            vkc_fill_image_barrier(b, r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
            vkCmdPipelineBarrier(sl.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            S.wb.push_back({ off, r->w, r->h, r->vw, r->vh, r->vstride, r->gfmt, r->key, r->fmt, S.scale });
        }
    }
    S.col->rendered_frame = V.frame;
    if (g_ub_late) {
        for (auto &u : S.ub_recs) { g_prof.ub_checked++; uint8_t *dst = V.ring_ptr + (u.off % RING_BYTES); if (memcmp(dst, H(u.gp), u.bytes) != 0) { g_prof.ub_late++; if (g_ub_late >= 2) memcpy(dst, H(u.gp), u.bytes); } }
    }
    S.ub_recs.clear();
    std::vector<SyncObj *> syncs;
    uint64_t ser = vkc_submit_slot(std::move(notifs), std::move(syncs), !final_scene);
    if (final_scene) {
        S.col->valid = true; if (S.dep) S.dep->valid = S.dstore;
        if (S.fsync) S.fsync->gpu_serial = ser;
        if (S.vsync) S.vsync->gpu_serial = ser;
    }
}

void vk_end_scene(Ctx &c, const Notif &vn, const Notif &fn) {
    std::lock_guard<std::recursive_mutex> lk(g_be_mu);
    if (!S.active) return; uint64_t t0 = rt_time_us(); struct E { uint64_t t0; ~E() { g_prof.end_us += rt_time_us() - t0; } } eg{ t0 };
    std::vector<Notification> n;
    if (vn.address) n.push_back({ vn.address, vn.value });
    if (fn.address) n.push_back({ fn.address, fn.value });
    end_pass_and_submit(std::move(n), true);
    S.active = false; c.in_scene = false;
   
}

void vk_midscene_flush(Ctx &c, const Notif &vn) {
    std::lock_guard<std::recursive_mutex> lk(g_be_mu);
    (void)c;
    if (!S.active) return;
    std::vector<Notification> n; if (vn.address) n.push_back({ vn.address, vn.value });
    end_pass_and_submit(std::move(n), false);
    S.col->valid = true; if (S.dep) S.dep->valid = true;
    vkc_acquire_slot();
    begin_pass(true);
}

static void split_scene(const Scene::Rc *area = nullptr) {
    g_prof.split++;
    GXM_LOGD("scene split");
    end_pass_and_submit({}, false);
    S.col->valid = true; if (S.dep) S.dep->valid = true;
    vkc_acquire_slot();
    begin_pass(true, area);
}

/* ================================================================================================ */
/* samplers + textures                                                                               */
/* ================================================================================================ */
static VkSamplerAddressMode addr_mode(uint32_t m) {
    switch (m) {
    case 0: case 4: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 1: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 3: return V.have_mirror_clamp ? VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}
static VkSampler get_sampler(const TexInfo &t, uint32_t levels, bool linear_ok) {
    int bias = (int)lroundf(t.lod_bias * 8.0f) + 64; if (bias < 0) bias = 0; if (bias > 255) bias = 255;
    uint64_t key = (uint64_t)(t.minf & 1) | ((uint64_t)(t.magf & 1) << 1) | ((uint64_t)(t.mipf & 1) << 2) | ((uint64_t)t.u << 3) | ((uint64_t)t.v << 6) | ((uint64_t)bias << 9)
                   | ((uint64_t)((uint32_t)t.lod_min & 15) << 17) | ((uint64_t)(levels & 15) << 21) | ((uint64_t)linear_ok << 25);
    auto it = s_samplers.find(key); if (it != s_samplers.end()) return it->second;
    VkSamplerCreateInfo si{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.minFilter = ((t.minf & 1) && linear_ok) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; si.magFilter = ((t.magf & 1) && linear_ok) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = (t.mipf && linear_ok) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = addr_mode(t.u); si.addressModeV = addr_mode(t.v); si.addressModeW = addr_mode(t.v);
    si.mipLodBias = std::min((float)(bias - 64) / 8.0f, V.props.limits.maxSamplerLodBias);
    si.minLod = t.mipf ? std::min(t.lod_min, (float)(levels > 0 ? levels - 1 : 0)) : 0.0f; si.maxLod = (t.mipf && levels > 1) ? (float)(levels - 1) : 0.0f;
    if (!t.mipf) si.minLod = si.maxLod = 0.0f;
    si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    VkSampler s = VK_NULL_HANDLE; VKCHK(vkCreateSampler(V.dev, &si, nullptr, &s));
    s_samplers[key] = s; return s;
}

static uint64_t tex_key(const TexInfo &t) {
    uint32_t w0 = t.cw[0] & ((t.type == GXM_TT_LINEAR_STRIDED) ? 0xFFFFFFFFu : (0x1Eu << 16 | 3u << 27 | 1u << 31));
    uint32_t k[4] = { w0, t.cw[1], t.cw[2], t.cw[3] & 0x7FFFFFFFu };
    return fnv(k, sizeof k);
}

static void evict_textures(uint32_t need_bytes) {
    if (V.tex_bytes + need_bytes <= V.tex_budget) return;
    std::vector<std::pair<uint64_t, uint64_t>> order;   /* (last_use, key) */
    for (auto &kv : V.textures) order.push_back({ kv.second->last_use, kv.first });
    std::sort(order.begin(), order.end());
    for (auto &o : order) {
        if (V.tex_bytes + need_bytes <= V.tex_budget * 9 / 10) break;
        TexEntry *e = V.textures[o.second];
        if (e->last_use == S.scene_id) continue;
        vkc_retire_image(e->img, e->view, e->view_cube, e->mem, VK_NULL_HANDLE, VK_NULL_HANDLE);
        V.tex_bytes -= e->bytes; delete e; V.textures.erase(o.second);
    }
}

void vk_invalidate_range(uint32_t addr, uint32_t size) {
    if (!V.dev) return;
    std::lock_guard<std::recursive_mutex> lk(g_be_mu);
    uint64_t end = (uint64_t)addr + size;
    for (auto it = V.textures.begin(); it != V.textures.end();) {
        TexEntry *e = it->second;
        if (e->data < end && (uint64_t)e->data + e->size > addr) {
            vkc_retire_image(e->img, e->view, e->view_cube, e->mem, VK_NULL_HANDLE, VK_NULL_HANDLE);
            V.tex_bytes -= e->bytes; delete e; it = V.textures.erase(it);
        } else ++it;
    }
    for (auto it = V.colors.begin(); it != V.colors.end();) {
        RImg *r = it->second;
        if (r != S.col && it->first >= addr && it->first < end) { retire_rimg(r); it = V.colors.erase(it); } else ++it;
    }
}

static TexEntry *tex_get(const TexInfo &t) {
    uint64_t key = tex_key(t);
    TexEntry *e = nullptr;
    auto it = V.textures.find(key);
    if (it != V.textures.end()) e = it->second;
    if (e && e->epoch != S.scene_id) {
        uint64_t th0 = rt_time_us(); uint64_t h = tex_hash_guest(t); g_prof.hash_us += rt_time_us() - th0;
        if (h == e->hash) e->epoch = S.scene_id;
        else { vkc_retire_image(e->img, e->view, e->view_cube, e->mem, VK_NULL_HANDLE, VK_NULL_HANDLE); V.tex_bytes -= e->bytes; delete e; V.textures.erase(it); e = nullptr; }
    }
    if (e) { e->last_use = S.scene_id; return e->bad ? nullptr : e; }

    uint64_t tt0 = rt_time_us(); struct TT { uint64_t t0; ~TT() { g_prof.tex_us += rt_time_us() - t0; g_prof.texs++; } } ttg{ tt0 };
    TexImage ti;
    e = new TexEntry(); e->data = t.data; e->size = tex_bytes_estimate(t); e->hash = tex_hash_guest(t); e->epoch = S.scene_id; e->last_use = S.scene_id;
    if (!tex_decode(t, ti, vkc_format_ok(VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT))
        || !vkc_format_ok(ti.fmt, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) {
        e->bad = true; V.textures[key] = e; return nullptr;
    }
    {   /* debug: GXM_DUMP_TEX=<dir> writes level 0 of every decoded RGBA8 texture as PPM (rgb) + PGM (alpha) */
        static const char *dd = getenv("GXM_DUMP_TEX"); static int cnt = 0;
        static const char *df = getenv("GXM_DUMP_TEX_FMT");   /* optional: only this base format (hex), e.g. 23 = PVRTII 4bpp */
        if (dd && cnt < 1500 && (!df || t.base == (uint32_t)strtoul(df, nullptr, 16)) && (ti.fmt == VK_FORMAT_R8G8B8A8_UNORM || ti.fmt == VK_FORMAT_R8G8B8A8_SRGB)) {
            cnt++; char path[600]; snprintf(path, sizeof path, "%s/tex_b%02x_%08x_%ux%u.ppm", dd, t.base, t.data, ti.lw[0], ti.lh[0]);
            if (FILE *f = fopen(path, "wb")) { fprintf(f, "P6\n%u %u\n255\n", ti.lw[0], ti.lh[0]); for (size_t i = 0; i < (size_t)ti.lw[0] * ti.lh[0]; i++) fwrite(&ti.bytes[ti.offs[0] + i * 4], 1, 3, f); fclose(f); }
            snprintf(path, sizeof path, "%s/tex_b%02x_%08x_%ux%u_a.pgm", dd, t.base, t.data, ti.lw[0], ti.lh[0]);
            if (FILE *f = fopen(path, "wb")) { fprintf(f, "P5\n%u %u\n255\n", ti.lw[0], ti.lh[0]); for (size_t i = 0; i < (size_t)ti.lw[0] * ti.lh[0]; i++) fputc(ti.bytes[ti.offs[0] + i * 4 + 3], f); fclose(f); }
        }
    }
    e->linear_ok = ti.linear_ok && vkc_format_ok(ti.fmt, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    e->cube = t.cube; e->bytes = (uint32_t)ti.bytes.size();
    evict_textures(e->bytes);
    VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; ci.flags = t.cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = ti.fmt;
    ci.extent = { ti.w, ti.h, 1 }; ci.mipLevels = ti.levels; ci.arrayLayers = ti.layers; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(V.dev, &ci, nullptr, &e->img) != VK_SUCCESS) { e->bad = true; V.textures[key] = e; return nullptr; }
    VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, e->img, &rq);
    e->mem = gpu_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false);
    if (!e->mem.mem) { vkDestroyImage(V.dev, e->img, nullptr); e->img = VK_NULL_HANDLE; e->bad = true; V.textures[key] = e; return nullptr; }
    vkBindImageMemory(V.dev, e->img, e->mem.mem, e->mem.off);
    /* staging */
    Slot &sl = V.slots[g_cur_slot];
    VkBuffer stg = VK_NULL_HANDLE; Alloc stg_mem; uint64_t stg_off = 0; VkBuffer src_buf;
    uint8_t *dst = nullptr;
    if (ti.bytes.size() < (uint64_t)RING_BYTES / 4) dst = vkc_ring_alloc(ti.bytes.size(), 16, &stg_off);
    if (dst) src_buf = V.ring;
    else {
        VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = ti.bytes.size(); bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VKCHK(vkCreateBuffer(V.dev, &bi, nullptr, &stg)); VkMemoryRequirements br; vkGetBufferMemoryRequirements(V.dev, stg, &br);
        stg_mem = gpu_alloc(br, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, true);
        vkBindBufferMemory(V.dev, stg, stg_mem.mem, stg_mem.off); dst = stg_mem.mapped; src_buf = stg; stg_off = 0;
        vkd_retire_to_slot(g_cur_slot, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, stg_mem, stg, VK_NULL_HANDLE);
    }
    memcpy(dst, ti.bytes.data(), ti.bytes.size());
    VkImageMemoryBarrier b; vkc_fill_image_barrier(b, e->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, ti.layers, ti.levels);
    vkCmdPipelineBarrier(vkc_ucb(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    std::vector<VkBufferImageCopy> regions;
    for (uint32_t f = 0; f < ti.layers; f++)
        for (uint32_t n = 0; n < ti.levels; n++) {
            VkBufferImageCopy r{}; r.bufferOffset = stg_off + ti.offs[f * ti.levels + n]; r.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, n, f, 1 }; r.imageExtent = { ti.lw[n], ti.lh[n], 1 };
            regions.push_back(r);
        }
    vkCmdCopyBufferToImage(vkc_ucb(), src_buf, e->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regions.size(), regions.data());
    vkc_fill_image_barrier(b, e->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, ti.layers, ti.levels);
    vkCmdPipelineBarrier(vkc_ucb(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    e->view = vkc_make_view(e->img, ti.fmt, t.cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, ti.levels, ti.layers, ti.map);
    V.tex_bytes += e->bytes;
    V.textures[key] = e;
    return e;
}

/* depth/stencil buffers sampled as textures: copy the aspect into a color image (once per scene, recorded in the upload command buffer) */
static VkImageView get_depth_tap(RImg *r, int which, uint32_t swz) {
    DepthTap &tp = r->taps[which];
    VkFormat fmt = which ? VK_FORMAT_R8_UNORM : (r->fmt == VK_FORMAT_D16_UNORM ? VK_FORMAT_R16_UNORM : VK_FORMAT_R32_SFLOAT);
    uint32_t bpp = which ? 1 : (fmt == VK_FORMAT_R16_UNORM ? 2 : 4);
    if (r == S.dep || !r->valid) return VK_NULL_HANDLE;
    Slot &sl = V.slots[g_cur_slot];
    if (!tp.img) {
        VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent = { r->w, r->h, 1 }; ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(V.dev, &ci, nullptr, &tp.img) != VK_SUCCESS) { tp.img = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
        VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, tp.img, &rq); tp.mem = gpu_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false);
        if (!tp.mem.mem) { vkDestroyImage(V.dev, tp.img, nullptr); tp.img = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
        vkBindImageMemory(V.dev, tp.img, tp.mem.mem, tp.mem.off); tp.fmt = fmt;
        tp.view = vkc_make_view(tp.img, fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, bpp == 1 ? tex_map1(swz) : VkComponentMapping{});
    }
    if (tp.scene != S.scene_id) {
        uint64_t off; uint8_t *p = vkc_ring_alloc((uint64_t)r->w * r->h * bpp, 16, &off);
        if (!p) return VK_NULL_HANDLE;
        tp.scene = S.scene_id; g_prof.tap_n++; g_prof.tap_kb += (uint64_t)r->w * r->h * bpp / 1024;
        const VkImageAspectFlags all = VK_IMAGE_ASPECT_DEPTH_BIT | (r->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0), one = which ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
        const VkAccessFlags aw = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        VkImageMemoryBarrier b[2];
        vkc_fill_image_barrier(b[0], r->img, all, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, aw, VK_ACCESS_TRANSFER_READ_BIT);
        vkc_fill_image_barrier(b[1], tp.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(vkc_ucb(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
        VkBufferImageCopy rg{}; rg.bufferOffset = off; rg.imageSubresource = { one, 0, 0, 1 }; rg.imageExtent = { r->w, r->h, 1 };
        vkCmdCopyImageToBuffer(vkc_ucb(), r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, V.ring, 1, &rg);
        VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(vkc_ucb(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        VkBufferImageCopy rg2{}; rg2.bufferOffset = off; rg2.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; rg2.imageExtent = { r->w, r->h, 1 };
        vkCmdCopyBufferToImage(vkc_ucb(), V.ring, tp.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg2);
        vkc_fill_image_barrier(b[0], r->img, all, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        vkc_fill_image_barrier(b[1], tp.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        vkCmdPipelineBarrier(vkc_ucb(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
    }
    return tp.view;
}

struct Bound { VkImageView view; VkSampler samp; };

static Bound resolve_tex(const uint32_t cw[4], bool want_cube, bool *used_dummy) {
    Bound b{ V.dummy_view[want_cube ? 1 : 0], V.dummy_samp };
    TexInfo t; tex_parse(cw, t);
    if (g_trace >= 3) TRACE("    tex unit data=0x%08x base=0x%x swz=%u type=0x%x %ux%u mips=%u gamma=%u filt=%u/%u u=%u v=%u", t.data, t.base, t.swz, t.type, t.width, t.height, t.mips, t.gamma, t.minf, t.magf, t.u, t.v);
    if (used_dummy) *used_dummy = true;
    if (!t.data) return b;
    if (t.cube != want_cube) return b;
    uint32_t cx0, cy0; RImg *r = t.cube ? nullptr : find_rt(t.data, &cx0, &cy0);
    if (r) {
        if (g_trace) { static std::unordered_map<uint64_t, int> seen; uint64_t k = ((uint64_t)t.data << 32) ^ (t.base << 8) ^ t.swz ^ ((uint64_t)r->gfmt << 40); if (!seen[k]++) TRACE("RT-as-texture 0x%08x: surface 0x%08x fmt 0x%08x (vk %d) %ux%u sampled as base 0x%x swz %u type 0x%x gamma %u %ux%u crop %u,%u", t.data, r->key, r->gfmt, (int)r->fmt, r->vw, r->vh, t.base, t.swz, t.type, t.gamma, t.width, t.height, cx0, cy0); }
        if (r->valid) {
            r->last_use = S.scene_id;
            if (r != S.col && cx0 == 0 && cy0 == 0 && t.width == r->vw && t.height == r->vh) { if (used_dummy) *used_dummy = false; b.view = (t.gamma && r->view_srgb) ? r->view_srgb : r->view; b.samp = get_sampler(t, 1, true); return b; }
            VkImageView cv = get_crop(r, cx0, cy0, t.width, t.height);
            if (cv) { if (used_dummy) *used_dummy = false; b.view = cv; b.samp = get_sampler(t, 1, true); return b; }
        }
    }
    if (!t.cube) {
        auto di = V.depth_by_addr.find(t.data);
        if (di != V.depth_by_addr.end()) {
            VkImageView dv = get_depth_tap(di->second.first, di->second.second, t.swz);
            if (g_trace) { static std::unordered_map<uint32_t, int> seen; if (!seen[t.data]++) TRACE("depth/stencil-as-texture 0x%08x (%s) base 0x%x swz %u %ux%u -> %s", t.data, di->second.second ? "stencil" : "depth", t.base, t.swz, t.width, t.height, dv ? "copied" : "UNAVAILABLE (not stored/valid)"); }
            if (dv) { if (used_dummy) *used_dummy = false; b.view = dv; b.samp = get_sampler(t, 1, false); return b; }
        }
    }
    TexEntry *e = tex_get(t);
    if (!e) return b;
    if (used_dummy) *used_dummy = false;
    b.view = e->view; b.samp = get_sampler(t, e->cube ? 1 : std::max(1u, t.mips), e->linear_ok);
    if (t.type != GXM_TT_SWIZZLED && t.type != GXM_TT_CUBE && t.type != GXM_TT_SWIZZLED_ARB && t.type != GXM_TT_CUBE_ARB) b.samp = get_sampler(t, 1, e->linear_ok);
    return b;
}

static VkDescriptorSet get_texture_set_slow(Ctx &c, Program *vprog, Program *fprog, bool fetch);
static VkDescriptorSet get_texture_set(Ctx &c, Program *vprog, Program *fprog, bool fetch) {
    uint64_t qk = 0xcbf29ce484222325ull;
    {   /* quick key: raw texture control words of the used units + masks + pass identity */
        uint32_t m[4] = { vprog ? vprog->tex_used : 0, fprog ? fprog->tex_used : 0, vprog ? vprog->cube_mask : 0, fprog ? fprog->cube_mask : 0 };
        qk = fnv(m, sizeof m, qk); qk = fnv(&S.pass_id, 8, qk);
        for (int i = 0; i < 16; i++) {
            if (fprog && ((fprog->tex_used >> i) & 1) && c.ftex_set[i]) qk = fnv(c.ftex[i], 16, qk ^ (uint64_t)(i + 1));
            if (vprog && ((vprog->tex_used >> i) & 1) && c.vtex_set[i]) qk = fnv(c.vtex[i], 16, qk ^ (uint64_t)(i + 101));
        }
        if (fetch) qk = fnv(&S.att_view, sizeof(VkImageView), qk ^ 0xFB);
        auto qi = s_dq[g_cur_slot].find(qk); if (qi != s_dq[g_cur_slot].end()) return qi->second;
    }
    VkDescriptorSet res = get_texture_set_slow(c, vprog, fprog, fetch);
    if (res) s_dq[g_cur_slot][qk] = res;
    return res;
}
static VkDescriptorSet get_texture_set_slow(Ctx &c, Program *vprog, Program *fprog, bool fetch) {
    Bound bs[32];
    for (int i = 0; i < 16; i++) {
        bool fc = fprog && ((fprog->cube_mask >> i) & 1), vc = vprog && ((vprog->cube_mask >> i) & 1);
        bool f_used = fprog && ((fprog->tex_used >> i) & 1), v_used = vprog && ((vprog->tex_used >> i) & 1);
        bs[i] = { V.dummy_view[fc ? 1 : 0], V.dummy_samp }; bs[16 + i] = { V.dummy_view[vc ? 1 : 0], V.dummy_samp };
        if (f_used && c.ftex_set[i]) bs[i] = resolve_tex(c.ftex[i], fc, nullptr);
        if (v_used && c.vtex_set[i]) bs[16 + i] = resolve_tex(c.vtex[i], vc, nullptr);
    }
    uint64_t h = fnv(bs, sizeof bs);
    if (fetch) h = fnv(&S.att_view, sizeof(VkImageView), h ^ 0xFB);
    auto &cache = s_desc[g_cur_slot];
    auto it = cache.find(h); if (it != cache.end()) return it->second;
    Slot &sl = V.slots[g_cur_slot];
    VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; ai.descriptorPool = sl.dpool; ai.descriptorSetCount = 1; ai.pSetLayouts = &V.dsl1;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(V.dev, &ai, &ds) != VK_SUCCESS) return VK_NULL_HANDLE;   /* pool exhausted: caller splits */
    VkDescriptorImageInfo ii[33]; VkWriteDescriptorSet w[33];
    for (int i = 0; i < 32; i++) {
        ii[i] = { bs[i].samp, bs[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        w[i] = VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; w[i].dstSet = ds; w[i].dstBinding = (uint32_t)i; w[i].descriptorCount = 1; w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[i].pImageInfo = &ii[i];
    }
    uint32_t nw = 32;
    if (fetch) {
        ii[32] = { VK_NULL_HANDLE, S.att_view, VK_IMAGE_LAYOUT_GENERAL };
        w[32] = VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; w[32].dstSet = ds; w[32].dstBinding = 32; w[32].descriptorCount = 1; w[32].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; w[32].pImageInfo = &ii[32];
        nw = 33;
    }
    vkUpdateDescriptorSets(V.dev, nw, w, 0, nullptr);
    cache[h] = ds; return ds;
}

/* ================================================================================================ */
/* pipelines                                                                                         */
/* ================================================================================================ */
static VkFormat vertex_format(uint32_t af, uint32_t comps, uint32_t ptype) {
    bool intin = (ptype == GXM_PT_U32 || ptype == GXM_PT_S32 || ptype == GXM_PT_U16 || ptype == GXM_PT_S16 || ptype == GXM_PT_U8 || ptype == GXM_PT_S8);
    if (comps < 1) comps = 1; if (comps > 4) comps = 4;
    auto pick = [&](VkFormat a, VkFormat b, VkFormat c3, VkFormat d) { return comps == 1 ? a : comps == 2 ? b : comps == 3 ? c3 : d; };
    VkFormat f = VK_FORMAT_UNDEFINED;
    switch (af) {
    case GXM_AF_U8:  f = intin ? pick(VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT) : pick(VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8A8_USCALED); break;
    case GXM_AF_S8:  f = intin ? pick(VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT) : pick(VK_FORMAT_R8_SSCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R8G8B8A8_SSCALED); break;
    case GXM_AF_U8N: f = pick(VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM); break;
    case GXM_AF_S8N: f = pick(VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8A8_SNORM); break;
    case GXM_AF_U16: f = intin ? pick(VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16A16_UINT) : pick(VK_FORMAT_R16_USCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16A16_USCALED); break;
    case GXM_AF_S16: f = intin ? pick(VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16_SINT, VK_FORMAT_R16G16B16A16_SINT) : pick(VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED); break;
    case GXM_AF_U16N: f = pick(VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM); break;
    case GXM_AF_S16N: f = pick(VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16A16_SNORM); break;
    case GXM_AF_F16: f = pick(VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT); break;
    case GXM_AF_F32: f = pick(VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT); break;
    default: f = intin ? pick(VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT) : pick(VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT); break;
    }
    /* vertex-buffer support is optional for 3-component 8/16-bit formats: widen */
    VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(V.phys, f, &p);
    if (!(p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) && comps == 3) f = vertex_format(af, 4, ptype);
    return f;
}

/* UNTYPED attributes carry the raw register contents (PA registers): reinterpret them according to the program's parameter type */
static VkFormat untyped_format(uint32_t ptype, uint32_t comps) {
    if (comps < 1) comps = 1; if (comps > 4) comps = 4;
    auto pick = [&](VkFormat a, VkFormat b, VkFormat c3, VkFormat d) { return comps == 1 ? a : comps == 2 ? b : comps == 3 ? c3 : d; };
    switch (ptype) {
    case GXM_PT_F16: return pick(VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT);
    case GXM_PT_U16: return pick(VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_UINT);
    case GXM_PT_S16: return pick(VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16A16_SINT, VK_FORMAT_R16G16B16A16_SINT);
    case GXM_PT_U8:  return pick(VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_UINT);
    case GXM_PT_S8:  return pick(VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_SINT);
    case GXM_PT_U32: return pick(VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT);
    case GXM_PT_S32: return pick(VK_FORMAT_R32_SINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32B32_SINT, VK_FORMAT_R32G32B32A32_SINT);
    default: return pick(VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT);
    }
}

/* exported for the shader patcher: builds the Vulkan vertex input description of a vertex program */
void vk_build_vertex_input(VertexProgram &vp, const uint8_t *attrs_guest_ptr, uint32_t attr_count, const uint8_t *streams_guest_ptr, uint32_t stream_count) {
    vp.binds.clear(); vp.attrs.clear(); vp.stream_count = stream_count;
    for (uint32_t i = 0; i < stream_count && i < GXM_MAX_STREAMS; i++) {
        uint16_t stride, src; memcpy(&stride, streams_guest_ptr + i * 4, 2); memcpy(&src, streams_guest_ptr + i * 4 + 2, 2);
        vp.stream_stride[i] = stride;
        VkVertexInputBindingDescription b{}; b.binding = i; b.stride = stride; b.inputRate = (src & 2) ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
        vp.binds.push_back(b);
    }
    for (uint32_t i = 0; i < attr_count; i++) {
        const uint8_t *a = attrs_guest_ptr + i * 8;
        uint16_t stream, off, reg; memcpy(&stream, a, 2); memcpy(&off, a + 2, 2); uint8_t fmt = a[4], comps = a[5]; memcpy(&reg, a + 6, 2);
        const AttrInfo *ai = nullptr;
        for (auto &x : vp.prog->attrs) if (x.resource_index == reg) { ai = &x; break; }
        if (!ai) continue;     /* attribute not used by the program */
        if (stream >= stream_count) continue;
        VkVertexInputAttributeDescription d{}; d.location = ai->location; d.binding = stream; d.offset = off; d.format = vertex_format(fmt, comps, ai->ptype);
        if (fmt == GXM_AF_UNTYPED) d.format = untyped_format(ai->ptype, ai->comps ? ai->comps : comps);
        vp.attrs.push_back(d);
    }
    /* drop bindings without attributes (keeps pipelines small); keep indices */
    std::vector<VkVertexInputBindingDescription> nb;
    for (auto &b : vp.binds) { bool used = false; for (auto &a : vp.attrs) if (a.binding == b.binding) used = true; if (used) nb.push_back(b); }
    vp.binds = nb;
}

static VkBlendFactor bf(uint32_t f) {
    static const VkBlendFactor t[12] = { VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_ONE };
    return t[f % 12];
}
static VkBlendOp bo(uint32_t f) {
    static const VkBlendOp t[6] = { VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX };
    return t[f % 6];
}
static VkStencilOp sop(uint32_t o) {
    static const VkStencilOp t[8] = { VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP };
    return t[o & 7];
}
static VkCompareOp cop(uint32_t f) {
    static const VkCompareOp t[8] = { VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS };
    return t[f & 7];
}

static VkPipeline get_pipeline(Ctx &c, uint32_t prim, bool fp_on, bool fetch) {
    VertexProgram *vp = c.vp; FragmentProgram *fp = c.fp; Program *vprog = vp->prog;
    const bool has_depth = S.dep != nullptr;
    VkPrimitiveTopology topo = prim == GXM_PRIM_LINES ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : prim == GXM_PRIM_POINTS ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST :
        prim == GXM_PRIM_TRIANGLE_STRIP ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : prim == GXM_PRIM_TRIANGLE_FAN ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPolygonMode pm = VK_POLYGON_MODE_FILL;
    if (c.poly_front == 0x8000u || c.poly_front == 0x28000u) pm = VK_POLYGON_MODE_LINE; else if (c.poly_front == 0x18000u || c.poly_front == 0x30000u || c.poly_front == 0x10000u || c.poly_front == 0x20000u) pm = VK_POLYGON_MODE_POINT;
    if (!V.have_fill_nonsolid) pm = VK_POLYGON_MODE_FILL;
    VkCullModeFlags cull = c.cull == GXM_CULL_CW ? VK_CULL_MODE_BACK_BIT : c.cull == GXM_CULL_CCW ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
    bool dwrite = has_depth && (c.depth_write & GXM_DEPTH_WRITE_DISABLED) == 0;
    uint32_t dfunc = (c.depth_func >> 22) & 7;
    const BlendInfo &bl = fp->blend;
    bool blend_on = fp_on && !fetch && bl.valid && (bl.color_func != 0 || bl.alpha_func != 0);
    uint32_t cmask = fp_on ? (bl.valid ? bl.color_mask : 0xF) : 0;
    uint32_t vk_mask = ((cmask >> 1) & 1) | (((cmask >> 2) & 1) << 1) | (((cmask >> 3) & 1) << 2) | ((cmask & 1) << 3);
    const StencilState &st = c.stencil;
    PipeKey k; memset(&k, 0, sizeof k);
    k.w[0] = (uint64_t)(uintptr_t)vprog->module; k.w[1] = fp_on ? (uint64_t)(uintptr_t)fp->prog->module : 0; k.w[2] = vp->id;
    k.w[3] = (uint64_t)S.cfmt | ((uint64_t)(has_depth ? S.dfmt : 0) << 16) | ((uint64_t)S.has_stencil << 32);
    k.w[4] = (uint64_t)topo | ((uint64_t)pm << 8) | ((uint64_t)cull << 12) | ((uint64_t)dfunc << 16) | ((uint64_t)dwrite << 20) | ((uint64_t)has_depth << 21);
    k.w[5] = (uint64_t)((st.func >> 25) & 7) | ((uint64_t)(st.fail & 7) << 3) | ((uint64_t)(st.zfail & 7) << 6) | ((uint64_t)(st.zpass & 7) << 9);
    k.w[6] = (uint64_t)blend_on | ((uint64_t)bl.color_func << 1) | ((uint64_t)bl.alpha_func << 4) | ((uint64_t)bl.color_src << 7) | ((uint64_t)bl.color_dst << 11) | ((uint64_t)bl.alpha_src << 15) | ((uint64_t)bl.alpha_dst << 19) | ((uint64_t)vk_mask << 23) | ((uint64_t)fetch << 31) | ((uint64_t)S.fbf << 32);
    if (g_pipe_async || !s_pending.empty()) {   /* collect pipelines finished by the worker thread */
        std::vector<PipeJob *> done; { std::lock_guard<std::mutex> lk(s_pj_mu); done.swap(s_pj_ready); }
        for (PipeJob *j : done) { s_pipes[j->key] = j->result; s_pending.erase(j->key); g_prof.pipes++; V.pipe_count++; delete j; }
        if (s_pending.count(k)) return VK_NULL_HANDLE;
    }
    auto it = s_pipes.find(k); if (it != s_pipes.end()) return it->second;
    uint64_t pt0 = rt_time_us();

    VkPipelineShaderStageCreateInfo stg[2]{}; uint32_t ns = 0;
    stg[ns].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stg[ns].stage = VK_SHADER_STAGE_VERTEX_BIT; stg[ns].module = vprog->module; stg[ns].pName = "main"; ns++;
    if (fp_on) { stg[ns].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stg[ns].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stg[ns].module = fp->prog->module; stg[ns].pName = "main"; ns++; }
    VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO }; vi.vertexBindingDescriptionCount = (uint32_t)vp->binds.size(); vi.pVertexBindingDescriptions = vp->binds.data();
    vi.vertexAttributeDescriptionCount = (uint32_t)vp->attrs.size(); vi.pVertexAttributeDescriptions = vp->attrs.data();
    VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO }; ia.topology = topo;
    VkPipelineViewportStateCreateInfo vs{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO }; vs.viewportCount = 1; vs.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO }; rs.polygonMode = pm; rs.cullMode = cull; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.depthBiasEnable = VK_TRUE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO }; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = has_depth ? VK_TRUE : VK_FALSE; ds.depthWriteEnable = dwrite ? VK_TRUE : VK_FALSE; ds.depthCompareOp = cop(dfunc);
    if (has_depth && S.has_stencil) {
        ds.stencilTestEnable = VK_TRUE;
        VkStencilOpState so{}; so.failOp = sop(st.fail); so.depthFailOp = sop(st.zfail); so.passOp = sop(st.zpass); so.compareOp = cop((st.func >> 25) & 7);
        ds.front = ds.back = so;
    }
    VkPipelineColorBlendAttachmentState ba{}; ba.colorWriteMask = vk_mask;
    if (blend_on) {
        ba.blendEnable = VK_TRUE;
        bool cf = bl.color_func != 0, af = bl.alpha_func != 0;
        ba.srcColorBlendFactor = cf ? bf(bl.color_src) : VK_BLEND_FACTOR_ONE; ba.dstColorBlendFactor = cf ? bf(bl.color_dst) : VK_BLEND_FACTOR_ZERO; ba.colorBlendOp = cf ? bo(bl.color_func) : VK_BLEND_OP_ADD;
        ba.srcAlphaBlendFactor = af ? bf(bl.alpha_src) : VK_BLEND_FACTOR_ONE; ba.dstAlphaBlendFactor = af ? bf(bl.alpha_dst) : VK_BLEND_FACTOR_ZERO; ba.alphaBlendOp = af ? bo(bl.alpha_func) : VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO }; cb.attachmentCount = 1; cb.pAttachments = &ba;
    if (fetch && V.fbf_mode == 1) cb.flags = 0x1u;   /* VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT */
    VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dy{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO }; dy.dynamicStateCount = 6; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gi{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO }; gi.stageCount = ns; gi.pStages = stg; gi.pVertexInputState = &vi; gi.pInputAssemblyState = &ia; gi.pViewportState = &vs;
    gi.pRasterizationState = &rs; gi.pMultisampleState = &ms; gi.pDepthStencilState = &ds; gi.pColorBlendState = &cb; gi.pDynamicState = &dy; gi.layout = V.pl; gi.renderPass = S.rp; gi.subpass = 0;
    PipeJob *job = new PipeJob(); job->key = k; memcpy(job->stg, stg, sizeof stg); job->binds = vp->binds; job->attrs = vp->attrs;
    job->vi = vi; job->vi.pVertexBindingDescriptions = job->binds.data(); job->vi.pVertexAttributeDescriptions = job->attrs.data();
    job->ia = ia; job->vs = vs; job->rs = rs; job->ms = ms; job->ds = ds; job->ba = ba; job->cb = cb; job->cb.pAttachments = &job->ba;
    memcpy(job->dyn, dyn, sizeof dyn); job->dy = dy; job->dy.pDynamicStates = job->dyn;
    job->gi = gi; job->gi.pStages = job->stg; job->gi.pVertexInputState = &job->vi; job->gi.pInputAssemblyState = &job->ia; job->gi.pViewportState = &job->vs; job->gi.pRasterizationState = &job->rs;
    job->gi.pMultisampleState = &job->ms; job->gi.pDepthStencilState = &job->ds; job->gi.pColorBlendState = &job->cb; job->gi.pDynamicState = &job->dy;
    if (g_pipe_async) {
        s_pending.insert(k);
        { std::lock_guard<std::mutex> lk(s_pj_mu); s_pj_queue.push_back(job); if (!s_pj_thread) s_pj_thread = new std::thread([] {
            for (;;) {
                PipeJob *j; { std::unique_lock<std::mutex> lk(s_pj_mu); s_pj_cv.wait(lk, [] { return !s_pj_queue.empty(); }); j = s_pj_queue.front(); s_pj_queue.pop_front(); }
                uint64_t t0 = rt_time_us();
                VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &j->gi, nullptr, &j->result);
                if (r != VK_SUCCESS) { GXM_LOGE("vkCreateGraphicsPipelines (async) failed %d", (int)r); j->result = VK_NULL_HANDLE; }
                g_prof.pipe_us += rt_time_us() - t0;
                std::lock_guard<std::mutex> lk(s_pj_mu); s_pj_ready.push_back(j);
            } }); }
        s_pj_cv.notify_one();
        return VK_NULL_HANDLE;
    }
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &job->gi, nullptr, &p);
    if (r != VK_SUCCESS) { GXM_LOGE("vkCreateGraphicsPipelines failed %d", (int)r); p = VK_NULL_HANDLE; }
    delete job;
    s_pipes[k] = p; uint64_t dt = rt_time_us() - pt0; g_prof.pipe_us += dt; g_prof.pipes++; V.pipe_count++;
    if (g_pipe_async_mode < 0) {   /* automatic: switch to background compilation when compiles are slow on this device */
        double ms_ = dt / 1000.0; g_pipe_ema_ms = g_pipe_samples++ ? g_pipe_ema_ms * 0.8 + ms_ * 0.2 : ms_;
        if (g_pipe_samples >= 6 && g_pipe_ema_ms > 25.0) { g_pipe_async = true; GXM_LOGI("pipeline compiles are slow (avg %.0f ms): switching to asynchronous pipeline creation", g_pipe_ema_ms); }
    }
    if (s_pipes.size() % 64 == 0) GXM_LOGI("%u pipelines", (unsigned)s_pipes.size());
    return p;
}

/* ================================================================================================ */
/* draw                                                                                              */
/* ================================================================================================ */
extern "C" bool mem_is_committed(uint32_t addr) __attribute__((weak));
static uint32_t readable_bytes(uint32_t gp, uint32_t want) {   /* clamp to committed guest pages when the core can tell */
    if (!mem_is_committed) return want;
    uint32_t n = 0;
    while (n < want) { uint32_t a = gp + n, nx = (a & ~0xFFFu) + 0x1000u; if (!mem_is_committed(a)) break; n += nx - a; }
    return std::min(n, want);
}
static bool ub_slot_for(uint32_t i, int *slot) {
    if (i == GXM_DEFAULT_UB) { *slot = 7; return true; }
    if (i < 7) { *slot = (int)i; return true; }
    return false;
}

static int vk_draw_impl(Ctx &c, uint32_t prim, uint32_t idxfmt, uint32_t index_data, uint32_t count);
int vk_draw(Ctx &c, uint32_t prim, uint32_t idxfmt, uint32_t index_data, uint32_t count) {
    std::lock_guard<std::recursive_mutex> lk(g_be_mu);
    uint64_t t0 = rt_time_us(); int r = vk_draw_impl(c, prim, idxfmt, index_data, count); g_prof.draw_us += rt_time_us() - t0; return r;
}
/* scaled-pixel rectangle a draw can touch: viewport rectangle intersected with the region-clip scissor and the target */
static Scene::Rc draw_rect(const Ctx &c) {
    float vxo, vxs, vyo, vys; const float sc = S.scale;
    if (c.viewport_set) { vxo = c.vx_off; vxs = c.vx_sc; vyo = c.vy_off; vys = c.vy_sc; } else { vxo = 0.5f * S.vw; vxs = 0.5f * S.vw; vyo = 0.5f * S.vh; vys = -0.5f * S.vh; }
    float px = (vxo - fabsf(vxs)) * sc, py = (vyo - vys) * sc, pw = 2.0f * fabsf(vxs) * sc, ph = 2.0f * vys * sc;
    Scene::Rc r{ (int32_t)std::min(px, px + pw), (int32_t)std::min(py, py + ph), (int32_t)ceilf(std::max(px, px + pw)), (int32_t)ceilf(std::max(py, py + ph)) };
    int32_t sx0 = 0, sy0 = 0, sx1 = (int32_t)S.col->w, sy1 = (int32_t)S.col->h;
    if (c.rc_mode == GXM_REGION_OUTSIDE) { sx0 = (int32_t)(c.rc_x0 * sc); sy0 = (int32_t)(c.rc_y0 * sc); sx1 = std::min<int32_t>(sx1, (int32_t)((c.rc_x1 + 1) * sc)); sy1 = std::min<int32_t>(sy1, (int32_t)((c.rc_y1 + 1) * sc)); }
    r.x0 = std::max(r.x0, sx0); r.y0 = std::max(r.y0, sy0); r.x1 = std::min(r.x1, sx1); r.y1 = std::min(r.y1, sy1);
    return r;
}
static int vk_draw_impl(Ctx &c, uint32_t prim, uint32_t idxfmt, uint32_t index_data, uint32_t count) {
    if (!S.active) { TRACE("draw: not in scene"); return GXM_ERR_NOT_WITHIN_SCENE; }
    if (!c.vp || !c.fp) { TRACE("draw: null program vp=%p fp=%p", (void *)c.vp, (void *)c.fp); return GXM_ERR_NULL_PROGRAM; }
    if (count == 0) { TRACE("draw: count 0"); return GXM_OK; }
    VertexProgram *vp = c.vp; FragmentProgram *fp = c.fp;
    Program *vprog = vp->prog, *fprog = fp->prog;
    const bool fp_on = c.fp_enable;
    if (!vprog->module || (fp_on && !fprog->module)) { TRACE("draw: SKIP missing module vs=%016llx fs=%016llx", (unsigned long long)vprog->hash, (unsigned long long)fprog->hash); if (g_skip_missing) return GXM_OK; }
    if (!vprog->module || (fp_on && !fprog->module)) return GXM_OK;
    if (!index_data) return GXM_ERR_INVALID_POINTER;
    const bool fetch = fp_on && fprog->fb_fetch;
    if (fetch && !S.fbf) {   /* switch this target to the framebuffer-fetch render pass variant (one split, then remembered) */
        S.col->fbf_hint = true; g_prof.split_fbf++; split_scene();
    }

    {   /* a draw sampling a region of the surface it renders into: flush the pass only if that region was already written in this pass
         * (the Vita read tile memory); otherwise the region can be copied out from the previous state at the start of this slot */
        bool hazard = false, selfsample = false;
        for (int i = 0; i < 16 && !hazard; i++) {
            for (int st = 0; st < 2 && !hazard; st++) {
                Program *pr = st == 0 ? vprog : (fp_on ? fprog : nullptr); if (!pr || !((pr->tex_used >> i) & 1)) continue;
                const uint32_t *cw = st == 0 ? c.vtex[i] : c.ftex[i]; if (!(st == 0 ? c.vtex_set[i] : c.ftex_set[i])) continue;
                TexInfo t; tex_parse(cw, t); uint32_t a, b2; if (!t.data || t.cube || find_rt(t.data, &a, &b2) != S.col) continue; selfsample = true;
                int32_t rx0 = (int32_t)(a * S.scale), ry0 = (int32_t)(b2 * S.scale), rx1 = (int32_t)ceilf((a + t.width) * S.scale), ry1 = (int32_t)ceilf((b2 + t.height) * S.scale);
                for (auto &w : S.written) if (w.x0 < rx1 && rx0 < w.x1 && w.y0 < ry1 && ry0 < w.y1) { hazard = true; break; }
            }
        }
        /* region-overlap tracking (skip the split when the sampled region was not written in this pass) is experimental: it coincided with hangs, so it is opt-in */
        static const bool track = getenv("GXM_HAZARD_TRACKING") != nullptr;
        if ((track && hazard) || (!track && S.pass_draws > 0 && selfsample)) { Scene::Rc dr = draw_rect(c); g_prof.split_self++; split_scene(&dr); }
        else if (!S.area_full) {   /* pass limited to a sub-rectangle: a draw outside it needs a full-target pass */
            Scene::Rc dr = draw_rect(c);
            if (dr.x0 < S.area.x0 || dr.y0 < S.area.y0 || dr.x1 > S.area.x1 || dr.y1 > S.area.y1) { g_prof.split_area++; split_scene(); }
        }
    }
    for (int attempt = 0; attempt < 2; attempt++) {
        Slot &sl = V.slots[g_cur_slot];
        const bool idx32 = (idxfmt == GXM_INDEX_U32);
        uint64_t sg0 = rt_time_us();
        const uint32_t isz = idx32 ? 4 : 2;
        const uint8_t *ip = H(index_data);
        uint32_t mn = ~0u, mx = 0;
        if (idx32) { for (uint32_t i = 0; i < count; i++) { uint32_t v; memcpy(&v, ip + i * 4, 4); mn = std::min(mn, v); mx = std::max(mx, v); } }
        else { for (uint32_t i = 0; i < count; i++) { uint16_t v; memcpy(&v, ip + i * 2, 2); mn = std::min<uint32_t>(mn, v); mx = std::max<uint32_t>(mx, v); } }
        if (mx - mn > (1u << 24)) return GXM_OK;

        /* --- ring data: indices, streams, uniforms --- */
        uint64_t off_idx = 0, off_vb[GXM_MAX_STREAMS] = { 0 };
        uint8_t *p = vkc_ring_alloc((uint64_t)count * isz, 4, &off_idx);
        bool ok = p != nullptr;
        if (ok) memcpy(p, ip, (size_t)count * isz);
        VkBuffer vbufs[GXM_MAX_STREAMS]; VkDeviceSize voffs[GXM_MAX_STREAMS]; uint32_t first_binding = 0, nb = 0; (void)first_binding;
        std::vector<VkBuffer> vbl; std::vector<VkDeviceSize> vol; std::vector<uint32_t> vbind;
        for (auto &b : vp->binds) {
            if (!ok) break;
            uint32_t s = b.binding, stride = b.stride;
            if (!c.streams[s]) { GXM_LOGW("draw: vertex stream %u not set", s); return GXM_OK; }
            uint64_t lo, bytes;
            if (b.inputRate == VK_VERTEX_INPUT_RATE_VERTEX) { lo = (uint64_t)mn * stride; bytes = (uint64_t)(mx - mn + 1) * stride; } else { lo = 0; bytes = stride; }
            p = vkc_ring_alloc(bytes + 16, 16, &off_vb[s]);
            if (!p) { ok = false; break; }
            memcpy(p, H(c.streams[s]) + lo, (size_t)bytes);
            vbl.push_back(V.ring); vol.push_back(off_vb[s]); vbind.push_back(s);
        }
        (void)vbufs; (void)voffs; (void)nb;
        uint64_t sg1 = rt_time_us(); g_prof.s_idx += sg1 - sg0;
        PC pc; memset(&pc, 0xFF, sizeof pc);
        for (int st = 0; st < 2 && ok; st++) {
            Program *pr = st == 0 ? vprog : fprog; if (st == 1 && !fp_on) continue;
            for (uint32_t i = 0; i < GXM_MAX_UB; i++) {
                int slot; if (!ub_slot_for(i, &slot)) continue;
                uint32_t gp = c.ub[st][i]; if (!gp) continue;
                uint32_t words = i == GXM_DEFAULT_UB ? pr->default_words : (pr->ub_words[i] ? pr->ub_words[i] : pr->ub_mem_words[i] ? pr->ub_mem_words[i] : 4096);   /* memory-read buffers (skinning palettes) have no container: shaders use up to 4096 words */
                if (!words) continue;
                uint32_t bytes = std::min(words * 4u, 65536u);
                if (!pr->ub_words[i] && i != GXM_DEFAULT_UB) bytes = readable_bytes(gp, bytes);
                UbCache &uc = S.ub[st][slot];
                uint64_t h = hash_words(H(gp), bytes);
                if (uc.off != ~0ull && uc.ptr == gp && uc.size == bytes && uc.hash == h) { pc.base[st * 8 + slot] = (uint32_t)(uc.off / 16); continue; }
                uint64_t off; uint8_t *q = vkc_ring_alloc(bytes + 16, 16, &off);
                if (!q) { ok = false; break; }
                memcpy(q, H(gp), bytes); memset(q + bytes, 0, 16);
                if (g_ub_late) S.ub_recs.push_back({ gp, bytes, off });
                uc.ptr = gp; uc.size = bytes; uc.hash = h; uc.off = off; pc.base[st * 8 + slot] = (uint32_t)(off / 16);
            }
        }
        uint64_t sg2 = rt_time_us(); g_prof.s_ubvb += sg2 - sg1;
        uint64_t dt0 = rt_time_us();
        VkDescriptorSet tset = ok ? get_texture_set(c, vprog, fp_on ? fprog : nullptr, fetch) : VK_NULL_HANDLE;
        g_prof.desc_us += rt_time_us() - dt0;
        if (!ok || !tset) {
            if (attempt == 0) { g_prof.split_ring++; split_scene(); continue; }
            GXM_LOGW("draw skipped: ring/descriptor exhaustion"); return GXM_OK;
        }
        uint64_t sg3 = rt_time_us();
        VkPipeline pipe = get_pipeline(c, prim, fp_on, fetch);
        if (!pipe) return GXM_OK;
        VkCommandBuffer cb = sl.cb;
        if (!S.dset0) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.pl, 0, 1, &V.dset0, 0, nullptr); S.dset0 = true; }
        if (S.pipe != pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); S.pipe = pipe; }
        if (S.tset != tset) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.pl, 1, 1, &tset, 0, nullptr); S.tset = tset; }

        /* viewport / scissor */
        float vxo, vxs, vyo, vys, vzo, vzs;
        if (c.viewport_set) { vxo = c.vx_off; vxs = c.vx_sc; vyo = c.vy_off; vys = c.vy_sc; vzo = c.vz_off; vzs = c.vz_sc; }
        else { vxo = 0.5f * S.vw; vxs = 0.5f * S.vw; vyo = 0.5f * S.vh; vys = -0.5f * S.vh; vzo = 0.5f; vzs = 0.5f; }
        VkViewport vpt; const float sc = S.scale;
        vpt.x = (vxo - fabsf(vxs)) * sc; vpt.y = (vyo - vys) * sc; vpt.width = 2.0f * fabsf(vxs) * sc; vpt.height = 2.0f * vys * sc; vpt.minDepth = 0.0f; vpt.maxDepth = 1.0f;
        if (!S.vp_valid || memcmp(&S.vp, &vpt, sizeof vpt) != 0) { vkCmdSetViewport(cb, 0, 1, &vpt); S.vp = vpt; S.vp_valid = true; }
        VkRect2D scr; scr.offset = { 0, 0 }; scr.extent = { S.col->w, S.col->h };
        if (c.rc_mode == GXM_REGION_OUTSIDE) {
            int32_t x0 = (int32_t)(c.rc_x0 * sc), y0 = (int32_t)(c.rc_y0 * sc), x1 = (int32_t)((c.rc_x1 + 1) * sc), y1 = (int32_t)((c.rc_y1 + 1) * sc);
            x1 = std::min<int32_t>(x1, (int32_t)S.col->w); y1 = std::min<int32_t>(y1, (int32_t)S.col->h);
            scr.offset = { x0, y0 }; scr.extent = { (uint32_t)std::max(0, x1 - x0), (uint32_t)std::max(0, y1 - y0) };
        } else if (c.rc_mode == GXM_REGION_ALL) scr.extent = { 0, 0 };
        if (!S.sc_valid || memcmp(&S.sc, &scr, sizeof scr) != 0) { vkCmdSetScissor(cb, 0, 1, &scr); S.sc = scr; S.sc_valid = true; }
        {   /* region written by this draw: scissor intersected with the viewport rectangle */
            int32_t vx0 = (int32_t)std::min(vpt.x, vpt.x + vpt.width), vx1 = (int32_t)ceilf(std::max(vpt.x, vpt.x + vpt.width)), vy0 = (int32_t)std::min(vpt.y, vpt.y + vpt.height), vy1 = (int32_t)ceilf(std::max(vpt.y, vpt.y + vpt.height));
            S.written.push_back({ std::max<int32_t>(vx0, scr.offset.x), std::max<int32_t>(vy0, scr.offset.y), std::min<int32_t>(vx1, scr.offset.x + (int32_t)scr.extent.width), std::min<int32_t>(vy1, scr.offset.y + (int32_t)scr.extent.height) });
            if (S.written.size() > 256) { S.written.assign(1, { 0, 0, (int32_t)S.col->w, (int32_t)S.col->h }); }
        }
        float bc = (float)c.bias_units, bs = (float)c.bias_factor;
        if (S.bias_c != bc || S.bias_s != bs) { vkCmdSetDepthBias(cb, bc, 0.0f, bs); S.bias_c = bc; S.bias_s = bs; }
        if (S.has_stencil) {
            if (S.st_ref != c.stencil.ref) { vkCmdSetStencilReference(cb, VK_STENCIL_FRONT_AND_BACK, c.stencil.ref); S.st_ref = c.stencil.ref; }
            if (S.st_cm != c.stencil.cmask) { vkCmdSetStencilCompareMask(cb, VK_STENCIL_FRONT_AND_BACK, c.stencil.cmask); S.st_cm = c.stencil.cmask; }
            if (S.st_wm != c.stencil.wmask) { vkCmdSetStencilWriteMask(cb, VK_STENCIL_FRONT_AND_BACK, c.stencil.wmask); S.st_wm = c.stencil.wmask; }
        }
        pc.fb[0] = sc; pc.fb[1] = 1.0f / sc; pc.fb[2] = (float)S.col->w; pc.fb[3] = (float)S.col->h;
        pc.zv[0] = vzo; pc.zv[1] = vzs; pc.zv[2] = pc.zv[3] = 0.0f;
        vkCmdPushConstants(cb, V.pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        /* visibility test */
        int want = (c.vis_enable && c.vis_buffer) ? (int)c.vis_index : -1;
        if (want != S.vis_cur) {
            if (S.vis_cur >= 0 && S.vis.back().q != ~0u) vkCmdEndQuery(cb, sl.qpool, S.vis.back().q);
            S.vis_cur = -1;
            if (want >= 0) {
                /* out of queries: report 'visible' (q = ~0) instead of leaving a stale/zero entry, which would make the game cull the object (pop-in) */
                uint32_t q = ~0u;
                if (sl.qused < QUERY_MAX) { q = sl.qused++; vkCmdBeginQuery(cb, sl.qpool, q, 0); } else { static int w = 0; if (w++ < 3) GXM_LOGW("visibility query pool exhausted (%u): remaining tests report visible", QUERY_MAX); }
                g_prof.vis_q++; if (q == ~0u) g_prof.vis_over++;
                S.vis.push_back({ q, (uint32_t)want, c.vis_op }); S.vis_buf = c.vis_buffer; S.vis_stride = c.vis_stride; S.vis_cur = want;
            }
        }
        if (!vbl.empty()) {
            /* bind each binding individually (bindings may be sparse) */
            for (size_t i = 0; i < vbl.size(); i++) { VkDeviceSize o = vol[i]; vkCmdBindVertexBuffers(cb, vbind[i], 1, &vbl[i], &o); }
        }
        if (fetch && V.fbf_mode == 2) {   /* make previous color writes visible to the input-attachment read of this draw */
            VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER }; mb.srcAccessMask = mb.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &mb, 0, nullptr, 0, nullptr);
        }
        vkCmdBindIndexBuffer(cb, V.ring, off_idx, idx32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
        TRACE("draw: scene %llu vs=%016llx fs=%016llx%s prim=0x%x idx=%u(%s) min=%u max=%u binds=%u attrs=%u vp=[%.0f %.0f %.0f %.0f] sc=[%d %d %u %u] cull=%u zfunc=%u zw=%d fp_on=%d fetch=%d blend=%d mask=%x tex0=%d tgt=%ux%u",
              (unsigned long long)S.scene_id, (unsigned long long)vprog->hash, (unsigned long long)fprog->hash, fprog->fallback ? "(fb)" : "", prim, count, idx32 ? "u32" : "u16", mn, mx,
              (unsigned)vp->binds.size(), (unsigned)vp->attrs.size(), vpt.x, vpt.y, vpt.width, vpt.height, scr.offset.x, scr.offset.y, scr.extent.width, scr.extent.height, c.cull,
              (c.depth_func >> 22) & 7, (c.depth_write & GXM_DEPTH_WRITE_DISABLED) == 0, fp_on, fetch, fp->blend.valid ? fp->blend.color_func : -1, fp->blend.valid ? fp->blend.color_mask : 0xF, c.ftex_set[0], S.col->w, S.col->h);
        if (g_trace >= 4) {
            for (int st = 0; st < 2; st++) for (int bi = 0; bi < GXM_MAX_UB; bi++) if (c.ub[st][bi]) {
                const uint32_t *w = (const uint32_t *)H(c.ub[st][bi]); char buf[256]; int n = 0;
                for (int k = 0; k < 16; k++) n += snprintf(buf + n, sizeof buf - n, "%08x ", w[k]);
                TRACE("   ub[%s][%d]=0x%08x: %s", st ? "frag" : "vert", bi, c.ub[st][bi], buf);
            }
        }
        if (g_trace >= 2) {
            for (auto &a : vp->attrs) TRACE("   attr loc=%u bind=%u off=%u vkfmt=%d", a.location, a.binding, a.offset, (int)a.format);
            for (auto &bd : vp->binds) TRACE("   bind %u stride=%u rate=%d ptr=0x%08x", bd.binding, bd.stride, (int)bd.inputRate, c.streams[bd.binding]);
            for (auto &at : vprog->attrs) TRACE("   prog attr %s res=%u loc=%u comps=%u ptype=%u", at.name.c_str(), at.resource_index, at.location, at.comps, at.ptype);
        }
        { uint64_t sg4 = rt_time_us(); g_prof.s_pipe += sg4 - sg3; g_prof.s_rec += sg4 - sg3; }
        vkCmdDrawIndexed(cb, count, 1, 0, -(int32_t)mn, 0);
        S.draws++; S.pass_draws++; g_prof.draws++;
        return GXM_OK;
    }
    return GXM_OK;
}

/* ================================================================================================ */
/* present source lookup                                                                             */
/* ================================================================================================ */
RImg *vkd_find_present_image(const DisplayFB &fb) {
    std::lock_guard<std::recursive_mutex> lk(g_be_mu);
    auto it = V.colors.find(fb.base);
    if (it != V.colors.end() && it->second->valid) { it->second->is_display = true; return it->second; }
    /* not a rendered surface: upload the raw memory (A8B8G8R8) once per call */
    if (!fb.base) return nullptr;
    uint32_t w = fb.width ? fb.width : 960, h = fb.height ? fb.height : 544, pitch = fb.pitch ? fb.pitch : w;
    if (!V.raw_fb || V.raw_fb->w != w || V.raw_fb->h != h) {
        if (V.raw_fb) { vk_wait_serial(vk_last_serial()); vkc_destroy_rimg_now(V.raw_fb); }
        V.raw_fb = vkc_create_rimg(0, w, h, VK_FORMAT_R8G8B8A8_UNORM, false, false); if (!V.raw_fb) return nullptr;
        V.raw_fb->vw = w; V.raw_fb->vh = h;
    }
    VkBuffer stg; VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = (uint64_t)w * h * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    vkCreateBuffer(V.dev, &bi, nullptr, &stg); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, stg, &rq);
    Alloc sm = gpu_alloc(rq, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, true);
    vkBindBufferMemory(V.dev, stg, sm.mem, sm.off);
    for (uint32_t y = 0; y < h; y++) memcpy(sm.mapped + (uint64_t)y * w * 4, H(fb.base) + (uint64_t)y * pitch * 4, (size_t)w * 4);
    VkCommandBuffer cb = V.pres_cb[0]; if (V.pres_cb_serial[0]) vk_wait_serial(V.pres_cb_serial[0]); vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo cbi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cb, &cbi);
    VkImageMemoryBarrier b; vkc_fill_image_barrier(b, V.raw_fb->img, VK_IMAGE_ASPECT_COLOR_BIT, V.raw_fb->valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy rg{}; rg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; rg.imageExtent = { w, h, 1 };
    vkCmdCopyBufferToImage(cb, stg, V.raw_fb->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
    vkc_fill_image_barrier(b, V.raw_fb->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    vkEndCommandBuffer(cb);
    VkFence fe; VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(V.dev, &fi, nullptr, &fe);
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    { std::lock_guard<std::mutex> qk(V.queue_mu); vkQueueSubmit(V.queue, 1, &si, fe); }
    vkWaitForFences(V.dev, 1, &fe, VK_TRUE, ~0ull); vkDestroyFence(V.dev, fe, nullptr);
    vkDestroyBuffer(V.dev, stg, nullptr); gpu_free(sm);
    V.raw_fb->valid = true;
    return V.raw_fb;
}

/* ================================================================================================ */
/* debug readback (tests)                                                                            */
bool gxm_debug_readback(uint32_t data_addr, std::vector<uint8_t> *rgba, uint32_t *w, uint32_t *h) {
    vk_finish();
    auto it = V.colors.find(data_addr); if (it == V.colors.end()) return false;
    RImg *r = it->second; if (r->fmt != VK_FORMAT_R8G8B8A8_UNORM) return false;
    VkBuffer stg; VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = (uint64_t)r->w * r->h * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    vkCreateBuffer(V.dev, &bi, nullptr, &stg); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, stg, &rq);
    Alloc sm = gpu_alloc(rq, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, true); vkBindBufferMemory(V.dev, stg, sm.mem, sm.off);
    std::lock_guard<std::mutex> pl(V.pres_mu);
    VkCommandBuffer cb = V.pres_cb[1]; if (V.pres_cb_serial[1]) vk_wait_serial(V.pres_cb_serial[1]); vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo cbi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cb, &cbi);
    VkImageMemoryBarrier b; vkc_fill_image_barrier(b, r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy rg{}; rg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; rg.imageExtent = { r->w, r->h, 1 };
    vkCmdCopyImageToBuffer(cb, r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stg, 1, &rg);
    vkc_fill_image_barrier(b, r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    vkEndCommandBuffer(cb);
    VkFence fe; VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(V.dev, &fi, nullptr, &fe);
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    { std::lock_guard<std::mutex> qk(V.queue_mu); vkQueueSubmit(V.queue, 1, &si, fe); }
    vkWaitForFences(V.dev, 1, &fe, VK_TRUE, ~0ull); vkDestroyFence(V.dev, fe, nullptr);
    rgba->assign(sm.mapped, sm.mapped + (size_t)r->w * r->h * 4); *w = r->w; *h = r->h;
    vkDestroyBuffer(V.dev, stg, nullptr); gpu_free(sm); return true;
}

void gxm_debug_pipeline_stats(uint32_t *total, uint32_t *failed) {
    *total = (uint32_t)s_pipes.size(); *failed = 0;
    for (auto &kv : s_pipes) if (!kv.second) (*failed)++;
}

/* ================================================================================================ */
/* debug: dump every live color target as PPM (env GXM_DUMP_TARGETS=<comma list of present counts>, GXM_DUMP_DIR) */
static float half_to_float(uint16_t h) {
    uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023; float f;
    if (e == 0) f = ldexpf((float)m, -24); else if (e == 31) f = m ? NAN : INFINITY; else f = ldexpf((float)(m | 1024), (int)e - 25);
    return s ? -f : f;
}
void gxm_debug_dump_targets(uint64_t frame_no);
void gxm_debug_dump_targets(uint64_t frame_no) {
    static std::vector<uint64_t> list; static bool init = false; static std::string dir;
    if (!init) {
        init = true; const char *e = getenv("GXM_DUMP_TARGETS"); if (e) { const char *p = e; while (*p) { list.push_back(strtoull(p, nullptr, 10)); while (*p && *p != ',') p++; if (*p == ',') p++; } }
        const char *d = getenv("GXM_DUMP_DIR"); dir = d ? d : "gxm_dump";
    }
    static uint64_t last = ~0ull; if (frame_no == last || std::find(list.begin(), list.end(), frame_no) == list.end()) return; last = frame_no;
    vk_finish();
    float hdr_scale = getenv("GXM_DUMP_SCALE") ? (float)atof(getenv("GXM_DUMP_SCALE")) : 1.0f;
    for (auto &kv : V.depths) {   /* depth buffers: grayscale of the depth aspect, with min/max */
        RImg *r = kv.second; if (!r->valid || (r->fmt != VK_FORMAT_D32_SFLOAT && r->fmt != VK_FORMAT_D32_SFLOAT_S8_UINT)) continue;
        VkBuffer stg; VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = (uint64_t)r->w * r->h * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vkCreateBuffer(V.dev, &bi, nullptr, &stg); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, stg, &rq);
        Alloc sm = gpu_alloc(rq, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, true); vkBindBufferMemory(V.dev, stg, sm.mem, sm.off);
        std::lock_guard<std::mutex> pl(V.pres_mu);
        VkCommandBuffer cb = V.pres_cb[1]; if (V.pres_cb_serial[1]) vk_wait_serial(V.pres_cb_serial[1]); vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo cbi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cb, &cbi);
        VkImageAspectFlags all = VK_IMAGE_ASPECT_DEPTH_BIT | (r->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        VkImageMemoryBarrier b; vkc_fill_image_barrier(b, r->img, all, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy rg{}; rg.imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }; rg.imageExtent = { r->w, r->h, 1 };
        vkCmdCopyImageToBuffer(cb, r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stg, 1, &rg);
        vkc_fill_image_barrier(b, r->img, all, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        vkEndCommandBuffer(cb);
        VkFence fe; VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(V.dev, &fi, nullptr, &fe);
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
        { std::lock_guard<std::mutex> qk(V.queue_mu); vkQueueSubmit(V.queue, 1, &si, fe); }
        vkWaitForFences(V.dev, 1, &fe, VK_TRUE, ~0ull); vkDestroyFence(V.dev, fe, nullptr);
        const float *d = (const float *)sm.mapped; float mn = 1e30f, mx = -1e30f; for (size_t i = 0; i < (size_t)r->w * r->h; i++) { mn = std::min(mn, d[i]); mx = std::max(mx, d[i]); }
        char path[512]; snprintf(path, sizeof path, "%s/f%llu_depth_%08x_%ux%u.ppm", dir.c_str(), (unsigned long long)frame_no, r->key, r->w, r->h);
        FILE *f = fopen(path, "wb");
        if (f) { fprintf(f, "P5%c%u %u%c255%c", 10, r->w, r->h, 10, 10); std::vector<uint8_t> row(r->w); float lo = mn, span = std::max(mx - mn, 1e-6f);
            for (uint32_t y = 0; y < r->h; y++) { for (uint32_t x = 0; x < r->w; x++) row[x] = (uint8_t)(255.0f * (d[(size_t)y * r->w + x] - lo) / span); fwrite(row.data(), 1, row.size(), f); } fclose(f); }
        GXM_LOGI("dump depth %s min %.6f max %.6f", path, mn, mx);
        vkDestroyBuffer(V.dev, stg, nullptr); gpu_free(sm);
    }
    for (auto &kv : V.colors) {
        RImg *r = kv.second; uint32_t bpp = 0;
        switch (r->fmt) { case VK_FORMAT_R8G8B8A8_UNORM: bpp = 4; break; case VK_FORMAT_R16G16B16A16_SFLOAT: bpp = 8; break; case VK_FORMAT_R8_UNORM: bpp = 1; break; case VK_FORMAT_R8G8_UNORM: bpp = 2; break;
                    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: bpp = 4; break; case VK_FORMAT_R16_SFLOAT: bpp = 2; break; case VK_FORMAT_R32_SFLOAT: bpp = 4; break; default: break; }
        if (!bpp) continue;
        VkBuffer stg; VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = (uint64_t)r->w * r->h * bpp; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vkCreateBuffer(V.dev, &bi, nullptr, &stg); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, stg, &rq);
        Alloc sm = gpu_alloc(rq, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, true); vkBindBufferMemory(V.dev, stg, sm.mem, sm.off);
        std::lock_guard<std::mutex> pl(V.pres_mu);
        VkCommandBuffer cb = V.pres_cb[1]; if (V.pres_cb_serial[1]) vk_wait_serial(V.pres_cb_serial[1]); vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo cbi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cb, &cbi);
        VkImageMemoryBarrier b; vkc_fill_image_barrier(b, r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        if (!r->valid) b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy rg{}; rg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; rg.imageExtent = { r->w, r->h, 1 };
        vkCmdCopyImageToBuffer(cb, r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stg, 1, &rg);
        vkc_fill_image_barrier(b, r->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        vkEndCommandBuffer(cb);
        VkFence fe; VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; vkCreateFence(V.dev, &fi, nullptr, &fe);
        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
        { std::lock_guard<std::mutex> qk(V.queue_mu); vkQueueSubmit(V.queue, 1, &si, fe); }
        vkWaitForFences(V.dev, 1, &fe, VK_TRUE, ~0ull); vkDestroyFence(V.dev, fe, nullptr);
        char path[512]; snprintf(path, sizeof path, "%s/f%llu_%08x_fmt%d_%ux%u.ppm", dir.c_str(), (unsigned long long)frame_no, kv.first, (int)r->fmt, r->w, r->h);
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%u %u\n255\n", r->w, r->h); const uint8_t *src = sm.mapped; float mx[3] = { 0, 0, 0 };
            std::vector<uint8_t> row((size_t)r->w * 3);
            for (uint32_t y = 0; y < r->h; y++) {
                for (uint32_t x = 0; x < r->w; x++) {
                    const uint8_t *p = src + ((size_t)y * r->w + x) * bpp; float c[3] = { 0, 0, 0 };
                    switch (r->fmt) {
                    case VK_FORMAT_R8G8B8A8_UNORM: for (int k = 0; k < 3; k++) c[k] = p[k] / 255.0f; break;
                    case VK_FORMAT_R16G16B16A16_SFLOAT: for (int k = 0; k < 3; k++) { uint16_t h; memcpy(&h, p + 2 * k, 2); c[k] = half_to_float(h) * hdr_scale; mx[k] = std::max(mx[k], c[k]); } break;
                    case VK_FORMAT_R8_UNORM: c[0] = c[1] = c[2] = p[0] / 255.0f; break;
                    case VK_FORMAT_R8G8_UNORM: c[0] = p[0] / 255.0f; c[1] = p[1] / 255.0f; break;
                    case VK_FORMAT_R16_SFLOAT: { uint16_t h; memcpy(&h, p, 2); c[0] = c[1] = c[2] = half_to_float(h) * hdr_scale; break; }
                    case VK_FORMAT_R32_SFLOAT: { float v; memcpy(&v, p, 4); c[0] = c[1] = c[2] = v * hdr_scale; break; }
                    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: { uint32_t v; memcpy(&v, p, 4); c[0] = (v & 1023) / 1023.0f; c[1] = ((v >> 10) & 1023) / 1023.0f; c[2] = ((v >> 20) & 1023) / 1023.0f; break; }
                    default: break;
                    }
                    for (int k = 0; k < 3; k++) { float v = c[k] < 0 ? 0 : c[k] > 1 ? 1 : c[k]; row[x * 3 + k] = (uint8_t)(v * 255.0f + 0.5f); }
                }
                fwrite(row.data(), 1, row.size(), f);
            }
            fclose(f);
            if (r->fmt == VK_FORMAT_R16G16B16A16_SFLOAT) GXM_LOGI("dump %s (HDR max rgb %.2f %.2f %.2f, scale %.2f)", path, mx[0] / hdr_scale, mx[1] / hdr_scale, mx[2] / hdr_scale, hdr_scale); else GXM_LOGI("dump %s", path);
        }
        vkDestroyBuffer(V.dev, stg, nullptr); gpu_free(sm);
    }
}
