#include <jni.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#include <signal.h>
#include <setjmp.h>
#include <unistd.h>
#include <fcntl.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cerrno>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>
#include "triangle_vert.h"
#include "triangle_frag.h"
#include "texture_vert.h"
#include "texture_frag.h"

namespace {
sigjmp_buf jump_buffer;
volatile sig_atomic_t signal_seen = 0;
void on_test_signal(int sig) { signal_seen = sig; siglongjmp(jump_buffer, 1); }

std::string read_text(const char* path) {
    std::ifstream f(path);
    if (!f) return "unavailable";
    std::ostringstream out; out << f.rdbuf();
    std::string s = out.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

bool has_extension(const std::vector<VkExtensionProperties>& xs, const char* wanted) {
    return std::any_of(xs.begin(), xs.end(), [wanted](const auto& x) { return std::strcmp(x.extensionName, wanted) == 0; });
}

std::string vulkan_triangle() {
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = "OneiPadOS diagnostics"; ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
    VkInstance instance = VK_NULL_HANDLE;
    VkResult r = vkCreateInstance(&ici, nullptr, &instance);
    if (r != VK_SUCCESS) return "Vulkan triangle: FAIL vkCreateInstance=" + std::to_string(r);
    uint32_t count = 0;
    r = vkEnumeratePhysicalDevices(instance, &count, nullptr);
    if (r != VK_SUCCESS || count == 0) { vkDestroyInstance(instance, nullptr); return "Vulkan triangle: FAIL no physical device"; }
    std::vector<VkPhysicalDevice> phys(count);
    r = vkEnumeratePhysicalDevices(instance, &count, phys.data());
    if (r != VK_SUCCESS) { vkDestroyInstance(instance, nullptr); return "Vulkan triangle: FAIL vkEnumeratePhysicalDevices=" + std::to_string(r); }
    VkPhysicalDevice chosen = phys[0]; VkPhysicalDeviceProperties props{}; vkGetPhysicalDeviceProperties(chosen, &props);
    uint32_t ext_count = 0; vkEnumerateDeviceExtensionProperties(chosen, nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> dev_ext(ext_count); vkEnumerateDeviceExtensionProperties(chosen, nullptr, &ext_count, dev_ext.data());
    std::ostringstream device_report; device_report << "Vulkan device=" << props.deviceName << " api=" << VK_VERSION_MAJOR(props.apiVersion) << "." << VK_VERSION_MINOR(props.apiVersion)
      << " vendor=0x" << std::hex << props.vendorID << " device=0x" << props.deviceID << std::dec
      << " external_memory_fd=" << has_extension(dev_ext, "VK_KHR_external_memory_fd")
      << " external_memory_dma_buf=" << has_extension(dev_ext, "VK_EXT_external_memory_dma_buf")
      << " android_hardware_buffer=" << has_extension(dev_ext, "VK_ANDROID_external_memory_android_hardware_buffer")
      << " external_semaphore_fd=" << has_extension(dev_ext, "VK_KHR_external_semaphore_fd")
      << " sync_fd=" << has_extension(dev_ext, "VK_KHR_external_semaphore_fd") << " extensions=";
    for (const auto& x : dev_ext) device_report << x.extensionName << ",";
    if (has_extension(dev_ext, "VK_ANDROID_external_memory_android_hardware_buffer")) {
        VkPhysicalDeviceExternalImageFormatInfo external_info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO};
        external_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
        VkPhysicalDeviceImageFormatInfo2 image_info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        image_info.pNext = &external_info; image_info.format = VK_FORMAT_R8G8B8A8_UNORM; image_info.type = VK_IMAGE_TYPE_2D;
        image_info.tiling = VK_IMAGE_TILING_OPTIMAL; image_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        VkExternalImageFormatProperties external_props{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
        VkImageFormatProperties2 image_props{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2}; image_props.pNext = &external_props;
        VkResult query = vkGetPhysicalDeviceImageFormatProperties2(chosen, &image_info, &image_props);
        device_report << " AHB_sampled_image_query=" << (query == VK_SUCCESS ? "PASS" : "FAIL:" + std::to_string(query));
    } else device_report << " AHB_sampled_image_query=extension-missing";
    if (has_extension(dev_ext, "VK_KHR_external_semaphore_fd")) {
        VkPhysicalDeviceExternalSemaphoreInfo sem_info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
        sem_info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        VkExternalSemaphoreProperties sem_props{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        vkGetPhysicalDeviceExternalSemaphoreProperties(chosen, &sem_info, &sem_props);
        device_report << " sync_fd_import=" << ((sem_props.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT) ? "yes" : "no")
                      << " sync_fd_export=" << ((sem_props.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT) ? "yes" : "no");
    } else device_report << " sync_fd_import_export=extension-missing";
    uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(chosen, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qprops(qn); vkGetPhysicalDeviceQueueFamilyProperties(chosen, &qn, qprops.data());
    uint32_t family = qn;
    for (uint32_t i = 0; i < qn; ++i) if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { family = i; break; }
    if (family == qn) { vkDestroyInstance(instance, nullptr); return device_report.str() + "\nVulkan triangle: FAIL no graphics queue"; }
    float priority = 1.0f; VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = family; qci.queueCount = 1; qci.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    VkDevice device = VK_NULL_HANDLE; r = vkCreateDevice(chosen, &dci, nullptr, &device);
    if (r != VK_SUCCESS) { vkDestroyInstance(instance, nullptr); return device_report.str() + "\nVulkan triangle: FAIL vkCreateDevice=" + std::to_string(r); }
    bool device_created = true;
    VkQueue queue; vkGetDeviceQueue(device, family, 0, &queue);
    VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(chosen, &mp);
    auto memory_type = [&](uint32_t bits, VkMemoryPropertyFlags flags) -> uint32_t {
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) return i;
        return UINT32_MAX;
    };
    constexpr uint32_t W = 128, H = 128;
    VkImage image = VK_NULL_HANDLE; VkDeviceMemory image_mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE;
    VkImage texture = VK_NULL_HANDLE; VkDeviceMemory texture_mem = VK_NULL_HANDLE; VkImageView texture_view = VK_NULL_HANDLE;
    VkSampler texture_sampler = VK_NULL_HANDLE; VkDescriptorSetLayout texture_set_layout = VK_NULL_HANDLE;
    VkDescriptorPool texture_pool = VK_NULL_HANDLE; VkDescriptorSet texture_set = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE; VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE; VkPipelineLayout texture_layout = VK_NULL_HANDLE; VkPipeline texture_pipeline = VK_NULL_HANDLE;
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE, texture_vs = VK_NULL_HANDLE, texture_fs = VK_NULL_HANDLE;
    VkBuffer readback = VK_NULL_HANDLE; VkDeviceMemory readback_mem = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE;
    auto cleanup = [&]() {
        if (device_created) vkDeviceWaitIdle(device);
        if (fence) vkDestroyFence(device, fence, nullptr); if (pool) vkDestroyCommandPool(device, pool, nullptr);
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr); if (texture_pipeline) vkDestroyPipeline(device, texture_pipeline, nullptr);
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr); if (texture_layout) vkDestroyPipelineLayout(device, texture_layout, nullptr);
        if (vs) vkDestroyShaderModule(device, vs, nullptr); if (fs) vkDestroyShaderModule(device, fs, nullptr);
        if (texture_vs) vkDestroyShaderModule(device, texture_vs, nullptr); if (texture_fs) vkDestroyShaderModule(device, texture_fs, nullptr);
        if (texture_pool) vkDestroyDescriptorPool(device, texture_pool, nullptr);
        if (texture_set_layout) vkDestroyDescriptorSetLayout(device, texture_set_layout, nullptr);
        if (texture_sampler) vkDestroySampler(device, texture_sampler, nullptr);
        if (texture_view) vkDestroyImageView(device, texture_view, nullptr); if (texture) vkDestroyImage(device, texture, nullptr);
        if (fb) vkDestroyFramebuffer(device, fb, nullptr); if (pass) vkDestroyRenderPass(device, pass, nullptr);
        if (texture_mem) vkFreeMemory(device, texture_mem, nullptr);
        if (view) vkDestroyImageView(device, view, nullptr); if (image) vkDestroyImage(device, image, nullptr);
        if (image_mem) vkFreeMemory(device, image_mem, nullptr); if (readback) vkDestroyBuffer(device, readback, nullptr);
        if (readback_mem) vkFreeMemory(device, readback_mem, nullptr);
        if (device_created) vkDestroyDevice(device, nullptr);
        vkDestroyInstance(instance, nullptr);
    };
    auto fail = [&](const char* where, VkResult err) { std::string out = std::string("Vulkan triangle: FAIL ") + where + "=" + std::to_string(err); cleanup(); return out; };

    VkImageCreateInfo im{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; im.imageType = VK_IMAGE_TYPE_2D; im.format = VK_FORMAT_R8G8B8A8_UNORM;
    im.extent = {W,H,1}; im.mipLevels = 1; im.arrayLayers = 1; im.samples = VK_SAMPLE_COUNT_1_BIT; im.tiling = VK_IMAGE_TILING_OPTIMAL;
    im.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT; im.sharingMode = VK_SHARING_MODE_EXCLUSIVE; im.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if ((r = vkCreateImage(device, &im, nullptr, &image)) != VK_SUCCESS) return fail("vkCreateImage", r);
    VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device, image, &req); uint32_t mt = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) mt = memory_type(req.memoryTypeBits, 0);
    if (mt == UINT32_MAX) return fail("image memory type", VK_ERROR_FEATURE_NOT_PRESENT);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = req.size; mai.memoryTypeIndex = mt;
    if ((r = vkAllocateMemory(device, &mai, nullptr, &image_mem)) != VK_SUCCESS) return fail("vkAllocateMemory(image)", r);
    if ((r = vkBindImageMemory(device, image, image_mem, 0)) != VK_SUCCESS) return fail("vkBindImageMemory", r);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}; if ((r = vkCreateImageView(device, &vi, nullptr, &view)) != VK_SUCCESS) return fail("vkCreateImageView", r);
    // Allocate a real Vulkan texture in host-visible linear tiling, populate it from CPU memory, then sample it in
    // the second half of the render target. This deliberately measures image sampling rather than a Canvas bitmap.
    VkFormatProperties texture_format{}; vkGetPhysicalDeviceFormatProperties(chosen, VK_FORMAT_R8G8B8A8_UNORM, &texture_format);
    const bool linear_texture = (texture_format.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    const bool optimal_texture = (texture_format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    if (!optimal_texture) return fail("RGBA texture sampling unsupported", VK_ERROR_FORMAT_NOT_SUPPORTED);
    if (!linear_texture) return fail("linear RGBA texture upload unsupported (staging path not implemented)", VK_ERROR_FORMAT_NOT_SUPPORTED);
    VkImageCreateInfo ti{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ti.imageType = VK_IMAGE_TYPE_2D; ti.format = VK_FORMAT_R8G8B8A8_UNORM;
    ti.extent = {64,64,1}; ti.mipLevels = 1; ti.arrayLayers = 1; ti.samples = VK_SAMPLE_COUNT_1_BIT; ti.tiling = VK_IMAGE_TILING_LINEAR;
    ti.usage = VK_IMAGE_USAGE_SAMPLED_BIT; ti.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ti.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    if ((r = vkCreateImage(device, &ti, nullptr, &texture)) != VK_SUCCESS) return fail("vkCreateImage(texture)", r);
    VkMemoryRequirements texture_req{}; vkGetImageMemoryRequirements(device, texture, &texture_req);
    uint32_t texture_mt = memory_type(texture_req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (texture_mt == UINT32_MAX) return fail("host-visible coherent texture memory type", VK_ERROR_FEATURE_NOT_PRESENT);
    VkMemoryAllocateInfo texture_mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; texture_mai.allocationSize = texture_req.size; texture_mai.memoryTypeIndex = texture_mt;
    if ((r = vkAllocateMemory(device, &texture_mai, nullptr, &texture_mem)) != VK_SUCCESS) return fail("vkAllocateMemory(texture)", r);
    if ((r = vkBindImageMemory(device, texture, texture_mem, 0)) != VK_SUCCESS) return fail("vkBindImageMemory(texture)", r);
    VkImageSubresource texture_sub{VK_IMAGE_ASPECT_COLOR_BIT,0,0}; VkSubresourceLayout texture_layout_info{};
    vkGetImageSubresourceLayout(device, texture, &texture_sub, &texture_layout_info);
    void* texture_pixels = nullptr;
    if ((r = vkMapMemory(device, texture_mem, 0, VK_WHOLE_SIZE, 0, &texture_pixels)) != VK_SUCCESS) return fail("vkMapMemory(texture)", r);
    auto* tex = static_cast<uint8_t*>(texture_pixels) + texture_layout_info.offset;
    for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 64; ++x) {
        uint8_t* px = tex + y * texture_layout_info.rowPitch + x * 4;
        const bool check = ((x / 8) + (y / 8)) % 2 == 0;
        px[0] = check ? 240 : 20; px[1] = check ? 80 : 220; px[2] = check ? 32 : 230; px[3] = 255;
    }
    vkUnmapMemory(device, texture_mem);
    VkImageViewCreateInfo tvi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; tvi.image = texture; tvi.viewType = VK_IMAGE_VIEW_TYPE_2D; tvi.format = VK_FORMAT_R8G8B8A8_UNORM;
    tvi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}; if ((r = vkCreateImageView(device, &tvi, nullptr, &texture_view)) != VK_SUCCESS) return fail("vkCreateImageView(texture)", r);
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; sci.magFilter = VK_FILTER_NEAREST; sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; sci.maxLod = 0;
    if ((r = vkCreateSampler(device, &sci, nullptr, &texture_sampler)) != VK_SUCCESS) return fail("vkCreateSampler", r);
    VkDescriptorSetLayoutBinding tex_binding{}; tex_binding.binding = 0; tex_binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    tex_binding.descriptorCount = 1; tex_binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dsli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; dsli.bindingCount = 1; dsli.pBindings = &tex_binding;
    if ((r = vkCreateDescriptorSetLayout(device, &dsli, nullptr, &texture_set_layout)) != VK_SUCCESS) return fail("vkCreateDescriptorSetLayout", r);
    VkDescriptorPoolSize dps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1}; VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = 1; dpci.poolSizeCount = 1; dpci.pPoolSizes = &dps;
    if ((r = vkCreateDescriptorPool(device, &dpci, nullptr, &texture_pool)) != VK_SUCCESS) return fail("vkCreateDescriptorPool", r);
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dsai.descriptorPool = texture_pool; dsai.descriptorSetCount = 1; dsai.pSetLayouts = &texture_set_layout;
    if ((r = vkAllocateDescriptorSets(device, &dsai, &texture_set)) != VK_SUCCESS) return fail("vkAllocateDescriptorSets", r);
    VkDescriptorImageInfo dii{texture_sampler,texture_view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}; VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = texture_set; write.dstBinding = 0; write.descriptorCount = 1; write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; write.pImageInfo = &dii;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    VkAttachmentDescription ad{}; ad.format = VK_FORMAT_R8G8B8A8_UNORM; ad.samples = VK_SAMPLE_COUNT_1_BIT; ad.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ad.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ad.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ad.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; ad.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; ad.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ar{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}; VkSubpassDescription sub{}; sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sub.colorAttachmentCount = 1; sub.pColorAttachments = &ar;
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL; deps[0].dstSubpass = 0; deps[0].srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT; deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0; deps[1].dstSubpass = VK_SUBPASS_EXTERNAL; deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT; deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; deps[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo pri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; pri.attachmentCount = 1; pri.pAttachments = &ad; pri.subpassCount = 1; pri.pSubpasses = &sub; pri.dependencyCount = 2; pri.pDependencies = deps;
    if ((r = vkCreateRenderPass(device, &pri, nullptr, &pass)) != VK_SUCCESS) return fail("vkCreateRenderPass", r);
    VkFramebufferCreateInfo fbi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fbi.renderPass = pass; fbi.attachmentCount = 1; fbi.pAttachments = &view; fbi.width = W; fbi.height = H; fbi.layers = 1;
    if ((r = vkCreateFramebuffer(device, &fbi, nullptr, &fb)) != VK_SUCCESS) return fail("vkCreateFramebuffer", r);
    VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; sm.codeSize = sizeof(triangle_vert_spv); sm.pCode = triangle_vert_spv;
    if ((r = vkCreateShaderModule(device, &sm, nullptr, &vs)) != VK_SUCCESS) return fail("vertex shader", r);
    sm.codeSize = sizeof(triangle_frag_spv); sm.pCode = triangle_frag_spv;
    if ((r = vkCreateShaderModule(device, &sm, nullptr, &fs)) != VK_SUCCESS) return fail("fragment shader", r);
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = vs; stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = fs; stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vis{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ias{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ias.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp{0,0,float(W),float(H),0,1}; VkRect2D sc{{0,0},{W,H}}; VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vps.viewportCount = 1; vps.pViewports = &vp; vps.scissorCount = 1; vps.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{}; cba.colorWriteMask = 0xf; VkPipelineColorBlendStateCreateInfo cbs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cbs.attachmentCount = 1; cbs.pAttachments = &cba;
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; if ((r = vkCreatePipelineLayout(device, &pli, nullptr, &layout)) != VK_SUCCESS) return fail("vkCreatePipelineLayout", r);
    VkGraphicsPipelineCreateInfo gpi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; gpi.stageCount = 2; gpi.pStages = stages; gpi.pVertexInputState = &vis; gpi.pInputAssemblyState = &ias; gpi.pViewportState = &vps; gpi.pRasterizationState = &rs; gpi.pMultisampleState = &ms; gpi.pColorBlendState = &cbs; gpi.layout = layout; gpi.renderPass = pass; gpi.subpass = 0;
    if ((r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gpi, nullptr, &pipeline)) != VK_SUCCESS) return fail("vkCreateGraphicsPipelines", r);
    VkShaderModuleCreateInfo tsm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; tsm.codeSize = sizeof(texture_vert_spv); tsm.pCode = texture_vert_spv;
    if ((r = vkCreateShaderModule(device, &tsm, nullptr, &texture_vs)) != VK_SUCCESS) return fail("texture vertex shader", r);
    tsm.codeSize = sizeof(texture_frag_spv); tsm.pCode = texture_frag_spv;
    if ((r = vkCreateShaderModule(device, &tsm, nullptr, &texture_fs)) != VK_SUCCESS) return fail("texture fragment shader", r);
    VkPipelineLayoutCreateInfo tpli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; tpli.setLayoutCount = 1; tpli.pSetLayouts = &texture_set_layout;
    if ((r = vkCreatePipelineLayout(device, &tpli, nullptr, &texture_layout)) != VK_SUCCESS) return fail("vkCreatePipelineLayout(texture)", r);
    VkPipelineShaderStageCreateInfo texture_stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    texture_stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; texture_stages[0].module = texture_vs; texture_stages[0].pName = "main";
    texture_stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; texture_stages[1].module = texture_fs; texture_stages[1].pName = "main";
    VkGraphicsPipelineCreateInfo tgpi = gpi; tgpi.pStages = texture_stages; tgpi.layout = texture_layout;
    if ((r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &tgpi, nullptr, &texture_pipeline)) != VK_SUCCESS) return fail("vkCreateGraphicsPipelines(texture)", r);
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = W*H*4*2; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if ((r = vkCreateBuffer(device, &bi, nullptr, &readback)) != VK_SUCCESS) return fail("vkCreateBuffer", r);
    vkGetBufferMemoryRequirements(device, readback, &req); mt = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt == UINT32_MAX) return fail("host-visible memory type", VK_ERROR_FEATURE_NOT_PRESENT);
    mai.allocationSize = req.size; mai.memoryTypeIndex = mt; if ((r = vkAllocateMemory(device, &mai, nullptr, &readback_mem)) != VK_SUCCESS) return fail("vkAllocateMemory(buffer)", r);
    if ((r = vkBindBufferMemory(device, readback, readback_mem, 0)) != VK_SUCCESS) return fail("vkBindBufferMemory", r);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = family;
    if ((r = vkCreateCommandPool(device, &pci, nullptr, &pool)) != VK_SUCCESS) return fail("vkCreateCommandPool", r);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cai.commandPool = pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    VkCommandBuffer cmd; if ((r = vkAllocateCommandBuffers(device, &cai, &cmd)) != VK_SUCCESS) return fail("vkAllocateCommandBuffers", r);
    VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if ((r = vkBeginCommandBuffer(cmd, &cbi)) != VK_SUCCESS) return fail("vkBeginCommandBuffer", r);
    VkImageMemoryBarrier texture_ready{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; texture_ready.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    texture_ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; texture_ready.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED; texture_ready.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    texture_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; texture_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; texture_ready.image = texture;
    texture_ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &texture_ready);
    VkClearValue clear{}; VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; rbi.renderPass = pass; rbi.framebuffer = fb; rbi.renderArea = sc; rbi.clearValueCount = 1; rbi.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline); vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, texture_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, texture_layout, 0, 1, &texture_set, 0, nullptr); vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; copy.imageExtent = {W,H,1}; vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    if ((r = vkEndCommandBuffer(cmd)) != VK_SUCCESS) return fail("vkEndCommandBuffer", r);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if ((r = vkCreateFence(device, &fci, nullptr, &fence)) != VK_SUCCESS) return fail("vkCreateFence", r);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd; if ((r = vkQueueSubmit(queue, 1, &si, fence)) != VK_SUCCESS) return fail("vkQueueSubmit", r);
    if ((r = vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ULL)) != VK_SUCCESS) return fail("vkWaitForFences", r);
    void* pixels = nullptr; if ((r = vkMapMemory(device, readback_mem, 0, W*H*4*2, 0, &pixels)) != VK_SUCCESS) return fail("vkMapMemory", r);
    size_t lit = 0, texture_lit = 0; std::unordered_set<uint32_t> texture_colors; auto* p = static_cast<uint8_t*>(pixels);
    for (size_t i = 0; i < W*H; ++i) if (p[i*4] || p[i*4+1] || p[i*4+2]) ++lit;
    for (uint32_t y = 0; y < H; ++y) for (uint32_t x = W/2; x < W; ++x) {
        const size_t i = size_t(y)*W+x; const uint8_t* q = p + i*4;
        if (q[0] || q[1] || q[2]) { ++texture_lit; uint32_t rgba = uint32_t(q[0]) | (uint32_t(q[1])<<8) | (uint32_t(q[2])<<16) | (uint32_t(q[3])<<24); texture_colors.insert(rgba); }
    }
    vkUnmapMemory(device, readback_mem); cleanup();
    if (lit < 1000) return device_report.str() + "\nVulkan triangle: FAIL rendered pixels=" + std::to_string(lit);
    if (texture_lit < 500 || texture_colors.size() < 2) return device_report.str() + "\nVulkan texture render: FAIL sampled_pixels=" + std::to_string(texture_lit) + " distinct_colors=" + std::to_string(texture_colors.size());
    return device_report.str() + "\nVulkan triangle: PASS pixels=" + std::to_string(lit) + " (offscreen RGBA readback verified)"
        + "\nVulkan texture render: PASS sampled_pixels=" + std::to_string(texture_lit) + " distinct_colors=" + std::to_string(texture_colors.size()) + " (64x64 checker texture sampled by a fragment shader)";
}
} // namespace

