// smsr_vk.h - SMSR 1.0 (Engine\smsr.h) on Vulkan: the picture made twice as large by our own network, in Super Video
// (video.cpp) - the same three passes the Windows engine runs (Linux\tools\build_smsr_spirv.py makes them from the very
// same text). Its pictures are made with MsmVk's MakeImage (and turned to GENERAL by its Settle); everything stays
// GENERAL. Bindings: t0..t8 at 0..8, u0..u3 at 16..19, the network's numbers (a uniform buffer) at 25.
#pragma once
#include <string>
#include "spirv/smsr_spirv.h"
#include "spirv/smsr_weights.h"

class SmsrVk
{
public:
    MsmImage out;                                   // the result: 2w x 2h, GENERAL (R8G8B8A8, or the format asked for)
    int strength = 100;                             // round 88o: the network's detail, percent

    // Its passes, numbers and pictures for w x h pictures. False: not here (the caller scales as before).
    // (Round 88n, the layer: out in the swapchain's own working format, and a descriptor pool for each of `slots`
    // command buffers that may be in flight at once.)
    bool Init(const VkFns &fns, MsmVk &msm, uint32_t pw, uint32_t ph, std::string &why, VkFormat out_format = VK_FORMAT_R8G8B8A8_UNORM, int slots = 1)
    {
        f = fns; w = pw; h = ph;
        VkPhysicalDeviceMemoryProperties mp = {};
        f.vkGetPhysicalDeviceMemoryProperties(f.physical, &mp);
        VkDescriptorSetLayoutBinding b[14] = {};
        for (uint32_t i = 0; i < 9; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        for (uint32_t i = 0; i < 4; ++i) b[9 + i] = {16 + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[13] = {25, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 14; li.pBindings = b;
        if (f.vkCreateDescriptorSetLayout(f.device, &li, nullptr, &set_layout) != VK_SUCCESS) return No(why, "its descriptor layout");
        VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount = 1; pi.pSetLayouts = &set_layout; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &range;
        if (f.vkCreatePipelineLayout(f.device, &pi, nullptr, &layout) != VK_SUCCESS) return No(why, "its pipeline layout");
        // (Round 88o: five - the head, each body layer its own, the tail: smsr_spirv.h's order.)
        VkPipeline *pipes[5] = {&head, &body[0], &body[1], &body[2], &tail};
        for (int i = 0; i < 5; ++i)
        {
            const SmsrSpirvPass &pass = kSmsrSpirv[i];
            VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = pass.bytes; mi.pCode = pass.code;
            VkShaderModule module = VK_NULL_HANDLE;
            if (f.vkCreateShaderModule(f.device, &mi, nullptr, &module) != VK_SUCCESS) return No(why, pass.name);
            VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, pass.name, nullptr};
            ci.layout = layout;
            const VkResult made = f.vkCreateComputePipelines(f.device, VK_NULL_HANDLE, 1, &ci, nullptr, pipes[i]);
            f.vkDestroyShaderModule(f.device, module, nullptr);
            if (made != VK_SUCCESS) return No(why, pass.name);
        }
        // The network's numbers: a uniform buffer the processor writes once.
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = sizeof(kSmsrWeights); bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (f.vkCreateBuffer(f.device, &bi, nullptr, &weights) != VK_SUCCESS) return No(why, "its numbers");
        VkMemoryRequirements req = {};
        f.vkGetBufferMemoryRequirements(f.device, weights, &req);
        const VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t type = UINT32_MAX;
        for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & need) == need) type = i;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        void *mapped = nullptr;
        if (type == UINT32_MAX || f.vkAllocateMemory(f.device, &ai, nullptr, &weights_memory) != VK_SUCCESS ||
            f.vkBindBufferMemory(f.device, weights, weights_memory, 0) != VK_SUCCESS ||
            f.vkMapMemory(f.device, weights_memory, 0, sizeof(kSmsrWeights), 0, &mapped) != VK_SUCCESS) return No(why, "its numbers' memory");
        memcpy(mapped, kSmsrWeights, sizeof(kSmsrWeights));
        f.vkUnmapMemory(f.device, weights_memory);
        VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSets * 9}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSets * 4},
                                         {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSets}};
        VkDescriptorPoolCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        di.maxSets = kSets; di.poolSizeCount = 3; di.pPoolSizes = sizes;
        pools.assign(static_cast<size_t>(std::max(1, slots)), VK_NULL_HANDLE);
        for (auto &one : pools)
            if (f.vkCreateDescriptorPool(f.device, &di, nullptr, &one) != VK_SUCCESS) return No(why, "its descriptor pool");
        pool = pools[0];
        for (auto &set : feat)
            for (auto &image : set)
                if (!msm.MakeImage(w, h, VK_FORMAT_R16G16B16A16_SFLOAT, image)) return No(why, "its working pictures");
        if (!msm.MakeImage(w * 2, h * 2, out_format, out)) return No(why, "its result");
        return true;
    }

    // Before a command buffer's first Run: the descriptor sets of the last one given back (it is done).
    void Begin(int slot = 0)
    {
        if (pools.empty()) return;
        pool = pools[static_cast<size_t>(slot) % pools.size()];
        f.vkResetDescriptorPool(f.device, pool, 0);
    }

    // pic (GENERAL, sampled) into out at twice its size. Waits for whatever came before it (a pass, a copy).
    void Run(VkCommandBuffer cb, const MsmImage &pic)
    {
        Barrier(cb);
        const MsmImage *none[8] = {};
        Pass(cb, head, none, &pic, feat[0], 0);
        const int from[3] = {0, 1, 2}, into[3] = {1, 2, 1};
        for (int layer = 0; layer < 3; ++layer)
        {
            const MsmImage *reads[8] = {&feat[from[layer]][0], &feat[from[layer]][1], &feat[from[layer]][2], &feat[from[layer]][3]};
            Pass(cb, body[layer], reads, &pic, feat[into[layer]], layer);
        }
        const MsmImage *reads[8] = {&feat[1][0], &feat[1][1], &feat[1][2], &feat[1][3], &feat[0][0], &feat[0][1], &feat[0][2], &feat[0][3]};
        const MsmImage outs[4] = {out, out, out, out};
        Pass(cb, tail, reads, &pic, outs, 0);
    }

    void Destroy(MsmVk &msm)
    {
        for (auto &set : feat) for (auto &image : set) msm.Free(image);
        msm.Free(out);
        for (VkPipeline *p : {&head, &body[0], &body[1], &body[2], &tail}) if (*p) { f.vkDestroyPipeline(f.device, *p, nullptr); *p = VK_NULL_HANDLE; }
        for (auto &one : pools) if (one) f.vkDestroyDescriptorPool(f.device, one, nullptr);
        pools.clear();
        if (layout) f.vkDestroyPipelineLayout(f.device, layout, nullptr);
        if (set_layout) f.vkDestroyDescriptorSetLayout(f.device, set_layout, nullptr);
        if (weights) f.vkDestroyBuffer(f.device, weights, nullptr);
        if (weights_memory) f.vkFreeMemory(f.device, weights_memory, nullptr);
        pool = VK_NULL_HANDLE; layout = VK_NULL_HANDLE; set_layout = VK_NULL_HANDLE; weights = VK_NULL_HANDLE; weights_memory = VK_NULL_HANDLE;
    }

