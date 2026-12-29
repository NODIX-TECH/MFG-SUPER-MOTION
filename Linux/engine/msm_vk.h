// msm_vk.h - SMFG 1.2 on Vulkan: the Windows engine's own generator (Engine\msm_fg.h) with its passes as SPIR-V
// (spirv\msm_spirv.h - made from the same shader text by Linux\tools\build_spirv.py) and its numbers (spirv\msm_tune.h,
// word for word). What msm_fg.h does with D3D12 this does with Vulkan, pass for pass, number for number:
//   - every picture of its own lives in VK_IMAGE_LAYOUT_GENERAL, and each pass is followed by one barrier (a pass's
//     results are read by the next), where D3D12 turned each written picture to UAV and back;
//   - a pass's eight pictures read, two written and the sampler are one descriptor set, from a ring of eight pools (a
//     pool is reset when its turn comes round again - the D3D12 heap's eight tables a pair);
//   - the pass's 28 numbers are push constants (112 bytes, the cbuffer's own layout - round 88: r too);
//   - the marks are a 32-bit number a pixel (D3D12: 8 bits): the one picture the passes add to atomically says r32ui,
//     and the marks are written through the same place;
//   - 1.1.5, the light form (msm_fg.h's part 8: each place's word chosen once a pair by the picture, every frame in between
//     drawn by one pass, the marks only in the tiles that have them): the passes that write the frames have a layout of
//     their own (RecordWide), five frames in one go - more in several -, and the lists of tiles are emptied by the command
//     buffer itself. Not on a card without seven storage pictures a stage or 256 threads a group, nor for a picture of more
//     tiles than one dispatch may have groups (past 5K): the frames then as before it.
// Not here: Adaptive Motion Learning's read-outs (MsmHud) - there is no Adaptive Motion Learning on Linux.
//
// The frames handed over (before, after) and the picture written (into) are the caller's, in GENERAL as well:
// before and after sampled, into a storage image of the frames' size.
#pragma once
#include "vk_fns.h"
#include "spirv/msm_spirv.h"
#include "spirv/msm_tune.h"
#include "spirv/tri_spirv.h"       // round 101: the Triangle Mesh generator's passes (tri_vk.inl, at the end of the class)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct MsmImage
{
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t w = 0, h = 0;
    explicit operator bool() const { return image != VK_NULL_HANDLE; }
};
#include "smai_vk.h"               // 1.1.6: SMAI's network (its drawing: smai_draw.inl, at the end of the class)

// What a pair may be told beside its two frames (msm_fg.h: MsmAsk).
struct MsmAsk
{
    float expected_x = 0.0f, expected_y = 0.0f;     // where the picture as a whole went, pixels (0, 0: not known)
    bool marks = true;                              // read-outs kept still
    bool fast = false;                              // the lighter search
    // Round 88 (msm_fg.h's round 86): how much lighter the frame after is as a whole (0: not known). The Linux layer
    // gives none yet - its small luma comes back four frames late, too late for the pair it would be told of.
    float light = 0.0f;
};

class MsmVk
{
public:
    static constexpr uint32_t kLevels = 5, kPasses = 256, kPairs = 32;
    static constexpr uint32_t kAtOnce = 5;          // (the light form: frames in between drawn by one pass - spirv: outs[5])
    MsmTune tune;
    uint32_t full_w = 0, full_h = 0, w = 0, h = 0;
    // 1.1.6: the queue families that may use a picture MakeImage is asked to share (the layer makes the frames on one queue and shows them
    // from another).
    std::vector<uint32_t> shared_between;

