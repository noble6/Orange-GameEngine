#pragma once

#include <atomic>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct SDL_Window;

namespace orange {

constexpr std::uint32_t kFramesInFlight = 2;

struct GpuBuffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct GpuImage {
    VkImage handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    std::vector<VkImageView> mipViews;
    std::vector<VkImageView> layerViews;
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t mips = 1;
    std::uint32_t layers = 1;
    VkDeviceSize bytes = 0;
};

struct ImageDesc {
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    std::uint32_t depth = 1;  // More than one makes a volume.
    std::uint32_t mips = 1;
    std::uint32_t layers = 1;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    bool mipViews = false;
    bool layerViews = false;
};

// Owns the device, the swapchain and per frame synchronization. Works without a window: the
// "swapchain" is then a plain offscreen image, which is what tests and CI use.
class VulkanContext {
public:
    bool initialize(SDL_Window* window, bool vsync, std::uint32_t width, std::uint32_t height);
    void shutdown();

    // Returns VK_NULL_HANDLE when the window cannot be drawn to right now (minimized, resizing).
    VkCommandBuffer beginFrame();
    void endFrame();
    void requestResize(std::uint32_t width, std::uint32_t height);
    void setVsync(bool on);
    void waitIdle() const { vkDeviceWaitIdle(device); }

    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible, GpuBuffer& out, bool readback = false);
    void destroyBuffer(GpuBuffer& buffer);
    bool createImage(const ImageDesc& desc, GpuImage& out);
    void destroyImage(GpuImage& image);
    // Destroys once no frame in flight can still be using it.
    void retire(GpuBuffer& buffer);
    void retire(GpuImage& image);
    void deferred(std::function<void()> fn);

    void uploadBuffer(const GpuBuffer& target, VkDeviceSize offset, const void* data, VkDeviceSize size);
    void immediate(const std::function<void(VkCommandBuffer)>& record);
    // Tightly packed RGBA8 copy of an 8 bit color image that is in the given layout.
    bool readImage(VkImage image, VkFormat format, std::uint32_t width, std::uint32_t height, VkImageLayout layout, std::vector<std::uint8_t>& rgba);

    VkImage backbuffer() const { return images_[imageIndex_]; }
    VkImageView backbufferView() const { return views_[imageIndex_]; }
    VkImageLayout backbufferFinalLayout() const { return surface_ != VK_NULL_HANDLE ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; }
    std::uint32_t backbufferCount() const { return static_cast<std::uint32_t>(images_.size()); }

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::uint32_t queueFamily = 0;
    VkPhysicalDeviceProperties properties{};
    VkFormat backbufferFormat = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent{};
    std::uint32_t frameIndex = 0;  // 0 .. kFramesInFlight - 1
    std::uint64_t frameNumber = 0;
    bool pipelineStatistics = false;
    bool blockCompression = false;
    double timestampPeriod = 1.0;
    double fenceWaitMs = 0.0;
    std::atomic<std::uint64_t> memoryAllocated{0};  // Upload buffers are also made on other threads.
    static int validationErrors();

private:
    bool createSwapchain();
    void destroySwapchain();
    std::uint32_t memoryType(std::uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred) const;
    void runDeferred(bool all);

    SDL_Window* window_ = nullptr;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory_{};
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkSemaphore> renderDone_;
    GpuImage offscreen_;
    struct Frame {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
    };
    Frame frames_[kFramesInFlight];
    VkCommandPool uploadPool_ = VK_NULL_HANDLE;
    std::uint32_t imageIndex_ = 0;
    bool vsync_ = true;
    bool dirty_ = false;
    std::uint32_t wantWidth_ = 0;
    std::uint32_t wantHeight_ = 0;
    struct Deferred {
        std::uint64_t frame;
        std::function<void()> fn;
    };
    std::vector<Deferred> deferred_;
};

void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
                  VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess,
                  VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT, std::uint32_t baseMip = 0,
                  std::uint32_t mipCount = VK_REMAINING_MIP_LEVELS);

}  // namespace orange
