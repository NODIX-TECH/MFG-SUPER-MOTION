// smai_card.h (1.1.6) - what SMAI's network (smai_vk.h) may use of a card, asked for where the device is made: calculating in half floats
// (shaderFloat16), and the matrix units (VK_KHR_cooperative_matrix with sixteen by sixteen by sixteen half floats, which also needs half floats in
// the buffers and Vulkan's own memory model). A game has often turned some of this on itself: what is in its list already is turned on there -
// the same structure may not be in the list twice.
#pragma once
#include "vk_fns.h"
#include <algorithm>
#include <cstring>
#include <vector>

struct SmaiCard
{
    bool half_floats = false, matrix_units = false;     // what will be asked for (after Look), and - the device made - what is there
    bool ai_cores = false;                              // a card of its own with AI cores that are not used here: SMAI's full network by "Auto" too

    // As the app tells them on Windows: Radeon RX 7000 and 9000, Intel Arc. (NVIDIA's are the matrix units.)
    static bool Named(const char *name)
    {
        if (strstr(name, "Arc")) return true;
        for (const char *at = name; (at = strstr(at, "RX ")) != nullptr; at += 3)
            if ((at[3] == '7' || at[3] == '9') && at[4] >= '0' && at[4] <= '9' && at[5] >= '0' && at[5] <= '9' && at[6] >= '0' && at[6] <= '9') return true;
        return strstr(name, "NAVI3") || strstr(name, "NAVI4");
    }

