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
#include <vector>
#include "triangle_vert.h"
#include "triangle_frag.h"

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
    std::vector<VkPhysicalDevice> phys(count); vkEnumeratePhysicalDevices(instance, &count, phys.data());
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
    VkQueue queue; vkGetDeviceQueue(device, family, 0, &queue);
    VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(chosen, &mp);
    auto memory_type = [&](uint32_t bits, VkMemoryPropertyFlags flags) -> uint32_t {
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
            if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) return i;
        return UINT32_MAX;
    };
    constexpr uint32_t W = 128, H = 128;
    VkImage image = VK_NULL_HANDLE; VkDeviceMemory image_mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE; VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE; VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkBuffer readback = VK_NULL_HANDLE; VkDeviceMemory readback_mem = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE;
    auto cleanup = [&]() {
        if (device) vkDeviceWaitIdle(device);
        if (fence) vkDestroyFence(device, fence, nullptr); if (pool) vkDestroyCommandPool(device, pool, nullptr);
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr); if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
        if (vs) vkDestroyShaderModule(device, vs, nullptr); if (fs) vkDestroyShaderModule(device, fs, nullptr);
        if (fb) vkDestroyFramebuffer(device, fb, nullptr); if (pass) vkDestroyRenderPass(device, pass, nullptr);
        if (view) vkDestroyImageView(device, view, nullptr); if (image) vkDestroyImage(device, image, nullptr);
        if (image_mem) vkFreeMemory(device, image_mem, nullptr); if (readback) vkDestroyBuffer(device, readback, nullptr);
        if (readback_mem) vkFreeMemory(device, readback_mem, nullptr);
        vkDestroyDevice(device, nullptr); vkDestroyInstance(instance, nullptr);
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
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = W*H*4; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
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
    VkClearValue clear{}; VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; rbi.renderPass = pass; rbi.framebuffer = fb; rbi.renderArea = sc; rbi.clearValueCount = 1; rbi.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE); vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline); vkCmdDraw(cmd, 3, 1, 0, 0); vkCmdEndRenderPass(cmd);
    VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; copy.imageExtent = {W,H,1}; vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    if ((r = vkEndCommandBuffer(cmd)) != VK_SUCCESS) return fail("vkEndCommandBuffer", r);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if ((r = vkCreateFence(device, &fci, nullptr, &fence)) != VK_SUCCESS) return fail("vkCreateFence", r);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd; if ((r = vkQueueSubmit(queue, 1, &si, fence)) != VK_SUCCESS) return fail("vkQueueSubmit", r);
    if ((r = vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ULL)) != VK_SUCCESS) return fail("vkWaitForFences", r);
    void* pixels = nullptr; if ((r = vkMapMemory(device, readback_mem, 0, W*H*4, 0, &pixels)) != VK_SUCCESS) return fail("vkMapMemory", r);
    size_t lit = 0; auto* p = static_cast<uint8_t*>(pixels); for (size_t i = 0; i < W*H; ++i) if (p[i*4] || p[i*4+1] || p[i*4+2]) ++lit;
    vkUnmapMemory(device, readback_mem); cleanup();
    if (lit < 1000) return device_report.str() + "\nVulkan triangle: FAIL rendered pixels=" + std::to_string(lit);
    return device_report.str() + "\nVulkan triangle: PASS pixels=" + std::to_string(lit) + " (offscreen RGBA readback verified)";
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
    o << "kernel=" << u.release << " arch=" << u.machine << " page_size=" << page << "\n";
    unsigned long hwcap = getauxval(AT_HWCAP); o << "HWCAP=0x" << std::hex << hwcap << std::dec << " PACA=" << ((hwcap & (1UL<<30)) ? "yes" : "no") << "\n";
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