    // The passes and what they need whatever the size. log: where a line goes.
    bool Init(const VkFns &fns, std::function<void(const char *)> log)
    {
        f = fns;
        say = std::move(log);
        if (pipelines_made) return true;
        VkPhysicalDeviceMemoryProperties mp = {};
        f.vkGetPhysicalDeviceMemoryProperties(f.physical, &mp);
        memory = mp;
        // Bindings as Linux\tools\build_spirv.py shifts them: t0..t7 at 0..7, u0 and u1 at 16 and 17, the sampler at 32.
        VkDescriptorSetLayoutBinding b[11] = {};
        for (uint32_t i = 0; i < 8; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[8] = {16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[9] = {17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[10] = {32, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 11; li.pBindings = b;
        if (f.vkCreateDescriptorSetLayout(f.device, &li, nullptr, &set_layout) != VK_SUCCESS) return Fail("its descriptor layout");
        VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 112};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount = 1; pi.pSetLayouts = &set_layout; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &range;
        if (f.vkCreatePipelineLayout(f.device, &pi, nullptr, &layout) != VK_SUCCESS) return Fail("its pipeline layout");
        if (!Make(luma, "LumaMain") || !Make(halve, "HalveMain") || !Make(search, "SearchMain") || !Make(refine, "RefineMain") ||
            !Make(relax, "RelaxMain") || !Make(far_away, "FarMain") || !Make(fill, "FillMain") || !Make(cross_splat, "CrossSplatMain") ||
            !Make(cross, "CrossMain") || !Make(subpel, "SubpelMain") || !Make(at_large, "LargeMain") || !Make(mark, "MarkMain") ||
            !Make(clear, "ClearMain"))
            return Fail(refused);
        // (1.1.5: the frames by the light form; the passes that drew them before it - WarpMain is the longest of all to make -
        // only where it is not to be had, or the tune says light 0.)
        light_made = tune.light > 0.0f && LightInit();
        if (!light_made && !MakeBefore()) return Fail(refused);
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 1000.0f;
        if (f.vkCreateSampler(f.device, &si, nullptr, &sampler) != VK_SUCCESS) return Fail("its sampler");
        // (And room for the light form's own sets: ten pictures read, seven written, two buffers each.)
        constexpr uint32_t wide = 32;
        VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kPasses * 8 + wide * 10}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kPasses * 2 + wide * (2 + kAtOnce)},
                                         {VK_DESCRIPTOR_TYPE_SAMPLER, kPasses}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, wide * 2}};
        for (auto &pool : pools)
        {
            VkDescriptorPoolCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            di.maxSets = kPasses; di.poolSizeCount = 4; di.pPoolSizes = sizes;
            if (f.vkCreateDescriptorPool(f.device, &di, nullptr, &pool) != VK_SUCCESS) return Fail("its descriptor pools");
        }
        // The pictures a place of a pass's table gets when nothing is put in it (D3D12: a null descriptor).
        if (!MakeImage(1, 1, VK_FORMAT_R16G16B16A16_SFLOAT, dummy_f) || !MakeImage(1, 1, VK_FORMAT_R32_UINT, dummy_u)) return Fail("its pictures");
        pipelines_made = true;
        return true;
    }

    // The size the motion is looked for at (msm_fg.h: MsmSize).
    static void Size(uint32_t fw, uint32_t fh, int share, uint32_t &ow, uint32_t &oh)
    {
        const double part = std::clamp(share, 10, 100) / 100.0;
        ow = std::max(320u, static_cast<uint32_t>(std::lround(fw * part / 32.0)) * 32u);
        oh = std::max(192u, static_cast<uint32_t>(std::lround(fh * part / 32.0)) * 32u);
    }

    // Are the frames in between made by the light form? (The share of the picture the motion is looked for at goes by it, too:
    // it needs five sevenths of what the form before did - layer.cpp's FlowOf, lf_dlssg.inl on Windows.)
    bool Light() const { return light_made && tune.light > 0.0f; }

    // What it works in, for frames of this size (msm_fg.h: MsmReady). share: "Flow", percent. frames: their format (half floats:
    // linear HDR).
    bool Ready(uint32_t fw, uint32_t fh, int share, VkFormat frames = VK_FORMAT_R8G8B8A8_UNORM)
    {
        if (failed || !pipelines_made) return false;
        uint32_t nw = 0, nh = 0;
        Size(fw, fh, share, nw, nh);
        if (fw == full_w && fh == full_h && nw == w && nh == h && resolved) return true;
        // (1.1.5: another share of the picture while it runs - the card may still be at the last pairs with the pictures there are.)
        if (resolved) f.vkDeviceWaitIdle(f.device);
        Close();
        const VkFormat field = VK_FORMAT_R16G16B16A16_SFLOAT;
        for (uint32_t level = 0; level < kLevels; ++level)
        {
            lw[level] = nw >> level; lh[level] = nh >> level;
            bw[level] = lw[level] / 2; bh[level] = lh[level] / 2;
            // (The brightness in four channels, the first one used: a single 16-bit channel need not be writable by a
            // shader on every card, four are.)
            for (int frame = 0; frame < 2; ++frame)
                if (!MakeImage(lw[level], lh[level], field, bright[frame][level])) return Fail("its pictures");
            for (int way = 0; way < 2; ++way)
                for (int turn = 0; turn < 2; ++turn)
                    if (!MakeImage(bw[level], bh[level], field, blocks[way][level][turn])) return Fail("its pictures");
        }
        for (int way = 0; way < 2; ++way)
            if (!MakeImage(bw[0], bh[0], field, flow[way]) || !MakeImage(bw[0], bh[0], field, rough[way]) ||
                !MakeImage(bw[0], bh[0], VK_FORMAT_R32_UINT, landed[way]) || !MakeImage(bw[kLevels - 1], bh[kLevels - 1], field, large[way]))
                return Fail("its pictures");
        if (!MakeImage(bw[0], bh[0], field, back_before)) return Fail("its pictures");
        if (!MakeImage(bw[0], bh[0], field, resolved) || !MakeImage(bw[0], bh[0], field, resolving) || !MakeImage(bw[0], bh[0], field, nudge) ||
            !MakeImage(fw, fh, VK_FORMAT_R32_UINT, marks[0]) || !MakeImage(fw, fh, VK_FORMAT_R32_UINT, marks[1]))
            return Fail("its pictures");
        if (Light() && !LightPictures(fw, fh, frames == VK_FORMAT_R16G16B16A16_SFLOAT))
        {
            light_made = false;
            say("[msm] the light form is not there (its pictures) - the frames are made as before it");
            if (!MakeBefore()) return Fail(refused);
        }
        full_w = fw; full_h = fh; w = nw; h = nh;
        char line[230];
        snprintf(line, sizeof(line), "[msm] SMFG 1.5 (Vulkan): the motion is looked for at %ux%u (%u x %u blocks), frames in between drawn at %ux%u%s",
                 w, h, bw[0], bh[0], fw, fh, Light() ? " (the light form)" : "");
        say(line);
        return true;
    }

    // The frame before of the next pair is not the frame after of the last one.
    void Forget() { chained = false; }

    // Round 74: the read-outs Adaptive Motion Learning learnt for the game (msm_fg.h: MsmHud) - a cell a pixel of its
    // small picture, 1 where something stays on the screen while the picture moves; put into the marks before the next
    // pair as marks already held. Empty: none.
    void Hud(const std::vector<unsigned char> &cells, int cw, int ch)
    {
        if (cw <= 0 || ch <= 0 || cells.size() != static_cast<size_t>(cw) * ch) { hud_cells.clear(); hud_w = hud_h = 0; }
        else { hud_cells = cells; hud_w = cw; hud_h = ch; }
        hud_pending = true;
    }

    // A pair's own work (msm_fg.h: MsmPair). before, after: the two real frames (sampled, GENERAL).
    void Pair(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmAsk &ask = MsmAsk())
    {
        if (!resolved) return;
        pair = (pair + 1) % kPairs;
        pass = 0;
        f.vkResetDescriptorPool(f.device, pools[pair], 0);
        Settle(cb);
        // (Round 86 / 88: how much of the neighbourhoods' mean difference the search takes away - Apart, r.x - and
        // whether the frames are linear HDR - Between, r.y.)
        {
            const float span = std::max(tune.zero_mean_full - tune.zero_mean_from, 1e-4f);
            zero_mean_now = tune.zero_mean * std::clamp((std::fabs(ask.light) - tune.zero_mean_from) / span, 0.0f, 1.0f);
            linear = before.format == VK_FORMAT_R16G16B16A16_SFLOAT;
        }
        // 1.1.6: SMAI's network, where the caller has given one (smai_draw.inl).
        if (AiDraws()) { AiPair(cb, before, after, ask); return; }
        // Round 101, "Triangle Mesh" (tri_vk.inl): the pair's work done by the mesh of triangles instead.
        if (TriWanted() && TriEnsure(before.format)) { Settle(cb); TriPair(cb, before, after, ask); return; }
        int set_before = -1;
        if (chained) for (int set = 0; set < 2; ++set) if (holds[set] == before.image) set_before = set;
        // (Round 87 / 88: the pair before's way back kept - the one written last becomes the one read.)
        back_kept = set_before >= 0 && back_kept && tune.keep > 0.0f;
        std::swap(flow[1], back_before);
        const bool light_now = Light();
        follows = set_before >= 0;
        if (set_before < 0) { set_before = 0; Brightness(cb, before, 0, light_now); }
        const int set_after = 1 - set_before;
        Brightness(cb, after, set_after, light_now, !ask.marks);
        of_before = set_before;
        chained = true;
        fast = ask.fast;
        // Each way: way 0 from the frame before to the one after, way 1 back - a step of the one and of the other side by side,
        // one wait for the two (1.1.5, as msm_fg.h's MsmRecordMany).
        const uint32_t last = kLevels - 1;
        const float per_texel_x = static_cast<float>(full_w) / w, per_texel_y = static_cast<float>(full_h) / h;
        const int from[2] = {set_before, set_after}, to[2] = {set_after, set_before};
        const MsmImage *settled[2][kLevels] = {};
        for (int level = static_cast<int>(last); level >= 0; --level)
        {
            Pass p[2];
            for (int way = 0; way < 2; ++way)
            {
                Pass &one = p[way];
                const float sign = way == 0 ? 1.0f : -1.0f, texel = static_cast<float>(1u << level);
                one.read[0] = &bright[from[way]][level]; one.read[1] = &bright[to[way]][level];
                one.inv_a[0] = 1.0f / lw[level]; one.inv_a[1] = 1.0f / lh[level];
                one.w = bw[level]; one.h = bh[level];
                one.m[2] = static_cast<float>(bw[level] - 1); one.m[3] = static_cast<float>(bh[level] - 1);
                one.write = &blocks[way][level][0];
                one.k[2] = tune.sure_gain; one.k[3] = tune.sure_floor;
                if (level == static_cast<int>(last))
                {
                    one.pipe = search;
                    one.k[0] = tune.search_far;
                    one.n[0] = sign * ask.expected_x / (per_texel_x * texel); one.n[1] = sign * ask.expected_y / (per_texel_y * texel);
                    one.n[2] = tune.search_wide; one.n[3] = tune.search_wide_shows;     // (1.1.5, as Windows 1.1.4's b114fast)
                }
                else
                {
                    one.pipe = refine;
                    one.k[0] = tune.refine_far; one.k[1] = tune.refine_plain;
                    if (tune.hint_all > 0.5f && (ask.expected_x != 0.0f || ask.expected_y != 0.0f))
                    {
                        one.n[0] = sign * ask.expected_x / (per_texel_x * texel); one.n[1] = sign * ask.expected_y / (per_texel_y * texel);
                        one.n[2] = 1.0f;
                    }
                    one.read[2] = settled[way][level + 1];
                    one.m[0] = static_cast<float>(bw[level + 1] - 1); one.m[1] = static_cast<float>(bh[level + 1] - 1);
                }
                Record(cb, one, way == 1);
            }
            int turn = 0;
            const int times = ask.fast ? (level >= static_cast<int>(last) - 1 ? 2 : 1)
                                       : (level == 0 ? tune.relax_large : level >= static_cast<int>(last) - 1 ? tune.relax_small : tune.relax_mid);
            for (int i = 0; i < times; ++i)
            {
                for (int way = 0; way < 2; ++way)
                {
                    Pass q = p[way];
                    q.pipe = relax;
                    q.k[0] = tune.relax_far;
                    q.read[2] = &blocks[way][level][turn];
                    q.write = &blocks[way][level][1 - turn];
                    Record(cb, q, way == 1);
                }
                turn = 1 - turn;
            }
            for (int way = 0; way < 2; ++way) settled[way][level] = &blocks[way][level][turn];
            if (level == 1 && tune.far_reach >= 2.0f)
            {
                // (The light form: the way forward only - what it finds the way back is told, or the choice asks.)
                const int ways = light_now ? 1 : 2;
                for (int way = 0; way < ways; ++way)
                {
                    Pass q = p[way];
                    q.pipe = far_away;
                    q.read[2] = &blocks[way][level][turn];
                    q.write = &blocks[way][level][1 - turn];
                    q.n[0] = tune.found_floor; q.n[1] = tune.found_contrast; q.n[2] = tune.far_share; q.n[3] = tune.far_floor;
                    q.m[0] = tune.far_reach; q.m[1] = tune.shows_floor;
                    Record(cb, q, way == ways - 1);
                    settled[way][level] = q.write;
                }
            }
        }
        if (tune.cross > 0.5f && !ask.fast)
        {
            for (int way = 0; way < 2; ++way)
            {
                Pass wipe;
                wipe.pipe = clear; wipe.reach = &landed[way]; wipe.w = bw[0]; wipe.h = bh[0];
                Record(cb, wipe, way == 1);
            }
            for (int way = 0; way < 2; ++way)
            {
                Pass p;
                p.pipe = cross_splat;
                p.read[0] = settled[way][0];
                p.reach = &landed[way];
                p.w = bw[0]; p.h = bh[0];
                p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
                Record(cb, p, way == 1);
            }
            const MsmImage *told[2] = {};
            for (int way = 0; way < 2; ++way)
            {
                const MsmImage *other = settled[way][0] == &blocks[way][0][0] ? &blocks[way][0][1] : &blocks[way][0][0];
                Pass p;
                p.pipe = cross;
                p.read[0] = &bright[from[way]][0]; p.read[1] = &bright[to[way]][0];
                p.read[2] = settled[way][0];
                p.reached[0] = &landed[1 - way];
                told[way] = other;
                p.write = other;
                p.inv_a[0] = 1.0f / lw[0]; p.inv_a[1] = 1.0f / lh[0];
                p.w = bw[0]; p.h = bh[0];
                p.k[0] = tune.cross_floor; p.k[1] = tune.cross_share; p.k[2] = tune.sure_gain; p.k[3] = tune.sure_floor;
                Record(cb, p, way == 1);
            }
            for (int way = 0; way < 2; ++way) settled[way][0] = told[way];
        }
        for (int way = 0; way < 2; ++way)
        {
            Pass p;
            p.pipe = subpel;
            p.read[0] = &bright[from[way]][0]; p.read[1] = &bright[to[way]][0];
            p.read[2] = settled[way][0]; p.read[3] = settled[1 - way][0];
            p.write = &rough[way];
            p.inv_a[0] = 1.0f / lw[0]; p.inv_a[1] = 1.0f / lh[0];
            p.w = bw[0]; p.h = bh[0];
            p.k[0] = tune.found_floor; p.k[1] = tune.found_contrast; p.k[2] = tune.back_floor; p.k[3] = tune.back_far;
            p.m[0] = tune.shows_gain; p.m[1] = tune.shows_floor;
            p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
            Record(cb, p, way == 1);
        }
        for (int way = 0; way < 2; ++way)
        {
            Pass p;
            p.pipe = at_large;
            p.read[0] = &rough[way];
            p.write = &large[way];
            p.w = bw[last]; p.h = bh[last];
            p.k[0] = tune.large_near; p.k[1] = tune.large_far;
            p.m[0] = static_cast<float>(bw[0] / bw[last]);
            p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
            Record(cb, p, way == 1);
        }
        for (int way = 0; way < 2; ++way)
        {
            Pass p;
            p.pipe = fill;
            p.read[0] = &rough[way]; p.read[1] = &large[way];
            p.read[2] = way == 0 ? &before : &after; p.read[3] = way == 0 ? &after : &before;
            if (light_now) { p.read[2] = &little[from[way]]; p.read[3] = &little[to[way]]; }
            p.write = &flow[way];
            p.inv_a[0] = 1.0f / lw[0]; p.inv_a[1] = 1.0f / lh[0];
            p.w = bw[0]; p.h = bh[0];
            p.k[0] = tune.fill_say; p.k[1] = tune.alias_ratio; p.k[2] = tune.alias_floor;
            if (way == 0 && back_kept)
            {
                p.read[4] = &back_before;
                p.o[0] = tune.keep; p.o[1] = tune.keep_ratio; p.o[2] = tune.keep_floor; p.o[3] = tune.keep_steady;
            }
            // (No SMFG Net words here - msm_fg.h's round 88 helper is the Windows engine's: q stays 0.)
            Record(cb, p, way == 1);
        }
        if (light_now)
        {
            Words(cb);
            if (ask.marks || !tiles_wiped)
            {
                Pass wipe;
                wipe.pipe = wipe_tiles; wipe.write = &tiles; wipe.w = (full_w + 15) / 16; wipe.h = (full_h + 15) / 16;
                Record(cb, wipe);
            }
            tiles_wiped = !ask.marks;
        }
        back_kept = true;
        if (marks_hold == 0 || (!ask.marks && marks_hold != 1))
        {
            Pass wipe;
            wipe.pipe = clear; wipe.reach = &marks[marks_now]; wipe.w = full_w; wipe.h = full_h;
            Record(cb, wipe);
            marks_hold = 1;
            hud_pending = !hud_cells.empty();
        }
        if (ask.marks && hud_pending && HudSeed(cb)) marks_hold = 2;
        if (ask.marks)
        {
            Pass p;
            p.pipe = mark;
            p.read[0] = &before; p.read[1] = &after; p.read[2] = &flow[0]; p.read[3] = &flow[1]; p.read[4] = &large[0];
            p.reached[0] = &marks[marks_now];
            marks_now = 1 - marks_now;
            p.reach = &marks[marks_now];
            p.inv_a[0] = 1.0f / full_w; p.inv_a[1] = 1.0f / full_h;
            p.w = full_w; p.h = full_h;
            p.k[0] = tune.mark_pairs; p.k[1] = per_texel_x; p.k[2] = per_texel_y; p.k[3] = tune.mark_most;
            p.n[0] = tune.same; p.n[1] = tune.differs;
            p.m[0] = tune.mark_moves;
            if (light_now)
            {
                p.pipe = mark_light;
                p.read[2] = &resolved; p.read[3] = &little[set_before]; p.read[5] = &little[set_after];
                p.write = &tiles;
                const MsmImage *bent = &bends[set_after];           // (the frame after's bends: made on the way)
                RecordWide(cb, p, &bends[set_before], nullptr, &bent, 1);
                Barrier(cb);
            }
            else Record(cb, p);
            marks_hold = 2;
        }
        aligned = false;
        if (tune.align > 0.0f && tune.direct > 0.0f && !light_now)
        {
            Pass r;
            r.pipe = resolve;
            r.read[0] = &before; r.read[1] = &after; r.read[3] = &large[0]; r.read[4] = &flow[0]; r.read[5] = &flow[1];
            r.k[0] = 0.5f; r.k[1] = tune.direct;
            r.write = &resolving;
            r.inv_a[0] = 1.0f / lw[0]; r.inv_a[1] = 1.0f / lh[0];
            r.w = bw[0]; r.h = bh[0];
            r.m[2] = static_cast<float>(bw[0] - 1); r.m[3] = static_cast<float>(bh[0] - 1);
            Record(cb, r);
            Pass e;
            e.pipe = edge;
            e.k[0] = tune.alone_near; e.k[1] = tune.alone_share;
            e.k[2] = tune.fluid > 0.0f ? tune.fluid_near : 0.0f; e.k[3] = tune.fluid_share;
            e.read[0] = &resolving;
            e.write = &resolved;
            e.w = bw[0]; e.h = bh[0];
            e.m[2] = static_cast<float>(bw[0] - 1); e.m[3] = static_cast<float>(bh[0] - 1);
            Record(cb, e);
            Pass a;
            a.pipe = align;
            a.read[0] = &before; a.read[1] = &after; a.read[2] = &resolved;
            a.write = &nudge;
            a.inv_a[0] = 1.0f / full_w; a.inv_a[1] = 1.0f / full_h;
            a.w = bw[0]; a.h = bh[0];
            a.k[0] = std::clamp(tune.align_steps, 1.0f, 4.0f); a.k[1] = tune.align_most; a.k[2] = tune.align_floor;
            a.m[0] = per_texel_x; a.m[1] = per_texel_y;
            Record(cb, a);
            aligned = true;
        }
    }

    // The last pair's frames in between, moments[i] into into[i]: by the light form all of them in one go (five at most),
    // before it one after the other (msm_fg.h: MsmFrames).
    void Frames(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmImage *into, const float *moments, size_t count)
    {
        if (!resolved) return;
        if (AiDraws()) { AiFrames(cb, before, after, into, moments, count); return; }
        const bool light_now = Light() && !(TriWanted() && tri_kept && t_draw);
        for (size_t i = 0; i < count; i += light_now ? kAtOnce : 1)
        {
            if (light_now) FramesLight(cb, before, after, into + i, moments + i, static_cast<uint32_t>(std::min<size_t>(kAtOnce, count - i)));
            else Frame(cb, before, after, into[i], moments[i]);
        }
    }

    // A frame in between of the last pair at `moment` (0 the frame before .. 1 the frame after) into `into`
    // (msm_fg.h: MsmFrame).
    void Frame(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmImage &into, float moment)
    {
        if (!resolved) return;
        if (AiDraws()) { AiFrames(cb, before, after, &into, &moment, 1); return; }
        if (TriWanted() && tri_kept && t_draw) { TriFrame(cb, before, after, into, moment); return; }      // (round 101: the triangles draw it)
        if (Light()) { FramesLight(cb, before, after, &into, &moment, 1); return; }
        for (int way = 0; way < 2 && tune.direct <= 0.0f; ++way)
        {
            Pass wipe;
            wipe.pipe = clear; wipe.reach = &landed[way]; wipe.w = bw[0]; wipe.h = bh[0];
            Record(cb, wipe);
            Pass p;
            p.pipe = splat;
            p.read[0] = &flow[way]; p.read[1] = &large[way];
            p.reach = &landed[way];
            p.inv_a[0] = 1.0f / lw[0]; p.inv_a[1] = 1.0f / lh[0];
            p.w = bw[0]; p.h = bh[0];
            p.k[0] = way == 0 ? moment : 1.0f - moment;
            p.k[1] = way == 0 ? 1.0f : -1.0f;
            p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
            Record(cb, p);
        }
        {
            Pass p;
            p.pipe = resolve;
            p.reached[0] = &landed[0]; p.reached[1] = &landed[1];
            p.read[0] = &before; p.read[1] = &after; p.read[3] = &large[0]; p.read[4] = &flow[0]; p.read[5] = &flow[1];
            p.k[1] = tune.direct;
            p.write = &resolving;
            p.inv_a[0] = 1.0f / lw[0]; p.inv_a[1] = 1.0f / lh[0];
            p.w = bw[0]; p.h = bh[0];
            p.k[0] = moment;
            p.m[0] = tune.large_floor; p.m[1] = tune.large_share;
            p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
            p.o[2] = tune.large_share > 0.0f && !fast ? 1.0f : 0.0f;
            p.o[3] = (static_cast<float>(w) / full_w) * (static_cast<float>(w) / full_w);
            Record(cb, p);
        }
        {
            Pass p;
            p.pipe = edge;
            p.k[0] = tune.alone_near; p.k[1] = tune.alone_share;
            p.k[2] = tune.fluid > 0.0f ? tune.fluid_near : 0.0f; p.k[3] = tune.fluid_share;
            p.read[0] = &resolving;
            p.write = &resolved;
            p.w = bw[0]; p.h = bh[0];
            p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
            if (aligned) { p.read[1] = &nudge; p.q[0] = 1.0f; p.q[1] = tune.align_own; }
            Record(cb, p);
        }
        {
            Pass p;
            p.pipe = warp;
            p.read[0] = &before; p.read[1] = &after; p.read[2] = &resolved; p.read[3] = &large[0];
            p.read[4] = &flow[0]; p.read[5] = &flow[1];
            p.reached[0] = &marks[marks_now];
            p.write = &into;
            p.inv_a[0] = tune.sharp_read > 0.0f ? 1.0f / full_w : 0.0f; p.inv_a[1] = tune.sharp_read > 0.0f ? 1.0f / full_h : 0.0f;
            p.w = full_w; p.h = full_h;
            p.k[0] = moment;
            p.k[1] = static_cast<float>(full_w) / w; p.k[2] = static_cast<float>(full_h) / h;
            p.k[3] = tune.mark_holds;
            p.q[0] = tune.rest_nearer;
            p.q[1] = tune.fluid > 0.0f ? tune.fluid_edge * w / (0.35f * full_w) : 0.0f; p.q[2] = tune.fluid_edge_fall;
            p.q[3] = tune.occlude;
            // (n.x: "soft" for the SMFG 1.0/1.1 drawing; the fluid one, which never reads it, takes the halo - round 75.)
            p.n[0] = tune.fluid > 0.0f ? tune.halo : tune.soft;
            p.r[0] = tune.halo_unsure;                                      // (1.1.5, WarpMain's r.z, as Windows b114draw)
            p.n[1] = tune.fluid;
            p.n[2] = tune.fluid > 0.0f ? tune.fluid_apart : tune.apart; p.n[3] = tune.fluid > 0.0f ? tune.fluid_steep : tune.apart_steep;
            // (o.z: "edge" for SMFG 1.0/1.1; the fluid drawing takes sharp_fast there, scaled from 1920 across - round 76.)
            p.o[0] = tune.nearer_from; p.o[1] = tune.nearer_to; p.o[2] = tune.fluid > 0.0f ? tune.sharp_fast * full_w / 1920.0f : tune.edge; p.o[3] = tune.one_sided;
            p.m[0] = static_cast<float>(bw[0]); p.m[1] = static_cast<float>(bh[0]); p.m[2] = tune.nearer_word; p.m[3] = tune.mixed_fits;
            // (Round 84 / 88, fluid: m.z, m.w and o.w carry the fallback - from, to, how far - as msm_fg.h's MsmFrame.)
            if (tune.fluid > 0.0f) { p.m[2] = tune.fallback_from; p.m[3] = std::max(tune.fallback_to, tune.fallback_from + 0.001f); p.o[3] = tune.fallback; }
            Record(cb, p);
        }
    }

    // A picture of the caller's or of this file's own: device memory, one view, and - before its first use - turned to
    // GENERAL by the next Pair (or by Settle). usage: what more than sampled and storage it is used for. shared: by every family of
    // shared_between, not only the one this works on.
    bool MakeImage(uint32_t iw, uint32_t ih, VkFormat format, MsmImage &out,
                   VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                   bool shared = false)
    {
        VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D; ii.format = format; ii.extent = {iw, ih, 1};
        ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = usage; ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (shared && shared_between.size() > 1)
        {
            ii.sharingMode = VK_SHARING_MODE_CONCURRENT;
            ii.queueFamilyIndexCount = static_cast<uint32_t>(shared_between.size()); ii.pQueueFamilyIndices = shared_between.data();
        }
        if (f.vkCreateImage(f.device, &ii, nullptr, &out.image) != VK_SUCCESS) { out = MsmImage(); return false; }
        VkMemoryRequirements req = {};
        f.vkGetImageMemoryRequirements(f.device, out.image, &req);
        uint32_t type = UINT32_MAX;
        for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
        for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
            if (req.memoryTypeBits & (1u << i)) type = i;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        if (type == UINT32_MAX || f.vkAllocateMemory(f.device, &ai, nullptr, &out.memory) != VK_SUCCESS ||
            f.vkBindImageMemory(f.device, out.image, out.memory, 0) != VK_SUCCESS)
        {
            Free(out);
            return false;
        }
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = out.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (f.vkCreateImageView(f.device, &vi, nullptr, &out.view) != VK_SUCCESS) { Free(out); return false; }
        out.format = format; out.w = iw; out.h = ih;
        fresh.push_back(out.image);
        return true;
    }

    // Pictures made since the last pair turned to GENERAL (and cleared) - the caller's too. Done by Pair; call it
    // before the caller's own first use of a picture of MakeImage's if that comes first.
    void Settle(VkCommandBuffer cb)
    {
        if (fresh.empty()) return;
        std::vector<VkImageMemoryBarrier> to(fresh.size());
        for (size_t i = 0; i < fresh.size(); ++i)
        {
            to[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            to[i].srcAccessMask = 0; to[i].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            to[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; to[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            to[i].srcQueueFamilyIndex = to[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            to[i].image = fresh[i]; to[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                               static_cast<uint32_t>(to.size()), to.data());
        // (Cleared: the uint ones to 0, the rest to 0 too - nothing reads a picture of these before it is written but
        // the dummies, and they must say "nothing".)
        const VkClearColorValue zero = {};
        const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        for (VkImage image : fresh) f.vkCmdClearColorImage(cb, image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
        Barrier(cb);
        fresh.clear();
    }

    void Free(MsmImage &image)
    {
        // (1.1.6: one let go before its first use is no longer to be turned: a swapchain given up before its first pair left its pictures' names
        // here, the generator is kept for the next one, and the driver was handed pictures that were gone - a crash.)
        if (image.image) fresh.erase(std::remove(fresh.begin(), fresh.end(), image.image), fresh.end());
        if (image.view) f.vkDestroyImageView(f.device, image.view, nullptr);
        if (image.image) f.vkDestroyImage(f.device, image.image, nullptr);
        if (image.memory) f.vkFreeMemory(f.device, image.memory, nullptr);
        image = MsmImage();
    }

    // The pictures of one size (msm_fg.h: MsmClose). The device must be done with them.
    void Close()
    {
        for (auto &frame : bright) for (auto &image : frame) Free(image);
        for (auto &way : blocks) for (auto &level : way) for (auto &image : level) Free(image);
        for (auto &image : flow) Free(image);
        Free(back_before); back_kept = false;
        for (auto &image : rough) Free(image);
        for (auto &image : large) Free(image);
        for (auto &image : landed) Free(image);
        Free(resolving); Free(resolved); Free(nudge);
        for (auto &image : little) Free(image);
        for (auto &image : bends) Free(image);
        Free(words_before); Free(hides); Free(tiles);
        if (tile_memory) f.vkFreeMemory(f.device, tile_memory, nullptr);
        if (tile_lists) f.vkDestroyBuffer(f.device, tile_lists, nullptr);
        tile_memory = VK_NULL_HANDLE; tile_lists = VK_NULL_HANDLE;
        words_kept = follows = tiles_wiped = false;
        for (auto &image : marks) Free(image);
        marks_hold = 0; aligned = false; chained = false;
        ai_after = VK_NULL_HANDLE;
        TriClose();
        holds[0] = holds[1] = VK_NULL_HANDLE;
        full_w = full_h = w = h = 0;
    }

    // Everything. The device must be done with it.
    void Destroy()
    {
        Close();
        AiFree();
        TriDestroy();
        HudFree();
        Free(dummy_f); Free(dummy_u);
        for (VkPipeline pipe : pipes) f.vkDestroyPipeline(f.device, pipe, nullptr);
        pipes.clear();
        light_made = false; warp = VK_NULL_HANDLE;
        for (auto &pool : pools) if (pool) { f.vkDestroyDescriptorPool(f.device, pool, nullptr); pool = VK_NULL_HANDLE; }
        if (sampler) f.vkDestroySampler(f.device, sampler, nullptr);
        if (layout) f.vkDestroyPipelineLayout(f.device, layout, nullptr);
        if (set_layout) f.vkDestroyDescriptorSetLayout(f.device, set_layout, nullptr);
        if (wide_layout) f.vkDestroyPipelineLayout(f.device, wide_layout, nullptr);
        if (wide_set_layout) f.vkDestroyDescriptorSetLayout(f.device, wide_set_layout, nullptr);
        sampler = VK_NULL_HANDLE; layout = VK_NULL_HANDLE; set_layout = VK_NULL_HANDLE; wide_layout = VK_NULL_HANDLE; wide_set_layout = VK_NULL_HANDLE;
        pipelines_made = false;
        fresh.clear();
    }

    bool Failed() const { return failed; }

private:
    // The read-outs into the marks (msm_fg.h: MsmHudSeed): a buffer the processor fills, a mark a pixel - held
    // (128), and as long as a mark may be held (64 | 24) - copied into the marks the next pass reads.
    std::vector<unsigned char> hud_cells;
    int hud_w = 0, hud_h = 0;
    bool hud_pending = false;
    VkBuffer hud_buffer = VK_NULL_HANDLE;
    VkDeviceMemory hud_memory = VK_NULL_HANDLE;
    uint32_t *hud_bytes = nullptr;
    uint32_t hud_buffer_w = 0, hud_buffer_h = 0;
    bool HudSeed(VkCommandBuffer cb)
    {
        hud_pending = false;
        if (!marks[marks_now]) return false;
        if (!hud_buffer || hud_buffer_w != full_w || hud_buffer_h != full_h)
        {
            HudFree();
            VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size = static_cast<VkDeviceSize>(full_w) * full_h * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (f.vkCreateBuffer(f.device, &bi, nullptr, &hud_buffer) != VK_SUCCESS) { hud_buffer = VK_NULL_HANDLE; return false; }
            VkMemoryRequirements req = {};
            f.vkGetBufferMemoryRequirements(f.device, hud_buffer, &req);
            const VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            uint32_t type = UINT32_MAX;
            for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
                if ((req.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & need) == need) type = i;
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = req.size; ai.memoryTypeIndex = type;
            void *mapped = nullptr;
            if (type == UINT32_MAX || f.vkAllocateMemory(f.device, &ai, nullptr, &hud_memory) != VK_SUCCESS ||
                f.vkBindBufferMemory(f.device, hud_buffer, hud_memory, 0) != VK_SUCCESS ||
                f.vkMapMemory(f.device, hud_memory, 0, bi.size, 0, &mapped) != VK_SUCCESS) { HudFree(); return false; }
            hud_bytes = static_cast<uint32_t *>(mapped);
            hud_buffer_w = full_w; hud_buffer_h = full_h;
        }
        // (The buffer's last copy was handed in pairs ago - long done.)
        const bool any = !hud_cells.empty();
        for (uint32_t y = 0; y < full_h; ++y)
        {
            uint32_t *row = hud_bytes + static_cast<size_t>(y) * full_w;
            if (!any) { memset(row, 0, full_w * 4); continue; }
            const unsigned char *cells = hud_cells.data() + static_cast<size_t>(y * static_cast<uint32_t>(hud_h) / full_h) * hud_w;
            for (uint32_t x = 0; x < full_w; ++x) row[x] = cells[x * static_cast<uint32_t>(hud_w) / full_w] ? (128u | 64u | 24u) : 0u;
        }
        VkMemoryBarrier before = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        before.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT; before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
        VkBufferImageCopy region = {};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {full_w, full_h, 1};
        f.vkCmdCopyBufferToImage(cb, hud_buffer, marks[marks_now].image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        VkMemoryBarrier after = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
        return true;
    }
    void HudFree()
    {
        if (hud_memory) f.vkFreeMemory(f.device, hud_memory, nullptr);
        if (hud_buffer) f.vkDestroyBuffer(f.device, hud_buffer, nullptr);
        hud_memory = VK_NULL_HANDLE; hud_buffer = VK_NULL_HANDLE; hud_bytes = nullptr; hud_buffer_w = hud_buffer_h = 0;
    }

    struct Pass
    {
        VkPipeline pipe = VK_NULL_HANDLE;
        const MsmImage *read[6] = {}, *reached[2] = {};
        const MsmImage *write = nullptr, *reach = nullptr;
        uint32_t w = 0, h = 0;
        float inv_a[2] = {}, k[4] = {}, m[4] = {}, n[4] = {}, o[4] = {}, q[4] = {};
        float r[2] = {};            // 1.1.5: r.zw of the numbers (r.xy: zero_mean_now, linear)
    };

    VkFns f;
    std::function<void(const char *)> say = [](const char *) {};
    VkPhysicalDeviceMemoryProperties memory = {};
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorPool pools[kPairs] = {};
    std::vector<VkPipeline> pipes;
    const char *refused = "a pass";                 // (Make: the one the card would not take)
    VkPipeline luma = VK_NULL_HANDLE, halve = VK_NULL_HANDLE, search = VK_NULL_HANDLE, refine = VK_NULL_HANDLE, relax = VK_NULL_HANDLE,
               far_away = VK_NULL_HANDLE, fill = VK_NULL_HANDLE, cross_splat = VK_NULL_HANDLE, cross = VK_NULL_HANDLE,
               subpel = VK_NULL_HANDLE, at_large = VK_NULL_HANDLE, mark = VK_NULL_HANDLE, clear = VK_NULL_HANDLE, splat = VK_NULL_HANDLE,
               resolve = VK_NULL_HANDLE, edge = VK_NULL_HANDLE, align = VK_NULL_HANDLE, warp = VK_NULL_HANDLE;
    bool pipelines_made = false, failed = false;
    uint32_t lw[kLevels] = {}, lh[kLevels] = {}, bw[kLevels] = {}, bh[kLevels] = {};
    MsmImage bright[2][kLevels], blocks[2][kLevels][2], flow[2], rough[2], large[2], landed[2], resolving, resolved, nudge, marks[2];
    MsmImage back_before;                           // round 87 / 88: the pair before's way back (flow[1] and it change places)
    // 1.1.5, the light form (msm_fg.h's MsmState): its passes and their wider layout; the two frames at half their size and how
    // they bend (by set, as `bright`), the pair before's words, what hides each place, the tiles that have a mark, FlagMain's two
    // lists of them.
    VkDescriptorSetLayout wide_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout wide_layout = VK_NULL_HANDLE;
    VkPipeline shrink = VK_NULL_HANDLE, curve = VK_NULL_HANDLE, pick = VK_NULL_HANDLE, settle_words = VK_NULL_HANDLE, meet = VK_NULL_HANDLE,
               wipe_tiles = VK_NULL_HANDLE, hide = VK_NULL_HANDLE, mark_light = VK_NULL_HANDLE, flag = VK_NULL_HANDLE, draw[kAtOnce] = {}, draw_marked[kAtOnce] = {};
    MsmImage little[2], bends[2], words_before, hides, tiles;
    VkBuffer tile_lists = VK_NULL_HANDLE;
    VkDeviceMemory tile_memory = VK_NULL_HANDLE;
    bool light_made = false, words_kept = false, follows = false, tiles_wiped = false;
    int of_before = 0;                              // the set the pair's frame before is in
    MsmImage dummy_f, dummy_u;
    std::vector<VkImage> fresh;
    int marks_now = 0, marks_hold = 0;
    bool aligned = false, chained = false, fast = false, back_kept = false, linear = false;
    float zero_mean_now = 0.0f;
    VkImage holds[2] = {};
    uint32_t pair = 0, pass = 0;

    bool Fail(const char *what)
    {
        failed = true;
        char line[300];
        snprintf(line, sizeof(line), "[msm] unavailable (Vulkan): %s", what);
        say(line);
        return false;
    }

    // One pass of the SPIR-V made of msm_fg.h, by its name.
    bool Make(VkPipeline &out, const char *name, bool wide = false)
    {
        refused = name;
        for (const MsmSpirvPass &one : kMsmSpirv)
        {
            if (strcmp(one.name, name) != 0) continue;
            VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = one.bytes; mi.pCode = one.code;
            VkShaderModule module = VK_NULL_HANDLE;
            if (f.vkCreateShaderModule(f.device, &mi, nullptr, &module) != VK_SUCCESS) return false;
            VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, one.name, nullptr};
            ci.layout = wide ? wide_layout : layout;
            VkPipeline pipe = VK_NULL_HANDLE;
            const VkResult made = f.vkCreateComputePipelines(f.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
            f.vkDestroyShaderModule(f.device, module, nullptr);
            if (made != VK_SUCCESS) return false;
            pipes.push_back(pipe);
            out = pipe;
            return true;
        }
        return false;
    }

    // The passes that drew the frames before the light form.
    bool MakeBefore()
    {
        return warp || (Make(splat, "SplatMain") && Make(resolve, "ResolveMain") && Make(edge, "EdgeMain") && Make(align, "AlignMain") && Make(warp, "WarpMain"));
    }

    // The light form's layout and passes, once. False: this card has not the room for it, or would not take a pass.
    bool LightInit()
    {
        VkPhysicalDeviceProperties props = {};
        f.vkGetPhysicalDeviceProperties(f.physical, &props);
        const VkPhysicalDeviceLimits &most = props.limits;
        if (most.maxPerStageDescriptorStorageImages < 2 + kAtOnce || most.maxComputeWorkGroupInvocations < 256 ||
            most.maxComputeWorkGroupSize[0] < 16 || most.maxComputeWorkGroupSize[1] < 16)
        {
            say("[msm] the light form is not there (the card's limits) - the frames are made as before it");
            return false;
        }
        // Bindings as Linux\tools\build_spirv.py shifts them: t0..t9 at 0..9, the lists of tiles read at 10 and written at 18,
        // u0 and u1 at 16 and 17, the frames in between at 19, the sampler at 32.
        VkDescriptorSetLayoutBinding b[16] = {};
        for (uint32_t i = 0; i < 10; ++i) b[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[10] = {10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[11] = {16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[12] = {17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[13] = {18, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[14] = {19, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kAtOnce, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[15] = {32, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 16; li.pBindings = b;
        VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 112};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount = 1; pi.pSetLayouts = &wide_set_layout; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &range;
        static const char *const plain[kAtOnce] = {"Light1Main", "Light2Main", "Light3Main", "Light4Main", "Light5Main"};
        static const char *const marked[kAtOnce] = {"Marked1Main", "Marked2Main", "Marked3Main", "Marked4Main", "Marked5Main"};
        refused = "its layout";
        bool there = f.vkCreateDescriptorSetLayout(f.device, &li, nullptr, &wide_set_layout) == VK_SUCCESS &&
                     f.vkCreatePipelineLayout(f.device, &pi, nullptr, &wide_layout) == VK_SUCCESS &&
                     Make(shrink, "SmallMain") && Make(curve, "CurveMain") && Make(pick, "PickMain") && Make(settle_words, "SettleMain") &&
                     Make(meet, "MeetMain") && Make(wipe_tiles, "WipeMain") && Make(hide, "HideMain") &&
                     Make(mark_light, "MarkLightMain", true) && Make(flag, "FlagMain", true);
        for (uint32_t i = 0; i < kAtOnce && there; ++i) there = Make(draw[i], plain[i], true) && Make(draw_marked[i], marked[i], true);
        if (there) return true;
        char line[200];
        snprintf(line, sizeof(line), "[msm] the light form is not there (%s) - the frames are made as before it", refused);
        say(line);
        return false;
    }

    // Can a picture of this format be written by a pass and read between its pixels, on this card?
    bool Holds(VkFormat format)
    {
        VkFormatProperties props = {};
        f.vkGetPhysicalDeviceFormatProperties(f.physical, format, &props);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        return (props.optimalTilingFeatures & need) == need;
    }

    // What the light form works in beside the rest (msm_fg.h: MsmReady). False: not there - or the picture has more tiles than one
    // dispatch may have groups.
    bool LightPictures(uint32_t fw, uint32_t fh, bool half_floats)
    {
        VkPhysicalDeviceProperties props = {};
        f.vkGetPhysicalDeviceProperties(f.physical, &props);
        const uint32_t across = (fw + 15) / 16, down = (fh + 15) / 16;
        if (across * down > props.limits.maxComputeWorkGroupCount[0]) return false;
        // (The bends in two channels where the card writes such pictures - eight bits each, half floats for linear HDR; else in
        // four, which every card does.)
        const VkFormat bent = half_floats ? (Holds(VK_FORMAT_R16G16_SFLOAT) ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT)
                                          : (Holds(VK_FORMAT_R8G8_SNORM) ? VK_FORMAT_R8G8_SNORM : VK_FORMAT_R8G8B8A8_SNORM);
        if (!MakeImage(bw[0], bh[0], VK_FORMAT_R16G16B16A16_SFLOAT, words_before) || !MakeImage(across, down, VK_FORMAT_R8G8B8A8_UNORM, tiles) ||
            !MakeImage(3 * bw[0], bh[0], VK_FORMAT_R8G8B8A8_SNORM, hides)) return false;
        for (int frame = 0; frame < 2; ++frame)
            if (!MakeImage((fw + 1) / 2, (fh + 1) / 2, VK_FORMAT_R8G8B8A8_UNORM, little[frame]) || !MakeImage(fw, fh, bent, bends[frame])) return false;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = 32 + 8ull * across * down;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (f.vkCreateBuffer(f.device, &bi, nullptr, &tile_lists) != VK_SUCCESS) { tile_lists = VK_NULL_HANDLE; return false; }
        VkMemoryRequirements req = {};
        f.vkGetBufferMemoryRequirements(f.device, tile_lists, &req);
        uint32_t type = UINT32_MAX;
        for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
        for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i) if (req.memoryTypeBits & (1u << i)) type = i;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        return type != UINT32_MAX && f.vkAllocateMemory(f.device, &ai, nullptr, &tile_memory) == VK_SUCCESS &&
               f.vkBindBufferMemory(f.device, tile_lists, tile_memory, 0) == VK_SUCCESS;
    }

    // Each place's word for the pair, into `resolved` (msm_fg.h: MsmWords).
    void Words(VkCommandBuffer cb)
    {
        std::swap(resolved, words_before);          // (the pair before's: asked too, where this pair follows it)
        const int rounds = std::max(0, tune.light_settles);
        const MsmImage *into = rounds % 2 ? &resolved : &resolving, *other = rounds % 2 ? &resolving : &resolved;
        Pass p;
        p.pipe = pick;
        p.read[0] = &little[of_before]; p.read[1] = &little[1 - of_before];
        p.read[2] = &flow[0]; p.read[3] = &flow[1]; p.read[4] = &large[0]; p.read[5] = &words_before;
        p.write = into;
        p.inv_a[0] = 1.0f / full_w; p.inv_a[1] = 1.0f / full_h;
        p.w = bw[0]; p.h = bh[0];
        p.k[1] = static_cast<float>(full_w) / w; p.k[2] = static_cast<float>(full_h) / h; p.k[3] = tune.light_same;
        p.m[0] = tune.light_reach; p.m[1] = tune.light_far; p.m[2] = tune.light_same;
        p.n[0] = tune.light_most;
        p.o[0] = follows && words_kept && tune.light_past > 0.0f ? 1.0f : 0.0f;
        Record(cb, p);
        words_kept = true;
        p.pipe = settle_words;
        p.read[3] = p.read[4] = p.read[5] = nullptr;
        p.m[1] = tune.light_around; p.m[2] = tune.light_like;
        for (int i = 0; i < rounds; ++i)
        {
            p.read[2] = into; p.write = other;
            Record(cb, p);
            std::swap(into, other);
        }
        Pass e;
        e.pipe = meet;
        e.read[2] = into; e.write = other;          // (after the rounds: always `resolved`)
        e.w = bw[0]; e.h = bh[0];
        e.k[0] = tune.alone_near; e.k[1] = tune.alone_share;
        Record(cb, e);
    }

    // Up to five frames in between of the last pair by one pass (msm_fg.h: MsmFramesLight).
    void FramesLight(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmImage *into, const float *moments, uint32_t count)
    {
        const uint32_t across = (full_w + 15) / 16, down = (full_h + 15) / 16;
        Pass p;
        p.read[2] = &resolved;
        p.k[0] = static_cast<float>(count); p.k[1] = static_cast<float>(full_w) / w; p.k[2] = static_cast<float>(full_h) / h; p.k[3] = tune.mark_holds;
        p.m[0] = static_cast<float>(bw[0]); p.m[1] = static_cast<float>(bh[0]);
        p.n[0] = tune.light_mix; p.n[1] = tune.light_sharp * full_w / 1920.0f; p.n[2] = static_cast<float>(across * down);
        float *const at[] = {&p.o[0], &p.o[1], &p.o[2], &p.o[3], &p.q[0]};
        static_assert(sizeof(at) / sizeof(at[0]) == kAtOnce, "a moment for each frame");
        for (uint32_t i = 0; i < count; ++i) *at[i] = moments[i];
        // The lists' beginning as each go finds it: no tile in either (what was drawn by them before is done first).
        const uint32_t none[8] = {0, 1, 1, 0, 0, 1, 1, 0};
        Wait(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        f.vkCmdUpdateBuffer(cb, tile_lists, 0, sizeof(none), none);
        Wait(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        Pass t = p;
        t.pipe = flag;
        t.read[3] = &tiles;
        t.w = across; t.h = down;
        RecordWide(cb, t, nullptr, nullptr, nullptr, 0);
        // (What hides each place at these moments, beside the lists: neither needs the other. Not wanted: nothing counts as another movement.)
        Pass h = p;
        h.pipe = hide;
        h.write = &hides;
        h.n[0] = tune.light_hides_fit; h.n[1] = tune.light_hides > 0.0f ? tune.light_hides_from : 1e9f;
        h.w = (count + 3) / 4 * bw[0]; h.h = bh[0];
        Record(cb, h, false);
        p.read[3] = &hides;
        Wait(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
        const MsmImage *outs[kAtOnce] = {};
        for (uint32_t i = 0; i < count; ++i) outs[i] = into + i;
        p.read[0] = &before; p.read[1] = &after;
        p.reached[0] = &marks[marks_now];
        p.w = full_w; p.h = full_h;
        // (No tile is in both lists: the two draw side by side.)
        p.pipe = draw[count - 1];
        RecordWide(cb, p, &bends[of_before], &bends[1 - of_before], outs, count, 0);
        p.pipe = draw_marked[count - 1];
        RecordWide(cb, p, &bends[of_before], &bends[1 - of_before], outs, count, 1);
        Barrier(cb);
    }

    void Wait(VkCommandBuffer cb, VkPipelineStageFlags done, VkAccessFlags wrote, VkPipelineStageFlags next, VkAccessFlags uses)
    {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = wrote; mb.dstAccessMask = uses;
        f.vkCmdPipelineBarrier(cb, done, next, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // What one pass wrote is read by the next (and by a copy after the last).
    void Barrier(VkCommandBuffer cb)
    {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // light_now, the light form: and the frame at half its size; bent: and how it bends (else the marks' pass makes that).
    void Brightness(VkCommandBuffer cb, const MsmImage &frame, int set, bool light_now = false, bool bent = true)
    {
        Pass p;
        p.pipe = luma;
        p.read[0] = &frame; p.write = &bright[set][0];
        p.w = lw[0]; p.h = lh[0];
        p.inv_a[0] = 1.0f / full_w; p.inv_a[1] = 1.0f / full_h;
        if (light_now)
        {
            Pass half, bend;
            half.pipe = shrink; half.read[0] = &frame; half.write = &little[set]; half.w = (full_w + 1) / 2; half.h = (full_h + 1) / 2;
            Record(cb, half, false);
            bend.pipe = curve; bend.read[0] = &frame; bend.write = &bends[set]; bend.w = full_w; bend.h = full_h;
            if (bent) Record(cb, bend, false);
        }
        Record(cb, p);
        for (uint32_t level = 1; level < kLevels; ++level)
        {
            Pass q;
            q.pipe = halve;
            q.read[0] = &bright[set][level - 1]; q.write = &bright[set][level];
            q.w = lw[level]; q.h = lh[level];
            q.inv_a[0] = 1.0f / lw[level - 1]; q.inv_a[1] = 1.0f / lh[level - 1];
            Record(cb, q);
        }
        holds[set] = frame.image;
    }

    // wait: what it wrote is read by the next pass (false: the next one needs nothing of it, and waits for both).
    void Record(VkCommandBuffer cb, const Pass &p, bool wait = true)
    {
        if (pass >= kPasses || !p.pipe) return;
        ++pass;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pools[pair]; ai.descriptorSetCount = 1; ai.pSetLayouts = &set_layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (f.vkAllocateDescriptorSets(f.device, &ai, &set) != VK_SUCCESS) return;
        VkDescriptorImageInfo images[11] = {};
        VkWriteDescriptorSet writes[11] = {};
        for (uint32_t i = 0; i < 11; ++i)
        {
            const MsmImage *image = nullptr;
            uint32_t binding = i;
            VkDescriptorType type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            if (i < 6) image = p.read[i] && *p.read[i] ? p.read[i] : &dummy_f;
            else if (i < 8) image = p.reached[i - 6] && *p.reached[i - 6] ? p.reached[i - 6] : &dummy_u;
            else if (i == 8) { binding = 16; type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; image = p.write && *p.write ? p.write : &dummy_f; }
            else if (i == 9) { binding = 17; type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; image = p.reach && *p.reach ? p.reach : &dummy_u; }
            else { binding = 32; type = VK_DESCRIPTOR_TYPE_SAMPLER; }
            images[i].sampler = sampler;
            images[i].imageView = image ? image->view : VK_NULL_HANDLE;
            images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[i].dstSet = set; writes[i].dstBinding = binding; writes[i].descriptorCount = 1;
            writes[i].descriptorType = type; writes[i].pImageInfo = &images[i];
        }
        f.vkUpdateDescriptorSets(f.device, 11, writes, 0, nullptr);
        const float numbers[28] = { p.inv_a[0], p.inv_a[1], 1.0f / p.w, 1.0f / p.h, p.k[0], p.k[1], p.k[2], p.k[3],
                                    p.m[0], p.m[1], p.m[2], p.m[3], p.n[0], p.n[1], p.n[2], p.n[3], p.o[0], p.o[1], p.o[2], p.o[3],
                                    p.q[0], p.q[1], p.q[2], p.q[3], zero_mean_now, linear ? 1.0f : 0.0f, p.r[0], p.r[1] };
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        f.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(numbers), numbers);
        f.vkCmdDispatch(cb, (p.w + 7) / 8, (p.h + 7) / 8, 1);
        if (wait) Barrier(cb);
    }

    // A pass of the light form's wider layout: how the two frames bend, the lists of tiles, the frames in between (outs).
    // counted 0, 1: a group for each tile of that list (else the picture's w x h). The caller waits for what it wrote.
    void RecordWide(VkCommandBuffer cb, const Pass &p, const MsmImage *bends_a, const MsmImage *bends_b, const MsmImage *const *outs, uint32_t outs_n, int counted = -1)
    {
        if (pass >= kPasses || !p.pipe) return;
        ++pass;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pools[pair]; ai.descriptorSetCount = 1; ai.pSetLayouts = &wide_set_layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (f.vkAllocateDescriptorSets(f.device, &ai, &set) != VK_SUCCESS) return;
        VkDescriptorImageInfo images[13] = {}, written[kAtOnce] = {};
        const VkDescriptorBufferInfo lists = {tile_lists, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet writes[16] = {};
        uint32_t n = 0;
        auto image = [&](uint32_t binding, VkDescriptorType type, const MsmImage *of, const MsmImage &none) {
            images[n].sampler = sampler;
            images[n].imageView = of && *of ? of->view : none.view;
            images[n].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            writes[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[n].dstSet = set; writes[n].dstBinding = binding; writes[n].descriptorCount = 1; writes[n].descriptorType = type; writes[n].pImageInfo = &images[n];
            ++n;
        };
        for (uint32_t i = 0; i < 6; ++i) image(i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, p.read[i], dummy_f);
        for (uint32_t i = 0; i < 2; ++i) image(6 + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, p.reached[i], dummy_u);
        image(8, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, bends_a, dummy_f);
        image(9, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, bends_b, dummy_f);
        image(16, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, p.write, dummy_f);
        image(17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, p.reach, dummy_u);
        image(32, VK_DESCRIPTOR_TYPE_SAMPLER, nullptr, dummy_f);
        for (uint32_t i = 0; i < kAtOnce; ++i)
        {
            const MsmImage *one = outs && i < outs_n ? outs[i] : nullptr;
            written[i].imageView = one && *one ? one->view : dummy_f.view;
            written[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        writes[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[n].dstSet = set; writes[n].dstBinding = 19; writes[n].descriptorCount = kAtOnce; writes[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[n++].pImageInfo = written;
        for (const uint32_t binding : {10u, 18u})
        {
            writes[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[n].dstSet = set; writes[n].dstBinding = binding; writes[n].descriptorCount = 1; writes[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[n++].pBufferInfo = &lists;
        }
        f.vkUpdateDescriptorSets(f.device, n, writes, 0, nullptr);
        const float numbers[28] = { p.inv_a[0], p.inv_a[1], 1.0f / p.w, 1.0f / p.h, p.k[0], p.k[1], p.k[2], p.k[3],
                                    p.m[0], p.m[1], p.m[2], p.m[3], p.n[0], p.n[1], p.n[2], p.n[3], p.o[0], p.o[1], p.o[2], p.o[3],
                                    p.q[0], p.q[1], p.q[2], p.q[3], zero_mean_now, linear ? 1.0f : 0.0f, p.r[0], p.r[1] };
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, wide_layout, 0, 1, &set, 0, nullptr);
        f.vkCmdPushConstants(cb, wide_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(numbers), numbers);
        if (counted >= 0) f.vkCmdDispatchIndirect(cb, tile_lists, 16ull * counted);
        else f.vkCmdDispatch(cb, (p.w + 7) / 8, (p.h + 7) / 8, 1);
    }

#include "tri_vk.inl"
#include "smai_draw.inl"
};
