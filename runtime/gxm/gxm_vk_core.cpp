/* gxm_vk_core.cpp - Vulkan instance/device, GPU memory, ring arenas, command slots, submission + completion thread, swapchain/present. */
#include "gxm_vk_internal.h"

VkS &V = *new VkS();   // leaked on purpose (threads outlive static destruction)
GxmGlobals G;
uint8_t *g_gmem = nullptr;
thread_local int g_cur_slot = -1;
std::recursive_mutex g_be_mu;
GxmProf g_prof;

/* ================================================================================================ */
/* GPU memory sub-allocator                                                                          */
/* ================================================================================================ */
struct MemBlock {
    VkDeviceMemory mem = VK_NULL_HANDLE; uint32_t type = 0; uint64_t size = 0; uint8_t *mapped = nullptr;
    std::vector<std::pair<uint64_t, uint64_t>> freel;   /* sorted (offset,size) */
    bool dedicated = false;
};
static std::vector<MemBlock *> s_blocks; static std::mutex s_mem_mu;

uint32_t gpu_find_type(uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) {
    uint32_t best = ~0u;
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++) {
        if (!(bits & (1u << i))) continue;
        VkMemoryPropertyFlags f = V.mem.memoryTypes[i].propertyFlags;
        if ((f & required) != required) continue;
        if ((f & preferred) == preferred) return i;
        if (best == ~0u) best = i;
    }
    /* second pass: any type satisfying 'required' with the most 'preferred' bits */
    return best;
}

Alloc gpu_alloc(const VkMemoryRequirements &req, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred, bool want_map) {
    Alloc a;
    uint32_t type = gpu_find_type(req.memoryTypeBits, required | preferred, 0);
    if (type == ~0u) type = gpu_find_type(req.memoryTypeBits, required, preferred);
    if (type == ~0u) { GXM_LOGE("no memory type for req bits 0x%x flags 0x%x", req.memoryTypeBits, required); return a; }
    uint64_t gran = V.props.limits.bufferImageGranularity ? V.props.limits.bufferImageGranularity : 1;
    uint64_t al = std::max<uint64_t>(req.alignment, gran);
    uint64_t sz = (req.size + gran - 1) / gran * gran;
    std::lock_guard<std::mutex> lk(s_mem_mu);
    for (MemBlock *b : s_blocks) {
        if (b->type != type || b->dedicated) continue;
        for (size_t i = 0; i < b->freel.size(); i++) {
            uint64_t o = b->freel[i].first, s = b->freel[i].second, ao = (o + al - 1) / al * al;
            if (ao + sz > o + s) continue;
            /* split */
            std::pair<uint64_t, uint64_t> pre = { o, ao - o }, post = { ao + sz, o + s - (ao + sz) };
            b->freel.erase(b->freel.begin() + i);
            if (post.second) b->freel.insert(b->freel.begin() + i, post);
            if (pre.second) b->freel.insert(b->freel.begin() + i, pre);
            a.mem = b->mem; a.off = ao; a.size = sz; a.blk = b; a.mapped = b->mapped ? b->mapped + ao : nullptr;
            return a;
        }
    }
    MemBlock *b = new MemBlock(); b->type = type;
    const uint64_t BLOCK = 128ull << 20;
    b->dedicated = sz >= (48ull << 20);
    b->size = b->dedicated ? sz : std::max(BLOCK, sz);
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO }; ai.allocationSize = b->size; ai.memoryTypeIndex = type;
    VkResult r = vkAllocateMemory(V.dev, &ai, nullptr, &b->mem);
    if (r != VK_SUCCESS && !b->dedicated && sz < BLOCK) { /* try a smaller block */
        b->size = std::max<uint64_t>(sz, 16ull << 20); ai.allocationSize = b->size; r = vkAllocateMemory(V.dev, &ai, nullptr, &b->mem);
    }
    if (r != VK_SUCCESS) { GXM_LOGE("vkAllocateMemory(%llu) failed %d", (unsigned long long)b->size, (int)r); delete b; return a; }
    if (want_map || (V.mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
        if (V.mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
            vkMapMemory(V.dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void **)&b->mapped);
    }
    b->freel.push_back({ 0, b->size });
    s_blocks.push_back(b);
    uint64_t o = 0; b->freel.clear();
    if (b->size > sz) b->freel.push_back({ sz, b->size - sz });
    a.mem = b->mem; a.off = o; a.size = sz; a.blk = b; a.mapped = b->mapped;
    return a;
}

void gpu_free(const Alloc &a) {
    if (!a.blk) return;
    MemBlock *b = a.blk;
    std::lock_guard<std::mutex> lk(s_mem_mu);
    if (b->dedicated) {
        vkFreeMemory(V.dev, b->mem, nullptr);
        s_blocks.erase(std::remove(s_blocks.begin(), s_blocks.end(), b), s_blocks.end());
        delete b; return;
    }
    auto &fl = b->freel; std::pair<uint64_t, uint64_t> n = { a.off, a.size };
    auto it = std::lower_bound(fl.begin(), fl.end(), n);
    it = fl.insert(it, n);
    size_t i = it - fl.begin();
    if (i + 1 < fl.size() && fl[i].first + fl[i].second == fl[i + 1].first) { fl[i].second += fl[i + 1].second; fl.erase(fl.begin() + i + 1); }
    if (i > 0 && fl[i - 1].first + fl[i - 1].second == fl[i].first) { fl[i - 1].second += fl[i].second; fl.erase(fl.begin() + i); }
}

/* ================================================================================================ */
/* helpers                                                                                           */
/* ================================================================================================ */
bool vkc_format_ok(VkFormat f, VkFormatFeatureFlags need) {
    VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(V.phys, f, &p);
    return (p.optimalTilingFeatures & need) == need;
}

void vkc_fill_image_barrier(VkImageMemoryBarrier &b, VkImage img, VkImageAspectFlags asp, VkImageLayout o, VkImageLayout n, VkAccessFlags sa, VkAccessFlags da, uint32_t layers, uint32_t levels) {
    b = VkImageMemoryBarrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = sa; b.dstAccessMask = da; b.oldLayout = o; b.newLayout = n; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img; b.subresourceRange = { asp, 0, levels, 0, layers };
}

