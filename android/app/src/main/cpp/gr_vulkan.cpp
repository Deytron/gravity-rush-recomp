#include "gr_vulkan.h"
#include "gr_log.h"
#include "triangle_spv.h"

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

constexpr int kMaxFramesInFlight = 2;

const char *kInstanceExtensions[] = {
    VK_KHR_SURFACE_EXTENSION_NAME,
    VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
};

struct PushConstants {
    float angle;
    float aspect;
    float time;
};

struct VulkanState {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t graphics_queue_family = UINT32_MAX;
    uint32_t present_queue_family = UINT32_MAX;
    VkQueue graphics_queue = VK_NULL_HANDLE;
    VkQueue present_queue = VK_NULL_HANDLE;

    ANativeWindow *window = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    int surface_generation = 0;

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat swapchain_format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR swapchain_colorspace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D swapchain_extent{0, 0};
    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    std::vector<VkImage> swapchain_images;
    std::vector<VkImageView> swapchain_views;
    std::vector<VkFramebuffer> framebuffers;

    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;

    VkCommandPool command_pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> command_buffers;

    std::vector<VkSemaphore> image_available_sems;
    std::vector<VkSemaphore> render_finished_sems;
    std::vector<VkFence> in_flight_fences;
    std::vector<VkFence> images_in_flight;

    uint32_t current_frame = 0;
    uint64_t total_frames = 0;
    bool swapchain_dirty = false;
    bool device_logged = false;
};

VulkanState g_vk;

const char *device_type_str(VkPhysicalDeviceType t) {
    switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "Integrated GPU";
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return "Discrete GPU";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return "Virtual GPU";
    case VK_PHYSICAL_DEVICE_TYPE_CPU:            return "CPU";
    default:                                     return "Other";
    }
}

const char *present_mode_str(VkPresentModeKHR m) {
    switch (m) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR:    return "IMMEDIATE";
    case VK_PRESENT_MODE_MAILBOX_KHR:      return "MAILBOX";
    case VK_PRESENT_MODE_FIFO_KHR:         return "FIFO";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
    default:                               return "OTHER";
    }
}

