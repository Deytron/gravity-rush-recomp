/* gxm_vk_internal.h - internal state shared by gxm_vk_core.cpp (device/memory/swapchain/submission) and gxm_vk_draw.cpp (scenes/draws). */
#pragma once
#include "gxm_internal.h"

#define VKCHK(x) do { VkResult _r = (x); if (_r != VK_SUCCESS) { GXM_LOGE("%s failed: %d (%s:%d)", #x, (int)_r, __FILE__, __LINE__); } } while (0)

enum { NUM_SLOTS = 16, RING_BYTES = 128u << 20 };
enum { MAX_PUSH = 96, QUERY_MAX = 2048 };

/* ---- GPU memory sub-allocator ---- */
struct MemBlock;
struct Alloc { VkDeviceMemory mem = VK_NULL_HANDLE; uint64_t off = 0, size = 0; MemBlock *blk = nullptr; uint8_t *mapped = nullptr; };
Alloc gpu_alloc(const VkMemoryRequirements &req, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred, bool want_map);
void  gpu_free(const Alloc &a);
uint32_t gpu_find_type(uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred);

/* ---- images owned by us (render targets, depth) ---- */
struct Crop { uint32_t x0, y0, w, h; VkImage img = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; Alloc mem; uint64_t scene = 0; };
struct DepthTap { VkImage img = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; Alloc mem; VkFormat fmt = VK_FORMAT_UNDEFINED; uint64_t scene = 0; };
struct RImg {
    VkImage img = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE, view2 = VK_NULL_HANDLE, view_srgb = VK_NULL_HANDLE; Alloc mem; VkFormat fmt = VK_FORMAT_UNDEFINED;   /* view2: depth-only view for sampling */
    uint32_t w = 0, h = 0;            /* real (scaled) size */
    uint32_t vw = 0, vh = 0;          /* Vita size */
    uint32_t key = 0;                 /* guest data address */
    bool valid = false;               /* has defined contents */
    bool depth = false, stencil = false;
    uint32_t gfmt = 0; uint32_t ggamma = 0;                /* GXM color format of the surface that created it */
    uint32_t vstride = 0;             /* surface row pitch in pixels (Vita) */
    DepthTap taps[2];                 /* [0] depth, [1] stencil as color textures (copied on demand) */
    std::vector<Crop> crops;          /* sub-rect copies used when the game samples part of a surface as a texture */
    bool is_display = false;          /* passed to sceDisplaySetFrameBuf */
    uint32_t gtype = 0;               /* SceGxmColorSurfaceType */
    bool fbf_hint = false;            /* scenes rendering into this target used framebuffer fetch before */
    uint64_t last_use = 0;
    uint64_t rendered_frame = 0;      /* V.frame when a pass last rendered into it (stale surfaces must not shadow real textures that reuse their memory) */
};

/* ---- textures ---- */
struct TexEntry {
    VkImage img = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE, view_cube = VK_NULL_HANDLE; Alloc mem;
    uint64_t hash = 0; uint64_t epoch = 0; uint64_t last_use = 0; uint32_t bytes = 0; bool linear_ok = true; bool cube = false; bool bad = false;
    uint32_t data = 0, size = 0;
};

/* ---- command slots ---- */
struct Notification { uint32_t addr, value; };
struct WbJob { uint64_t ring_off; uint32_t w, h, vw, vh, vstride, gfmt, addr; VkFormat fmt; float scale; };
struct SubmitRec {
    std::vector<WbJob> wb;            /* render-target readbacks into guest memory (CPU reads of GPU-written surfaces) */
    uint64_t serial = 0; VkFence fence = VK_NULL_HANDLE; int slot = -1;
    std::vector<Notification> notifs;
    std::vector<SyncObj *> syncs;      /* nothing to do at completion currently (gpu_serial recorded at submit) */
    struct VisRec { uint32_t q, idx, op; };
    std::vector<VisRec> vis; uint32_t vis_buf = 0, vis_stride = 0;
    int vis_slot = -1;
    int present_cb = -1;
};
struct RetireItem { uint64_t serial; VkImage img; VkImageView v0, v1; Alloc mem; VkBuffer buf; VkFramebuffer fb; };

struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE, ucb = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    uint64_t serial = 0;               /* serial of last submit (0 = never) */
    uint64_t rb = 0, re = 0;          /* absolute ring positions [begin,end) used by this slot */
    uint32_t desc_sets_used = 0;
    VkQueryPool qpool = VK_NULL_HANDLE; uint32_t qused = 0;
    bool recording = false; bool ucb_open = false;
};

struct Swapchain {
    VkSwapchainKHR sc = VK_NULL_HANDLE; VkFormat fmt = VK_FORMAT_UNDEFINED; VkExtent2D ext{}; std::vector<VkImage> imgs;
    std::vector<VkSemaphore> render_done; std::vector<VkSemaphore> acquire_sem; uint32_t acq_idx = 0; int surf_gen = -1; bool pre_identity = false; VkExtent2D want_ext{};
};