VkImageView vkc_make_view(VkImage img, VkFormat fmt, VkImageViewType type, VkImageAspectFlags asp, uint32_t levels, uint32_t layers, VkComponentMapping map) {
    VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO }; vi.image = img; vi.viewType = type; vi.format = fmt; vi.components = map;
    vi.subresourceRange = { asp, 0, levels, 0, layers };
    VkImageView v = VK_NULL_HANDLE; VKCHK(vkCreateImageView(V.dev, &vi, nullptr, &v)); return v;
}

VkShaderModule vk_create_shader(const uint32_t *words, size_t bytes) {
    if (!V.dev) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO }; ci.codeSize = bytes; ci.pCode = words;
    VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vkCreateShaderModule(V.dev, &ci, nullptr, &m);
    if (r != VK_SUCCESS) { GXM_LOGE("vkCreateShaderModule failed %d (size %u)", (int)r, (unsigned)bytes); return VK_NULL_HANDLE; }
    return m;
}

RImg *vkc_create_rimg(uint32_t key, uint32_t w, uint32_t h, VkFormat fmt, bool depth, bool stencil, bool srgb_view) {
    RImg *r = new RImg(); r->key = key; r->w = w; r->h = h; r->fmt = fmt; r->depth = depth; r->stencil = stencil;
    VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = fmt; ci.extent = { w, h, 1 }; ci.mipLevels = 1; ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (srgb_view) ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    VkFormat fl[2] = { fmt, VK_FORMAT_R8G8B8A8_SRGB }; VkImageFormatListCreateInfoKHR fli{ VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO_KHR }; fli.viewFormatCount = 2; fli.pViewFormats = fl;
    if (srgb_view && V.have_fmt_list) ci.pNext = &fli;
    ci.usage = depth ? (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
                     : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT);
    if (vkCreateImage(V.dev, &ci, nullptr, &r->img) != VK_SUCCESS) { delete r; return nullptr; }
    VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, r->img, &rq);
    r->mem = gpu_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false);
    if (!r->mem.mem) { vkDestroyImage(V.dev, r->img, nullptr); delete r; return nullptr; }
    vkBindImageMemory(V.dev, r->img, r->mem.mem, r->mem.off);
    VkImageAspectFlags asp = depth ? (VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0)) : VK_IMAGE_ASPECT_COLOR_BIT;
    r->view = vkc_make_view(r->img, fmt, VK_IMAGE_VIEW_TYPE_2D, asp, 1, 1, VkComponentMapping{});
    if (srgb_view) r->view_srgb = vkc_make_view(r->img, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_VIEW_TYPE_2D, asp, 1, 1, VkComponentMapping{});
    if (depth) r->view2 = vkc_make_view(r->img, fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_DEPTH_BIT, 1, 1, VkComponentMapping{});
    return r;
}
void vkc_destroy_rimg_now(RImg *r) {
    if (!r) return;
    vkDestroyImageView(V.dev, r->view, nullptr); if (r->view2) vkDestroyImageView(V.dev, r->view2, nullptr); if (r->view_srgb) vkDestroyImageView(V.dev, r->view_srgb, nullptr); vkDestroyImage(V.dev, r->img, nullptr); gpu_free(r->mem); delete r;
}

void vkc_retire_image(VkImage img, VkImageView v0, VkImageView v1, const Alloc &mem, VkBuffer buf, VkFramebuffer fb) {
    /* attach to the currently recording slot (freed when that slot is recycled) -> see vkc_acquire_slot */
    extern void vkd_retire_to_slot(int slot, VkImage, VkImageView, VkImageView, const Alloc &, VkBuffer, VkFramebuffer);
    if (g_cur_slot < 0) vkc_acquire_slot();
    vkd_retire_to_slot(g_cur_slot, img, v0, v1, mem, buf, fb);
}

/* ================================================================================================ */
/* completion thread                                                                                 */
/* ================================================================================================ */
extern void vkd_complete_rec(SubmitRec &rec);   /* gxm_vk_draw.cpp: visibility readback etc. */

static void comp_main() {
    for (;;) {
        SubmitRec rec;
        {
            std::unique_lock<std::mutex> lk(V.sub_mu);
            V.sub_cv.wait(lk, [] { return V.quit || !V.inflight.empty(); });
            if (V.inflight.empty()) { if (V.quit) return; continue; }
            rec = V.inflight.front();
        }
        for (;;) {
            VkResult r = vkWaitForFences(V.dev, 1, &rec.fence, VK_TRUE, 1000000000ull);
            if (r == VK_SUCCESS) break;
            if (r != VK_TIMEOUT) { GXM_LOGE("vkWaitForFences failed %d", (int)r); break; }
            if (V.quit) return;
        }
        vkd_complete_rec(rec);
        for (auto &n : rec.notifs) { if (n.addr) { std::atomic_thread_fence(std::memory_order_release); memcpy(g_gmem + n.addr, &n.value, 4); } }
        vkResetFences(V.dev, 1, &rec.fence);
        {
            std::lock_guard<std::mutex> lk(V.sub_mu);
            V.fence_pool.push_back(rec.fence);
            V.inflight.pop_front();
            V.done_serial.store(rec.serial);
        }
        V.done_cv.notify_all();
    }
}

void vk_wait_serial(uint64_t s) {
    if (s == 0) return;
    std::unique_lock<std::mutex> lk(V.sub_mu);
    V.done_cv.wait(lk, [&] { return V.done_serial.load() >= s || V.quit; });
}
bool vk_serial_done(uint64_t s) { return V.done_serial.load() >= s; }
uint64_t vk_last_serial() { std::lock_guard<std::mutex> lk(V.sub_mu); return V.next_serial - 1; }

