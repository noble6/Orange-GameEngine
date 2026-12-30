// Which mips of which textures are in GPU memory. The culling shader writes down how many pixels a repeat of a
// material's texture covers where it is seen nearest. From that follows the finest mip anybody can see, and only
// those are read from disk. What is not seen any more stays until the memory is needed.
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Jobs.h"
#include "engine/core/Log.h"
#include "engine/render/SceneRenderer.h"

namespace orange {
namespace {

constexpr VkPipelineStageFlags2 kCopy = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
constexpr VkPipelineStageFlags2 kReaders = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr std::uint64_t kUploadPerFrame = 6u << 20;
constexpr int kLoadsAtOnce = 12;

OgtHeader shapeOf(const TextureAsset& t) {
    OgtHeader h;
    h.width = t.width;
    h.height = t.height;
    h.mipCount = t.mips;
    h.format = t.blockFormat;
    return h;
}

std::uint64_t bytesFrom(const OgtHeader& h, std::uint32_t top) { return mipOffset(h, h.mipCount) - mipOffset(h, top); }

}  // namespace

// Loaded mips wait here for the render thread.
struct SceneRenderer::StreamInbox {
    struct Item {
        std::size_t texture = 0;
        std::uint64_t version = 0;
        std::uint32_t top = 0;
        std::uint32_t end = 0;
        GpuBuffer staging;  // Filled where it was read, so the render thread copies nothing.
        bool good = false;
    };
    std::mutex mutex;
    std::condition_variable idle;
    std::vector<Item> items;
    int working = 0;

    static void read(VulkanContext& vk, const TextureFile& file, Item& item) {
        const std::uint32_t count = item.end - item.top;
        item.good = vk.createBuffer(file.bytes(item.top, count), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, item.staging) && file.read(item.top, count, item.staging.mapped);
    }
};

VkImageView SceneRenderer::textureView(int id) {
    if (id < 0 || id >= static_cast<int>(textures_.size())) return VK_NULL_HANDLE;
    streams_[static_cast<std::size_t>(id)].pinned = true;
    return textures_[static_cast<std::size_t>(id)].view;
}

// Replaces the image of a texture by one with more or fewer mips. What both have is copied on the GPU.
bool SceneRenderer::resizeTexture(VkCommandBuffer cmd, std::size_t i, std::uint32_t top, GpuBuffer* staging) {
    const TextureAsset& t = assets_->textures()[i];
    const OgtHeader h = shapeOf(t);
    Stream& s = streams_[i];
    GpuImage& old = textures_[i];
    ImageDesc d;
    d.format = old.format;
    d.width = std::max(1u, h.width >> top);
    d.height = std::max(1u, h.height >> top);
    d.mips = h.mipCount - top;
    d.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    GpuImage fresh;
    if (!vk_->createImage(d, fresh)) return false;
    imageBarrier(cmd, old.handle, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kReaders, VK_ACCESS_2_SHADER_READ_BIT, kCopy, VK_ACCESS_2_TRANSFER_READ_BIT);
    imageBarrier(cmd, fresh.handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, kCopy, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const auto extent = [&](std::uint32_t mip) { return VkExtent3D{std::max(1u, h.width >> mip), std::max(1u, h.height >> mip), 1}; };
    std::vector<VkBufferImageCopy> fromBuffer;
    std::vector<VkImageCopy> fromImage;
    for (std::uint32_t mip = top; mip < h.mipCount; ++mip) {
        if (mip < s.top) {
            VkBufferImageCopy c{};
            c.bufferOffset = mipOffset(h, mip) - mipOffset(h, top);
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip - top, 0, 1};
            c.imageExtent = extent(mip);
            fromBuffer.push_back(c);
        } else {
            VkImageCopy c{};
            c.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip - s.top, 0, 1};
            c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip - top, 0, 1};
            c.extent = extent(mip);
            fromImage.push_back(c);
        }
    }
    if (!fromBuffer.empty()) vkCmdCopyBufferToImage(cmd, staging->handle, fresh.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<std::uint32_t>(fromBuffer.size()), fromBuffer.data());
    vkCmdCopyImage(cmd, old.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, fresh.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<std::uint32_t>(fromImage.size()), fromImage.data());
    // The interface may still draw the old one this frame.
    imageBarrier(cmd, old.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCopy, VK_ACCESS_2_TRANSFER_READ_BIT, kReaders, VK_ACCESS_2_SHADER_READ_BIT);
    imageBarrier(cmd, fresh.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCopy, VK_ACCESS_2_TRANSFER_WRITE_BIT, kReaders, VK_ACCESS_2_SHADER_READ_BIT);
    vk_->retire(old);
    old = fresh;
    s.top = top;
    for (Frame& f : frames_) f.texturesWritten = std::min(f.texturesWritten, static_cast<std::uint32_t>(i));
    if (s.pinned) ++outputVersion_;
    return true;
}

