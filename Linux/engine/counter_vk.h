// counter_vk.h - the FPS counter in the frame, for the Linux layer (1.1.4: the Windows engine's Console card,
// Engine\lf_counter.inl, "FPS counter" in the app - its size, its corner, "Advanced" with the frame time line).
//
// As on Windows it is drawn into the frames themselves, just before they are shown - no window of its own over the
// game (a compositor would then blend the two for every frame). The card is drawn on the CPU (counter_card.h) only when
// what it says changes, into the next of a few slots of a buffer the card reads (Publish); then, for each frame, where
// the card goes the frame's own bits are copied out into a small picture of the layer's (the patch), the card is
// blended onto them by a compute pass (counter_vk.hlsl - in the frame's own format: 8-bit, 10-bit, HDR10 or scRGB) and
// they are copied back (Stamp). Only copies and a compute pass - what the layer already asks of a swapchain - and only
// where the card is. The frames SMFG makes the next frames from are taken before it: the card is never in its input.
// Two patches: one for the game's thread (its real frames), one for the presenter's (the frames between).
#pragma once
#include "vk_fns.h"
#include "counter_card.h"
#include "spirv/counter_spirv.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>

class CounterVk
{
public:
    static constexpr int kSlots = 6, kMargin = 12;

    bool ok() const { return ready; }