static uint64_t submit_raw(const VkCommandBuffer *cbs, uint32_t ncb, VkSemaphore wait, VkPipelineStageFlags wstage, VkSemaphore signal, SubmitRec &rec) {
    { std::lock_guard<std::mutex> lk(V.sub_mu); if (!V.fence_pool.empty()) { rec.fence = V.fence_pool.back(); V.fence_pool.pop_back(); } }
    if (!rec.fence) { VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VKCHK(vkCreateFence(V.dev, &fi, nullptr, &rec.fence)); }
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = ncb; si.pCommandBuffers = cbs;
    if (wait) { si.waitSemaphoreCount = 1; si.pWaitSemaphores = &wait; si.pWaitDstStageMask = &wstage; }
    if (signal) { si.signalSemaphoreCount = 1; si.pSignalSemaphores = &signal; }
    std::lock_guard<std::mutex> qk(V.queue_mu);
    {
        std::lock_guard<std::mutex> lk(V.sub_mu);
        rec.serial = V.next_serial++;
    }
    VKCHK(vkQueueSubmit(V.queue, 1, &si, rec.fence));
    {
        std::lock_guard<std::mutex> lk(V.sub_mu);
        V.inflight.push_back(rec);
    }
    V.sub_cv.notify_all();
    return rec.serial;
}

/* ================================================================================================ */
/* slots                                                                                             */
/* ================================================================================================ */
extern void vkd_slot_reset(int slot);   /* gxm_vk_draw.cpp: clears per-slot caches, frees retired items */

VkCommandBuffer vkc_ucb() {
    Slot &sl = V.slots[g_cur_slot];
    if (!sl.ucb_open) { VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; VKCHK(vkBeginCommandBuffer(sl.ucb, &bi)); sl.ucb_open = true; }
    return sl.ucb;
}

bool vkc_acquire_slot() {
    int s = V.next_slot; for (int k = 0; k < NUM_SLOTS && V.slots[s].recording; k++) s = (s + 1) % NUM_SLOTS;
    V.next_slot = (s + 1) % NUM_SLOTS;
    Slot &sl = V.slots[s];
    if (sl.serial) {
        if (!vk_serial_done(sl.serial)) { /* stall: GPU is more than NUM_SLOTS scenes behind */ uint64_t t0 = rt_time_us(); vk_wait_serial(sl.serial); g_prof.slot_us += rt_time_us() - t0; }
    }
    vkd_slot_reset(s);
    VKCHK(vkResetCommandPool(V.dev, sl.pool, 0));
    VKCHK(vkResetDescriptorPool(V.dev, sl.dpool, 0));
    sl.rb = V.ring_head; sl.re = V.ring_head; sl.desc_sets_used = 0; sl.qused = 0;
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VKCHK(vkBeginCommandBuffer(sl.cb, &bi)); sl.ucb_open = false;
    sl.recording = true; sl.serial = 0;
    g_cur_slot = s;
    return true;
}

static uint64_t ring_tail() {
    uint64_t t = V.ring_head;
    for (int i = 0; i < NUM_SLOTS; i++) {
        const Slot &s = V.slots[i];
        if ((s.recording || (s.serial && !vk_serial_done(s.serial))) && s.rb < t) t = s.rb;
    }
    return t;
}

uint8_t *vkc_ring_alloc(uint64_t bytes, uint64_t align, uint64_t *out_off) {
    const uint64_t R = RING_BYTES;
    if (bytes > R / 2) return nullptr;
    uint64_t p = (V.ring_head + align - 1) / align * align, phys = p % R;
    if (phys + bytes > R) { p += R - phys; phys = 0; }
    for (;;) {
        uint64_t tail = ring_tail();
        if (p + bytes - tail <= R) break;
        /* wait for the oldest in-flight slot (other than the one being recorded) */
        int oldest = -1; uint64_t ob = ~0ull;
        for (int i = 0; i < NUM_SLOTS; i++) {
            const Slot &s = V.slots[i];
            if (!s.recording && s.serial && !vk_serial_done(s.serial) && s.rb < ob) { ob = s.rb; oldest = i; }
        }
        if (oldest < 0) return nullptr;
        { uint64_t t0 = rt_time_us(); vk_wait_serial(V.slots[oldest].serial); g_prof.ring_us += rt_time_us() - t0; }
    }
    V.ring_head = p + bytes; *out_off = phys;
    return V.ring_ptr + phys;
}

uint64_t vkc_submit_slot(std::vector<Notification> &&notifs, std::vector<SyncObj *> &&syncs, bool keep_open_next) {
    (void)keep_open_next;
    Slot &sl = V.slots[g_cur_slot];
    VKCHK(vkEndCommandBuffer(sl.cb));
    VkCommandBuffer cbs[2] = { sl.ucb, sl.cb }; uint32_t ncb = 1;
    if (sl.ucb_open) { VKCHK(vkEndCommandBuffer(sl.ucb)); ncb = 2; } else cbs[0] = sl.cb;
    sl.ucb_open = false;
    SubmitRec rec; rec.slot = g_cur_slot; rec.notifs = std::move(notifs); rec.syncs = std::move(syncs);
    extern void vkd_prepare_rec(SubmitRec &rec);
    vkd_prepare_rec(rec);
    uint64_t s = submit_raw(cbs, ncb, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, rec);
    sl.re = V.ring_head; sl.serial = s; sl.recording = false; g_cur_slot = -1;
    return s;
}

void vk_finish() {
    if (!V.dev) return;
    if (g_cur_slot >= 0) { /* flush what is recorded so far (outside of a render pass only) */ }
    uint64_t s = vk_last_serial();
    vk_wait_serial(s);
}

/* ================================================================================================ */
/* init                                                                                              */
/* ================================================================================================ */
static bool create_instance() {
    const char *e = getenv("GR_VK_LOADER");
    (void)e;
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)plat_vk_get_instance_proc_addr();
    if (gipa && !getenv("GXM_OWN_LOADER")) volkInitializeCustom(gipa); else if (volkInitialize() != VK_SUCCESS) { GXM_LOGE("no Vulkan loader"); return false; }
    uint32_t ext_n = 0; const char *const *plat_ext = plat_vk_instance_extensions(&ext_n);
    std::vector<const char *> exts(plat_ext, plat_ext + ext_n);
    std::vector<const char *> layers;
    bool validation = getenv("GXM_VALIDATION") != nullptr;
    if (validation) layers.push_back("VK_LAYER_KHRONOS_validation");
    VkApplicationInfo ai{ VK_STRUCTURE_TYPE_APPLICATION_INFO }; ai.pApplicationName = "GravityRushPort"; ai.apiVersion = VK_API_VERSION_1_1;
    uint32_t inst_ver = VK_API_VERSION_1_0; if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&inst_ver);
    if (inst_ver < VK_API_VERSION_1_1) ai.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO }; ci.pApplicationInfo = &ai;
    ci.enabledExtensionCount = (uint32_t)exts.size(); ci.ppEnabledExtensionNames = exts.data();
    ci.enabledLayerCount = (uint32_t)layers.size(); ci.ppEnabledLayerNames = layers.data();
    VkResult r = vkCreateInstance(&ci, nullptr, &V.inst);
    if (r != VK_SUCCESS && validation) { ci.enabledLayerCount = 0; r = vkCreateInstance(&ci, nullptr, &V.inst); }
    if (r != VK_SUCCESS) { GXM_LOGE("vkCreateInstance failed %d", (int)r); return false; }
    volkLoadInstance(V.inst);
    return true;
}

