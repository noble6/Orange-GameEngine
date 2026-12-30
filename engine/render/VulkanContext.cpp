#include "engine/render/VulkanContext.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "engine/core/Log.h"

namespace orange {
namespace {

std::atomic<int> gValidationErrors{0};

VKAPI_ATTR VkBool32 VKAPI_CALL onValidation(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        if (gValidationErrors.fetch_add(1) < 20) ORANGE_ERROR("Vulkan: %s", data->pMessage);
    } else {
        ORANGE_WARN("Vulkan: %s", data->pMessage);
    }
    return VK_FALSE;
}

bool envFlag(const char* name, bool fallback) {
    const char* v = std::getenv(name);
    return v == nullptr || v[0] == '\0' ? fallback : (v[0] != '0' && v[0] != 'n' && v[0] != 'f');
}

bool hasExtension(const std::vector<VkExtensionProperties>& list, const char* name) {
    return std::any_of(list.begin(), list.end(), [&](const auto& e) { return std::strcmp(e.extensionName, name) == 0; });
}

}  // namespace

int VulkanContext::validationErrors() {
    return gValidationErrors.load();
}

void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                  VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess, VkImageAspectFlags aspect,
                  std::uint32_t baseMip, std::uint32_t mipCount) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, baseMip, mipCount, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

bool VulkanContext::initialize(SDL_Window* window, bool vsync, std::uint32_t width, std::uint32_t height) {
    window_ = window;
    vsync_ = vsync;
    wantWidth_ = width;
    wantHeight_ = height;

    std::uint32_t version = 0;
    vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) {
        ORANGE_ERROR("Vulkan 1.3 is required, the installed loader is older");
        return false;
    }
    std::vector<const char*> extensions;
    if (window != nullptr) {
        unsigned count = 0;
        if (SDL_Vulkan_GetInstanceExtensions(window, &count, nullptr) != SDL_TRUE) {
            ORANGE_ERROR("SDL has no Vulkan support here: %s", SDL_GetError());
            return false;
        }
        extensions.resize(count);
        SDL_Vulkan_GetInstanceExtensions(window, &count, extensions.data());
    }
#ifdef NDEBUG
    bool validation = envFlag("TPS_VK_VALIDATION", false);
#else
    bool validation = envFlag("TPS_VK_VALIDATION", true);