bool check_instance_extensions() {
    uint32_t ext_count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> exts(ext_count);
    vkEnumerateInstanceExtensionProperties(nullptr, &ext_count, exts.data());

    gr_log(GR_LOG_INFO, "Vulkan instance extensions available: %u", ext_count);
    for (const char *req : kInstanceExtensions) {
        bool found = false;
        for (const auto &e : exts) {
            if (strcmp(e.extensionName, req) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            gr_log(GR_LOG_ERROR, "Required Vulkan instance extension missing: %s", req);
            return false;
        }
    }
    return true;
}

bool pick_physical_device() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(g_vk.instance, &count, nullptr);
    if (count == 0) {
        gr_log(GR_LOG_ERROR, "No Vulkan physical devices found");
        return false;
    }

    std::vector<VkPhysicalDevice> devs(count);
    vkEnumeratePhysicalDevices(g_vk.instance, &count, devs.data());
    gr_log(GR_LOG_INFO, "Enumerated %u Vulkan physical device(s):", count);

    int best_score = -1;
    VkPhysicalDevice best_dev = VK_NULL_HANDLE;
    uint32_t best_gfx = UINT32_MAX;
    uint32_t best_pres = UINT32_MAX;

    for (uint32_t i = 0; i < count; i++) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(devs[i], &props);

        uint32_t major = VK_API_VERSION_MAJOR(props.apiVersion);
        uint32_t minor = VK_API_VERSION_MINOR(props.apiVersion);
        uint32_t patch = VK_API_VERSION_PATCH(props.apiVersion);
        gr_log(GR_LOG_INFO, "  [%u] %s (%s) vendor=0x%04x device=0x%04x api=%u.%u.%u driver=0x%08x",
               i, props.deviceName, device_type_str(props.deviceType),
               props.vendorID, props.deviceID, major, minor, patch, props.driverVersion);

        if (props.apiVersion < VK_API_VERSION_1_1) {
            gr_log(GR_LOG_WARN, "    Skipping device [%u]: Vulkan < 1.1", i);
            continue;
        }

        /* Check swapchain extension */
        uint32_t dev_ext_count = 0;
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &dev_ext_count, nullptr);
        std::vector<VkExtensionProperties> dev_exts(dev_ext_count);
        vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &dev_ext_count, dev_exts.data());
        bool has_swapchain = false;
        for (const auto &e : dev_exts) {
            if (strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
                has_swapchain = true;
                break;
            }
        }
        if (!has_swapchain) {
            gr_log(GR_LOG_WARN, "    Skipping device [%u]: missing VK_KHR_swapchain", i);
            continue;
        }

        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qf_count, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qf_count, qfs.data());

        uint32_t gfx = UINT32_MAX;
        uint32_t pres = UINT32_MAX;
        for (uint32_t q = 0; q < qf_count; q++) {
            VkBool32 present_ok = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], q, g_vk.surface, &present_ok);
            if ((qfs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present_ok) {
                gfx = q;
                pres = q;
                break;
            }
            if ((qfs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && gfx == UINT32_MAX) {
                gfx = q;
            }
            if (present_ok && pres == UINT32_MAX) {
                pres = q;
            }
        }
        if (gfx == UINT32_MAX || pres == UINT32_MAX) {
            gr_log(GR_LOG_WARN, "    Skipping device [%u]: no graphics+present queue", i);
            continue;
        }

        int score = 10;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 100;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 80;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score = 60;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) score = 20;

        if (score > best_score) {
            best_score = score;
            best_dev = devs[i];
            best_gfx = gfx;
            best_pres = pres;
        }
    }

    if (best_dev == VK_NULL_HANDLE) {
        gr_log(GR_LOG_ERROR, "No suitable Vulkan 1.1+ GPU found");
        return false;
    }

    g_vk.physical_device = best_dev;
    g_vk.graphics_queue_family = best_gfx;
    g_vk.present_queue_family = best_pres;

    if (!g_vk.device_logged) {
        VkPhysicalDeviceProperties props{};
        VkPhysicalDeviceMemoryProperties mem{};
        vkGetPhysicalDeviceProperties(best_dev, &props);
        vkGetPhysicalDeviceMemoryProperties(best_dev, &mem);
        uint64_t device_local_mb = 0;
        for (uint32_t h = 0; h < mem.memoryHeapCount; h++) {
            if (mem.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                device_local_mb += mem.memoryHeaps[h].size / (1024ULL * 1024ULL);
            }
        }
        gr_log(GR_LOG_INFO,
               "Selected Vulkan GPU: %s (%s) | Vulkan %u.%u.%u | deviceLocal=%llu MB | qf gfx=%u present=%u",
               props.deviceName, device_type_str(props.deviceType),
               VK_API_VERSION_MAJOR(props.apiVersion),
               VK_API_VERSION_MINOR(props.apiVersion),
               VK_API_VERSION_PATCH(props.apiVersion),
               (unsigned long long)device_local_mb, best_gfx, best_pres);
        g_vk.device_logged = true;
    }
    return true;
}