static bool create_device() {
    uint64_t surf = 0;
    if (plat_vk_create_surface(V.inst, &surf) != 0) { GXM_LOGE("plat_vk_create_surface failed"); return false; }
    V.surf = (VkSurfaceKHR)surf;
    uint32_t n = 0; vkEnumeratePhysicalDevices(V.inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n); vkEnumeratePhysicalDevices(V.inst, &n, devs.data());
    GXM_LOGI("enumerated %u physical devices, first=%p inst=%p", n, n ? (void *)devs[0] : nullptr, (void *)V.inst);
    { PFN_vkGetPhysicalDeviceProperties f2 = (PFN_vkGetPhysicalDeviceProperties)vkGetInstanceProcAddr(V.inst, "vkGetPhysicalDeviceProperties"); GXM_LOGI("pfn volk=%p gipa=%p", (void *)vkGetPhysicalDeviceProperties, (void *)f2); }
    int want = getenv("GXM_GPU") ? atoi(getenv("GXM_GPU")) : -1;
    int best = -1, best_score = -1; uint32_t best_q = 0;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(devs[i], &p);
        uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn); vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, qs.data());
        int qf = -1;
        for (uint32_t q = 0; q < qn; q++) {
            VkBool32 pres = VK_FALSE; vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], q, V.surf, &pres);
            if ((qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && pres) { qf = (int)q; break; }
        }
        GXM_LOGI("GPU %u: %s (api %u.%u.%u, type %d) %s", i, p.deviceName, VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), (int)p.deviceType, qf >= 0 ? "" : "[no graphics+present queue]");
        if (qf < 0) continue;
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 1000 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 500 : 100;
        if (want == (int)i) score = 100000;
        if (score > best_score) { best_score = score; best = (int)i; best_q = (uint32_t)qf; }
    }
    if (best < 0) { GXM_LOGE("no suitable Vulkan device"); return false; }
    V.phys = devs[best]; V.qfam = best_q;
    vkGetPhysicalDeviceProperties(V.phys, &V.props); vkGetPhysicalDeviceMemoryProperties(V.phys, &V.mem); vkGetPhysicalDeviceFeatures(V.phys, &V.feats);
    GXM_LOGI("using GPU: %s", V.props.deviceName);
    VkPhysicalDeviceFeatures f{};
    f.fillModeNonSolid = V.feats.fillModeNonSolid; f.shaderClipDistance = V.feats.shaderClipDistance; f.samplerAnisotropy = V.feats.samplerAnisotropy;
    f.depthClamp = V.feats.depthClamp; f.occlusionQueryPrecise = V.feats.occlusionQueryPrecise; f.wideLines = V.feats.wideLines; f.largePoints = V.feats.largePoints;
    f.shaderStorageImageExtendedFormats = VK_FALSE;
    V.have_clip_distance = f.shaderClipDistance; V.have_fill_nonsolid = f.fillModeNonSolid;
    uint32_t en = 0; vkEnumerateDeviceExtensionProperties(V.phys, nullptr, &en, nullptr);
    std::vector<VkExtensionProperties> exts(en); vkEnumerateDeviceExtensionProperties(V.phys, nullptr, &en, exts.data());
    std::vector<const char *> dev_exts = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    for (auto &x : exts) if (!strcmp(x.extensionName, "VK_KHR_sampler_mirror_clamp_to_edge")) { dev_exts.push_back("VK_KHR_sampler_mirror_clamp_to_edge"); V.have_mirror_clamp = true; }
    for (auto &x : exts) if (!strcmp(x.extensionName, "VK_KHR_image_format_list")) { dev_exts.push_back("VK_KHR_image_format_list"); V.have_fmt_list = true; }   /* lets tilers keep compression for the sRGB-view (mutable) targets */
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO }; qci.queueFamilyIndex = V.qfam; qci.queueCount = 1; qci.pQueuePriorities = &prio;
    /* framebuffer fetch: prefer VK_EXT/ARM_rasterization_order_attachment_access (Adreno, Mali), else self-dependency + barrier */
    bool have_roaa = false; const char *roaa_name = nullptr;
    for (auto &x : exts) { if (!strcmp(x.extensionName, "VK_EXT_rasterization_order_attachment_access")) { roaa_name = "VK_EXT_rasterization_order_attachment_access"; break; } }
    if (!roaa_name) for (auto &x : exts) if (!strcmp(x.extensionName, "VK_ARM_rasterization_order_attachment_access")) roaa_name = "VK_ARM_rasterization_order_attachment_access";
    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT roaa{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT };
    if (roaa_name && vkGetPhysicalDeviceFeatures2) {
        VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 }; f2.pNext = &roaa; vkGetPhysicalDeviceFeatures2(V.phys, &f2);
        have_roaa = roaa.rasterizationOrderColorAttachmentAccess == VK_TRUE;
    }
    const char *force = getenv("GXM_FBFETCH");   /* A = rasterization order, B = barrier */
    if (force && (force[0] == 'B' || force[0] == 'b')) have_roaa = false;
    V.fbf_mode = have_roaa ? 1 : 2;
    if (have_roaa) dev_exts.push_back(roaa_name);
    GXM_LOGI("framebuffer fetch path: %s", have_roaa ? "A (rasterization-order attachment access, no barriers)" : "B (self-dependency + by-region barrier before each fb_fetch draw)");
    VkPhysicalDeviceFeatures2 f2en{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 }; f2en.features = f;
    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT roaa_en{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT };
    roaa_en.rasterizationOrderColorAttachmentAccess = VK_TRUE;
    if (have_roaa) f2en.pNext = &roaa_en;
    VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO }; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci; dci.pNext = &f2en; dci.pEnabledFeatures = nullptr;
    dci.enabledExtensionCount = (uint32_t)dev_exts.size(); dci.ppEnabledExtensionNames = dev_exts.data();
    VkResult r = vkCreateDevice(V.phys, &dci, nullptr, &V.dev);
    if (r != VK_SUCCESS) { GXM_LOGE("vkCreateDevice failed %d", (int)r); return false; }
    volkLoadDevice(V.dev);
    vkGetDeviceQueue(V.dev, V.qfam, 0, &V.queue);
    return true;
}