private:
    static constexpr uint32_t kSets = 64;           // five a picture: twelve pictures a command buffer at most
    VkFns f;
    uint32_t w = 0, h = 0;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline head = VK_NULL_HANDLE, body[3] = {}, tail = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;           // the one Begin picked
    std::vector<VkDescriptorPool> pools;
    VkBuffer weights = VK_NULL_HANDLE;
    VkDeviceMemory weights_memory = VK_NULL_HANDLE;
    MsmImage feat[3][4];

    static bool No(std::string &why, const char *what) { why = std::string("SMSR: ") + what; return false; }

    void Barrier(VkCommandBuffer cb)
    {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // One pass: reads (empty places get a picture of its own - never read), the picture at t8, four writes.
    void Pass(VkCommandBuffer cb, VkPipeline pipe, const MsmImage *const reads[8], const MsmImage *pic, const MsmImage writes[4], int layer)
    {
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &set_layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (f.vkAllocateDescriptorSets(f.device, &ai, &set) != VK_SUCCESS) return;
        VkDescriptorImageInfo images[13] = {};
        VkWriteDescriptorSet wr[14] = {};
        for (uint32_t i = 0; i < 13; ++i)
        {
            const MsmImage *image = i < 8 ? (reads[i] ? reads[i] : &feat[2][i % 4]) : i == 8 ? pic : &writes[i - 9];
            images[i].imageView = image->view; images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            wr[i].dstSet = set; wr[i].dstBinding = i < 9 ? i : 16 + (i - 9); wr[i].descriptorCount = 1;
            wr[i].descriptorType = i < 9 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            wr[i].pImageInfo = &images[i];
        }
        VkDescriptorBufferInfo buffer = {weights, 0, sizeof(kSmsrWeights)};
        wr[13] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr[13].dstSet = set; wr[13].dstBinding = 25; wr[13].descriptorCount = 1;
        wr[13].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[13].pBufferInfo = &buffer;
        f.vkUpdateDescriptorSets(f.device, 14, wr, 0, nullptr);
        const int32_t numbers[8] = {0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h), layer, std::clamp(strength, 0, 200), 0, 0};
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        f.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(numbers), numbers);
        f.vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
        Barrier(cb);
    }
};