#endif
    std::vector<const char*> layers;
    if (validation) {
        std::uint32_t n = 0;
        vkEnumerateInstanceLayerProperties(&n, nullptr);
        std::vector<VkLayerProperties> available(n);
        vkEnumerateInstanceLayerProperties(&n, available.data());
        validation = std::any_of(available.begin(), available.end(),
                                 [](const auto& l) { return std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0; });
        if (validation) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            ORANGE_INFO("Vulkan validation enabled");
        } else {
            ORANGE_WARN("Vulkan validation layers are not installed");
        }
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Orange Engine";
    app.pEngineName = "Orange Engine";
    app.engineVersion = VK_MAKE_VERSION(3, 0, 0);
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    ici.ppEnabledExtensionNames = extensions.data();
    ici.enabledLayerCount = static_cast<std::uint32_t>(layers.size());
    ici.ppEnabledLayerNames = layers.data();
    VkDebugUtilsMessengerCreateInfoEXT dci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    dci.pfnUserCallback = onValidation;
    const VkValidationFeatureEnableEXT syncValidation = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    features.enabledValidationFeatureCount = 1;
    features.pEnabledValidationFeatures = &syncValidation;
    if (validation) {
        features.pNext = &dci;
        ici.pNext = &features;
    }
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS) {
        ORANGE_ERROR("Cannot create a Vulkan instance");
        return false;
    }
    if (validation) {
        const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        if (create != nullptr) create(instance, &dci, nullptr, &messenger_);
    }
    if (window != nullptr && SDL_Vulkan_CreateSurface(window, instance, &surface_) != SDL_TRUE) {
        ORANGE_ERROR("Cannot create a window surface: %s", SDL_GetError());
        return false;
    }

    std::uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    int bestScore = -1;
    const char* wanted = std::getenv("ORANGE_GPU");
    std::string reasons;
    for (const VkPhysicalDevice d : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        std::uint32_t n = 0;
        vkEnumerateDeviceExtensionProperties(d, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> ext(n);
        vkEnumerateDeviceExtensionProperties(d, nullptr, &n, ext.data());
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
        VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
        VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
        const bool ok13 = p.apiVersion >= VK_API_VERSION_1_3;
        if (ok13) vkGetPhysicalDeviceFeatures2(d, &f);
        const bool features_ok = ok13 && f13.dynamicRendering && f13.shaderDemoteToHelperInvocation && f13.synchronization2 && f12.runtimeDescriptorArray &&
                                 f12.shaderSampledImageArrayNonUniformIndexing && f12.descriptorBindingPartiallyBound &&
                                 f11.shaderDrawParameters &&
                                 f.features.multiDrawIndirect && f.features.drawIndirectFirstInstance &&
                                 f.features.depthClamp && f.features.fragmentStoresAndAtomics;
        const bool ext_ok = hasExtension(ext, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) &&
                            (surface_ == VK_NULL_HANDLE || hasExtension(ext, VK_KHR_SWAPCHAIN_EXTENSION_NAME));
        std::uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> queues(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, queues.data());
        int family = -1;
        for (std::uint32_t i = 0; i < qn && family < 0; ++i) {
            VkBool32 present = VK_TRUE;
            if (surface_ != VK_NULL_HANDLE) vkGetPhysicalDeviceSurfaceSupportKHR(d, i, surface_, &present);
            const VkQueueFlags need = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((queues[i].queueFlags & need) == need && present == VK_TRUE) family = static_cast<int>(i);
        }
        if (!features_ok || !ext_ok || family < 0) {
            reasons += std::string("\n  ") + p.deviceName + (!ok13 ? ": no Vulkan 1.3" : (!features_ok || !ext_ok ? ": missing required features" : ": cannot present"));
            continue;
        }
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1);
        if (wanted != nullptr && std::string(p.deviceName).find(wanted) != std::string::npos) score = 10;
        if (score > bestScore) {
            bestScore = score;
            physical = d;
            properties = p;
            queueFamily = static_cast<std::uint32_t>(family);
            pipelineStatistics = f.features.pipelineStatisticsQuery == VK_TRUE;
            blockCompression = f.features.textureCompressionBC == VK_TRUE;
            timestampPeriod = queues[queueFamily].timestampValidBits > 0 ? static_cast<double>(p.limits.timestampPeriod) : 0.0;
        }
    }
    if (physical == VK_NULL_HANDLE) {
        ORANGE_ERROR("No usable GPU found.%s", reasons.c_str());
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    f13.shaderDemoteToHelperInvocation = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    f12.runtimeDescriptorArray = VK_TRUE;
    f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    f12.descriptorBindingPartiallyBound = VK_TRUE;
    f12.descriptorIndexing = VK_TRUE;
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    f11.shaderDrawParameters = VK_TRUE;
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceFeatures(physical, &supported);
    f.features.multiDrawIndirect = VK_TRUE;
    f.features.drawIndirectFirstInstance = VK_TRUE;
    f.features.depthClamp = VK_TRUE;
    f.features.fragmentStoresAndAtomics = VK_TRUE;
    f.features.samplerAnisotropy = supported.samplerAnisotropy;
    f.features.fillModeNonSolid = supported.fillModeNonSolid;
    f.features.pipelineStatisticsQuery = supported.pipelineStatisticsQuery;
    f.features.textureCompressionBC = supported.textureCompressionBC;
    std::vector<const char*> deviceExtensions{VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
    if (surface_ != VK_NULL_HANDLE) deviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    VkDeviceCreateInfo device_ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
    device_ci.queueCreateInfoCount = 1;
    device_ci.pQueueCreateInfos = &qci;
    device_ci.enabledExtensionCount = static_cast<std::uint32_t>(deviceExtensions.size());
    device_ci.ppEnabledExtensionNames = deviceExtensions.data();
    if (vkCreateDevice(physical, &device_ci, nullptr, &device) != VK_SUCCESS) {
        ORANGE_ERROR("Cannot create a Vulkan device on %s", properties.deviceName);
        return false;
    }
    vkGetDeviceQueue(device, queueFamily, 0, &queue);

    for (Frame& frame : frames_) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = queueFamily;
        vkCreateCommandPool(device, &pci, nullptr, &frame.pool);
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = frame.pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        vkAllocateCommandBuffers(device, &cai, &frame.cmd);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        vkCreateFence(device, &fci, nullptr, &frame.fence);
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(device, &sci, nullptr, &frame.acquired);
    }
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pci.queueFamilyIndex = queueFamily;
    vkCreateCommandPool(device, &pci, nullptr, &uploadPool_);
    ORANGE_INFO("GPU: %s", properties.deviceName);
    return createSwapchain();
}