static void create_layouts_and_ring() {
    /* ring buffer */
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = RING_BYTES;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VKCHK(vkCreateBuffer(V.dev, &bi, nullptr, &V.ring));
    VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, V.ring, &rq);
    V.ring_mem = gpu_alloc(rq, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, true);
    vkBindBufferMemory(V.dev, V.ring, V.ring_mem.mem, V.ring_mem.off);
    V.ring_ptr = V.ring_mem.mapped;
    /* set 0: ring SSBO */
    VkDescriptorSetLayoutBinding b0{ 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo l0{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO }; l0.bindingCount = 1; l0.pBindings = &b0;
    VKCHK(vkCreateDescriptorSetLayout(V.dev, &l0, nullptr, &V.dsl0));
    /* set 1: 16 fragment + 16 vertex samplers */
    VkDescriptorSetLayoutBinding b1[33];
    for (int i = 0; i < 32; i++) b1[i] = { (uint32_t)i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, i < 16 ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, nullptr };
    b1[32] = { 32, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };   /* framebuffer fetch (fb_in) */
    VkDescriptorSetLayoutCreateInfo l1{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO }; l1.bindingCount = 33; l1.pBindings = b1;
    VKCHK(vkCreateDescriptorSetLayout(V.dev, &l1, nullptr, &V.dsl1));
    VkPushConstantRange pcr{ VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, MAX_PUSH };
    VkDescriptorSetLayout dsls[2] = { V.dsl0, V.dsl1 };
    VkPipelineLayoutCreateInfo pli{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; pli.setLayoutCount = 2; pli.pSetLayouts = dsls; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pcr;
    VKCHK(vkCreatePipelineLayout(V.dev, &pli, nullptr, &V.pl));
    /* static set 0 */
    VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo dpi{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; dpi.maxSets = 1; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
    VKCHK(vkCreateDescriptorPool(V.dev, &dpi, nullptr, &V.dpool0));
    VkDescriptorSetAllocateInfo dai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO }; dai.descriptorPool = V.dpool0; dai.descriptorSetCount = 1; dai.pSetLayouts = &V.dsl0;
    VKCHK(vkAllocateDescriptorSets(V.dev, &dai, &V.dset0));
    VkDescriptorBufferInfo dbi{ V.ring, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet w{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }; w.dstSet = V.dset0; w.dstBinding = 0; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, nullptr);
    /* pipeline cache */
    std::vector<uint8_t> blob;
    const char *dr = plat_data_root();
    if (dr) {
        V.pcache_path = std::string(dr) + "/pipeline_cache.bin";
        FILE *f = fopen(V.pcache_path.c_str(), "rb");
        if (f) { fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET); if (sz > 0) { blob.resize((size_t)sz); if (fread(blob.data(), 1, blob.size(), f) != blob.size()) blob.clear(); } fclose(f); }
    }
    VkPipelineCacheCreateInfo pci{ VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO }; pci.initialDataSize = blob.size(); pci.pInitialData = blob.empty() ? nullptr : blob.data();
    if (vkCreatePipelineCache(V.dev, &pci, nullptr, &V.pcache) != VK_SUCCESS) { pci.initialDataSize = 0; pci.pInitialData = nullptr; vkCreatePipelineCache(V.dev, &pci, nullptr, &V.pcache); }
    /* slots */
    for (int i = 0; i < NUM_SLOTS; i++) {
        Slot &s = V.slots[i];
        VkCommandPoolCreateInfo cpi{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; cpi.queueFamilyIndex = V.qfam;
        VKCHK(vkCreateCommandPool(V.dev, &cpi, nullptr, &s.pool));
        VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO }; cai.commandPool = s.pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
        VKCHK(vkAllocateCommandBuffers(V.dev, &cai, &s.cb)); VKCHK(vkAllocateCommandBuffers(V.dev, &cai, &s.ucb));
        VkDescriptorPoolSize sz[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32 * 1024 }, { VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1024 } };
        VkDescriptorPoolCreateInfo dp{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO }; dp.maxSets = 1024; dp.poolSizeCount = 2; dp.pPoolSizes = sz;
        VKCHK(vkCreateDescriptorPool(V.dev, &dp, nullptr, &s.dpool));
        VkQueryPoolCreateInfo qi{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO }; qi.queryType = VK_QUERY_TYPE_OCCLUSION; qi.queryCount = QUERY_MAX;
        VKCHK(vkCreateQueryPool(V.dev, &qi, nullptr, &s.qpool));
    }
    /* present command buffers */
    VkCommandPoolCreateInfo cpi{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; cpi.queueFamilyIndex = V.qfam; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VKCHK(vkCreateCommandPool(V.dev, &cpi, nullptr, &V.pres_pool));
    VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO }; cai.commandPool = V.pres_pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 4;
    VKCHK(vkAllocateCommandBuffers(V.dev, &cai, V.pres_cb));
}

