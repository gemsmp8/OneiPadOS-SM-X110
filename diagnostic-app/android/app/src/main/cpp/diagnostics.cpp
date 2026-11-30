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
#include <ucontext.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cerrno>
#include <array>
#include <atomic>
#include <chrono>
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
volatile sig_atomic_t signal_code = 0;
volatile sig_atomic_t signal_usr1_seen = 0;
volatile sig_atomic_t signal_usr1_altstack = 0;
volatile sig_atomic_t context_signal_altstack = 0;
volatile sig_atomic_t context_was_modified = 0;
volatile uintptr_t signal_address = 0;
volatile uintptr_t signal_pc = 0;
uintptr_t alternate_stack_low = 0;
uintptr_t alternate_stack_high = 0;

uintptr_t context_pc(void* context) {
#if defined(__aarch64__)
    return context ? reinterpret_cast<ucontext_t*>(context)->uc_mcontext.pc : 0;
#else
    (void)context;
    return 0;
#endif
}

void record_signal(int sig, siginfo_t* info, void* context) {
    signal_seen = sig;
    signal_code = info ? info->si_code : 0;
    signal_address = info ? reinterpret_cast<uintptr_t>(info->si_addr) : 0;
    signal_pc = context_pc(context);
}

void on_recovery_signal(int sig, siginfo_t* info, void* context) {
    record_signal(sig, info, context);
    siglongjmp(jump_buffer, 1);
}

void on_context_signal(int sig, siginfo_t* info, void* context) {
    record_signal(sig, info, context);
    volatile int stack_marker = 0;
    uintptr_t at = reinterpret_cast<uintptr_t>(&stack_marker);
    context_signal_altstack = at >= alternate_stack_low && at < alternate_stack_high;
#if defined(__aarch64__)
    if (sig == SIGILL && context) {
        // The test's first instruction is an intentionally undefined A64 word. Skip exactly that instruction and
        // let the following MOV/RET sequence finish, proving Linux delivers an editable ucontext to the handler.
        reinterpret_cast<ucontext_t*>(context)->uc_mcontext.pc += sizeof(uint32_t);
        context_was_modified = 1;
    }
#endif
}