bool VulkanContext::createSwapchain() {
    dirty_ = false;
    if (surface_ == VK_NULL_HANDLE) {
        ImageDesc d;
        d.format = backbufferFormat;
        d.width = extent.width = std::max(1u, wantWidth_);
        d.height = extent.height = std::max(1u, wantHeight_);
        d.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!createImage(d, offscreen_)) return false;
        images_ = {offscreen_.handle};
        views_ = {offscreen_.view};
        return true;
    }
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface_, &caps);
    if (caps.currentExtent.width != 0xFFFFFFFFu) {
        extent = caps.currentExtent;
    } else {
        int w = 0;
        int h = 0;
        SDL_Vulkan_GetDrawableSize(window_, &w, &h);
        extent.width = std::clamp(static_cast<std::uint32_t>(w), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(static_cast<std::uint32_t>(h), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        dirty_ = true;
        return true;
    }
    std::uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface_, &n, formats.data());
    if (formats.empty()) return false;
    VkSurfaceFormatKHR chosen = formats[0];
    for (const VkSurfaceFormatKHR& f : formats) {
        // UNORM on purpose: the UI and the tonemapper both write display encoded values.
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosen = f;
            break;
        }
    }
    backbufferFormat = chosen.format;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface_, &n, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync_) {
        for (const VkPresentModeKHR m : {VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR}) {
            if (std::find(modes.begin(), modes.end(), m) != modes.end()) {
                mode = m;
                break;
            }
        }
    }
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_;
    ci.minImageCount = std::max(caps.minImageCount, 3u);
    if (caps.maxImageCount > 0) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) != 0 ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(device, &ci, nullptr, &swapchain_) != VK_SUCCESS) {
        ORANGE_ERROR("Cannot create a swapchain");
        return false;
    }
    vkGetSwapchainImagesKHR(device, swapchain_, &n, nullptr);
    images_.resize(n);
    vkGetSwapchainImagesKHR(device, swapchain_, &n, images_.data());
    for (const VkImage image : images_) {
        VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        v.image = image;
        v.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v.format = backbufferFormat;
        v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        vkCreateImageView(device, &v, nullptr, &view);
        views_.push_back(view);
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore s = VK_NULL_HANDLE;
        vkCreateSemaphore(device, &sci, nullptr, &s);
        renderDone_.push_back(s);
    }
    return true;
}