static void create_dummies() {
    VkSamplerCreateInfo si{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO }; si.magFilter = si.minFilter = VK_FILTER_NEAREST; si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = 0.25f; VKCHK(vkCreateSampler(V.dev, &si, nullptr, &V.dummy_samp));
    /* 1x1 white 2D (index 0) and cube (index 1): upload through a one-shot command buffer */
    VkBuffer stg; VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = 6 * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    vkCreateBuffer(V.dev, &bi, nullptr, &stg); VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, stg, &rq);
    Alloc sm = gpu_alloc(rq, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, true);
    vkBindBufferMemory(V.dev, stg, sm.mem, sm.off); memset(sm.mapped, 0xFF, 24);
    VkCommandBuffer cb = V.slots[0].cb; vkResetCommandPool(V.dev, V.slots[0].pool, 0);
    VkCommandBufferBeginInfo cbi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cb, &cbi);
    for (int k = 0; k < 2; k++) {
        uint32_t layers = k ? 6 : 1;
        VkImageCreateInfo ci{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }; ci.flags = k ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.extent = { 1, 1, 1 }; ci.mipLevels = 1; ci.arrayLayers = layers; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VKCHK(vkCreateImage(V.dev, &ci, nullptr, &V.dummy_img[k])); vkGetImageMemoryRequirements(V.dev, V.dummy_img[k], &rq);
        V.dummy_mem[k] = gpu_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false); vkBindImageMemory(V.dev, V.dummy_img[k], V.dummy_mem[k].mem, V.dummy_mem[k].off);
        VkImageMemoryBarrier b; vkc_fill_image_barrier(b, V.dummy_img[k], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, layers);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy rg{}; rg.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers }; rg.imageExtent = { 1, 1, 1 };
        vkCmdCopyBufferToImage(cb, stg, V.dummy_img[k], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
        vkc_fill_image_barrier(b, V.dummy_img[k], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, layers);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        V.dummy_view[k] = vkc_make_view(V.dummy_img[k], VK_FORMAT_R8G8B8A8_UNORM, k ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 1, layers, VkComponentMapping{});
    }
    vkEndCommandBuffer(cb);
    VkSubmitInfo su{ VK_STRUCTURE_TYPE_SUBMIT_INFO }; su.commandBufferCount = 1; su.pCommandBuffers = &cb;
    vkQueueSubmit(V.queue, 1, &su, VK_NULL_HANDLE); vkQueueWaitIdle(V.queue);
    vkDestroyBuffer(V.dev, stg, nullptr); gpu_free(sm);
}

bool vk_init(const SceGxmInitParamsHost &p) {
    (void)p;
    if (V.dev) return true;
    const char *sc = getenv("GXM_SCALE"); if (!sc) sc = getenv("GR_SCALE");
    V.scale = sc ? (float)atof(sc) : G.scale; if (V.scale < 0.5f || V.scale > 4.0f) V.scale = 2.0f;
    G.scale = V.scale;
    if (!create_instance() || !create_device()) return false;
    create_layouts_and_ring();
    create_dummies();
    V.comp_thread = std::thread(comp_main);
    extern void vkd_init();
    vkd_init();
    GXM_LOGI("Vulkan backend ready, render scale %.2f", V.scale);
    return true;
}

/* Persist the VkPipelineCache: at shutdown and periodically (the process is usually killed, not shut down), via temp file + rename. */
static void save_pipeline_cache() {
    if (V.pcache_path.empty() || !V.pcache) return;
    size_t sz = 0; vkGetPipelineCacheData(V.dev, V.pcache, &sz, nullptr);
    std::vector<uint8_t> d(sz); if (!sz || vkGetPipelineCacheData(V.dev, V.pcache, &sz, d.data()) != VK_SUCCESS) return;
    std::string tmp = V.pcache_path + ".tmp"; FILE *f = fopen(tmp.c_str(), "wb"); if (!f) return;
    bool ok = fwrite(d.data(), 1, sz, f) == sz; fclose(f);
    if (ok) { remove(V.pcache_path.c_str()); rename(tmp.c_str(), V.pcache_path.c_str()); }
    V.pipe_saved = V.pipe_count;
}
void vk_save_pipeline_cache_if_dirty() { if (V.pipe_count != V.pipe_saved) save_pipeline_cache(); }

void vk_shutdown() {
    if (!V.dev) return;
    vkDeviceWaitIdle(V.dev);
    { std::lock_guard<std::mutex> lk(V.sub_mu); V.quit = true; }
    V.sub_cv.notify_all(); V.done_cv.notify_all();
    if (V.comp_thread.joinable()) V.comp_thread.join();
    save_pipeline_cache();
    GXM_LOGI("Vulkan backend shut down");
    V.dev = VK_NULL_HANDLE;   /* leak the rest: process exits */
}

/* ================================================================================================ */
/* swapchain + present                                                                               */
/* ================================================================================================ */
static void destroy_swapchain() {
    if (V.sc.sc) {
        vkDeviceWaitIdle(V.dev);
        for (auto s : V.sc.render_done) vkDestroySemaphore(V.dev, s, nullptr);
        for (auto s : V.sc.acquire_sem) vkDestroySemaphore(V.dev, s, nullptr);
        V.sc.render_done.clear(); V.sc.acquire_sem.clear();
        vkDestroySwapchainKHR(V.dev, V.sc.sc, nullptr); V.sc.sc = VK_NULL_HANDLE; V.sc.imgs.clear();
    }
}

