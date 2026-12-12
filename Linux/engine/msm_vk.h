// msm_vk.h - SMFG 1.2 on Vulkan: the Windows engine's own generator (Engine\msm_fg.h) with its passes as SPIR-V
// (spirv\msm_spirv.h - made from the same shader text by Linux\tools\build_spirv.py) and its numbers (spirv\msm_tune.h,
// word for word). What msm_fg.h does with D3D12 this does with Vulkan, pass for pass, number for number:
//   - every picture of its own lives in VK_IMAGE_LAYOUT_GENERAL, and each pass is followed by one barrier (a pass's
//     results are read by the next), where D3D12 turned each written picture to UAV and back;
//   - a pass's eight pictures read, two written and the sampler are one descriptor set, from a ring of eight pools (a
//     pool is reset when its turn comes round again - the D3D12 heap's eight tables a pair);
//   - the pass's 28 numbers are push constants (112 bytes, the cbuffer's own layout - round 88: r too);
//   - the marks are a 32-bit number a pixel (D3D12: 8 bits): the one picture the passes add to atomically says r32ui,
//     and the marks are written through the same place.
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
    MsmTune tune;
    uint32_t full_w = 0, full_h = 0, w = 0, h = 0;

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
        for (const MsmSpirvPass &pass : kMsmSpirv)
        {
            VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = pass.bytes; mi.pCode = pass.code;
            VkShaderModule module = VK_NULL_HANDLE;
            if (f.vkCreateShaderModule(f.device, &mi, nullptr, &module) != VK_SUCCESS) return Fail(pass.name);
            VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, pass.name, nullptr};
            ci.layout = layout;
            VkPipeline pipe = VK_NULL_HANDLE;
            const VkResult made = f.vkCreateComputePipelines(f.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
            f.vkDestroyShaderModule(f.device, module, nullptr);
            if (made != VK_SUCCESS) return Fail(pass.name);
            pipes.push_back(pipe);
            names.push_back(pass.name);
        }
        luma = Pipe("LumaMain"); halve = Pipe("HalveMain"); search = Pipe("SearchMain"); refine = Pipe("RefineMain");
        relax = Pipe("RelaxMain"); far_away = Pipe("FarMain"); fill = Pipe("FillMain"); cross_splat = Pipe("CrossSplatMain");
        cross = Pipe("CrossMain"); subpel = Pipe("SubpelMain"); at_large = Pipe("LargeMain"); mark = Pipe("MarkMain");
        clear = Pipe("ClearMain"); splat = Pipe("SplatMain"); resolve = Pipe("ResolveMain"); edge = Pipe("EdgeMain");
        align = Pipe("AlignMain"); warp = Pipe("WarpMain");
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 1000.0f;
        if (f.vkCreateSampler(f.device, &si, nullptr, &sampler) != VK_SUCCESS) return Fail("its sampler");
        VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kPasses * 8}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kPasses * 2},
                                         {VK_DESCRIPTOR_TYPE_SAMPLER, kPasses}};
        for (auto &pool : pools)
        {
            VkDescriptorPoolCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            di.maxSets = kPasses; di.poolSizeCount = 3; di.pPoolSizes = sizes;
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

    // What it works in, for frames of this size (msm_fg.h: MsmReady). share: "Flow", percent.
    bool Ready(uint32_t fw, uint32_t fh, int share)
    {
        if (failed || !pipelines_made) return false;
        uint32_t nw = 0, nh = 0;
        Size(fw, fh, share, nw, nh);
        if (fw == full_w && fh == full_h && nw == w && nh == h && resolved) return true;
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
        full_w = fw; full_h = fh; w = nw; h = nh;
        char line[200];
        snprintf(line, sizeof(line), "[msm] SMFG 1.4 (Vulkan): the motion is looked for at %ux%u (%u x %u blocks), frames in between drawn at %ux%u",
                 w, h, bw[0], bh[0], fw, fh);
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
        // Round 101, "Triangle Mesh" (tri_vk.inl): the pair's work done by the mesh of triangles instead.
        if (TriWanted() && TriEnsure(before.format)) { Settle(cb); TriPair(cb, before, after, ask); return; }
        int set_before = -1;
        if (chained) for (int set = 0; set < 2; ++set) if (holds[set] == before.image) set_before = set;
        // (Round 87 / 88: the pair before's way back kept - the one written last becomes the one read.)
        back_kept = set_before >= 0 && back_kept && tune.keep > 0.0f;
        std::swap(flow[1], back_before);
        if (set_before < 0) { set_before = 0; Brightness(cb, before, 0); }
        const int set_after = 1 - set_before;
        Brightness(cb, after, set_after);
        chained = true;
        fast = ask.fast;
        const uint32_t last = kLevels - 1;
        const float per_texel_x = static_cast<float>(full_w) / w, per_texel_y = static_cast<float>(full_h) / h;
        const MsmImage *settled[2][kLevels] = {};
        for (int way = 0; way < 2; ++way)
        {
            const int from = way == 0 ? set_before : set_after, to = way == 0 ? set_after : set_before;
            for (int level = static_cast<int>(last); level >= 0; --level)
            {
                Pass p;
                p.read[0] = &bright[from][level]; p.read[1] = &bright[to][level];
                p.inv_a[0] = 1.0f / lw[level]; p.inv_a[1] = 1.0f / lh[level];
                p.w = bw[level]; p.h = bh[level];
                p.m[2] = static_cast<float>(bw[level] - 1); p.m[3] = static_cast<float>(bh[level] - 1);
                p.write = &blocks[way][level][0];
                p.k[2] = tune.sure_gain; p.k[3] = tune.sure_floor;
                if (level == static_cast<int>(last))
                {
                    p.pipe = search;
                    p.k[0] = tune.search_far;
                    const float sign = way == 0 ? 1.0f : -1.0f, texel = static_cast<float>(1u << last);
                    p.n[0] = sign * ask.expected_x / (per_texel_x * texel); p.n[1] = sign * ask.expected_y / (per_texel_y * texel);
                }
                else
                {
                    p.pipe = refine;
                    p.k[0] = tune.refine_far; p.k[1] = tune.refine_plain;
                    p.read[2] = settled[way][level + 1];
                    p.m[0] = static_cast<float>(bw[level + 1] - 1); p.m[1] = static_cast<float>(bh[level + 1] - 1);
                }
                Record(cb, p);
                int turn = 0;
                const int times = ask.fast ? (level >= static_cast<int>(last) - 1 ? 2 : 1)
                                           : (level == 0 ? tune.relax_large : level >= static_cast<int>(last) - 1 ? tune.relax_small : tune.relax_mid);
                for (int i = 0; i < times; ++i)
                {
                    Pass q = p;
                    q.pipe = relax;
                    q.k[0] = tune.relax_far;
                    q.read[2] = &blocks[way][level][turn];
                    q.write = &blocks[way][level][1 - turn];
                    Record(cb, q);
                    turn = 1 - turn;
                }
                if (level == 1 && tune.far_reach >= 2.0f)
                {
                    Pass q = p;
                    q.pipe = far_away;
                    q.read[2] = &blocks[way][level][turn];
                    q.write = &blocks[way][level][1 - turn];
                    q.n[0] = tune.found_floor; q.n[1] = tune.found_contrast; q.n[2] = tune.far_share; q.n[3] = tune.far_floor;
                    q.m[0] = tune.far_reach; q.m[1] = tune.shows_floor;
                    Record(cb, q);
                    turn = 1 - turn;
                }
                settled[way][level] = &blocks[way][level][turn];
            }
        }
        if (tune.cross > 0.5f && !ask.fast)
        {
            for (int way = 0; way < 2; ++way)
            {
                Pass wipe;
                wipe.pipe = clear; wipe.reach = &landed[way]; wipe.w = bw[0]; wipe.h = bh[0];
                Record(cb, wipe);
                Pass p;
                p.pipe = cross_splat;
                p.read[0] = settled[way][0];
                p.reach = &landed[way];
                p.w = bw[0]; p.h = bh[0];
                p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
                Record(cb, p);
            }
            const MsmImage *told[2] = {};
            for (int way = 0; way < 2; ++way)
            {
                const int from = way == 0 ? set_before : set_after, to = way == 0 ? set_after : set_before;
                const MsmImage *other = settled[way][0] == &blocks[way][0][0] ? &blocks[way][0][1] : &blocks[way][0][0];
                Pass p;
                p.pipe = cross;
                p.read[0] = &bright[from][0]; p.read[1] = &bright[to][0];
                p.read[2] = settled[way][0];
                p.reached[0] = &landed[1 - way];
                told[way] = other;
                p.write = other;
                p.inv_a[0] = 1.0f / lw[0]; p.inv_a[1] = 1.0f / lh[0];
                p.w = bw[0]; p.h = bh[0];
                p.k[0] = tune.cross_floor; p.k[1] = tune.cross_share; p.k[2] = tune.sure_gain; p.k[3] = tune.sure_floor;
                Record(cb, p);
            }
            for (int way = 0; way < 2; ++way) settled[way][0] = told[way];
        }
        for (int way = 0; way < 2; ++way)
        {
            const int from = way == 0 ? set_before : set_after, to = way == 0 ? set_after : set_before;
            Pass p;
            p.pipe = subpel;
            p.read[0] = &bright[from][0]; p.read[1] = &bright[to][0];
            p.read[2] = settled[way][0]; p.read[3] = settled[1 - way][0];
            p.write = &rough[way];
            p.inv_a[0] = 1.0f / lw[0]; p.inv_a[1] = 1.0f / lh[0];
            p.w = bw[0]; p.h = bh[0];
            p.k[0] = tune.found_floor; p.k[1] = tune.found_contrast; p.k[2] = tune.back_floor; p.k[3] = tune.back_far;
            p.m[0] = tune.shows_gain; p.m[1] = tune.shows_floor;
            p.m[2] = static_cast<float>(bw[0] - 1); p.m[3] = static_cast<float>(bh[0] - 1);
            Record(cb, p);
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
            Record(cb, p);
        }
        for (int way = 0; way < 2; ++way)
        {
            Pass p;
            p.pipe = fill;
            p.read[0] = &rough[way]; p.read[1] = &large[way];
            p.read[2] = way == 0 ? &before : &after; p.read[3] = way == 0 ? &after : &before;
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
            Record(cb, p);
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
            Record(cb, p);
            marks_hold = 2;
        }
        aligned = false;
        if (tune.align > 0.0f && tune.direct > 0.0f)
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

    // A frame in between of the last pair at `moment` (0 the frame before .. 1 the frame after) into `into`
    // (msm_fg.h: MsmFrame).
    void Frame(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmImage &into, float moment)
    {
        if (!resolved) return;
        if (TriWanted() && tri_kept && t_draw) { TriFrame(cb, before, after, into, moment); return; }      // (round 101: the triangles draw it)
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
    // GENERAL by the next Pair (or by Settle). usage: what more than sampled and storage it is used for.
    bool MakeImage(uint32_t iw, uint32_t ih, VkFormat format, MsmImage &out,
                   VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
    {
        VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D; ii.format = format; ii.extent = {iw, ih, 1};
        ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = usage; ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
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
        for (auto &image : marks) Free(image);
        marks_hold = 0; aligned = false; chained = false;
        TriClose();
        holds[0] = holds[1] = VK_NULL_HANDLE;
        full_w = full_h = w = h = 0;
    }

    // Everything. The device must be done with it.
    void Destroy()
    {
        Close();
        TriDestroy();
        HudFree();
        Free(dummy_f); Free(dummy_u);
        for (VkPipeline pipe : pipes) f.vkDestroyPipeline(f.device, pipe, nullptr);
        pipes.clear(); names.clear();
        for (auto &pool : pools) if (pool) { f.vkDestroyDescriptorPool(f.device, pool, nullptr); pool = VK_NULL_HANDLE; }
        if (sampler) f.vkDestroySampler(f.device, sampler, nullptr);
        if (layout) f.vkDestroyPipelineLayout(f.device, layout, nullptr);
        if (set_layout) f.vkDestroyDescriptorSetLayout(f.device, set_layout, nullptr);
        sampler = VK_NULL_HANDLE; layout = VK_NULL_HANDLE; set_layout = VK_NULL_HANDLE;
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
    };

    VkFns f;
    std::function<void(const char *)> say = [](const char *) {};
    VkPhysicalDeviceMemoryProperties memory = {};
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorPool pools[kPairs] = {};
    std::vector<VkPipeline> pipes;
    std::vector<const char *> names;
    VkPipeline luma = VK_NULL_HANDLE, halve = VK_NULL_HANDLE, search = VK_NULL_HANDLE, refine = VK_NULL_HANDLE, relax = VK_NULL_HANDLE,
               far_away = VK_NULL_HANDLE, fill = VK_NULL_HANDLE, cross_splat = VK_NULL_HANDLE, cross = VK_NULL_HANDLE,
               subpel = VK_NULL_HANDLE, at_large = VK_NULL_HANDLE, mark = VK_NULL_HANDLE, clear = VK_NULL_HANDLE, splat = VK_NULL_HANDLE,
               resolve = VK_NULL_HANDLE, edge = VK_NULL_HANDLE, align = VK_NULL_HANDLE, warp = VK_NULL_HANDLE;
    bool pipelines_made = false, failed = false;
    uint32_t lw[kLevels] = {}, lh[kLevels] = {}, bw[kLevels] = {}, bh[kLevels] = {};
    MsmImage bright[2][kLevels], blocks[2][kLevels][2], flow[2], rough[2], large[2], landed[2], resolving, resolved, nudge, marks[2];
    MsmImage back_before;                           // round 87 / 88: the pair before's way back (flow[1] and it change places)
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

    VkPipeline Pipe(const char *name)
    {
        for (size_t i = 0; i < names.size(); ++i) if (strcmp(names[i], name) == 0) return pipes[i];
        return VK_NULL_HANDLE;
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

    void Brightness(VkCommandBuffer cb, const MsmImage &frame, int set)
    {
        Pass p;
        p.pipe = luma;
        p.read[0] = &frame; p.write = &bright[set][0];
        p.w = lw[0]; p.h = lh[0];
        p.inv_a[0] = 1.0f / full_w; p.inv_a[1] = 1.0f / full_h;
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

    void Record(VkCommandBuffer cb, const Pass &p)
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
                                    p.q[0], p.q[1], p.q[2], p.q[3], zero_mean_now, linear ? 1.0f : 0.0f, 0.0f, 0.0f };
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        f.vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(numbers), numbers);
        f.vkCmdDispatch(cb, (p.w + 7) / 8, (p.h + 7) / 8, 1);
        Barrier(cb);
    }

#include "tri_vk.inl"
};