bool create_device() {
    float prio = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> queue_infos;
    uint32_t families[2] = {g_vk.graphics_queue_family, g_vk.present_queue_family};
    uint32_t unique_count = (families[0] == families[1]) ? 1 : 2;
    for (uint32_t i = 0; i < unique_count; i++) {
        VkDeviceQueueCreateInfo qi{};
        qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qi.queueFamilyIndex = families[i];
        qi.queueCount = 1;
        qi.pQueuePriorities = &prio;
        queue_infos.push_back(qi);
    }

    const char *dev_exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceFeatures features{};

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = static_cast<uint32_t>(queue_infos.size());
    dci.pQueueCreateInfos = queue_infos.data();
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;
    dci.pEnabledFeatures = &features;

    VkResult res = vkCreateDevice(g_vk.physical_device, &dci, nullptr, &g_vk.device);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateDevice failed: %d", (int)res);
        return false;
    }

    vkGetDeviceQueue(g_vk.device, g_vk.graphics_queue_family, 0, &g_vk.graphics_queue);
    vkGetDeviceQueue(g_vk.device, g_vk.present_queue_family, 0, &g_vk.present_queue);

    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = g_vk.graphics_queue_family;
    res = vkCreateCommandPool(g_vk.device, &pci, nullptr, &g_vk.command_pool);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateCommandPool failed: %d", (int)res);
        return false;
    }

    g_vk.image_available_sems.resize(kMaxFramesInFlight);
    g_vk.render_finished_sems.resize(kMaxFramesInFlight);
    g_vk.in_flight_fences.resize(kMaxFramesInFlight);

    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (int i = 0; i < kMaxFramesInFlight; i++) {
        if (vkCreateSemaphore(g_vk.device, &sci, nullptr, &g_vk.image_available_sems[i]) != VK_SUCCESS ||
            vkCreateSemaphore(g_vk.device, &sci, nullptr, &g_vk.render_finished_sems[i]) != VK_SUCCESS ||
            vkCreateFence(g_vk.device, &fci, nullptr, &g_vk.in_flight_fences[i]) != VK_SUCCESS) {
            gr_log(GR_LOG_ERROR, "Failed to create sync objects");
            return false;
        }
    }

    return true;
}

void destroy_swapchain_only() {
    if (g_vk.device == VK_NULL_HANDLE) return;
    vkDeviceWaitIdle(g_vk.device);

    if (!g_vk.command_buffers.empty()) {
        vkFreeCommandBuffers(g_vk.device, g_vk.command_pool,
                             static_cast<uint32_t>(g_vk.command_buffers.size()),
                             g_vk.command_buffers.data());
        g_vk.command_buffers.clear();
    }

    for (auto fb : g_vk.framebuffers) {
        if (fb != VK_NULL_HANDLE) vkDestroyFramebuffer(g_vk.device, fb, nullptr);
    }
    g_vk.framebuffers.clear();

    if (g_vk.pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.device, g_vk.pipeline, nullptr);
        g_vk.pipeline = VK_NULL_HANDLE;
    }
    if (g_vk.pipeline_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.device, g_vk.pipeline_layout, nullptr);
        g_vk.pipeline_layout = VK_NULL_HANDLE;
    }
    if (g_vk.render_pass != VK_NULL_HANDLE) {
        vkDestroyRenderPass(g_vk.device, g_vk.render_pass, nullptr);
        g_vk.render_pass = VK_NULL_HANDLE;
    }

    for (auto iv : g_vk.swapchain_views) {
        if (iv != VK_NULL_HANDLE) vkDestroyImageView(g_vk.device, iv, nullptr);
    }
    g_vk.swapchain_views.clear();
    g_vk.swapchain_images.clear();
    g_vk.images_in_flight.clear();

    if (g_vk.swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g_vk.device, g_vk.swapchain, nullptr);
        g_vk.swapchain = VK_NULL_HANDLE;
    }
}

bool create_shader_module(const uint32_t *words, size_t byte_size, VkShaderModule *out_mod) {
    VkShaderModuleCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = byte_size;
    ci.pCode = words;
    VkResult res = vkCreateShaderModule(g_vk.device, &ci, nullptr, out_mod);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateShaderModule failed: %d", (int)res);
        return false;
    }
    return true;
}