// What the shader saw some frames ago, as pixels per repeat of the texture for every texture.
void SceneRenderer::readWishes(const Frame& frame) {
    const auto* seen = reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(frame.buffers[StatsReadback].mapped) + sizeof(GpuStats));
    const std::size_t count = std::min<std::size_t>(frame.wishes, materialMaps_.size());
    for (std::size_t m = 0; m < count; ++m) {
        const float byUv = static_cast<float>(seen[m * 2]) / 8;
        const float byMeter = static_cast<float>(seen[m * 2 + 1]) / 8;
        if (byMeter <= 0) continue;
        const MaterialMaps& maps = materialMaps_[m];
        const auto want = [&](const MaterialMaps& of, float pixels) {
            for (const std::uint32_t id : of.maps) {
                if (id >= streams_.size()) continue;
                streams_[id].pixels = std::max(streams_[id].pixels, pixels / std::max(of.uvScale, 1e-4f));
                streams_[id].seen = frameNumber_;
            }
        };
        if (!maps.terrain) want(maps, maps.world ? byMeter : byUv);
        for (std::size_t l = 0; maps.terrain && l < 4; ++l) {
            if (maps.maps4[l] < materialMaps_.size()) want(materialMaps_[maps.maps4[l]], byMeter);
        }
    }
}