void on_delivery_signal(int sig, siginfo_t* info, void* context) {
    (void)info; (void)context;
    signal_usr1_seen = sig;
    volatile int stack_marker = 0;
    uintptr_t at = reinterpret_cast<uintptr_t>(&stack_marker);
    signal_usr1_altstack = at >= alternate_stack_low && at < alternate_stack_high;
}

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
    std::string driver_name = "unavailable";
    if (props.apiVersion >= VK_API_VERSION_1_2 || has_extension(dev_ext, "VK_KHR_driver_properties")) {
        VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 properties2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties2.pNext = &driver;
        vkGetPhysicalDeviceProperties2(chosen, &properties2);
        if (driver.driverName[0]) driver_name = driver.driverName;
    }
    std::ostringstream device_report; device_report << "Vulkan device=" << props.deviceName << " driver=" << driver_name << " api=" << VK_VERSION_MAJOR(props.apiVersion) << "." << VK_VERSION_MINOR(props.apiVersion)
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
    VkBuffer texture_upload = VK_NULL_HANDLE; VkDeviceMemory texture_upload_mem = VK_NULL_HANDLE;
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
        if (texture_upload) vkDestroyBuffer(device, texture_upload, nullptr);
        if (texture_upload_mem) vkFreeMemory(device, texture_upload_mem, nullptr);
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
    // Allocate an optimal-tiled Vulkan texture and upload through a host-visible staging buffer. This exercises the
    // normal GPU sampling path even on drivers that cannot sample linear-tiled images.
    VkFormatProperties texture_format{}; vkGetPhysicalDeviceFormatProperties(chosen, VK_FORMAT_R8G8B8A8_UNORM, &texture_format);
    const bool optimal_texture = (texture_format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    if (!optimal_texture) return fail("RGBA texture sampling unsupported", VK_ERROR_FORMAT_NOT_SUPPORTED);
    VkImageCreateInfo ti{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ti.imageType = VK_IMAGE_TYPE_2D; ti.format = VK_FORMAT_R8G8B8A8_UNORM;
    ti.extent = {64,64,1}; ti.mipLevels = 1; ti.arrayLayers = 1; ti.samples = VK_SAMPLE_COUNT_1_BIT; ti.tiling = VK_IMAGE_TILING_OPTIMAL;
    ti.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ti.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ti.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if ((r = vkCreateImage(device, &ti, nullptr, &texture)) != VK_SUCCESS) return fail("vkCreateImage(texture)", r);
    VkMemoryRequirements texture_req{}; vkGetImageMemoryRequirements(device, texture, &texture_req);
    uint32_t texture_mt = memory_type(texture_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (texture_mt == UINT32_MAX) texture_mt = memory_type(texture_req.memoryTypeBits, 0);
    if (texture_mt == UINT32_MAX) return fail("texture memory type", VK_ERROR_FEATURE_NOT_PRESENT);
    VkMemoryAllocateInfo texture_mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; texture_mai.allocationSize = texture_req.size; texture_mai.memoryTypeIndex = texture_mt;
    if ((r = vkAllocateMemory(device, &texture_mai, nullptr, &texture_mem)) != VK_SUCCESS) return fail("vkAllocateMemory(texture)", r);
    if ((r = vkBindImageMemory(device, texture, texture_mem, 0)) != VK_SUCCESS) return fail("vkBindImageMemory(texture)", r);
    VkBufferCreateInfo upload_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; upload_info.size = 64 * 64 * 4;
    upload_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT; upload_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if ((r = vkCreateBuffer(device, &upload_info, nullptr, &texture_upload)) != VK_SUCCESS) return fail("vkCreateBuffer(texture staging)", r);
    VkMemoryRequirements upload_req{}; vkGetBufferMemoryRequirements(device, texture_upload, &upload_req);
    uint32_t upload_mt = memory_type(upload_req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (upload_mt == UINT32_MAX) return fail("host-visible coherent staging memory", VK_ERROR_FEATURE_NOT_PRESENT);
    VkMemoryAllocateInfo upload_alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; upload_alloc.allocationSize = upload_req.size; upload_alloc.memoryTypeIndex = upload_mt;
    if ((r = vkAllocateMemory(device, &upload_alloc, nullptr, &texture_upload_mem)) != VK_SUCCESS) return fail("vkAllocateMemory(texture staging)", r);
    if ((r = vkBindBufferMemory(device, texture_upload, texture_upload_mem, 0)) != VK_SUCCESS) return fail("vkBindBufferMemory(texture staging)", r);
    void* texture_pixels = nullptr;
    if ((r = vkMapMemory(device, texture_upload_mem, 0, 64 * 64 * 4, 0, &texture_pixels)) != VK_SUCCESS) return fail("vkMapMemory(texture staging)", r);
    auto* tex = static_cast<uint8_t*>(texture_pixels);
    for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 64; ++x) {
        uint8_t* px = tex + (y * 64 + x) * 4;
        const bool check = ((x / 8) + (y / 8)) % 2 == 0;
        px[0] = check ? 240 : 20; px[1] = check ? 80 : 220; px[2] = check ? 32 : 230; px[3] = 255;
    }
    vkUnmapMemory(device, texture_upload_mem);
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
    VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if ((r = vkBeginCommandBuffer(cmd, &cbi)) != VK_SUCCESS) return fail("vkBeginCommandBuffer", r);
    VkImageMemoryBarrier texture_to_copy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; texture_to_copy.srcAccessMask = 0;
    texture_to_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; texture_to_copy.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; texture_to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    texture_to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; texture_to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; texture_to_copy.image = texture;
    texture_to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &texture_to_copy);
    VkBufferImageCopy texture_copy{}; texture_copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; texture_copy.imageExtent = {64,64,1};
    vkCmdCopyBufferToImage(cmd, texture_upload, texture, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &texture_copy);
    VkImageMemoryBarrier texture_ready{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; texture_ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    texture_ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; texture_ready.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; texture_ready.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    texture_ready.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; texture_ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; texture_ready.image = texture;
    texture_ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &texture_ready);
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
    vkUnmapMemory(device, readback_mem);
    constexpr uint32_t benchmark_frames = 30;
    const auto benchmark_start = std::chrono::steady_clock::now();
    VkResult benchmark_result = VK_SUCCESS;
    uint32_t completed_frames = 0;
    for (; completed_frames < benchmark_frames; ++completed_frames) {
        benchmark_result = vkResetFences(device, 1, &fence);
        if (benchmark_result != VK_SUCCESS) break;
        benchmark_result = vkQueueSubmit(queue, 1, &si, fence);
        if (benchmark_result != VK_SUCCESS) break;
        benchmark_result = vkWaitForFences(device, 1, &fence, VK_TRUE, 1'000'000'000ULL);
        if (benchmark_result != VK_SUCCESS) break;
    }
    const double benchmark_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - benchmark_start).count();
    cleanup();
    if (lit < 1000) return device_report.str() + "\nVulkan triangle: FAIL rendered pixels=" + std::to_string(lit);
    if (texture_lit < 500 || texture_colors.size() < 2) return device_report.str() + "\nVulkan texture render: FAIL sampled_pixels=" + std::to_string(texture_lit) + " distinct_colors=" + std::to_string(texture_colors.size());
    if (benchmark_result != VK_SUCCESS) return device_report.str() + "\nVulkan offscreen GPU benchmark: FAIL completed_frames=" + std::to_string(completed_frames) + " result=" + std::to_string(benchmark_result);
    return device_report.str() + "\nVulkan triangle: PASS pixels=" + std::to_string(lit) + " (offscreen RGBA readback verified)"
        + "\nVulkan texture render: PASS sampled_pixels=" + std::to_string(texture_lit) + " distinct_colors=" + std::to_string(texture_colors.size()) + " (64x64 checker texture sampled by a fragment shader)"
        + "\nVulkan offscreen GPU benchmark: PASS frames=" + std::to_string(completed_frames) + " duration_s=" + std::to_string(benchmark_seconds)
        + " fps=" + std::to_string(completed_frames / benchmark_seconds) + " (submit + fence + 128x128 render + readback copy; no display presentation)";
}
} // namespace

