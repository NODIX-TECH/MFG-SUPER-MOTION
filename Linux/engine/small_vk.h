// small_vk.h - 1.1.6: a real frame's brightness, 320 across, read by the processor (small_vk.hlsl). One pass into a buffer both see;
// `slots` of them, one for each command buffer that may be on its way at once.
#pragma once
#include "vk_fns.h"
#include "msm_vk.h"
#include "spirv/small_spirv.h"
#include <algorithm>
#include <cmath>

class SmallVk
{
public:
    static constexpr int kSlots = 4;
    uint32_t w = 0, h = 0;                      // of the small picture

    bool ok() const { return ready; }
    const unsigned char *Seen(int slot) const { return mapped[slot]; }      // (once the slot's command buffer is done)

    // For frames of fw x fh, read between their pixels in `format`. False: not on this card.
    bool Init(const VkFns &fns, uint32_t fw, uint32_t fh, VkFormat format)
    {
        f = fns;
        VkFormatProperties props = {};
        f.vkGetPhysicalDeviceFormatProperties(f.physical, format, &props);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((props.optimalTilingFeatures & need) != need) return false;
        full_w = fw; full_h = fh;
        w = 320; h = std::max(36u, static_cast<uint32_t>(std::lround(320.0 * fh / fw)));
        VkDescriptorSetLayoutBinding b[3] = {};
        b[0] = {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {16, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[2] = {32, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 3; li.pBindings = b;
        if (f.vkCreateDescriptorSetLayout(f.device, &li, nullptr, &set_layout) != VK_SUCCESS) return No();
        VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1; pl.pSetLayouts = &set_layout; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &range;
        if (f.vkCreatePipelineLayout(f.device, &pl, nullptr, &layout) != VK_SUCCESS) return No();
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = sizeof(kSpvSmallLuma); mi.pCode = kSpvSmallLuma;
        VkShaderModule module = VK_NULL_HANDLE;
        if (f.vkCreateShaderModule(f.device, &mi, nullptr, &module) != VK_SUCCESS) return No();
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "SmallLumaMain", nullptr};
        ci.layout = layout;
        const VkResult made = f.vkCreateComputePipelines(f.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
        f.vkDestroyShaderModule(f.device, module, nullptr);
        if (made != VK_SUCCESS) return No();
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (f.vkCreateSampler(f.device, &si, nullptr, &sampler) != VK_SUCCESS) return No();
        VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSlots}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSlots}, {VK_DESCRIPTOR_TYPE_SAMPLER, kSlots}};
        VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets = kSlots; pi.poolSizeCount = 3; pi.pPoolSizes = sizes;
        if (f.vkCreateDescriptorPool(f.device, &pi, nullptr, &pool) != VK_SUCCESS) return No();
        VkPhysicalDeviceMemoryProperties mp = {};
        f.vkGetPhysicalDeviceMemoryProperties(f.physical, &mp);
        for (int i = 0; i < kSlots; ++i)
        {
            VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size = static_cast<VkDeviceSize>(w) * h; bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (f.vkCreateBuffer(f.device, &bi, nullptr, &buffer[i]) != VK_SUCCESS) return No();
            VkMemoryRequirements req = {};
            f.vkGetBufferMemoryRequirements(f.device, buffer[i], &req);
            const VkMemoryPropertyFlags seen = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            uint32_t type = UINT32_MAX;
            for (const VkMemoryPropertyFlags want : {seen | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, seen})
                for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
                    if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & want) == want) type = t;
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size; ai.memoryTypeIndex = type;
            void *at = nullptr;
            if (type == UINT32_MAX || f.vkAllocateMemory(f.device, &ai, nullptr, &memory[i]) != VK_SUCCESS || f.vkBindBufferMemory(f.device, buffer[i], memory[i], 0) != VK_SUCCESS ||
                f.vkMapMemory(f.device, memory[i], 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS) return No();
            mapped[i] = static_cast<unsigned char *>(at);
            VkDescriptorSetAllocateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            di.descriptorPool = pool; di.descriptorSetCount = 1; di.pSetLayouts = &set_layout;
            if (f.vkAllocateDescriptorSets(f.device, &di, &set[i]) != VK_SUCCESS) return No();
        }
        ready = true;
        return true;
    }

    // `frame` (GENERAL) into the slot's buffer. The slot's last command buffer is done; what wrote the frame is waited for by the caller.
    void Record(VkCommandBuffer cb, const MsmImage &frame, int slot)
    {
        VkDescriptorImageInfo image = {VK_NULL_HANDLE, frame.view, VK_IMAGE_LAYOUT_GENERAL}, how = {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        VkDescriptorBufferInfo into = {buffer[slot], 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr[3] = {};
        wr[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set[slot], 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &image, nullptr, nullptr};
        wr[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set[slot], 16, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &into, nullptr};
        wr[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set[slot], 32, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &how, nullptr, nullptr};
        f.vkUpdateDescriptorSets(f.device, 3, wr, 0, nullptr);
        // (A tap reads two pixels each way: as many as it takes to read every pixel once.)
        auto taps = [](uint32_t full, uint32_t small) { return std::clamp((full + 2 * small - 1) / (2 * small), 1u, 8u); };
        const uint32_t numbers[4] = {w, h, taps(full_w, w), taps(full_h, h)};
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set[slot], 0, nullptr);
        f.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(numbers), numbers);
        f.vkCmdDispatch(cb, (w / 4 + 7) / 8, (h + 7) / 8, 1);
    }

    // Everything. The device must be done with it.
    void Destroy()
    {
        if (!f.device) return;
        for (int i = 0; i < kSlots; ++i)
        {
            if (memory[i]) f.vkFreeMemory(f.device, memory[i], nullptr);
            if (buffer[i]) f.vkDestroyBuffer(f.device, buffer[i], nullptr);
            memory[i] = VK_NULL_HANDLE; buffer[i] = VK_NULL_HANDLE; mapped[i] = nullptr; set[i] = VK_NULL_HANDLE;
        }
        if (pool) f.vkDestroyDescriptorPool(f.device, pool, nullptr);
        if (sampler) f.vkDestroySampler(f.device, sampler, nullptr);
        if (pipe) f.vkDestroyPipeline(f.device, pipe, nullptr);
        if (layout) f.vkDestroyPipelineLayout(f.device, layout, nullptr);
        if (set_layout) f.vkDestroyDescriptorSetLayout(f.device, set_layout, nullptr);
        pool = VK_NULL_HANDLE; sampler = VK_NULL_HANDLE; pipe = VK_NULL_HANDLE; layout = VK_NULL_HANDLE; set_layout = VK_NULL_HANDLE;
        ready = false;
    }

private:
    VkFns f;
    bool ready = false;
    uint32_t full_w = 0, full_h = 0;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set[kSlots] = {};
    VkBuffer buffer[kSlots] = {};
    VkDeviceMemory memory[kSlots] = {};
    unsigned char *mapped[kSlots] = {};

    bool No() { Destroy(); return false; }
};