bool create_render_pass_and_pipeline() {
    VkAttachmentDescription color_att{};
    color_att.format = g_vk.swapchain_format;
    color_att.samples = VK_SAMPLE_COUNT_1_BIT;
    color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color_att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color_att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color_att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference color_ref{};
    color_ref.attachment = 0;
    color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci{};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &color_att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 1;
    rpci.pDependencies = &dep;

    if (vkCreateRenderPass(g_vk.device, &rpci, nullptr, &g_vk.render_pass) != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateRenderPass failed");
        return false;
    }

    VkShaderModule vert_mod = VK_NULL_HANDLE;
    VkShaderModule frag_mod = VK_NULL_HANDLE;
    if (!create_shader_module(kTriangleVertSpv, sizeof(kTriangleVertSpv), &vert_mod) ||
        !create_shader_module(kTriangleFragSpv, sizeof(kTriangleFragSpv), &frag_mod)) {
        if (vert_mod) vkDestroyShaderModule(g_vk.device, vert_mod, nullptr);
        if (frag_mod) vkDestroyShaderModule(g_vk.device, frag_mod, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert_mod;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag_mod;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertex_in{};
    vertex_in.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo input_asm{};
    input_asm.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    input_asm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo vp_state{};
    vp_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp_state.viewportCount = 1;
    vp_state.scissorCount = 1;

    VkDynamicState dyn_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;

    VkPipelineRasterizationStateCreateInfo rast{};
    rast.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode = VK_CULL_MODE_NONE;
    rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rast.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo msaa{};
    msaa.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blend_att{};
    blend_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_att;

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;

    if (vkCreatePipelineLayout(g_vk.device, &plci, nullptr, &g_vk.pipeline_layout) != VK_SUCCESS) {
        vkDestroyShaderModule(g_vk.device, vert_mod, nullptr);
        vkDestroyShaderModule(g_vk.device, frag_mod, nullptr);
        gr_log(GR_LOG_ERROR, "vkCreatePipelineLayout failed");
        return false;
    }

    VkGraphicsPipelineCreateInfo gpci{};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vertex_in;
    gpci.pInputAssemblyState = &input_asm;
    gpci.pViewportState = &vp_state;
    gpci.pRasterizationState = &rast;
    gpci.pMultisampleState = &msaa;
    gpci.pColorBlendState = &blend;
    gpci.pDynamicState = &dyn;
    gpci.layout = g_vk.pipeline_layout;
    gpci.renderPass = g_vk.render_pass;
    gpci.subpass = 0;

    VkResult res = vkCreateGraphicsPipelines(g_vk.device, VK_NULL_HANDLE, 1, &gpci, nullptr, &g_vk.pipeline);
    vkDestroyShaderModule(g_vk.device, vert_mod, nullptr);
    vkDestroyShaderModule(g_vk.device, frag_mod, nullptr);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateGraphicsPipelines failed: %d", (int)res);
        return false;
    }
    return true;
}

bool create_swapchain_and_resources() {
    if (g_vk.surface == VK_NULL_HANDLE || g_vk.device == VK_NULL_HANDLE || g_vk.window == nullptr) {
        return false;
    }

    VkSurfaceCapabilitiesKHR caps{};
    VkResult res = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.physical_device, g_vk.surface, &caps);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed: %d", (int)res);
        return false;
    }

    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX || extent.height == UINT32_MAX) {
        int32_t nw = ANativeWindow_getWidth(g_vk.window);
        int32_t nh = ANativeWindow_getHeight(g_vk.window);
        extent.width = std::clamp(static_cast<uint32_t>(std::max(1, nw)),
                                  caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(static_cast<uint32_t>(std::max(1, nh)),
                                   caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        return false;
    }

    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physical_device, g_vk.surface, &fmt_count, nullptr);
    if (fmt_count == 0) {
        gr_log(GR_LOG_ERROR, "No surface formats available");
        return false;
    }
    std::vector<VkSurfaceFormatKHR> fmts(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.physical_device, g_vk.surface, &fmt_count, fmts.data());

    VkSurfaceFormatKHR chosen_fmt = fmts[0];
    for (const auto &f : fmts) {
        if ((f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen_fmt = f;
            break;
        }
    }

    /* FIFO is guaranteed by Vulkan spec and locks presentation to 60fps vsync. */
    VkPresentModeKHR chosen_present = VK_PRESENT_MODE_FIFO_KHR;
    uint32_t pm_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physical_device, g_vk.surface, &pm_count, nullptr);
    std::vector<VkPresentModeKHR> pms(pm_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.physical_device, g_vk.surface, &pm_count, pms.data());

    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) {
        img_count = caps.maxImageCount;
    }

    VkSurfaceTransformFlagBitsKHR pre_transform = caps.currentTransform;
    if (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
        pre_transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    }

    VkCompositeAlphaFlagBitsKHR composite_alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    const VkCompositeAlphaFlagBitsKHR alpha_prefs[] = {
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
    };
    for (auto a : alpha_prefs) {
        if (caps.supportedCompositeAlpha & a) {
            composite_alpha = a;
            break;
        }
    }

    VkSwapchainCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = g_vk.surface;
    sci.minImageCount = img_count;
    sci.imageFormat = chosen_fmt.format;
    sci.imageColorSpace = chosen_fmt.colorSpace;
    sci.imageExtent = extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    uint32_t qf_indices[2] = {g_vk.graphics_queue_family, g_vk.present_queue_family};
    if (g_vk.graphics_queue_family != g_vk.present_queue_family) {
        sci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        sci.queueFamilyIndexCount = 2;
        sci.pQueueFamilyIndices = qf_indices;
    } else {
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    sci.preTransform = pre_transform;
    sci.compositeAlpha = composite_alpha;
    sci.presentMode = chosen_present;
    sci.clipped = VK_TRUE;

    res = vkCreateSwapchainKHR(g_vk.device, &sci, nullptr, &g_vk.swapchain);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateSwapchainKHR failed: %d", (int)res);
        return false;
    }

    g_vk.swapchain_format = chosen_fmt.format;
    g_vk.swapchain_colorspace = chosen_fmt.colorSpace;
    g_vk.swapchain_extent = extent;
    g_vk.present_mode = chosen_present;

    uint32_t actual_imgs = 0;
    vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &actual_imgs, nullptr);
    g_vk.swapchain_images.resize(actual_imgs);
    vkGetSwapchainImagesKHR(g_vk.device, g_vk.swapchain, &actual_imgs, g_vk.swapchain_images.data());
    g_vk.images_in_flight.assign(actual_imgs, VK_NULL_HANDLE);

    if (!create_render_pass_and_pipeline()) {
        destroy_swapchain_only();
        return false;
    }

    g_vk.swapchain_views.resize(actual_imgs);
    g_vk.framebuffers.resize(actual_imgs);
    for (uint32_t i = 0; i < actual_imgs; i++) {
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = g_vk.swapchain_images[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = g_vk.swapchain_format;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.baseMipLevel = 0;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.baseArrayLayer = 0;
        ivci.subresourceRange.layerCount = 1;
        if (vkCreateImageView(g_vk.device, &ivci, nullptr, &g_vk.swapchain_views[i]) != VK_SUCCESS) {
            destroy_swapchain_only();
            return false;
        }

        VkFramebufferCreateInfo fbci{};
        fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass = g_vk.render_pass;
        fbci.attachmentCount = 1;
        fbci.pAttachments = &g_vk.swapchain_views[i];
        fbci.width = g_vk.swapchain_extent.width;
        fbci.height = g_vk.swapchain_extent.height;
        fbci.layers = 1;
        if (vkCreateFramebuffer(g_vk.device, &fbci, nullptr, &g_vk.framebuffers[i]) != VK_SUCCESS) {
            destroy_swapchain_only();
            return false;
        }
    }

    g_vk.command_buffers.resize(actual_imgs);
    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = g_vk.command_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = actual_imgs;
    if (vkAllocateCommandBuffers(g_vk.device, &cbai, g_vk.command_buffers.data()) != VK_SUCCESS) {
        destroy_swapchain_only();
        return false;
    }

    g_vk.swapchain_dirty = false;
    gr_log(GR_LOG_INFO,
           "Swapchain created: %ux%u | images=%u | format=%d | present=%s (60fps vsync) | transform=0x%x | gen=%d",
           g_vk.swapchain_extent.width, g_vk.swapchain_extent.height, actual_imgs,
           (int)g_vk.swapchain_format, present_mode_str(g_vk.present_mode),
           (unsigned)caps.currentTransform, g_vk.surface_generation);
    return true;
}