struct VkS {
    VkInstance inst = VK_NULL_HANDLE; VkPhysicalDevice phys = VK_NULL_HANDLE; VkDevice dev = VK_NULL_HANDLE; VkQueue queue = VK_NULL_HANDLE; uint32_t qfam = 0;
    VkSurfaceKHR surf = VK_NULL_HANDLE; VkPhysicalDeviceProperties props{}; VkPhysicalDeviceMemoryProperties mem{};
    VkPhysicalDeviceFeatures feats{}; bool have_clip_distance = false, have_fill_nonsolid = false, have_mirror_clamp = false, have_fmt_list = false;
    bool headless = false;
    int fbf_mode = 2;                 /* framebuffer fetch path: 1 = rasterization-order attachment access, 2 = self-dependency + by-region barrier */
    std::mutex queue_mu;
    /* ring */
    VkBuffer ring = VK_NULL_HANDLE; Alloc ring_mem; uint8_t *ring_ptr = nullptr;
    /* layouts */
    VkDescriptorSetLayout dsl0 = VK_NULL_HANDLE, dsl1 = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE;
    VkDescriptorPool dpool0 = VK_NULL_HANDLE; VkDescriptorSet dset0 = VK_NULL_HANDLE;
    VkPipelineCache pcache = VK_NULL_HANDLE; std::string pcache_path; std::atomic<uint32_t> pipe_count{0}; uint32_t pipe_saved = 0;
    /* dummies */
    VkImage dummy_img[2] = {0, 0}; VkImageView dummy_view[2] = {0, 0}; Alloc dummy_mem[2]; VkSampler dummy_samp = VK_NULL_HANDLE;
    /* slots */
    Slot slots[NUM_SLOTS]; int next_slot = 0; uint64_t ring_head = 0;
    /* submissions */
    std::mutex sub_mu; std::condition_variable sub_cv, done_cv;
    std::vector<VkFence> fence_pool; std::deque<SubmitRec> inflight; uint64_t next_serial = 1; std::atomic<uint64_t> done_serial{0};
    std::vector<RetireItem> retire; std::mutex retire_mu;
    std::thread comp_thread; std::atomic<bool> quit{false};
    /* present */
    Swapchain sc; std::mutex pres_mu;
    VkCommandPool pres_pool = VK_NULL_HANDLE; VkCommandBuffer pres_cb[4]; uint64_t pres_cb_serial[4] = {0, 0, 0, 0}; int pres_cb_next = 0;
    uint64_t epoch = 1; uint64_t frame = 0;
    float scale = 2.0f;
    /* images / textures / misc registries (render thread only unless noted) */
    std::unordered_map<uint32_t, RImg *> colors, depths;
    std::unordered_map<uint32_t, std::pair<RImg *, int>> depth_by_addr;   /* guest address of depth/stencil data -> image, 0 depth 1 stencil */
    std::unordered_map<uint64_t, TexEntry *> textures;
    uint64_t tex_bytes = 0, tex_budget = 1500ull << 20;
    RImg *raw_fb = nullptr;           /* uploaded display memory (fallback) */
    std::mutex img_mu;
};
extern VkS &V;
extern thread_local int g_cur_slot;      /* slot being recorded by this thread (-1 = none): every guest thread that renders owns its own scene + slot */
extern std::recursive_mutex g_be_mu;   /* backend caches (textures, pipelines, render targets, ring head) are shared: held during every scene/draw call */
struct GxmProf { std::atomic<uint64_t> pipe_us{0}, pipes{0}, tex_us{0}, texs{0}, hash_us{0}, sync_us{0}, slot_us{0}, ring_us{0}, draws{0}, scenes{0}, split{0}, wb_us{0}, acq_us{0}, pcbwait_us{0}, presq_us{0}, draw_us{0}, begin_us{0}, end_us{0}, setl_us{0}, ucp_us{0}, desc_us{0}, tex_bind_us{0}, s_idx{0}, s_ubvb{0}, s_pipe{0}, s_rec{0}, vis_q{0}, vis_over{0}, vis_zero{0}, vis_total{0}, split_self{0}, split_fbf{0}, split_ring{0}, split_area{0}, area_passes{0}, tap_n{0}, tap_kb{0}, crop_n{0}, crop_kb{0}, ub_checked{0}, ub_late{0}; };
extern GxmProf g_prof;

/* core -> draw */
VkCommandBuffer vkc_ucb();                    /* upload/copy command buffer of the current slot (begun lazily) */
bool vkc_acquire_slot();                      /* make g_cur_slot a fresh recording slot (waits for completion if needed) */
uint64_t vkc_submit_slot(std::vector<Notification> &&notifs, std::vector<SyncObj *> &&syncs, bool keep_open_next);   /* submits the current slot, returns serial */
uint8_t *vkc_ring_alloc(uint64_t bytes, uint64_t align, uint64_t *out_off);   /* circular ring; nullptr when the current scene alone filled it */
void vkc_retire_image(VkImage img, VkImageView v0, VkImageView v1, const Alloc &mem, VkBuffer buf, VkFramebuffer fb);
void vkc_fill_image_barrier(VkImageMemoryBarrier &b, VkImage img, VkImageAspectFlags asp, VkImageLayout o, VkImageLayout n, VkAccessFlags sa, VkAccessFlags da, uint32_t layers = 1, uint32_t levels = 1);
VkImageView vkc_make_view(VkImage img, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t levels, uint32_t layers, VkComponentMapping map);
RImg *vkc_create_rimg(uint32_t key, uint32_t w, uint32_t h, VkFormat fmt, bool depth, bool stencil, bool srgb_view = false);
void vkc_destroy_rimg_now(RImg *r);
bool vkc_format_ok(VkFormat f, VkFormatFeatureFlags need);