extern "C" JNIEXPORT jstring JNICALL Java_org_oneipados_diagnostics_NativeDiag_collect(JNIEnv* env, jclass) {
    std::ostringstream o;
    struct utsname u{}; uname(&u); long page = sysconf(_SC_PAGESIZE);
    o << "OneiPadOS SM-X110 device report\n";
    o << "process_uid=" << getuid() << " process_euid=" << geteuid() << " process_gid=" << getgid() << "\n";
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
    int va_bits = 0;
    std::ostringstream va_detail;
    for (int bits : {52,48,47,42,39,36}) {
        uintptr_t at = (uintptr_t(1) << bits) - uintptr_t(0x10000);
        errno = 0;
        void* m = mmap(reinterpret_cast<void*>(at), static_cast<size_t>(page), PROT_NONE,
                       MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE, -1, 0);
        int err = errno;
        if (m == reinterpret_cast<void*>(at)) {
            va_bits = bits;
            va_detail << bits << "=reserved@0x" << std::hex << at << std::dec;
            munmap(m, static_cast<size_t>(page));
            break;
        }
        va_detail << bits << "=errno:" << err << ",";
    }
    o << "user_va_probe_bits_at_least=" << va_bits << " candidates=" << va_detail.str()
      << " (fixed-noreplace lower-bound probe; failures can also mean an occupied range)\n";
    constexpr size_t RESERVE_BYTES = 256u * 1024u * 1024u;
    errno = 0;
    void* reservation = mmap(nullptr, RESERVE_BYTES, PROT_NONE,
                             MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0);
    int reserve_errno = errno;
    o << "address_space_reservation_256MiB=" << (reservation == MAP_FAILED ? "FAIL errno=" + std::to_string(reserve_errno)
          : "PASS address=0x" + [&] { std::ostringstream s; s << std::hex << reinterpret_cast<uintptr_t>(reservation); return s.str(); }());
    if (reservation != MAP_FAILED) munmap(reservation, RESERVE_BYTES);
    o << "\n";

#if defined(__aarch64__)
    // AAPCS64 does not define the value returned by a bare RET. Test real argument/return behavior, W^X and cache
    // synchronization instead: ADD X0,X0,#1; RET, followed by UDF; MOV X0,#81; RET.
    size_t host_page = page > 0 ? static_cast<size_t>(page) : 4096;
    size_t code_bytes = std::max<size_t>(host_page, 4096);
    errno = 0;
    void* exec = mmap(nullptr, code_bytes, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    int map_errno = errno;
    o << "arm64_exec_probe mmap_rw=" << (exec == MAP_FAILED ? "FAIL errno=" + std::to_string(map_errno) : "PASS address=0x" + [&] { std::ostringstream s; s << std::hex << reinterpret_cast<uintptr_t>(exec); return s.str(); }());
    if (exec != MAP_FAILED) {
        const uint32_t add_ret[] = {0x91000400u, 0xd65f03c0u};
        const uint32_t skip_undefined[] = {0x00000000u, 0xd2800a20u, 0xd65f03c0u};
        const uint32_t recover_undefined[] = {0x00000000u, 0xd65f03c0u};
        auto* code = static_cast<uint8_t*>(exec);
        std::memcpy(code, add_ret, sizeof(add_ret));
        std::memcpy(code + 16, skip_undefined, sizeof(skip_undefined));
        std::memcpy(code + 32, recover_undefined, sizeof(recover_undefined));
        __builtin___clear_cache(reinterpret_cast<char*>(exec), reinterpret_cast<char*>(exec) + 48);
        errno = 0;
        int prot_result = mprotect(exec, code_bytes, PROT_READ|PROT_EXEC);
        int prot_errno = errno;
        o << " mprotect_rw_to_rx=" << (prot_result == 0 ? "PASS" : "FAIL errno=" + std::to_string(prot_errno));
        if (prot_result == 0) {
            using ProbeFn = uint64_t (*)(uint64_t);
            uint64_t actual = reinterpret_cast<ProbeFn>(exec)(41);
            o << " arm64_callconv=" << (actual == 42 ? "PASS" : "FAIL") << " expected=42 actual=" << actual
              << " entry=0x" << std::hex << reinterpret_cast<uintptr_t>(exec)
              << " words=0x" << add_ret[0] << ",0x" << add_ret[1] << std::dec;

            stack_t alt{}, old_alt{};
            std::array<uint8_t, 64 * 1024> signal_stack{};
            alt.ss_sp = signal_stack.data(); alt.ss_size = signal_stack.size(); alt.ss_flags = 0;
            alternate_stack_low = reinterpret_cast<uintptr_t>(alt.ss_sp);
            alternate_stack_high = alternate_stack_low + alt.ss_size;
            errno = 0;
            int alt_rc = sigaltstack(&alt, &old_alt);
            int alt_errno = errno;
            struct sigaction skip_action{}, old_ill{};
            skip_action.sa_sigaction = on_context_signal;
            sigemptyset(&skip_action.sa_mask);
            skip_action.sa_flags = SA_SIGINFO | (alt_rc == 0 ? SA_ONSTACK : 0);
            errno = 0;
            int ill_rc = sigaction(SIGILL, &skip_action, &old_ill);
            int ill_errno = errno;
            signal_seen = signal_code = context_was_modified = context_signal_altstack = 0;
            uint64_t context_value = UINT64_MAX;
            if (alt_rc == 0 && ill_rc == 0) context_value = reinterpret_cast<ProbeFn>(code + 16)(0);
            o << "\nSIGILL context_skip=" << ((alt_rc == 0 && ill_rc == 0 && signal_seen == SIGILL && context_was_modified && context_value == 81) ? "PASS" : "FAIL")
              << " sigaction_errno=" << (ill_rc == 0 ? 0 : ill_errno) << " altstack_errno=" << (alt_rc == 0 ? 0 : alt_errno)
              << " signal=" << signal_seen << " si_code=" << signal_code << " fault_addr=0x" << std::hex << signal_address
              << " fault_pc=0x" << signal_pc << std::dec << " context_modified=" << context_was_modified
              << " expected_return=81 actual_return=" << context_value << " handler_on_altstack=" << context_signal_altstack;
            if (ill_rc == 0) sigaction(SIGILL, &old_ill, nullptr);

            struct sigaction recover_action{}, old_recover{};
            recover_action.sa_sigaction = on_recovery_signal;
            sigemptyset(&recover_action.sa_mask);
            recover_action.sa_flags = SA_SIGINFO | (alt_rc == 0 ? SA_ONSTACK : 0);
            errno = 0;
            int recover_rc = sigaction(SIGILL, &recover_action, &old_recover);
            int recover_errno = errno;
            signal_seen = signal_code = 0; signal_address = signal_pc = 0;
            int recovered = 0;
            if (recover_rc == 0) {
                if (sigsetjmp(jump_buffer, 1) == 0) { (void)reinterpret_cast<ProbeFn>(code + 32)(0); }
                else recovered = 1;
            }
            o << "\nSIGILL exception_recovery=" << (recovered && signal_seen == SIGILL ? "PASS" : "FAIL")
              << " sigaction_errno=" << (recover_rc == 0 ? 0 : recover_errno) << " signal=" << signal_seen
              << " si_code=" << signal_code << " fault_addr=0x" << std::hex << signal_address << " fault_pc=0x" << signal_pc << std::dec;
            if (recover_rc == 0) sigaction(SIGILL, &old_recover, nullptr);
            if (alt_rc == 0) { stack_t disable{}; disable.ss_flags = SS_DISABLE; sigaltstack(&disable, nullptr); sigaltstack(&old_alt, nullptr); }
        } else {
            o << " arm64_callconv=SKIP mprotect prevented execution";
        }
        munmap(exec, code_bytes);
    }
    o << "\n";
#else
    o << "arm64_exec_probe=SKIP not AArch64\n";
#endif

    // Test ordinary signal delivery separately from synchronous exception recovery. The earlier version longjmp'd
    // from the handler and called that delivery; if SIGUSR1 was blocked, raise() returned and produced a misleading
    // failure without showing the mask or pending state.
    sigset_t usr_set{}, original_mask{}, test_mask{}, pending{};
    sigemptyset(&usr_set); sigaddset(&usr_set, SIGUSR1);
    int mask_query = pthread_sigmask(SIG_SETMASK, nullptr, &original_mask);
    bool initially_blocked = mask_query == 0 && sigismember(&original_mask, SIGUSR1) == 1;
    int mask_change = pthread_sigmask(SIG_UNBLOCK, &usr_set, &test_mask);
    stack_t usr_alt{}, old_usr_alt{};
    std::array<uint8_t, 64 * 1024> usr_signal_stack{};
    usr_alt.ss_sp = usr_signal_stack.data(); usr_alt.ss_size = usr_signal_stack.size(); usr_alt.ss_flags = 0;
    alternate_stack_low = reinterpret_cast<uintptr_t>(usr_alt.ss_sp);
    alternate_stack_high = alternate_stack_low + usr_alt.ss_size;
    errno = 0; int usr_alt_rc = sigaltstack(&usr_alt, &old_usr_alt); int usr_alt_errno = errno;
    struct sigaction usr_action{}, old_usr{};
    usr_action.sa_sigaction = on_delivery_signal; sigemptyset(&usr_action.sa_mask); usr_action.sa_flags = SA_SIGINFO | (usr_alt_rc == 0 ? SA_ONSTACK : 0);
    errno = 0; int usr_rc = sigaction(SIGUSR1, &usr_action, &old_usr); int usr_errno = errno;
    signal_usr1_seen = signal_usr1_altstack = 0;
    int raise_rc = -1, raise_errno = 0;
    if (mask_change == 0 && usr_rc == 0) { errno = 0; raise_rc = raise(SIGUSR1); raise_errno = errno; }
    sigpending(&pending);
    bool pending_usr1 = sigismember(&pending, SIGUSR1) == 1;
    o << "signal_delivery SIGUSR1=" << ((signal_usr1_seen == SIGUSR1 && signal_usr1_altstack) ? "PASS" : "FAIL")
      << " initially_blocked=" << initially_blocked << " pthread_sigmask_errno=" << mask_change
      << " sigaltstack_errno=" << (usr_alt_rc == 0 ? 0 : usr_alt_errno)
      << " sigaction_errno=" << (usr_rc == 0 ? 0 : usr_errno) << " raise_rc=" << raise_rc << " raise_errno=" << raise_errno
      << " handler_signal=" << signal_usr1_seen << " handler_on_altstack=" << signal_usr1_altstack
      << " pending_after_raise=" << pending_usr1 << "\n";
    if (usr_rc == 0) sigaction(SIGUSR1, &old_usr, nullptr);
    if (usr_alt_rc == 0) { stack_t disable{}; disable.ss_flags = SS_DISABLE; sigaltstack(&disable, nullptr); sigaltstack(&old_usr_alt, nullptr); }
    if (mask_query == 0) pthread_sigmask(SIG_SETMASK, &original_mask, nullptr);

    struct sigaction segv_action{}, old_segv{};
    segv_action.sa_sigaction = on_recovery_signal; sigemptyset(&segv_action.sa_mask); segv_action.sa_flags = SA_SIGINFO;
    errno = 0; int segv_rc = sigaction(SIGSEGV, &segv_action, &old_segv); int segv_errno = errno;
    signal_seen = signal_code = 0; signal_address = signal_pc = 0;
    void* guard = mmap(nullptr, static_cast<size_t>(page), PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
    int guard_errno = errno;
    int segv_recovered = 0;
    if (guard != MAP_FAILED && segv_rc == 0) {
        if (sigsetjmp(jump_buffer, 1) == 0) { volatile uint8_t byte = *static_cast<volatile uint8_t*>(guard); (void)byte; }
        else segv_recovered = 1;
    }
    o << "SIGSEGV exception_recovery=" << (segv_recovered && signal_seen == SIGSEGV ? "PASS" : "FAIL")
      << " mmap_errno=" << (guard == MAP_FAILED ? guard_errno : 0) << " sigaction_errno=" << (segv_rc == 0 ? 0 : segv_errno)
      << " signal=" << signal_seen << " si_code=" << signal_code << " fault_addr=0x" << std::hex << signal_address
      << " fault_pc=0x" << signal_pc << std::dec << "\n";
    if (guard != MAP_FAILED) munmap(guard, static_cast<size_t>(page));
    if (segv_rc == 0) sigaction(SIGSEGV, &old_segv, nullptr);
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
    o << "Vulkan diagnostic suite: BEGIN\n";
    try {
        o << vulkan_triangle() << "\n";
    } catch (const std::exception& e) {
        o << "Vulkan diagnostic suite: FAIL exception=" << e.what() << "\n";
    } catch (...) {
        o << "Vulkan diagnostic suite: FAIL unknown native exception\n";
    }
    o << "Vulkan diagnostic suite: END\n";
    return env->NewStringUTF(o.str().c_str());
}

extern "C" JNIEXPORT jstring JNICALL Java_org_oneipados_diagnostics_NativeDiag_vulkanTests(JNIEnv* env, jclass) {
    try {
        return env->NewStringUTF((std::string("Vulkan diagnostic suite: BEGIN\n") + vulkan_triangle()
            + "\nVulkan presentation: NOT RUN (no Vulkan swapchain/surface test in this build)\nVulkan diagnostic suite: END").c_str());
    } catch (const std::exception& e) {
        return env->NewStringUTF((std::string("Vulkan diagnostic suite: FAIL exception=") + e.what()).c_str());
    } catch (...) {
        return env->NewStringUTF("Vulkan diagnostic suite: FAIL unknown native exception");
    }
}