bool recreate_swapchain() {
    if (g_vk.window == nullptr || g_vk.surface == VK_NULL_HANDLE) return false;
    int32_t w = ANativeWindow_getWidth(g_vk.window);
    int32_t h = ANativeWindow_getHeight(g_vk.window);
    if (w <= 0 || h <= 0) return false;

    destroy_swapchain_only();
    return create_swapchain_and_resources();
}

} // namespace

int gr_vulkan_init_instance(void) {
    if (g_vk.instance != VK_NULL_HANDLE) {
        return 0;
    }

    uint32_t api_ver = 0;
    if (vkEnumerateInstanceVersion(&api_ver) != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkEnumerateInstanceVersion failed");
        return -1;
    }
    gr_log(GR_LOG_INFO, "Vulkan loader instance version: %u.%u.%u",
           VK_API_VERSION_MAJOR(api_ver),
           VK_API_VERSION_MINOR(api_ver),
           VK_API_VERSION_PATCH(api_ver));

    if (api_ver < VK_API_VERSION_1_1) {
        gr_log(GR_LOG_ERROR, "Vulkan 1.1+ is required, loader reported %u.%u.%u",
               VK_API_VERSION_MAJOR(api_ver),
               VK_API_VERSION_MINOR(api_ver),
               VK_API_VERSION_PATCH(api_ver));
        return -1;
    }

    if (!check_instance_extensions()) {
        return -1;
    }

    VkApplicationInfo app_info{};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "Gravity Rush Port";
    app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.pEngineName = "GravityPort";
    app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app_info;
    ici.enabledExtensionCount = static_cast<uint32_t>(sizeof(kInstanceExtensions) / sizeof(kInstanceExtensions[0]));
    ici.ppEnabledExtensionNames = kInstanceExtensions;

    VkResult res = vkCreateInstance(&ici, nullptr, &g_vk.instance);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateInstance failed: %d", (int)res);
        return -1;
    }

    gr_log(GR_LOG_INFO, "VkInstance created (Vulkan 1.1+, extensions: %s, %s)",
           kInstanceExtensions[0], kInstanceExtensions[1]);
    return 0;
}