static bool create_swapchain() {
    int gen = plat_surface_generation();
    if (V.sc.surf_gen != -1 && gen != V.sc.surf_gen) {   /* surface was lost/recreated: get a new VkSurfaceKHR */
        destroy_swapchain(); vkDestroySurfaceKHR(V.inst, V.surf, nullptr); uint64_t s = 0;
        if (plat_vk_create_surface(V.inst, &s) != 0) return false; V.surf = (VkSurfaceKHR)s;
    }
    V.sc.surf_gen = gen;
    VkSurfaceCapabilitiesKHR caps; VKCHK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.phys, V.surf, &caps));
    uint32_t n = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(V.phys, V.surf, &n, nullptr); std::vector<VkSurfaceFormatKHR> fm(n); vkGetPhysicalDeviceSurfaceFormatsKHR(V.phys, V.surf, &n, fm.data());
    VkSurfaceFormatKHR sf = fm.empty() ? VkSurfaceFormatKHR{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR } : fm[0];
    for (auto &f : fm) if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) { sf = f; break; }
    VkExtent2D ext = caps.currentExtent;
    /* Rotation (Android): currentExtent is in the panel's native orientation. We render unrotated, so ask for IDENTITY and let the compositor rotate;
     * the swapchain extent must then be the *rotated* (display-oriented) size. Falls back to currentTransform (sideways picture) if IDENTITY is unsupported. */
    VkSurfaceTransformFlagBitsKHR pre = caps.currentTransform;
    if (caps.currentTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        if (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
            if (caps.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR | VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR)) std::swap(ext.width, ext.height);
            pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        } else GXM_LOGW("surface rotated (transform 0x%x) and IDENTITY unsupported: picture will be rotated", (unsigned)caps.currentTransform);
    }
    V.sc.pre_identity = (pre == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR && caps.currentTransform != pre);
    V.sc.want_ext = ext;
    if (ext.width == 0xFFFFFFFFu || ext.width == 0 || ext.height == 0) {
        int w = 0, h = 0; plat_get_drawable_size(&w, &h); ext = { (uint32_t)std::max(w, 16), (uint32_t)std::max(h, 16) };
    }
    if (ext.width == 0 || ext.height == 0) return false;
    uint32_t imgc = std::max(caps.minImageCount + 1, 3u); if (caps.maxImageCount && imgc > caps.maxImageCount) imgc = caps.maxImageCount;
    VkSwapchainKHR old = V.sc.sc;
    VkSwapchainCreateInfoKHR ci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR }; ci.surface = V.surf; ci.minImageCount = imgc; ci.imageFormat = sf.format; ci.imageColorSpace = sf.colorSpace;
    ci.imageExtent = ext; ci.imageArrayLayers = 1; ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = pre; ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    /* The game is already paced by the virtual 60 Hz vblank (sceDisplayWaitSetFrameBuf*), so a blocking FIFO present on top of it would add up (30 fps -> 20 fps).
     * Prefer MAILBOX (latest image wins, never blocks), else IMMEDIATE, else FIFO. GXM_PRESENT_MODE=fifo|mailbox|immediate overrides. */
    VkPresentModeKHR pm = VK_PRESENT_MODE_FIFO_KHR; { uint32_t pn = 0; vkGetPhysicalDeviceSurfacePresentModesKHR(V.phys, V.surf, &pn, nullptr); std::vector<VkPresentModeKHR> pms(pn); vkGetPhysicalDeviceSurfacePresentModesKHR(V.phys, V.surf, &pn, pms.data());
        const char *want = getenv("GXM_PRESENT_MODE"); bool mb = false, im = false; for (auto m : pms) { if (m == VK_PRESENT_MODE_MAILBOX_KHR) mb = true; if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) im = true; }
        if (want && !strcmp(want, "fifo")) pm = VK_PRESENT_MODE_FIFO_KHR; else if (want && !strcmp(want, "immediate") && im) pm = VK_PRESENT_MODE_IMMEDIATE_KHR; else if (mb) pm = VK_PRESENT_MODE_MAILBOX_KHR; else if (im) pm = VK_PRESENT_MODE_IMMEDIATE_KHR; }
    GXM_LOGI("present mode %d", (int)pm);
    ci.presentMode = pm; ci.clipped = VK_TRUE; ci.oldSwapchain = old;
    VkSwapchainKHR nsc = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(V.dev, &ci, nullptr, &nsc) != VK_SUCCESS) { GXM_LOGE("vkCreateSwapchainKHR failed"); return false; }
    if (old) { vkDeviceWaitIdle(V.dev); for (auto s : V.sc.render_done) vkDestroySemaphore(V.dev, s, nullptr); for (auto s : V.sc.acquire_sem) vkDestroySemaphore(V.dev, s, nullptr); V.sc.render_done.clear(); V.sc.acquire_sem.clear(); vkDestroySwapchainKHR(V.dev, old, nullptr); }
    V.sc.sc = nsc; V.sc.fmt = sf.format; V.sc.ext = ext;
    n = 0; vkGetSwapchainImagesKHR(V.dev, nsc, &n, nullptr); V.sc.imgs.resize(n); vkGetSwapchainImagesKHR(V.dev, nsc, &n, V.sc.imgs.data());
    VkSemaphoreCreateInfo semi{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    for (uint32_t i = 0; i < n; i++) { VkSemaphore s; vkCreateSemaphore(V.dev, &semi, nullptr, &s); V.sc.render_done.push_back(s); }
    for (uint32_t i = 0; i < n + 1; i++) { VkSemaphore s; vkCreateSemaphore(V.dev, &semi, nullptr, &s); V.sc.acquire_sem.push_back(s); }
    V.sc.acq_idx = 0;
    GXM_LOGI("swapchain %ux%u, %u images, format %d", ext.width, ext.height, n, (int)sf.format);
    return true;
}

extern RImg *vkd_find_present_image(const DisplayFB &fb);