extern "C" JNIEXPORT jstring JNICALL Java_org_oneipados_diagnostics_NativeDiag_collect(JNIEnv* env, jclass) {
    std::ostringstream o;
    struct utsname u{}; uname(&u); long page = sysconf(_SC_PAGESIZE);
    o << "OneiPadOS SM-X110 device report\n";
    char prop[PROP_VALUE_MAX]{}; __system_property_get("ro.product.model", prop); o << "ro.product.model=" << prop << "\n";
    __system_property_get("ro.product.device", prop); o << "ro.product.device=" << prop << "\n";
    __system_property_get("ro.board.platform", prop); o << "ro.board.platform=" << prop << "\n";
    __system_property_get("ro.soc.model", prop); o << "ro.soc.model=" << prop << "\n";
    __system_property_get("ro.product.cpu.abi", prop); o << "ro.product.cpu.abi=" << prop << "\n";
    o << "kernel=" << u.release << " arch=" << u.machine << " page_size=" << page << "\n";
    unsigned long hwcap = getauxval(AT_HWCAP); o << "HWCAP=0x" << std::hex << hwcap;
#if defined(AT_HWCAP2)
    unsigned long hwcap2 = getauxval(AT_HWCAP2); o << " HWCAP2=0x" << hwcap2;
#endif
    o << std::dec << " PACA=" << ((hwcap & (1UL<<30)) ? "yes" : "no") << " online_cpus=" << sysconf(_SC_NPROCESSORS_ONLN) << "\n";
    {
        std::istringstream cpuinfo(read_text("/proc/cpuinfo")); std::string line; unsigned shown = 0;
        while (std::getline(cpuinfo,line) && shown < 24) {
            if (line.rfind("processor",0)==0 || line.rfind("Features",0)==0 || line.rfind("CPU implementer",0)==0 || line.rfind("CPU part",0)==0) { o << "cpuinfo " << line << "\n"; ++shown; }
        }
    }
#if defined(__aarch64__)
    register uint64_t x17 asm("x17") = 0x1234567000ULL; register uint64_t x16 asm("x16") = 0x1234ULL;
    asm volatile("hint #8" : "+r"(x17) : "r"(x16)); o << "PAC instruction hint #8=" << (x17 != 0x1234567000ULL ? "changed pointer (hardware PAC active)" : "no visible change") << "\n";
#else
    o << "PAC instruction=not AArch64\n";
#endif
    int high = 0;
    for (int bits : {52,48,47,42,39,36}) { uintptr_t at = (uintptr_t(1) << bits) - uintptr_t(0x10000); void* m = mmap((void*)at, (size_t)page, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE, -1, 0); if (m == (void*)at) { high=bits; munmap(m,(size_t)page); break; } }
    o << "user_va_probe_bits_at_least=" << high << " (fixed-noreplace samples; see report as a lower-bound probe)\n";
    void* exec = mmap(nullptr, (size_t)page, PROT_READ|PROT_WRITE|PROT_EXEC, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    o << "anonymous_RWX_mapping=" << (exec == MAP_FAILED ? "FAIL errno=" + std::to_string(errno) : "PASS");
    if (exec != MAP_FAILED) {
#if defined(__aarch64__)
        const uint32_t ret = 0xd65f03c0; std::memcpy(exec,&ret,sizeof(ret)); __builtin___clear_cache((char*)exec,(char*)exec+4);
        o << " arm64_return=" << (reinterpret_cast<int(*)()>(exec)() == 0 ? "PASS" : "FAIL");
#endif
        munmap(exec,(size_t)page);
    }
    o << "\n";
    struct sigaction sa{}, old_ill{}; sa.sa_handler=on_test_signal; sigemptyset(&sa.sa_mask); sigaction(SIGILL,&sa,&old_ill); signal_seen=0;
    if (sigsetjmp(jump_buffer,1)==0) {
#if defined(__aarch64__)
        asm volatile(".inst 0x00000000");
#else
        raise(SIGILL);
#endif
        o << "SIGILL exception recovery=did not trap\n";
    } else o << "SIGILL exception recovery=PASS signal=" << signal_seen << "\n";
    sigaction(SIGILL,&old_ill,nullptr);
    struct sigaction sa_segv{}, old_segv{}; sa_segv.sa_handler=on_test_signal; sigemptyset(&sa_segv.sa_mask); sigaction(SIGSEGV,&sa_segv,&old_segv); signal_seen=0;
    void* guard=mmap(nullptr,(size_t)page,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if (guard != MAP_FAILED && sigsetjmp(jump_buffer,1)==0) { volatile uint8_t byte=*static_cast<volatile uint8_t*>(guard); (void)byte; o << "SIGSEGV exception recovery=did not trap\n"; }
    else if (guard != MAP_FAILED) o << "SIGSEGV exception recovery=PASS signal=" << signal_seen << "\n";
    else o << "SIGSEGV exception recovery=SKIP mmap_errno=" << errno << "\n";
    if (guard != MAP_FAILED) munmap(guard,(size_t)page); sigaction(SIGSEGV,&old_segv,nullptr);
    struct sigaction sa_usr{}, old_usr{}; sa_usr.sa_handler=on_test_signal; sigemptyset(&sa_usr.sa_mask); sigaction(SIGUSR1,&sa_usr,&old_usr); signal_seen=0;
    if (sigsetjmp(jump_buffer,1)==0) { raise(SIGUSR1); o << "signal delivery=FAIL\n"; } else o << "signal delivery=PASS signal=" << signal_seen << "\n";
    sigaction(SIGUSR1,&old_usr,nullptr);
    AHardwareBuffer_Desc desc{}; desc.width=64; desc.height=64; desc.layers=1; desc.format=AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM; desc.usage=AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN|AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN|AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
    AHardwareBuffer* ahb=nullptr; int ahbr=AHardwareBuffer_allocate(&desc,&ahb); o << "AHardwareBuffer allocate=" << (ahbr==0?"PASS":"FAIL error="+std::to_string(ahbr));
    if (ahbr==0) { AHardwareBuffer_Desc actual{}; AHardwareBuffer_describe(ahb,&actual); void* data=nullptr; int lock=AHardwareBuffer_lock(ahb,AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN,-1,nullptr,&data); o << " format=" << actual.format << " stride=" << actual.stride << " cpu_lock=" << (lock==0?"PASS":"FAIL"); if (lock==0) { std::memset(data,0x7f,actual.stride*actual.height*4); AHardwareBuffer_unlock(ahb,nullptr); } AHardwareBuffer_release(ahb); }
    o << "\n";
    for (const char* p : {"/dev/mali0","/dev/mali","/dev/dri/renderD128","/dev/dma_heap/system","/dev/dma_heap/system-uncached","/dev/udmabuf","/dev/kgsl-3d0"}) o << "node " << p << "=" << (access(p,R_OK|W_OK)==0?"read-write":(access(p,F_OK)==0?"present-not-accessible":"absent")) << "\n";
    o << "dma-buf sysfs=" << (access("/sys/class/dma_buf",R_OK)==0?"present":"not-visible") << "\n";
    struct rlimit lim{}; getrlimit(RLIMIT_AS,&lim); o << "RLIMIT_AS=" << lim.rlim_cur << "\n";
    o << "cgroup_memory_max=" << read_text("/sys/fs/cgroup/memory.max") << "\n";
    o << "cgroup_memory_current=" << read_text("/sys/fs/cgroup/memory.current") << "\n";
    o << "memory_pressure=" << read_text("/proc/pressure/memory") << "\n";
    o << "swap_status=" << read_text("/proc/swaps") << "\n";
    o << "meminfo:\n" << read_text("/proc/meminfo") << "\n";
    o << "status_cap_seccomp_memory:\n"; { std::istringstream in(read_text("/proc/self/status")); std::string line; while(std::getline(in,line)) if(line.rfind("Cap",0)==0||line.rfind("Seccomp",0)==0||line.rfind("VmRSS",0)==0||line.rfind("VmPeak",0)==0||line.rfind("VmSize",0)==0||line.rfind("VmData",0)==0) o<<line<<"\n"; }
    o << "selinux_context=" << read_text("/proc/self/attr/current") << "\n";
    o << "selinux_enforcing=" << read_text("/sys/fs/selinux/enforce") << "\n";
    o << vulkan_triangle() << "\n";
    return env->NewStringUTF(o.str().c_str());
}