int gr_vulkan_set_window(ANativeWindow *window) {
    if (window == nullptr) {
        gr_log(GR_LOG_INFO, "Vulkan surface lost / window terminated");
        destroy_swapchain_only();
        if (g_vk.surface != VK_NULL_HANDLE && g_vk.instance != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
            g_vk.surface = VK_NULL_HANDLE;
        }
        g_vk.window = nullptr;
        return 0;
    }

    if (g_vk.instance == VK_NULL_HANDLE && gr_vulkan_init_instance() != 0) {
        return -1;
    }

    destroy_swapchain_only();
    if (g_vk.surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
        g_vk.surface = VK_NULL_HANDLE;
    }

    g_vk.window = window;

    VkAndroidSurfaceCreateInfoKHR asci{};
    asci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    asci.window = window;
    VkResult res = vkCreateAndroidSurfaceKHR(g_vk.instance, &asci, nullptr, &g_vk.surface);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkCreateAndroidSurfaceKHR failed: %d", (int)res);
        g_vk.window = nullptr;
        return -1;
    }
    g_vk.surface_generation++;

    if (g_vk.device == VK_NULL_HANDLE) {
        if (!pick_physical_device() || !create_device()) {
            vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
            g_vk.surface = VK_NULL_HANDLE;
            g_vk.window = nullptr;
            return -1;
        }
    } else {
        VkBool32 present_ok = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.physical_device, g_vk.present_queue_family,
                                             g_vk.surface, &present_ok);
        if (!present_ok) {
            gr_log(GR_LOG_WARN, "Present queue family %u lost surface support on recreate",
                   g_vk.present_queue_family);
        }
    }

    if (!create_swapchain_and_resources()) {
        return -1;
    }
    return 0;
}

void gr_vulkan_on_resize(int width, int height) {
    gr_log(GR_LOG_INFO, "Window resize/config event: %dx%d", width, height);
    g_vk.swapchain_dirty = true;
}

int gr_vulkan_is_ready(void) {
    return (g_vk.device != VK_NULL_HANDLE &&
            g_vk.swapchain != VK_NULL_HANDLE &&
            g_vk.window != nullptr) ? 1 : 0;
}

void gr_vulkan_get_extent(int *out_w, int *out_h) {
    if (out_w) *out_w = static_cast<int>(g_vk.swapchain_extent.width);
    if (out_h) *out_h = static_cast<int>(g_vk.swapchain_extent.height);
}