void vk_present(const DisplayFB &fb) {
    if (!V.dev) return;
    RImg *src = vkd_find_present_image(fb);   /* takes g_be_mu: must happen before pres_mu (debug dumps take pres_mu while inside a scene) */
    std::lock_guard<std::mutex> pl(V.pres_mu);
    if (!src) { GXM_LOGW("present: no image for framebuffer 0x%08x", fb.base); return; }
    if (!V.sc.sc || plat_surface_generation() != V.sc.surf_gen) { if (!create_swapchain()) return; }
    for (int attempt = 0; attempt < 2; attempt++) {
        VkSemaphore acq = V.sc.acquire_sem[V.sc.acq_idx]; V.sc.acq_idx = (V.sc.acq_idx + 1) % (uint32_t)V.sc.acquire_sem.size();
        uint32_t idx = 0;
        uint64_t pa0 = rt_time_us();
        VkResult r = vkAcquireNextImageKHR(V.dev, V.sc.sc, 1000000000ull, acq, VK_NULL_HANDLE, &idx); g_prof.acq_us += rt_time_us() - pa0;
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { if (!create_swapchain()) return; continue; }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { GXM_LOGW("acquire failed %d", (int)r); return; }
        int ci = V.pres_cb_next; V.pres_cb_next = (V.pres_cb_next + 1) % 4;
        { uint64_t pw0 = rt_time_us(); if (V.pres_cb_serial[ci]) vk_wait_serial(V.pres_cb_serial[ci]); g_prof.pcbwait_us += rt_time_us() - pw0; }
        VkCommandBuffer cb = V.pres_cb[ci]; vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; vkBeginCommandBuffer(cb, &bi);
        VkImage dst = V.sc.imgs[idx];
        VkImageMemoryBarrier b[2];
        vkc_fill_image_barrier(b[0], src->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        vkc_fill_image_barrier(b[1], dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
        VkClearColorValue cc = { { 0, 0, 0, 1 } }; VkImageSubresourceRange rng{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdClearColorImage(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &rng);
        float sx = (float)V.sc.ext.width / (float)src->vw, sy = (float)V.sc.ext.height / (float)src->vh, s = std::min(sx, sy);
        int dw = (int)(src->vw * s), dh = (int)(src->vh * s), dx = ((int)V.sc.ext.width - dw) / 2, dy = ((int)V.sc.ext.height - dh) / 2;
        VkImageBlit bl{}; bl.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }; bl.dstSubresource = bl.srcSubresource;
        bl.srcOffsets[1] = { (int32_t)src->w, (int32_t)src->h, 1 }; bl.dstOffsets[0] = { dx, dy, 0 }; bl.dstOffsets[1] = { dx + dw, dy + dh, 1 };
        vkCmdBlitImage(cb, src->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
        vkc_fill_image_barrier(b[0], src->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        vkc_fill_image_barrier(b[1], dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, b);
        vkEndCommandBuffer(cb);
        SubmitRec rec; rec.present_cb = ci;
        uint64_t ser = submit_raw(&cb, 1, acq, VK_PIPELINE_STAGE_TRANSFER_BIT, V.sc.render_done[idx], rec);
        V.pres_cb_serial[ci] = ser;
        VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR }; pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &V.sc.render_done[idx]; pi.swapchainCount = 1; pi.pSwapchains = &V.sc.sc; pi.pImageIndices = &idx;
        {
            std::lock_guard<std::mutex> qk(V.queue_mu);
            uint64_t pq0 = rt_time_us(); r = vkQueuePresentKHR(V.queue, &pi); g_prof.presq_us += rt_time_us() - pq0;
        }
        V.frame++; V.epoch++;
        { extern void vk_save_pipeline_cache_if_dirty(); if (V.frame % 900 == 0) vk_save_pipeline_cache_if_dirty(); }   /* every ~15 s at 60 fps, only if new pipelines appeared */
        if (V.frame % 300 == 0) { static uint64_t t0 = rt_time_us(), last = t0, lf = 0; uint64_t now = rt_time_us(); GXM_LOGI("presented %llu frames, %.1f fps recently", (unsigned long long)V.frame, (V.frame - lf) * 1e6 / (double)(now - last));
          if (true) GXM_LOGI("profile (ms, cumulative): pipeline %llu (%llu), texture-create %llu (%llu), texture-hash %llu, sync-wait %llu, slot-wait %llu, ring-wait %llu, writeback-wait %llu; present internals: acquire %llu pcb-wait %llu queuePresent %llu; display: gpu-wait %llu queue-idle %llu present %llu vblank-wait %llu callback %llu; render-thread cpu (ms): draw %llu [idx-scan+vertex/index copy %llu, uniform copy %llu, descriptor-sets %llu, pipeline-lookup+state+record %llu] begin-scene %llu end-scene %llu; scenes %llu draws %llu splits %llu; visibility queries %llu (over-budget %llu), results %llu (zero %llu); split reasons: self-sample %llu fb-fetch-switch %llu ring/desc %llu render-area %llu (area-limited passes %llu); depth/stencil taps %llu (%llu MB), sub-rect crops %llu (%llu MB); uniform buffers re-checked %llu, changed after draw %llu", (unsigned long long)g_prof.pipe_us / 1000, (unsigned long long)g_prof.pipes.load(), (unsigned long long)g_prof.tex_us / 1000, (unsigned long long)g_prof.texs.load(), (unsigned long long)g_prof.hash_us / 1000, (unsigned long long)g_prof.sync_us / 1000, (unsigned long long)g_prof.slot_us / 1000, (unsigned long long)g_prof.ring_us / 1000, (unsigned long long)g_prof.wb_us / 1000, (unsigned long long)g_prof.acq_us / 1000, (unsigned long long)g_prof.pcbwait_us / 1000, (unsigned long long)g_prof.presq_us / 1000, (unsigned long long)g_gpuwait_us.load() / 1000, (unsigned long long)g_idle_us.load() / 1000, (unsigned long long)g_present_us.load() / 1000, (unsigned long long)g_vblank_wait_us.load() / 1000, (unsigned long long)g_cb_us.load() / 1000, (unsigned long long)g_prof.draw_us / 1000, (unsigned long long)g_prof.s_idx / 1000, (unsigned long long)g_prof.s_ubvb / 1000, (unsigned long long)g_prof.desc_us / 1000, (unsigned long long)g_prof.s_rec / 1000, (unsigned long long)g_prof.begin_us / 1000, (unsigned long long)g_prof.end_us / 1000, (unsigned long long)g_prof.scenes.load(), (unsigned long long)g_prof.draws.load(), (unsigned long long)g_prof.split.load(), (unsigned long long)g_prof.vis_q.load(), (unsigned long long)g_prof.vis_over.load(), (unsigned long long)g_prof.vis_total.load(), (unsigned long long)g_prof.vis_zero.load(), (unsigned long long)g_prof.split_self.load(), (unsigned long long)g_prof.split_fbf.load(), (unsigned long long)g_prof.split_ring.load(), (unsigned long long)g_prof.split_area.load(), (unsigned long long)g_prof.area_passes.load(), (unsigned long long)g_prof.tap_n.load(), (unsigned long long)g_prof.tap_kb.load() / 1024, (unsigned long long)g_prof.crop_n.load(), (unsigned long long)g_prof.crop_kb.load() / 1024, (unsigned long long)g_prof.ub_checked.load(), (unsigned long long)g_prof.ub_late.load()); last = now; lf = V.frame; }
        if (r == VK_ERROR_OUT_OF_DATE_KHR) create_swapchain();
        else if (r == VK_SUBOPTIMAL_KHR) {   /* only rebuild when the surface size really changed (SUBOPTIMAL is permanent when the compositor rotates for us) */
            VkSurfaceCapabilitiesKHR caps; if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.phys, V.surf, &caps) == VK_SUCCESS) {
                VkExtent2D e = caps.currentExtent; if (V.sc.pre_identity && (caps.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR))) std::swap(e.width, e.height);
                if (e.width != 0xFFFFFFFFu && (e.width != V.sc.ext.width || e.height != V.sc.ext.height)) create_swapchain(); } }
        return;
    }
}