void SceneRenderer::streamTextures(VkCommandBuffer cmd) {
    ORANGE_PROFILE("texture streaming");
    const std::vector<TextureAsset>& source = assets_->textures();
    if (streamInbox_ == nullptr) streamInbox_ = std::make_shared<StreamInbox>();

    // How far the finest mip that somebody sees is from the largest one.
    const std::size_t count = std::min(textures_.size(), source.size());
    std::vector<std::uint32_t> need(count, 0);
    std::uint64_t fixed = 0;
    std::uint64_t all = 0;
    const float bias = -std::log2(std::max(static_cast<float>(targetHeight_) / static_cast<float>(std::max(height_, 1u)), 1.0f));
    for (std::size_t i = 0; i < count; ++i) {
        const TextureAsset& t = source[i];
        Stream& s = streams_[i];
        s.streams = t.file != nullptr && s.version == t.version && s.usable;
        const OgtHeader h = shapeOf(t);
        if (!s.streams) {
            fixed += textures_[i].bytes;
            all += textures_[i].bytes;
            continue;
        }
        all += bytesFrom(h, 0);
        if (s.pinned || !settings.textureStreaming) {
            need[i] = 0;
        } else if (s.pixels <= 0) {
            need[i] = t.top;
        } else {
            const float level = std::log2(static_cast<float>(std::max(h.width, h.height)) / s.pixels) + bias;
            need[i] = static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::floor(level)), 0, static_cast<int>(t.top)));
        }
        s.pixels *= 0.97f;  // The wish fades, so it does not flicker with what is hidden for a moment.
        if (s.pixels < 1) s.pixels = 0;
    }

    // Too much for the budget: everything gets one mip less, until it fits.
    const std::uint64_t budget = textureBudget();
    std::uint32_t less = 0;
    const auto total = [&](std::uint32_t b) {
        std::uint64_t sum = fixed;
        for (std::size_t i = 0; i < count; ++i) {
            if (streams_[i].streams) sum += bytesFrom(shapeOf(source[i]), std::min(need[i] + b, source[i].top));
        }
        return sum;
    };
    const std::uint64_t wished = total(0);
    while (less < 14 && total(less) > budget) ++less;
    // What is left goes to the textures that are seen from the nearest.
    std::vector<std::uint8_t> spared(count, 0);
    if (less > 0) {
        std::uint64_t sum = total(less);
        std::vector<std::size_t> nearest;
        for (std::size_t i = 0; i < count; ++i) {
            if (streams_[i].streams && need[i] + less - 1 < source[i].top) nearest.push_back(i);
        }
        // Compared in steps, so the choice does not change with every move of the camera.
        const auto rank = [&](std::size_t i) { return static_cast<int>(std::log2(std::max(streams_[i].pixels, 1.0f)) * 2); };
        std::sort(nearest.begin(), nearest.end(), [&](std::size_t a, std::size_t b) { return rank(a) != rank(b) ? rank(a) > rank(b) : a < b; });
        for (const std::size_t i : nearest) {
            const std::uint64_t more = bytesFrom(shapeOf(source[i]), need[i] + less - 1) - bytesFrom(shapeOf(source[i]), std::min(need[i] + less, source[i].top));
            if (sum + more > budget) continue;
            sum += more;
            spared[i] = 1;
        }
    }

    std::uint64_t now = fixed;
    std::uint64_t coming = 0;
    int busy = 0;
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < count; ++i) {
        Stream& s = streams_[i];
        if (!s.streams) continue;
        s.target = std::min(need[i] + less - spared[i], source[i].top);
        now += bytesFrom(shapeOf(source[i]), s.top);
        if (s.loading < s.top) {
            coming += bytesFrom(shapeOf(source[i]), s.loading) - bytesFrom(shapeOf(source[i]), s.top);
            ++busy;
        } else if (s.target < s.top) {
            order.push_back(i);
        }
    }
    // The blurriest first.
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const std::uint32_t x = streams_[a].top - streams_[a].target;
        const std::uint32_t y = streams_[b].top - streams_[b].target;
        return x != y ? x > y : a < b;
    });
    std::uint64_t asked = 0;
    std::vector<StreamInbox::Item> direct;
    for (const std::size_t i : order) {
        if (!waitForAssets && busy >= kLoadsAtOnce) break;
        Stream& s = streams_[i];
        const TextureAsset& t = source[i];
        const std::uint64_t bytes = bytesFrom(shapeOf(t), s.target) - bytesFrom(shapeOf(t), s.top);
        asked += bytes;
        ++busy;
        s.loading = s.target;
        StreamInbox::Item item;
        item.texture = i;
        item.version = t.version;
        item.top = s.target;
        item.end = s.top;
        if (waitForAssets) {
            direct.push_back(std::move(item));
            continue;
        }
        {
            const std::lock_guard lock(streamInbox_->mutex);
            ++streamInbox_->working;
        }
        Jobs::run([inbox = streamInbox_, vk = vk_, file = t.file, item = std::move(item)]() mutable {
            StreamInbox::read(*vk, *file, item);
            const std::lock_guard lock(inbox->mutex);
            inbox->items.push_back(std::move(item));
            --inbox->working;
            inbox->idle.notify_all();
        });
    }

    // Make room, beginning with what was not seen for the longest time.
    if (now + coming + asked > budget) {
        std::vector<std::size_t> spare;
        for (std::size_t i = 0; i < count; ++i) {
            const Stream& s = streams_[i];
            if (s.streams && s.loading >= s.top && s.top < s.target) spare.push_back(i);
        }
        std::sort(spare.begin(), spare.end(), [&](std::size_t a, std::size_t b) { return streams_[a].seen != streams_[b].seen ? streams_[a].seen < streams_[b].seen : a < b; });
        for (const std::size_t i : spare) {
            if (now + coming + asked <= budget) break;
            const std::uint64_t before = bytesFrom(shapeOf(source[i]), streams_[i].top);
            if (!resizeTexture(cmd, i, streams_[i].target, nullptr)) break;
            streams_[i].loading = streams_[i].top;
            now -= before - bytesFrom(shapeOf(source[i]), streams_[i].top);
        }
    }

    // Take in what arrived.
    std::vector<StreamInbox::Item> items;
    if (waitForAssets) {
        Jobs::parallel(direct.size(), [&](std::size_t i) { StreamInbox::read(*vk_, *source[direct[i].texture].file, direct[i]); });
        items = std::move(direct);
    } else {
        const std::lock_guard lock(streamInbox_->mutex);
        std::uint64_t bytes = 0;
        std::size_t taken = 0;
        for (; taken < streamInbox_->items.size() && bytes < kUploadPerFrame; ++taken) bytes += streamInbox_->items[taken].staging.size;
        items.assign(std::make_move_iterator(streamInbox_->items.begin()), std::make_move_iterator(streamInbox_->items.begin() + static_cast<std::ptrdiff_t>(taken)));
        streamInbox_->items.erase(streamInbox_->items.begin(), streamInbox_->items.begin() + static_cast<std::ptrdiff_t>(taken));
    }
    for (StreamInbox::Item& item : items) {
        Stream& s = streams_[item.texture];
        GpuBuffer staging = item.staging;
        vk_->retire(item.staging);  // Once this frame is through.
        if (item.version != s.version) continue;  // Replaced since then.
        s.loading = s.top;
        if (!item.good) {
            ORANGE_ERROR("Cannot read %s", source[item.texture].file->path.string().c_str());
            s.usable = false;
        } else if (item.end != s.top || !resizeTexture(cmd, item.texture, item.top, &staging)) {
            continue;  // Shrunk in the meantime. It is asked for again if it is still wanted.
        } else {
            now += source[item.texture].file->bytes(item.top, item.end - item.top);
        }
        s.loading = s.top;
    }

    stats_.textureBytes = now;
    stats_.textureBytesAll = all;
    stats_.textureBytesWanted = wished;
    stats_.textureBudget = budget;
    stats_.texturesLoading = static_cast<std::uint32_t>(busy + assets_->loading());
    stats_.textureBias = less;
}

void SceneRenderer::stopStreaming() {
    if (streamInbox_ == nullptr) return;
    std::unique_lock lock(streamInbox_->mutex);
    streamInbox_->idle.wait(lock, [&] { return streamInbox_->working == 0; });
    for (StreamInbox::Item& i : streamInbox_->items) vk_->destroyBuffer(i.staging);
    streamInbox_->items.clear();
}

std::uint64_t SceneRenderer::textureBudget() const {
    if (settings.textureMemory > 0) return static_cast<std::uint64_t>(settings.textureMemory) << 20;
    std::uint64_t memory = 0;
    VkPhysicalDeviceMemoryProperties p;
    vkGetPhysicalDeviceMemoryProperties(vk_->physical, &p);
    for (std::uint32_t i = 0; i < p.memoryHeapCount; ++i) {
        if ((p.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) memory = std::max<std::uint64_t>(memory, p.memoryHeaps[i].size);
    }
    return std::max<std::uint64_t>(memory / 3, 256u << 20);
}

}  // namespace orange