int gr_vulkan_surface_generation(void) {
    return g_vk.surface_generation;
}

int gr_vulkan_render_frame(float time_sec, uint64_t *out_frame_count) {
    if (!gr_vulkan_is_ready()) {
        return 0;
    }

    if (g_vk.swapchain_dirty) {
        if (!recreate_swapchain()) {
            return 0;
        }
    }

    VkFence fence = g_vk.in_flight_fences[g_vk.current_frame];
    vkWaitForFences(g_vk.device, 1, &fence, VK_TRUE, UINT64_MAX);

    uint32_t img_idx = 0;
    VkResult res = vkAcquireNextImageKHR(
        g_vk.device, g_vk.swapchain, UINT64_MAX,
        g_vk.image_available_sems[g_vk.current_frame], VK_NULL_HANDLE, &img_idx);

    if (res == VK_ERROR_OUT_OF_DATE_KHR) {
        gr_log(GR_LOG_INFO, "Swapchain out of date on acquire; recreating");
        recreate_swapchain();
        return 0;
    } else if (res == VK_ERROR_SURFACE_LOST_KHR) {
        gr_log(GR_LOG_WARN, "Surface lost on acquire; releasing swapchain");
        gr_vulkan_set_window(nullptr);
        return 0;
    } else if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
        gr_log(GR_LOG_ERROR, "vkAcquireNextImageKHR failed: %d", (int)res);
        return -1;
    }

    if (g_vk.images_in_flight[img_idx] != VK_NULL_HANDLE) {
        vkWaitForFences(g_vk.device, 1, &g_vk.images_in_flight[img_idx], VK_TRUE, UINT64_MAX);
    }
    g_vk.images_in_flight[img_idx] = fence;

    vkResetFences(g_vk.device, 1, &fence);

    VkCommandBuffer cmd = g_vk.command_buffers[img_idx];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo cbi{};
    cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &cbi);

    /* Smooth Gravity Rush palette background cycle */
    float r = 0.07f + 0.05f * std::sinf(time_sec * 0.9f);
    float g = 0.11f + 0.08f * std::sinf(time_sec * 0.9f + 2.094f);
    float b = 0.22f + 0.12f * std::sinf(time_sec * 0.9f + 4.188f);

    VkClearValue clear_val{};
    clear_val.color = {{r, g, b, 1.0f}};

    VkRenderPassBeginInfo rpbi{};
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = g_vk.render_pass;
    rpbi.framebuffer = g_vk.framebuffers[img_idx];
    rpbi.renderArea.offset = {0, 0};
    rpbi.renderArea.extent = g_vk.swapchain_extent;
    rpbi.clearValueCount = 1;
    rpbi.pClearValues = &clear_val;

    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipeline);

    VkViewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(g_vk.swapchain_extent.width);
    vp.height = static_cast<float>(g_vk.swapchain_extent.height);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D scissor{{0, 0}, g_vk.swapchain_extent};
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    PushConstants pc{};
    pc.angle = time_sec * 1.15f;
    pc.aspect = static_cast<float>(g_vk.swapchain_extent.width) /
                static_cast<float>(std::max(1u, g_vk.swapchain_extent.height));
    pc.time = time_sec;
    vkCmdPushConstants(cmd, g_vk.pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);

    vkCmdDraw(cmd, 3, 1, 0, 0);

    vkCmdEndRenderPass(cmd);
    vkEndCommandBuffer(cmd);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &g_vk.image_available_sems[g_vk.current_frame];
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &g_vk.render_finished_sems[g_vk.current_frame];

    res = vkQueueSubmit(g_vk.graphics_queue, 1, &si, fence);
    if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkQueueSubmit failed: %d", (int)res);
        return -1;
    }

    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &g_vk.render_finished_sems[g_vk.current_frame];
    pi.swapchainCount = 1;
    pi.pSwapchains = &g_vk.swapchain;
    pi.pImageIndices = &img_idx;

    res = vkQueuePresentKHR(g_vk.present_queue, &pi);
    if (res == VK_ERROR_OUT_OF_DATE_KHR) {
        gr_log(GR_LOG_INFO, "Swapchain out of date on present; recreating");
        recreate_swapchain();
    } else if (res == VK_ERROR_SURFACE_LOST_KHR) {
        gr_log(GR_LOG_WARN, "Surface lost on present; releasing swapchain");
        gr_vulkan_set_window(nullptr);
        return 0;
    } else if (res == VK_SUBOPTIMAL_KHR) {
        /* On Android when preTransform=IDENTITY on a rotated display, SurfaceFlinger
         * returns VK_SUBOPTIMAL_KHR every frame as an advisory hint. Actual resizes
         * trigger APP_CMD_WINDOW_RESIZED or VK_ERROR_OUT_OF_DATE_KHR. */
        static bool s_logged_suboptimal = false;
        if (!s_logged_suboptimal) {
            gr_log(GR_LOG_INFO, "Swapchain present returned VK_SUBOPTIMAL_KHR (advisory preTransform hint; keeping swapchain)");
            s_logged_suboptimal = true;
        }
    } else if (res != VK_SUCCESS) {
        gr_log(GR_LOG_ERROR, "vkQueuePresentKHR failed: %d", (int)res);
        return -1;
    }

    g_vk.current_frame = (g_vk.current_frame + 1) % kMaxFramesInFlight;
    g_vk.total_frames++;
    if (out_frame_count) {
        *out_frame_count = g_vk.total_frames;
    }
    return 0;
}