void VulkanContext::destroySwapchain() {
    if (surface_ == VK_NULL_HANDLE) {
        destroyImage(offscreen_);
    } else {
        for (const VkImageView v : views_) vkDestroyImageView(device, v, nullptr);
        for (const VkSemaphore s : renderDone_) vkDestroySemaphore(device, s, nullptr);
        if (swapchain_ != VK_NULL_HANDLE) vkDestroySwapchainKHR(device, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
    views_.clear();
    renderDone_.clear();
    images_.clear();
}

void VulkanContext::requestResize(std::uint32_t width, std::uint32_t height) {
    wantWidth_ = width;
    wantHeight_ = height;
    dirty_ = true;
}

void VulkanContext::setVsync(bool on) {
    if (vsync_ != on) {
        vsync_ = on;
        dirty_ = true;
    }
}

VkCommandBuffer VulkanContext::beginFrame() {
    Frame& frame = frames_[frameIndex];
    const auto start = std::chrono::steady_clock::now();
    vkWaitForFences(device, 1, &frame.fence, VK_TRUE, UINT64_MAX);
    fenceWaitMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (dirty_) {
        waitIdle();
        destroySwapchain();
        if (!createSwapchain() || images_.empty()) return VK_NULL_HANDLE;
    }
    if (surface_ != VK_NULL_HANDLE) {
        const VkResult r = vkAcquireNextImageKHR(device, swapchain_, UINT64_MAX, frame.acquired, VK_NULL_HANDLE, &imageIndex_);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            dirty_ = true;
            return VK_NULL_HANDLE;
        }
        if (r == VK_SUBOPTIMAL_KHR) {
            dirty_ = true;
        } else if (r != VK_SUCCESS) {
            ORANGE_ERROR("Cannot acquire a swapchain image (%d)", static_cast<int>(r));
            dirty_ = true;
            return VK_NULL_HANDLE;
        }
    }
    vkResetFences(device, 1, &frame.fence);
    runDeferred(false);
    vkResetCommandPool(device, frame.pool, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(frame.cmd, &bi);
    return frame.cmd;
}

void VulkanContext::endFrame() {
    Frame& frame = frames_[frameIndex];
    vkEndCommandBuffer(frame.cmd);
    VkCommandBufferSubmitInfo c{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    c.commandBuffer = frame.cmd;
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = frame.acquired;
    wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &c;
    if (surface_ != VK_NULL_HANDLE) {
        signal.semaphore = renderDone_[imageIndex_];
        submit.waitSemaphoreInfoCount = submit.signalSemaphoreInfoCount = 1;
        submit.pWaitSemaphoreInfos = &wait;
        submit.pSignalSemaphoreInfos = &signal;
    }
    const VkResult submitted = vkQueueSubmit2(queue, 1, &submit, frame.fence);
    if (submitted != VK_SUCCESS) {
        ORANGE_ERROR("GPU submit failed (%d)", static_cast<int>(submitted));
        std::abort();  // The device is lost; there is no state left worth continuing with.
    }
    if (surface_ != VK_NULL_HANDLE) {
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &renderDone_[imageIndex_];
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain_;
        present.pImageIndices = &imageIndex_;
        const VkResult r = vkQueuePresentKHR(queue, &present);
        if (r != VK_SUCCESS) dirty_ = true;
    }
    frameIndex = (frameIndex + 1) % kFramesInFlight;
    ++frameNumber;
}

void VulkanContext::deferred(std::function<void()> fn) {
    deferred_.push_back(Deferred{frameNumber, std::move(fn)});
}

void VulkanContext::retire(GpuBuffer& buffer) {
    if (buffer.handle != VK_NULL_HANDLE) deferred([this, b = buffer]() mutable { destroyBuffer(b); });
    buffer = GpuBuffer{};
}

void VulkanContext::retire(GpuImage& image) {
    if (image.handle != VK_NULL_HANDLE) deferred([this, i = image]() mutable { destroyImage(i); });
    image = GpuImage{};
}

void VulkanContext::runDeferred(bool all) {
    std::vector<Deferred> ready;
    std::size_t kept = 0;
    for (Deferred& d : deferred_) {
        if (all || d.frame + kFramesInFlight <= frameNumber) ready.push_back(std::move(d));
        else deferred_[kept++] = std::move(d);
    }
    deferred_.resize(kept);
    for (Deferred& d : ready) d.fn();
}

void VulkanContext::shutdown() {
    if (device != VK_NULL_HANDLE) {
        waitIdle();
        runDeferred(true);
        destroySwapchain();
        for (Frame& f : frames_) {
            vkDestroyCommandPool(device, f.pool, nullptr);
            vkDestroyFence(device, f.fence, nullptr);
            vkDestroySemaphore(device, f.acquired, nullptr);
            f = Frame{};
        }
        vkDestroyCommandPool(device, uploadPool_, nullptr);
        vkDestroyDevice(device, nullptr);
        device = VK_NULL_HANDLE;
    }
    if (instance != VK_NULL_HANDLE) {
        if (surface_ != VK_NULL_HANDLE) vkDestroySurfaceKHR(instance, surface_, nullptr);
        if (messenger_ != VK_NULL_HANDLE) {
            const auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroy != nullptr) destroy(instance, messenger_, nullptr);
        }
        vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
    }
}

std::uint32_t VulkanContext::memoryType(std::uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred) const {
    for (const VkMemoryPropertyFlags need : {wanted | preferred, wanted}) {
        for (std::uint32_t i = 0; i < memory_.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) != 0 && (memory_.memoryTypes[i].propertyFlags & need) == need) return i;
        }
    }
    return UINT32_MAX;
}