    // Made for frames of `format` in `space` (once). False: it cannot draw on these frames (said in `say`).
    bool Init(const VkFns &fns, VkFormat format, VkColorSpaceKHR space, const std::function<void(const char *)> &say)
    {
        if (made) return ready;
        made = true;
        f = fns;
        char line[200];
        switch (format)
        {
        case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: packing = 0; break;
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB:
        case VK_FORMAT_A8B8G8R8_UNORM_PACK32: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: packing = 1; break;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: packing = 2; break;
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32: packing = 3; break;
        case VK_FORMAT_R16G16B16A16_SFLOAT: wide = true; packing = 4; break;
        default:
            snprintf(line, sizeof(line), "[counter] the frames' format (%d) is not one it draws on - no FPS counter", format);
            say(line);
            return false;
        }
        // What the card's colours are in these frames (lf_counter.inl's PSMain): HDR10's PQ or scRGB's light, white at 203 nits
        // (1.0 is 80; the layer is not told the desktop's own SDR white) - in any other space the codes as they are.
        white = 203.0f / 80.0f;
        encoding = space == VK_COLOR_SPACE_HDR10_ST2084_EXT ? 1 : space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? 2 : 0;
        auto fail = [&](const char *what) {
            snprintf(line, sizeof(line), "[counter] no FPS counter: %s could not be made", what);
            say(line);
            Destroy();
            return false;
        };
        VkPhysicalDeviceMemoryProperties memory = {};
        f.vkGetPhysicalDeviceMemoryProperties(f.physical, &memory);
        // The card's slots: what the CPU writes and the pass reads, in memory both see.
        slot_bytes = static_cast<VkDeviceSize>(CounterCard::kMaxW) * CounterCard::kMaxH * 4;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = slot_bytes * kSlots; bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (f.vkCreateBuffer(f.device, &bi, nullptr, &card) != VK_SUCCESS) return fail("its card buffer");
        VkMemoryRequirements req = {};
        f.vkGetBufferMemoryRequirements(f.device, card, &req);
        const VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < memory.memoryTypeCount && type == UINT32_MAX; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (memory.memoryTypes[t].propertyFlags & need) == need) type = t;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        void *at = nullptr;
        if (type == UINT32_MAX || f.vkAllocateMemory(f.device, &ai, nullptr, &card_memory) != VK_SUCCESS ||
            f.vkBindBufferMemory(f.device, card, card_memory, 0) != VK_SUCCESS ||
            f.vkMapMemory(f.device, card_memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS) return fail("its card buffer");
        mapped = static_cast<unsigned char *>(at);
        // The pass.
        VkDescriptorSetLayoutBinding b[2] = {};
        b[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 2; li.pBindings = b;
        if (f.vkCreateDescriptorSetLayout(f.device, &li, nullptr, &set_layout) != VK_SUCCESS) return fail("its descriptor layout");
        VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Numbers)};
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1; pl.pSetLayouts = &set_layout; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &range;
        if (f.vkCreatePipelineLayout(f.device, &pl, nullptr, &layout) != VK_SUCCESS) return fail("its pipeline layout");
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = wide ? sizeof(kSpvCounterStampWide) : sizeof(kSpvCounterStamp);
        mi.pCode = wide ? kSpvCounterStampWide : kSpvCounterStamp;
        VkShaderModule module = VK_NULL_HANDLE;
        if (f.vkCreateShaderModule(f.device, &mi, nullptr, &module) != VK_SUCCESS) return fail("its shader");
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "StampMain", nullptr};
        ci.layout = layout;
        const VkResult made_pipe = f.vkCreateComputePipelines(f.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
        f.vkDestroyShaderModule(f.device, module, nullptr);
        if (made_pipe != VK_SUCCESS) return fail("its pipeline");
        VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}};
        VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = 2; pi.poolSizeCount = 2; pi.pPoolSizes = sizes;
        if (f.vkCreateDescriptorPool(f.device, &pi, nullptr, &pool) != VK_SUCCESS) return fail("its descriptor pool");
        // The two patches: the frame's bits as they are (R32_UINT for 32 bits a pixel - a copy keeps them as they are
        // between formats of one size), RGBA16F for scRGB.
        for (Patch &p : patch)
        {
            VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ii.imageType = VK_IMAGE_TYPE_2D; ii.format = wide ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R32_UINT;
            ii.extent = {static_cast<uint32_t>(CounterCard::kMaxW), static_cast<uint32_t>(CounterCard::kMaxH), 1};
            ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (f.vkCreateImage(f.device, &ii, nullptr, &p.image) != VK_SUCCESS) return fail("its patch");
            f.vkGetImageMemoryRequirements(f.device, p.image, &req);
            type = UINT32_MAX;
            for (uint32_t t = 0; t < memory.memoryTypeCount && type == UINT32_MAX; ++t)
                if ((req.memoryTypeBits & (1u << t)) && (memory.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = t;
            for (uint32_t t = 0; t < memory.memoryTypeCount && type == UINT32_MAX; ++t)
                if (req.memoryTypeBits & (1u << t)) type = t;
            ai.allocationSize = req.size; ai.memoryTypeIndex = type;
            if (type == UINT32_MAX || f.vkAllocateMemory(f.device, &ai, nullptr, &p.memory) != VK_SUCCESS ||
                f.vkBindImageMemory(f.device, p.image, p.memory, 0) != VK_SUCCESS) return fail("its patch");
            VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = p.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ii.format;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (f.vkCreateImageView(f.device, &vi, nullptr, &p.view) != VK_SUCCESS) return fail("its patch");
            VkDescriptorSetAllocateInfo si = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            si.descriptorPool = pool; si.descriptorSetCount = 1; si.pSetLayouts = &set_layout;
            if (f.vkAllocateDescriptorSets(f.device, &si, &p.set) != VK_SUCCESS) return fail("its descriptor sets");
            VkDescriptorBufferInfo bin = {card, 0, VK_WHOLE_SIZE};
            VkDescriptorImageInfo iin = {VK_NULL_HANDLE, p.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[2] = {};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bin, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, p.set, 16, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &iin, nullptr, nullptr};
            f.vkUpdateDescriptorSets(f.device, 2, w, 0, nullptr);
        }
        ready = true;
        return true;
    }

    // The card into the next slot, then the one stamped from. One thread at a time (the game's).
    void Publish(const CounterCard &c)
    {
        if (!ready || c.w <= 0 || c.h <= 0) return;
        const int next = (published.load(std::memory_order_relaxed) + 1) % kSlots;
        unsigned char *to = mapped + slot_bytes * next;
        for (int y = 0; y < c.h; ++y)
            memcpy(to + static_cast<size_t>(y) * c.w * 4, c.rgba.data() + static_cast<size_t>(y) * CounterCard::kMaxW, static_cast<size_t>(c.w) * 4);
        slot_w[next] = static_cast<uint32_t>(c.w); slot_h[next] = static_cast<uint32_t>(c.h);
        published.store(next, std::memory_order_release);
    }

    // Whether a card is there to put on a frame iw x ih.
    bool Fits(uint32_t iw, uint32_t ih) const
    {
        const int slot = ready ? published.load(std::memory_order_acquire) : -1;
        return slot >= 0 && slot_w[slot] + kMargin <= iw && slot_h[slot] + kMargin <= ih;
    }

    // The card onto `image` (iw x ih, in `from`: TRANSFER_SRC_OPTIMAL or TRANSFER_DST_OPTIMAL) at `corner` (0 top left,
    // 1 top right, 2 bottom left, 3 bottom right), recorded into cb; the image is left TRANSFER_DST_OPTIMAL. which: the
    // patch, 0 for the game's thread, 1 for the presenter's. False: nothing recorded, the image as it was.
    bool Stamp(VkCommandBuffer cb, VkImage image, VkImageLayout from, uint32_t iw, uint32_t ih, int corner, int which)
    {
        if (!Fits(iw, ih)) return false;
        const int slot = published.load(std::memory_order_acquire);
        const uint32_t w = slot_w[slot], h = slot_h[slot];
        const int32_t x = std::clamp<int32_t>((corner & 1) ? static_cast<int32_t>(iw - w) - kMargin : kMargin, 0, static_cast<int32_t>(iw - w));
        const int32_t y = std::clamp<int32_t>((corner & 2) ? static_cast<int32_t>(ih - h) - kMargin : kMargin, 0, static_cast<int32_t>(ih - h));
        Patch &p = patch[which & 1];
        if (from == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
            Barrier(cb, image, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        Barrier(cb, p.image, p.laid ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        p.laid = true;
        VkImageCopy out = {};
        out.srcSubresource = out.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        out.srcOffset = {x, y, 0}; out.extent = {w, h, 1};
        f.vkCmdCopyImage(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p.image, VK_IMAGE_LAYOUT_GENERAL, 1, &out);
        Barrier(cb, p.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &p.set, 0, nullptr);
        const Numbers n = {w, h, static_cast<uint32_t>(slot_bytes * slot), packing, encoding, white};
        f.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(n), &n);
        f.vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
        Barrier(cb, p.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        Barrier(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageCopy back = {};
        back.srcSubresource = back.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        back.dstOffset = {x, y, 0}; back.extent = {w, h, 1};
        f.vkCmdCopyImage(cb, p.image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &back);
        return true;
    }

    // Tests (the layer's MFGSM_COUNTER_PROOF): the game thread's patch as its last stamp left it - the card on the frame,
    // in the frame's own bits - copied into `buffer` (w x h, 4 bytes a pixel; RGBA16F frames 8). how: the packing (4:
    // RGBA16F). False: none.
    bool ReadBack(VkCommandBuffer cb, VkBuffer buffer, uint32_t &w, uint32_t &h, uint32_t &how) const
    {
        const int slot = ready ? published.load(std::memory_order_acquire) : -1;
        if (slot < 0 || !patch[0].laid) return false;
        w = slot_w[slot]; h = slot_h[slot]; how = packing;
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        VkBufferImageCopy region = {};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w, h, 1};
        f.vkCmdCopyImageToBuffer(cb, patch[0].image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &region);
        return true;
    }

    // Everything. The device must be done with it.
    void Destroy()
    {
        if (!f.device) return;
        for (Patch &p : patch)
        {
            if (p.view) f.vkDestroyImageView(f.device, p.view, nullptr);
            if (p.image) f.vkDestroyImage(f.device, p.image, nullptr);
            if (p.memory) f.vkFreeMemory(f.device, p.memory, nullptr);
            p = Patch();
        }
        if (pool) f.vkDestroyDescriptorPool(f.device, pool, nullptr);
        if (pipe) f.vkDestroyPipeline(f.device, pipe, nullptr);
        if (layout) f.vkDestroyPipelineLayout(f.device, layout, nullptr);
        if (set_layout) f.vkDestroyDescriptorSetLayout(f.device, set_layout, nullptr);
        if (card) f.vkDestroyBuffer(f.device, card, nullptr);
        if (card_memory) f.vkFreeMemory(f.device, card_memory, nullptr);
        pool = VK_NULL_HANDLE; pipe = VK_NULL_HANDLE; layout = VK_NULL_HANDLE; set_layout = VK_NULL_HANDLE;
        card = VK_NULL_HANDLE; card_memory = VK_NULL_HANDLE; mapped = nullptr;
        ready = false;
    }

private:
    struct Numbers { uint32_t w, h, base, packing, encoding; float white; };
    struct Patch
    {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        bool laid = false;                  // in GENERAL (its first use moves it there)
    };

    void Barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                 VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
    {
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = src; b.dstAccessMask = dst; b.oldLayout = from; b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        f.vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    VkFns f;
    bool made = false, ready = false, wide = false;
    uint32_t packing = 0, encoding = 0;
    float white = 1.0f;
    VkBuffer card = VK_NULL_HANDLE;
    VkDeviceMemory card_memory = VK_NULL_HANDLE;
    unsigned char *mapped = nullptr;
    VkDeviceSize slot_bytes = 0;
    uint32_t slot_w[kSlots] = {}, slot_h[kSlots] = {};
    std::atomic<int> published{-1};
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    Patch patch[2];
};