void gr_vulkan_shutdown(void) {
    if (g_vk.device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g_vk.device);
    }

    destroy_swapchain_only();

    if (g_vk.device != VK_NULL_HANDLE) {
        for (auto s : g_vk.image_available_sems) {
            if (s != VK_NULL_HANDLE) vkDestroySemaphore(g_vk.device, s, nullptr);
        }
        for (auto s : g_vk.render_finished_sems) {
            if (s != VK_NULL_HANDLE) vkDestroySemaphore(g_vk.device, s, nullptr);
        }
        for (auto f : g_vk.in_flight_fences) {
            if (f != VK_NULL_HANDLE) vkDestroyFence(g_vk.device, f, nullptr);
        }
        g_vk.image_available_sems.clear();
        g_vk.render_finished_sems.clear();
        g_vk.in_flight_fences.clear();

        if (g_vk.command_pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(g_vk.device, g_vk.command_pool, nullptr);
            g_vk.command_pool = VK_NULL_HANDLE;
        }
        vkDestroyDevice(g_vk.device, nullptr);
        g_vk.device = VK_NULL_HANDLE;
    }

    if (g_vk.surface != VK_NULL_HANDLE && g_vk.instance != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, nullptr);
        g_vk.surface = VK_NULL_HANDLE;
    }

    if (g_vk.instance != VK_NULL_HANDLE) {
        vkDestroyInstance(g_vk.instance, nullptr);
        g_vk.instance = VK_NULL_HANDLE;
    }

    g_vk.physical_device = VK_NULL_HANDLE;
    g_vk.window = nullptr;
    gr_log(GR_LOG_INFO, "Vulkan shut down cleanly");
}

const char *const *gr_vulkan_instance_extensions(uint32_t *count) {
    if (count) {
        *count = static_cast<uint32_t>(sizeof(kInstanceExtensions) / sizeof(kInstanceExtensions[0]));
    }
    return kInstanceExtensions;
}

int gr_vulkan_create_surface_for_instance(void *instance, uint64_t *out_surface) {
    if (!instance || !out_surface || !g_vk.window) return -1;
    VkAndroidSurfaceCreateInfoKHR asci{};
    asci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    asci.window = g_vk.window;
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    if (vkCreateAndroidSurfaceKHR(reinterpret_cast<VkInstance>(instance), &asci, nullptr, &surf) != VK_SUCCESS) {
        return -1;
    }
    *out_surface = reinterpret_cast<uint64_t>(surf);
    return 0;
}

void *gr_vulkan_get_instance_proc_addr(void) {
    return reinterpret_cast<void *>(&vkGetInstanceProcAddr);
}
