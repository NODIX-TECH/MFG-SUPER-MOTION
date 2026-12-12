// vk_fns.h - the Vulkan calls the Linux engine makes, as one table of pointers. In the layer (layer.cpp) they are the
// next layer's (vkGetDeviceProcAddr down the chain); in the tests, the loader's. msm_vk.h and layer.cpp call only these.
#pragma once
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#define MFGSM_DEVICE_FNS(X) \
    X(vkGetDeviceQueue) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkQueuePresentKHR) X(vkDeviceWaitIdle) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkCreateImageView) X(vkDestroyImageView) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkCreateSampler) X(vkDestroySampler) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkFreeCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) X(vkCmdPipelineBarrier) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateGraphicsPipelines) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdDraw) \
    X(vkCmdCopyImage) X(vkCmdBlitImage) X(vkCmdClearColorImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyBufferToImage) \
    X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) X(vkGetFenceStatus) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR)

#define MFGSM_INSTANCE_FNS(X) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)

struct VkFns
{
#define MFGSM_MEMBER(name) PFN_##name name = nullptr;
    MFGSM_DEVICE_FNS(MFGSM_MEMBER)
    MFGSM_INSTANCE_FNS(MFGSM_MEMBER)
#undef MFGSM_MEMBER
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    const char *missing = nullptr;      // round 88: the first call the driver did not give (for the log)
};

// Fill the table: device calls from `gdpa`, instance calls from `gipa`. False when one is missing.
static bool VkFnsLoad(VkFns &f, VkInstance instance, VkDevice device, PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa)
{
    bool whole = true;
#define MFGSM_DEVICE_LOAD(name) f.name = reinterpret_cast<PFN_##name>(gdpa(device, #name)); if (!f.name) { if (whole) f.missing = #name; whole = false; }
#define MFGSM_INSTANCE_LOAD(name) f.name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); if (!f.name) { if (whole) f.missing = #name; whole = false; }
    MFGSM_DEVICE_FNS(MFGSM_DEVICE_LOAD)
    MFGSM_INSTANCE_FNS(MFGSM_INSTANCE_LOAD)
#undef MFGSM_DEVICE_LOAD
#undef MFGSM_INSTANCE_LOAD
    f.device = device;
    return whole;
}