    // What the card has. extensions: what the game names itself, so that none is named twice.
    void Look(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical, const char *const *extensions, uint32_t extension_count)
    {
        half_floats = matrix_units = ai_cores = false;
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
        auto features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(gipa(instance, "vkGetPhysicalDeviceFeatures2"));
        if (!features2) features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(gipa(instance, "vkGetPhysicalDeviceFeatures2KHR"));
        auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2"));
        if (!properties2) properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
        const auto listed = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(gipa(instance, "vkEnumerateDeviceExtensionProperties"));
        const auto shapes = reinterpret_cast<PFN_vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR>(gipa(instance, "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR"));
        if (!properties || !features2 || !properties2 || !listed) return;
        VkPhysicalDeviceProperties card = {};
        properties(physical, &card);
        // (Half floats are in Vulkan itself from 1.2 on; before it an extension that few cards of today are without.)
        if (card.apiVersion < VK_API_VERSION_1_2) return;
        bool matrix_named = false;
        {
            uint32_t n = 0;
            listed(physical, nullptr, &n, nullptr);
            std::vector<VkExtensionProperties> all(n);
            listed(physical, nullptr, &n, all.data());
            for (const VkExtensionProperties &e : all) if (!strcmp(e.extensionName, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME)) matrix_named = true;
        }
        VkPhysicalDeviceCooperativeMatrixFeaturesKHR units = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
        VkPhysicalDeviceVulkanMemoryModelFeatures model = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES};
        VkPhysicalDevice16BitStorageFeatures stored = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES, &model};
        VkPhysicalDeviceShaderFloat16Int8Features halves = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES, &stored};
        VkPhysicalDeviceFeatures2 has = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &halves};
        if (matrix_named) model.pNext = &units;
        features2(physical, &has);
        half_floats = halves.shaderFloat16 == VK_TRUE;
        ai_cores = half_floats && card.vendorID != 0x10DE && card.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU && Named(card.deviceName);
        // The matrix units: only where they have been tried - NVIDIA's, a subgroup of 32 to a matrix.
        if (!half_floats || !matrix_named || !units.cooperativeMatrix || !stored.storageBuffer16BitAccess || !model.vulkanMemoryModel || !shapes || card.vendorID != 0x10DE || card.apiVersion < VK_API_VERSION_1_3) return;
        VkPhysicalDeviceSubgroupProperties groups = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceProperties2 more = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &groups};
        properties2(physical, &more);
        if (groups.subgroupSize != 32) return;
        uint32_t n = 0;
        shapes(physical, &n, nullptr);
        VkCooperativeMatrixPropertiesKHR none = {};
        none.sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR;
        std::vector<VkCooperativeMatrixPropertiesKHR> all(n, none);
        shapes(physical, &n, all.data());
        for (const VkCooperativeMatrixPropertiesKHR &p : all)
            if (p.MSize == 16 && p.NSize == 16 && p.KSize == 16 && p.AType == VK_COMPONENT_TYPE_FLOAT16_KHR && p.BType == VK_COMPONENT_TYPE_FLOAT16_KHR && p.CType == VK_COMPONENT_TYPE_FLOAT16_KHR &&
                p.ResultType == VK_COMPONENT_TYPE_FLOAT16_KHR && p.scope == VK_SCOPE_SUBGROUP_KHR) matrix_units = true;
        named = false;
        for (uint32_t i = 0; i < extension_count; ++i) if (!strcmp(extensions[i], VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME)) named = true;
    }

    // The list for the device with what is asked for in it: `game`'s own, its structures turned on where they are there, and those that are not put before
    // them (they lie in this object, which must stay until the device is made).
    const void *Chain(const void *game)
    {
        const void *list = game;
        if (!half_floats) return list;
        bool halves_there = false, stored_there = false, model_there = false, units_there = false;
        for (auto *c = reinterpret_cast<VkBaseOutStructure *>(const_cast<void *>(game)); c; c = c->pNext)
        {
            switch (c->sType)
            {
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES:
                stored_there = true;
                if (matrix_units) reinterpret_cast<VkPhysicalDeviceVulkan11Features *>(c)->storageBuffer16BitAccess = VK_TRUE;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
                halves_there = model_there = true;
                reinterpret_cast<VkPhysicalDeviceVulkan12Features *>(c)->shaderFloat16 = VK_TRUE;
                if (matrix_units) reinterpret_cast<VkPhysicalDeviceVulkan12Features *>(c)->vulkanMemoryModel = VK_TRUE;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES:
                halves_there = true;
                reinterpret_cast<VkPhysicalDeviceShaderFloat16Int8Features *>(c)->shaderFloat16 = VK_TRUE;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES:
                stored_there = true;
                if (matrix_units) reinterpret_cast<VkPhysicalDevice16BitStorageFeatures *>(c)->storageBuffer16BitAccess = VK_TRUE;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES:
                model_there = true;
                if (matrix_units) reinterpret_cast<VkPhysicalDeviceVulkanMemoryModelFeatures *>(c)->vulkanMemoryModel = VK_TRUE;
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR:
                units_there = true;
                if (matrix_units) reinterpret_cast<VkPhysicalDeviceCooperativeMatrixFeaturesKHR *>(c)->cooperativeMatrix = VK_TRUE;
                break;
            default: break;
            }
        }
        auto first = [&](auto &one) { one.pNext = const_cast<void *>(list); list = &one; };
        if (!halves_there) { ask_halves.shaderFloat16 = VK_TRUE; first(ask_halves); }
        if (matrix_units)
        {
            if (!stored_there) { ask_stored.storageBuffer16BitAccess = VK_TRUE; first(ask_stored); }
            if (!model_there) { ask_model.vulkanMemoryModel = VK_TRUE; first(ask_model); }
            if (!units_there) { ask_units.cooperativeMatrix = VK_TRUE; first(ask_units); }
        }
        return list;
    }
    // The extension to name for the device, or null: none is needed, or the game names it itself.
    const char *Extension() const { return matrix_units && !named ? VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME : nullptr; }

private:
    bool named = false;
    VkPhysicalDeviceShaderFloat16Int8Features ask_halves = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
    VkPhysicalDevice16BitStorageFeatures ask_stored = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES};
    VkPhysicalDeviceVulkanMemoryModelFeatures ask_model = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR ask_units = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
};