bool VulkanContext::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, GpuBuffer& out, bool readback) {
    out = GpuBuffer{};
    out.size = std::max<VkDeviceSize>(size, 16);
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = out.size;
    ci.usage = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(device, &ci, nullptr, &out.handle) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, out.handle, &req);
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // Upload buffers prefer VRAM the CPU can write directly (resizable BAR); readback prefers cached RAM.
    const std::uint32_t type = hostVisible ? memoryType(req.memoryTypeBits, host, readback ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                                           : memoryType(req.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    VkResult r = vkAllocateMemory(device, &ai, nullptr, &out.memory);
    if (r != VK_SUCCESS && hostVisible) {  // The BAR heap can be tiny; fall back to system memory.
        ai.memoryTypeIndex = memoryType(req.memoryTypeBits, host, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        r = vkAllocateMemory(device, &ai, nullptr, &out.memory);
    }
    if (r != VK_SUCCESS) {
        ORANGE_ERROR("Out of GPU memory (buffer of %llu bytes)", static_cast<unsigned long long>(size));
        vkDestroyBuffer(device, out.handle, nullptr);
        out = GpuBuffer{};
        return false;
    }
    vkBindBufferMemory(device, out.handle, out.memory, 0);
    if (hostVisible) vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped);
    memoryAllocated += out.size;
    return true;
}

void VulkanContext::destroyBuffer(GpuBuffer& b) {
    if (b.handle != VK_NULL_HANDLE) {
        vkDestroyBuffer(device, b.handle, nullptr);
        vkFreeMemory(device, b.memory, nullptr);
        memoryAllocated -= b.size;
    }
    b = GpuBuffer{};
}

bool VulkanContext::createImage(const ImageDesc& d, GpuImage& out) {
    out = GpuImage{};
    out.format = d.format;
    out.width = d.width;
    out.height = d.height;
    out.mips = d.mips;
    out.layers = d.layers;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = d.depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = d.format;
    ci.extent = {d.width, d.height, d.depth};
    ci.mipLevels = d.mips;
    ci.arrayLayers = d.layers;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = d.usage;
    if (vkCreateImage(device, &ci, nullptr, &out.handle) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, out.handle, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memoryType(req.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(device, &ai, nullptr, &out.memory) != VK_SUCCESS) {
        ORANGE_ERROR("Out of GPU memory (%ux%u image)", d.width, d.height);
        vkDestroyImage(device, out.handle, nullptr);
        out = GpuImage{};
        return false;
    }
    vkBindImageMemory(device, out.handle, out.memory, 0);
    out.bytes = req.size;
    memoryAllocated += out.bytes;

    const bool depth = d.format == VK_FORMAT_D32_SFLOAT || d.format == VK_FORMAT_D16_UNORM;
    const auto makeView = [&](std::uint32_t mip, std::uint32_t mipCount, std::uint32_t layer, std::uint32_t layerCount, VkImageViewType type) {
        VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        v.image = out.handle;
        v.viewType = type;
        v.format = d.format;
        v.subresourceRange = {static_cast<VkImageAspectFlags>(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), mip, mipCount, layer, layerCount};
        VkImageView view = VK_NULL_HANDLE;
        vkCreateImageView(device, &v, nullptr, &view);
        return view;
    };
    out.view = makeView(0, d.mips, 0, d.layers, d.depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : d.layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
    for (std::uint32_t i = 0; d.mipViews && i < d.mips; ++i) out.mipViews.push_back(makeView(i, 1, 0, 1, VK_IMAGE_VIEW_TYPE_2D));
    for (std::uint32_t i = 0; d.layerViews && i < d.layers; ++i) out.layerViews.push_back(makeView(0, 1, i, 1, VK_IMAGE_VIEW_TYPE_2D));
    return true;
}

void VulkanContext::destroyImage(GpuImage& i) {
    if (i.handle != VK_NULL_HANDLE) {
        vkDestroyImageView(device, i.view, nullptr);
        for (const VkImageView v : i.mipViews) vkDestroyImageView(device, v, nullptr);
        for (const VkImageView v : i.layerViews) vkDestroyImageView(device, v, nullptr);
        vkDestroyImage(device, i.handle, nullptr);
        vkFreeMemory(device, i.memory, nullptr);
        memoryAllocated -= i.bytes;
    }
    i = GpuImage{};
}

void VulkanContext::immediate(const std::function<void(VkCommandBuffer)>& record) {
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = uploadPool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device, &cai, &cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    // Uploads touch resources that earlier frames read and later frames will read. An idle queue alone does not
    // make the writes visible to them.
    const auto everything = [&] {
        VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        m.srcStageMask = m.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        m.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        m.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &m;
        vkCmdPipelineBarrier2(cmd, &d);
    };
    everything();
    record(cmd);
    everything();
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
    vkFreeCommandBuffers(device, uploadPool_, 1, &cmd);
}

void VulkanContext::uploadBuffer(const GpuBuffer& target, VkDeviceSize offset, const void* data, VkDeviceSize size) {
    if (size == 0) return;
    GpuBuffer staging;
    if (!createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, staging)) return;
    std::memcpy(staging.mapped, data, size);
    immediate([&](VkCommandBuffer cmd) {
        const VkBufferCopy copy{0, offset, size};
        vkCmdCopyBuffer(cmd, staging.handle, target.handle, 1, &copy);
    });
    destroyBuffer(staging);
}

bool VulkanContext::readImage(VkImage image, VkFormat format, std::uint32_t width, std::uint32_t height, VkImageLayout layout,
                              std::vector<std::uint8_t>& rgba) {
    waitIdle();
    GpuBuffer staging;
    const VkDeviceSize size = static_cast<VkDeviceSize>(width) * height * 4;
    if (!createBuffer(size, 0, true, staging, true)) return false;
    immediate([&](VkCommandBuffer cmd) {
        const VkPipelineStageFlags2 all = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        const VkAccessFlags2 rw = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        imageBarrier(cmd, image, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, all, rw, all, rw);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {width, height, 1};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.handle, 1, &copy);
        imageBarrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout, all, rw, all, rw);
        VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers = &host;
        vkCmdPipelineBarrier2(cmd, &d);
    });
    rgba.resize(size);
    std::memcpy(rgba.data(), staging.mapped, size);
    destroyBuffer(staging);
    const bool bgr = format == VK_FORMAT_B8G8R8A8_UNORM;
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        if (bgr) std::swap(rgba[i], rgba[i + 2]);
        rgba[i + 3] = 255;
    }
    return true;
}

}  // namespace orange
