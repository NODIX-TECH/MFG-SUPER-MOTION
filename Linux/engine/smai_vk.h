// smai_vk.h (1.1.6) - SMAI 1.2 on Linux: its network run by the engine itself, in Vulkan compute passes, on any card.
//
// On Windows the same files (smai12.onnx, smai12-lite.onnx) go through DirectML, a piece of it at a time (Engine\msm_ai12n.h). Here their
// numbers are read out of them as they are, laid out for the passes of smai_vk.hlsl, and every step of the network is one of those passes:
//   - a card with matrix units this knows how to ask (VK_KHR_cooperative_matrix, sixteen by sixteen half floats: NVIDIA's RTX) runs the layers
//     by them; any other card by plain calculation, in half floats where it has them;
//   - the frame before's features are kept from the last pair, so each real frame is looked at once.
// What the network answers is made into the frames in between by msm_vk.h (smai_draw.inl), as msm_ai12.h does it.
//
// Everything of it is one object made whole by Make - on any thread, nothing of the generator's is touched - and used from then on by the one
// that records the frames.
#pragma once
#include "vk_fns.h"
#include "spirv/smai_spirv.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

class SmaiVk
{
public:
    static constexpr uint32_t kW = 640, kH = 384, kFine = 120;      // the network's picture; the numbers beside the motion, a coarse place
    static constexpr uint32_t kMidW = 3 * kW, kMidH = 3 * kH;       // the middle pictures (msm_ai12.h: kMidW)
    static constexpr uint32_t kAtOnce = 5;
    using Picture = MsmImage;       // (msm_vk.h, which reads this file after it)
    // What the drawing works with (smai_draw.inl): its passes, and its pictures - the answer (the field, the trusts, what is held), the middle
    // pictures, the sums, the field put right.
    VkPipeline mid = VK_NULL_HANDLE, nudge = VK_NULL_HANDLE, words = VK_NULL_HANDLE, hold = VK_NULL_HANDLE, sums = VK_NULL_HANDLE, plain[kAtOnce] = {}, held[kAtOnce] = {};
    Picture answer, trust, holds, middle, sum[3], fine;
    std::string name;               // "SMAI 1.2" / "SMAI 1.2 lite", as the app writes them
    int model = 0;                  // 4, 5 (the app's ai_model)
    bool matrix = false;            // by the card's matrix units
    std::function<void(VkCommandBuffer, const char *)> stamp;       // (tests: told of each step as it is recorded)

    // layout, wide: the drawing's two pipeline layouts (msm_vk.h's own). between: the queue families that may record it.
    bool Make(const VkFns &fns, const std::string &folder, int which, VkPipelineLayout layout, VkPipelineLayout wide, const std::vector<uint32_t> &between,
              std::function<void(const char *)> log)
    {
        f = fns; say = std::move(log); model = which; families = between;
        name = which == 5 ? "SMAI 1.2 lite" : "SMAI 1.2";
        f.vkGetPhysicalDeviceMemoryProperties(f.physical, &memory);
        const std::string file = folder + (which == 5 ? "/smai12-lite.onnx" : "/smai12.onnx");
        std::vector<uint8_t> bytes;
        if (FILE *in = fopen(file.c_str(), "rb"))
        {
            fseek(in, 0, SEEK_END);
            const long size = ftell(in);
            fseek(in, 0, SEEK_SET);
            if (size > 0) bytes.resize(static_cast<size_t>(size));
            if (!bytes.empty() && fread(bytes.data(), 1, bytes.size(), in) != bytes.size()) bytes.clear();
            fclose(in);
        }
        if (bytes.empty()) return No((file + " is not there").c_str());
        if (!Tensors(bytes.data(), bytes.data() + bytes.size(), t)) return No("its file is not one this engine reads");
        half = f.half_floats;
        matrix = f.matrix_units && half;
        bool whole = false;
        for (;;)
        {
            whole = Layouts() && Plan() && Buffers() && Pictures() && Drawing(layout, wide);
            if (whole || !matrix) break;
            say(("[smai] not by the card's matrix units (" + why + ") - plainly").c_str());
            Destroy();
            matrix = false; why.clear();
        }
        t.clear();
        if (!whole) { Destroy(); return false; }
        char line[240];
        snprintf(line, sizeof(line), "[smai] %s is ready: %zu steps %s, %.0f MB of numbers, %.0f MB to work in", name.c_str(), eyes[0].size() + net[0].size(),
                 matrix ? "by the card's matrix units" : half ? "in half floats" : "in whole floats", weights.size() * 2 / 1048576.0, arena_halves * 2 / 1048576.0);
        say(line);
        weights = std::vector<uint16_t>();
        return true;
    }
    const std::string &Why() const { return why; }

    // The network's work for a pair, up to its answer in the three pictures (all written, not yet waited for by more than compute passes).
    // slot: where the frame after's features go, 0 or 1 (the frame before's are, or go, in the other); known: the frame before's are there from
    // the last pair. linear: the frames are linear light.
    void Net(VkCommandBuffer cb, VkImageView before, VkImageView after, uint32_t full_w, uint32_t full_h, bool linear, int slot, bool known)
    {
        Begin(cb);
        if (!known) Eyes(cb, before, full_w, full_h, linear, 1 - slot);
        Eyes(cb, after, full_w, full_h, linear, slot);
        Run(cb, net[slot]);
    }

    // The card must be done with it.
    void Destroy()
    {
        for (VkPipeline p : pipes) f.vkDestroyPipeline(f.device, p, nullptr);
        pipes.clear(); made.clear(); laid.clear();
        for (Picture *p : {&answer, &trust, &holds, &middle, &sum[0], &sum[1], &sum[2], &fine})
        {
            if (p->view) f.vkDestroyImageView(f.device, p->view, nullptr);
            if (p->image) f.vkDestroyImage(f.device, p->image, nullptr);
            if (p->memory) f.vkFreeMemory(f.device, p->memory, nullptr);
            *p = Picture();
        }
        Drop(arena); Drop(numbers); Drop(staging);
        if (pool) f.vkDestroyDescriptorPool(f.device, pool, nullptr);
        if (sampler) f.vkDestroySampler(f.device, sampler, nullptr);
        if (own_layout) f.vkDestroyPipelineLayout(f.device, own_layout, nullptr);
        if (set_layout) f.vkDestroyDescriptorSetLayout(f.device, set_layout, nullptr);
        pool = VK_NULL_HANDLE; sampler = VK_NULL_HANDLE; own_layout = VK_NULL_HANDLE; set_layout = VK_NULL_HANDLE;
        for (auto &list : eyes) list.clear();
        for (auto &list : net) list.clear();
        weights.clear();
        arena_halves = 0; staged = 0; begun = 0; turn = 0;
    }

private:
    struct Numbers      // (smai_vk.hlsl: Numbers)
    {
        uint32_t w = 0, h = 0, in_row = 0, in_one = 0, in_from = 0, out_row = 0, out_one = 0, out_from = 0, eights = 0, act = 0, w_from = 0, b_from = 0, m_row = 0, m_one = 0, m_from = 0, pad = 0;
        float f[4] = {};
    };
    static_assert(sizeof(Numbers) == 80, "smai_vk.hlsl's numbers");
    struct Step { VkPipeline pipe = VK_NULL_HANDLE; Numbers n; uint32_t x = 1, y = 1, z = 1; bool wait = true; std::string name; };
    // A map in the arena, or some channels of one: where it begins (its border too), its places, from one place to the next.
    struct Map
    {
        uint32_t at = 0, w = 0, h = 0, one = 0, edge = 1;
        uint32_t row() const { return (w + 2 * edge) * one; }
        uint32_t first() const { return at + edge * (row() + one); }        // (its place 0, 0)
        Map from(uint32_t channel) const { Map m = *this; m.at += channel; return m; }
    };
    struct Tensor { std::vector<uint32_t> dims; int kind = 0; const uint8_t *raw = nullptr; size_t bytes = 0; };
    struct Part { uint32_t file, count, at; };          // (channels of a layer's input: which of the file's, how many, where they are in the map)
    struct Buffer { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; void *data = nullptr; };

    VkFns f;
    std::function<void(const char *)> say = [](const char *) {};
    std::string why;
    std::vector<uint32_t> families;
    VkPhysicalDeviceMemoryProperties memory = {};
    std::map<std::string, Tensor> t;
    std::map<std::string, VkPipeline> made;
    std::map<std::string, uint32_t> laid;               // (a layer's numbers: where they begin)
    std::vector<VkPipeline> pipes;
    std::vector<uint16_t> weights;
    std::vector<Step> eyes[2], net[2];
    Step prep[2];
    uint64_t arena_halves = 0;
    bool half = false;
    Buffer arena, numbers, staging;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout own_layout = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    static constexpr uint32_t kSets = 65;               // (one for the steps, the rest in turn for the frames read: two a pair)
    VkDescriptorSet sets[kSets] = {};
    uint32_t turn = 0;
    uint64_t begun = 0;                                 // the pairs recorded
    VkDeviceSize staged = 0;                            // (the numbers' bytes, on their way to the card)

    bool No(const char *what) { why = what; return false; }
    static uint32_t Pad(uint32_t channels) { return (channels + 15) & ~15u; }

    // The tensors of an ONNX file by name, where their numbers lie in it (msm_ai12n.h's Tensors).
    static bool Tensors(const uint8_t *at, const uint8_t *end, std::map<std::string, Tensor> &into)
    {
        struct Field { uint32_t number = 0, wire = 0; uint64_t value = 0; const uint8_t *from = nullptr, *to = nullptr; };
        auto number = [](const uint8_t *&p, const uint8_t *e, uint64_t &v) {
            v = 0;
            for (int s = 0; p < e && s < 64; s += 7) { const uint8_t c = *p++; v |= static_cast<uint64_t>(c & 127) << s; if (!(c & 128)) return true; }
            return false;
        };
        auto next = [&](const uint8_t *&p, const uint8_t *e, Field &d) {
            uint64_t key = 0;
            if (!number(p, e, key)) return false;
            d = Field(); d.number = static_cast<uint32_t>(key >> 3); d.wire = static_cast<uint32_t>(key & 7);
            if (d.wire == 0) return number(p, e, d.value);
            uint64_t n = d.wire == 1 ? 8 : d.wire == 5 ? 4 : 0;
            if (d.wire == 2 && !number(p, e, n)) return false;
            if ((d.wire != 1 && d.wire != 2 && d.wire != 5) || n > static_cast<uint64_t>(e - p)) return false;
            d.from = p; d.to = p += n;
            return true;
        };
        for (Field m; at < end;)
        {
            if (!next(at, end, m)) return false;
            if (m.number != 7 || m.wire != 2) continue;             // (the graph)
            for (const uint8_t *p = m.from; p < m.to;)
            {
                Field d;
                if (!next(p, m.to, d)) return false;
                if (d.number != 5 || d.wire != 2) continue;         // (a tensor of its own)
                Tensor one;
                std::string named;
                for (const uint8_t *q = d.from; q < d.to;)
                {
                    Field v;
                    if (!next(q, d.to, v)) return false;
                    if (v.number == 1 && v.wire == 0) one.dims.push_back(static_cast<uint32_t>(v.value));
                    else if (v.number == 1 && v.wire == 2) for (const uint8_t *e = v.from; e < v.to;) { uint64_t n = 0; if (!number(e, v.to, n)) return false; one.dims.push_back(static_cast<uint32_t>(n)); }
                    else if (v.number == 2 && v.wire == 0) one.kind = static_cast<int>(v.value);
                    else if (v.number == 8 && v.wire == 2) named.assign(reinterpret_cast<const char *>(v.from), static_cast<size_t>(v.to - v.from));
                    else if (v.number == 9 && v.wire == 2) { one.raw = v.from; one.bytes = static_cast<size_t>(v.to - v.from); }
                }
                into[named] = one;
            }
        }
        return !into.empty();
    }

    // ---- the passes
    VkPipeline Pass(const std::string &what, VkPipelineLayout with = VK_NULL_HANDLE)
    {
        const auto had = made.find(what);
        if (had != made.end()) return had->second;
        for (const SmaiSpirvPass &one : kSmaiSpirv)
        {
            if (what != one.name) continue;
            VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = one.bytes; mi.pCode = one.code;
            VkShaderModule module = VK_NULL_HANDLE;
            if (f.vkCreateShaderModule(f.device, &mi, nullptr, &module) != VK_SUCCESS) break;
            VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, one.begins, nullptr};
            ci.layout = with ? with : own_layout;
            VkPipeline pipe = VK_NULL_HANDLE;
            const VkResult r = f.vkCreateComputePipelines(f.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe);
            f.vkDestroyShaderModule(f.device, module, nullptr);
            if (r != VK_SUCCESS) break;
            pipes.push_back(pipe);
            made[what] = pipe;
            return pipe;
        }
        if (why.empty()) why = "this card would not take its pass " + what;
        return VK_NULL_HANDLE;
    }

    bool Layouts()
    {
        VkDescriptorSetLayoutBinding b[9] = {};
        for (uint32_t i = 0; i < 9; ++i)
            b[i] = {i, i < 4 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : i == 4 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : i == 5 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                    VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 9; li.pBindings = b;
        if (f.vkCreateDescriptorSetLayout(f.device, &li, nullptr, &set_layout) != VK_SUCCESS) return No("its descriptor layout");
        const VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Numbers)};
        VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount = 1; pi.pSetLayouts = &set_layout; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &range;
        if (f.vkCreatePipelineLayout(f.device, &pi, nullptr, &own_layout) != VK_SUCCESS) return No("its pipeline layout");
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (f.vkCreateSampler(f.device, &si, nullptr, &sampler) != VK_SUCCESS) return No("its sampler");
        return true;
    }

    // ---- the network, step by step
    Map New(uint32_t w, uint32_t h, uint32_t channels, uint32_t edge = 1)
    {
        Map m;
        m.at = static_cast<uint32_t>(arena_halves); m.w = w; m.h = h; m.one = channels; m.edge = edge;
        arena_halves += static_cast<uint64_t>(m.row()) * (h + 2 * edge) + 32;          // (and room behind it)
        arena_halves = (arena_halves + 31) & ~31ull;
        return m;
    }
    uint32_t Width(const char *what) const { const auto i = t.find(what); return i == t.end() || i->second.dims.empty() ? 0u : i->second.dims[0]; }

    // Outputs done at once by the matrix units: 64, 32 or 16 of them.
    static uint32_t Blocks(uint32_t outputs) { return outputs % 64 == 0 ? 4 : outputs % 32 == 0 ? 2 : 1; }

    // A layer's numbers, laid out as its pass reads them: for each lot of outputs their biases, then - the input's channels by eight or sixteen,
    // the places of the kernel, each channel - what it gives each output. `parts`: which of the map's channels are the file's (the others: nothing).
    bool Lay(const std::string &layer, const std::vector<Part> &parts, uint32_t in_channels, uint32_t taps, bool by_matrix, uint32_t &from)
    {
        const auto had = laid.find(layer);
        if (had != laid.end()) { from = had->second; return true; }
        const auto w = t.find(layer + ".weight"), b = t.find(layer + ".bias");
        if (w == t.end() || w->second.kind != 10 || w->second.dims.size() != 4 || w->second.dims[2] != taps || w->second.dims[3] != taps) return No(("a layer is not the one expected: " + layer).c_str());
        const uint32_t outs = w->second.dims[0], ins = w->second.dims[1], square = taps * taps;
        if (w->second.bytes != static_cast<size_t>(outs) * ins * square * 2) return No(("a layer's numbers: " + layer).c_str());
        const bool biased = b != t.end() && b->second.kind == 10 && b->second.bytes == static_cast<size_t>(outs) * 2;
        std::vector<int> of(in_channels, -1);
        for (const Part &p : parts) for (uint32_t c = 0; c < p.count; ++c) if (p.at + c < in_channels && p.file + c < ins) of[p.at + c] = static_cast<int>(p.file + c);
        auto weight = [&](uint32_t o, uint32_t i, uint32_t k) -> uint16_t {
            if (o >= outs || of[i] < 0) return 0;
            uint16_t v; memcpy(&v, w->second.raw + ((static_cast<size_t>(o) * ins + static_cast<size_t>(of[i])) * square + k) * 2, 2);
            return v;
        };
        auto bias = [&](uint32_t o) -> uint16_t { if (!biased || o >= outs) return 0; uint16_t v; memcpy(&v, b->second.raw + static_cast<size_t>(o) * 2, 2); return v; };
        weights.resize((weights.size() + 31) & ~static_cast<size_t>(31), 0);
        from = static_cast<uint32_t>(weights.size());
        const uint32_t padded = Pad(outs), blocks = by_matrix ? Blocks(padded) : 0, lot = by_matrix ? blocks * 16 : 8, group = by_matrix ? 16 : 8;
        for (uint32_t o = 0; o < padded; o += lot)
        {
            if (by_matrix)
            {
                // (The biases as a matrix: the same row for each of sixteen places.)
                for (uint32_t n = 0; n < blocks; ++n) for (uint32_t r = 0; r < 16; ++r) for (uint32_t e = 0; e < 16; ++e) weights.push_back(bias(o + n * 16 + e));
                for (uint32_t i = 0; i < in_channels; i += group) for (uint32_t k = 0; k < square; ++k) for (uint32_t n = 0; n < blocks; ++n)
                    for (uint32_t j = 0; j < 16; ++j) for (uint32_t e = 0; e < 16; ++e) weights.push_back(weight(o + n * 16 + e, i + j, k));
            }
            else
            {
                for (uint32_t e = 0; e < 8; ++e) weights.push_back(bias(o + e));
                for (uint32_t i = 0; i < in_channels; i += group) for (uint32_t k = 0; k < square; ++k)
                    for (uint32_t j = 0; j < 8; ++j) for (uint32_t e = 0; e < 8; ++e) weights.push_back(weight(o + e, i + j, k));
            }
        }
        laid[layer] = from;
        return true;
    }

    // A layer from one map into another (its size the one written; stride 2: half the one read).
    bool Layer(std::vector<Step> &to, const std::string &layer, const Map &in, const Map &out, uint32_t in_channels, uint32_t stride, bool act, std::vector<Part> parts = {}, bool wait = true)
    {
        const auto w = t.find(layer + ".weight");
        if (w == t.end() || w->second.dims.size() != 4) return No(("a layer is not there: " + layer).c_str());
        const uint32_t outs = Pad(w->second.dims[0]), taps = w->second.dims[2];
        if (parts.empty()) parts.push_back({0, w->second.dims[1], 0});
        const bool by_matrix = matrix && in_channels % 16 == 0 && in.one % 16 == 0 && out.w >= 16;
        Step s;
        if (!Lay(layer, parts, in_channels, taps, by_matrix, s.n.w_from)) return false;
        char what[40];
        if (by_matrix)
        {
            const uint32_t runs = out.w % 80 == 0 ? 5 : 3, blocks = Blocks(outs);
            snprintf(what, sizeof(what), "LayerT%uS%uA%uB%u", taps, stride, runs, blocks);
            s.x = (out.w + 16 * runs - 1) / (16 * runs); s.y = out.h; s.z = outs / (16 * blocks);
            s.n.eights = in_channels / 16;
        }
        else
        {
            // (Fewer places a thread on the smallest maps: they would not keep the whole card busy. And never eight of them at a time but for one tap:
            // a seventh faster on an RTX 3060, ten times as slow on an Intel UHD 730, which has not the registers for it.)
            const uint32_t px = taps == 1 ? 4 : stride == 1 && out.w < 80 && outs <= 128 ? 1 : 2, across = px * 10, down = 2 * (px == 4 ? 12 : 6);
            snprintf(what, sizeof(what), "LayerT%uS%uP%u2H%d", taps, stride, px, half ? 1 : 0);
            s.x = (out.w + across - 1) / across; s.y = (out.h + down - 1) / down; s.z = outs / 8;
            s.n.eights = in_channels / 8;
        }
        s.pipe = Pass(what);
        s.n.w = out.w; s.n.h = out.h;
        s.n.in_row = in.row(); s.n.in_one = in.one; s.n.in_from = taps == 1 ? in.first() : in.at;       // (three taps: from the place before, in the border)
        s.n.out_row = out.row(); s.n.out_one = out.one; s.n.out_from = out.first();
        s.n.act = act ? 1 : 0;
        s.wait = wait;
        s.name = layer;
        to.push_back(s);
        return s.pipe != VK_NULL_HANDLE;
    }
    // One of the passes between the layers: into `out`, eight by eight places a group.
    Step &Other(std::vector<Step> &to, const char *what, const Map &in, const Map &out, uint32_t channels, bool wait = true)
    {
        Step s;
        s.pipe = Pass(what);
        s.n.w = out.w; s.n.h = out.h;
        s.n.in_row = in.row(); s.n.in_one = in.one; s.n.in_from = in.first();
        s.n.out_row = out.row(); s.n.out_one = out.one; s.n.out_from = out.first();
        s.n.eights = channels / 8;
        s.x = (out.w + 7) / 8; s.y = (out.h + 7) / 8;
        s.wait = wait;
        s.name = what;
        to.push_back(s);
        return to.back();
    }
    static void Third(Step &s, const Map &m) { s.n.m_row = m.row(); s.n.m_one = m.one; s.n.m_from = m.first(); }

    // Every step of the network, for both turns of the two frames' places.
    bool Plan()
    {
        const uint32_t e1 = Width("n.eyes.0.1.0.weight"), e2 = Width("n.eyes.1.1.0.weight"), e3 = Width("n.eyes.2.1.0.weight"), e4 = Width("n.eyes.3.1.0.weight"), asks = Width("q.weight"),
                       near0 = Width("n.near.0.0.weight"), near1 = Width("n.near.1.0.weight"), g0 = Width("n.hand.0.weight"), g1 = Width("n.hand.1.weight"),
                       w0 = Width("n.think.0.0.0.weight"), w1 = Width("n.think.1.0.0.weight"), w2 = Width("n.think.2.0.0.weight"), close = Width("n.closer.0.weight"), after = Width("n.after.0.0.weight");
        const auto leans = t.find("leans"), at = t.find("at");
        constexpr uint32_t sw = kW / 16, sh = kH / 16, places = sw * sh;
        if (at == t.end() || at->second.dims != std::vector<uint32_t>{places, 33 * 15}) return No("its match is not the one expected");
        if (leans == t.end() || leans->second.kind != 1 || leans->second.bytes != 8) return No("it does not say how its match leans");
        float lean[2];
        memcpy(lean, leans->second.raw, sizeof(lean));
        if (!e1 || !e2 || !e3 || !e4 || !asks || !near0 || !near1 || !g0 || !g1 || !w0 || !w1 || !w2 || Width("n.last.weight") != kFine || (close && (Width("n.turn.weight") != 4 || !after)))
            return No("its layers are not the ones expected");
        const uint32_t E1 = Pad(e1), E2 = Pad(e2), E3 = Pad(e3), E4 = Pad(e4), Q = Pad(asks), N0 = Pad(near0), N1 = Pad(near1), G0 = Pad(g0), G1 = Pad(g1), W0 = Pad(w0), W1 = Pad(w1), W2 = Pad(w2), C = Pad(close);
        // The maps. Of each of the two frames: its features at 1/2, 1/4, 1/16, what the match asks by. Of the pair: all pairs, what the match found,
        // around each place; the joined ones each thought begins with; the features read where the motion says; and room to work in.
        const Map picture = New(kW, kH, 8), half1 = New(kW / 2, kH / 2, E1), quarter1 = New(kW / 4, kH / 4, E2), eighth1 = New(kW / 8, kH / 8, E3), eighth2 = New(kW / 8, kH / 8, E3), small1 = New(sw, sh, E4);
        Map halves[2], quarters[2], smalls[2], ask[2];
        for (int k = 0; k < 2; ++k) { halves[k] = New(kW / 2, kH / 2, E1); quarters[k] = New(kW / 4, kH / 4, E2); smalls[k] = New(sw, sh, E4); ask[k] = New(sw, sh, Q, 0); }
        const Map pairs = New(places, places, 1, 0), beside = New(places, 1, 4, 0);
        const Map join0 = New(sw, sh, 2 * E4 + 16), found = join0.from(2 * E4), t0[2] = {New(sw, sh, W0), New(sw, sh, W0)}, hand0 = New(sw, sh, G0), hand0b = New(sw, sh, G0);
        const Map join1 = New(kW / 8, kH / 8, N0 + G0), up0 = join1.from(N0), seen1 = New(kW / 4, kH / 4, 2 * E2), t1[2] = {New(kW / 8, kH / 8, W1), New(kW / 8, kH / 8, W1)}, hand1 = New(kW / 8, kH / 8, G1), hand1b = New(kW / 8, kH / 8, G1);
        const Map join2 = New(kW / 4, kH / 4, N1 + G1 + 2 * E2), up1 = join2.from(N1), seen0 = New(kW / 2, kH / 2, 2 * E1), t2[2] = {New(kW / 4, kH / 4, W2), New(kW / 4, kH / 4, W2)};
        const Map join3 = close ? New(kW / 4, kH / 4, C + W2) : Map(), thought = join3.from(C), turned = close ? New(kW / 4, kH / 4, 16) : Map(), moved = close ? New(kW / 4, kH / 4, 16) : Map(), fine_ = New(kW / 4, kH / 4, Pad(kFine));
        const std::string last = "n.last";
        for (int a = 0; a < 2; ++a)             // (a: the place the frame after has)
        {
            const int b = 1 - a;
            // The eyes, of the frame in place a.
            {
                std::vector<Step> &l = eyes[a];
                std::vector<Step> one;
                Other(one, "PrepMain", picture, picture, 8);
                prep[a] = one[0];
                if (!Layer(l, "n.eyes.0.0.0", picture, half1, 8, 2, true, {{0, 3, 0}}) || !Layer(l, "n.eyes.0.1.0", half1, halves[a], E1, 1, true) ||
                    !Layer(l, "n.eyes.1.0.0", halves[a], quarter1, E1, 2, true) || !Layer(l, "n.eyes.1.1.0", quarter1, quarters[a], E2, 1, true) ||
                    !Layer(l, "n.eyes.2.0.0", quarters[a], eighth1, E2, 2, true) || !Layer(l, "n.eyes.2.1.0", eighth1, eighth2, E3, 1, true) ||
                    !Layer(l, "n.eyes.3.0.0", eighth2, small1, E3, 2, true) || !Layer(l, "n.eyes.3.1.0", small1, smalls[a], E4, 1, true) ||
                    !Layer(l, "q", smalls[a], ask[a], E4, 1, false)) return false;
            }
            std::vector<Step> &l = net[a];
            // Every place against every place, and what the match finds in it: asked twice, the second time leaning to what is around.
            {
                Step s;
                s.pipe = Pass(matrix ? "AlikeA5B4" : half ? "AlikeH1" : "AlikeH0");
                s.n.w = places; s.n.h = places; s.n.in_one = Q; s.n.in_row = sw * Q; s.n.in_from = ask[b].at; s.n.b_from = ask[a].at;
                s.n.out_row = places; s.n.out_one = 1; s.n.out_from = pairs.at; s.n.eights = Q / (matrix ? 16 : 8);
                s.x = matrix ? (places / 16 + 4) / 5 : places / 64; s.y = places / 64;
                s.name = "AlikeMain";
                l.push_back(s);
            }
            l.back().wait = false;
            Other(l, "SideMain", smalls[b], join0, E4).n.b_from = smalls[a].first();
            const auto best = [&](float leans_to) {
                Step s;
                s.pipe = Pass("BestMain");
                s.n.w = sw; s.n.h = sh; s.n.in_row = places; s.n.in_from = pairs.at; s.n.b_from = beside.at;
                s.n.out_row = found.row(); s.n.out_one = found.one; s.n.out_from = found.first();
                s.n.f[0] = lean[0]; s.n.f[1] = leans_to;
                s.x = (sw + 3) / 4; s.y = sh;
                s.name = "BestMain";
                l.push_back(s);
            };
            best(0.0f);
            if (lean[1] > 0.0f)
            {
                Step &s = Other(l, "LeanMain", found, found, 8);
                s.n.out_from = beside.at;
                best(lean[1]);
            }
            // The thoughts at 1/16, 1/8, 1/4: each layer after layer; what one hands on is made twice the size for the next.
            const auto think = [&](const std::string &which, const Map &from, uint32_t channels, const std::vector<Part> &parts, const Map *room, uint32_t wide, const Map *into) -> const Map * {
                const Map *in = &from;
                int k = 0;
                for (; t.count(which + "." + std::to_string(k) + ".0.weight"); ++k)
                {
                    const bool ends = !t.count(which + "." + std::to_string(k + 1) + ".0.weight");
                    const Map *out = ends && into ? into : &room[k & 1];
                    if (!Layer(l, which + "." + std::to_string(k) + ".0", *in, *out, k == 0 ? channels : wide, 1, true, k == 0 ? parts : std::vector<Part>())) return nullptr;
                    in = out;
                }
                return in;
            };
            const Map *x = think("n.think.0", join0, 2 * E4 + 16, {{0, e4, 0}, {e4, e4, E4}, {2 * e4, 3, 2 * E4}}, t0, W0, nullptr);
            if (!x || !Layer(l, "n.hand.0", *x, hand0, W0, 1, false, {}, false) || !Layer(l, "found", found, hand0b, 16, 1, false)) return false;
            Other(l, "TwiceMain", hand0, up0, G0).n.b_from = hand0b.first();
            Step *s = &Other(l, "ReadMain", quarters[b], seen1, E2);
            s->n.b_from = quarters[a].first(); s->n.f[0] = 4.0f; Third(*s, up0);
            if (!Layer(l, "n.near.0.0", seen1, join1, 2 * E2, 2, true, {{0, e2, 0}, {e2, e2, E2}})) return false;
            x = think("n.think.1", join1, N0 + G0, {{0, near0, 0}, {near0, g0, N0}}, t1, W1, nullptr);
            if (!x || !Layer(l, "n.hand.1", *x, hand1, W1, 1, false, {}, false) || !Layer(l, "keep", up0, hand1b, G0, 1, false)) return false;
            Other(l, "TwiceMain", hand1, up1, G1, false).n.b_from = hand1b.first();
            Other(l, "SideMain", quarters[b], join2.from(N1 + G1), E2).n.b_from = quarters[a].first();
            s = &Other(l, "ReadMain", halves[b], seen0, E1);
            s->n.b_from = halves[a].first(); s->n.f[0] = 8.0f; Third(*s, up1);
            const std::vector<Part> both = {{0, e1, 0}, {e1, e1, E1}};
            if (!Layer(l, "n.near.1.0", seen0, join2, 2 * E1, 2, true, both)) return false;
            x = think("n.think.2", join2, N1 + G1 + 2 * E2, {{0, near1, 0}, {near1, g1, N1}, {near1 + g1, e2, N1 + G1}, {near1 + g1 + e2, e2, N1 + G1 + E2}}, t2, W2, close ? &thought : nullptr);
            if (!x) return false;
            const Map *move = &up1;
            if (close)
            {
                // The last look: both frames once more, where the motion says now.
                if (!Layer(l, "n.turn", thought, turned, W2, 1, false)) return false;
                Third(Other(l, "AddMain", up1, moved, 8), turned);
                move = &moved;
                s = &Other(l, "ReadMain", halves[b], seen0, E1);
                s->n.b_from = halves[a].first(); s->n.f[0] = 8.0f; Third(*s, moved);
                if (!Layer(l, "n.closer.0", seen0, join3, 2 * E1, 2, true, both)) return false;
                x = think("n.after", join3, C + W2, {{0, close, 0}, {close, w2, C}}, t2, W2, nullptr);
                if (!x) return false;
            }
            if (!Layer(l, last, *x, fine_, W2, 1, false)) return false;
            Step field;
            field.pipe = Pass("FieldMain");
            field.n.w = kW; field.n.h = kH; field.n.in_row = fine_.row(); field.n.in_one = fine_.one; field.n.in_from = fine_.first();
            field.x = kW / 8; field.y = kH / 8;
            field.name = "FieldMain";
            Third(field, *move);
            l.push_back(field);
            for (const Step &one : l) if (!one.pipe) return false;
        }
        return prep[0].pipe != VK_NULL_HANDLE;
    }

    // ---- what it lies in
    void Drop(Buffer &b)
    {
        if (b.memory) f.vkFreeMemory(f.device, b.memory, nullptr);
        if (b.buffer) f.vkDestroyBuffer(f.device, b.buffer, nullptr);
        b = Buffer();
    }
    void Sharing(VkSharingMode &mode, uint32_t &count, const uint32_t *&which) const
    {
        mode = families.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
        if (families.size() > 1) { count = static_cast<uint32_t>(families.size()); which = families.data(); }
    }
    bool Room(VkDeviceMemory &into, const VkMemoryRequirements &req, bool host)
    {
        const VkMemoryPropertyFlags need = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        uint32_t type = UINT32_MAX;
        for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i) if ((req.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & need) == need) type = i;
        if (!host) for (uint32_t i = 0; i < memory.memoryTypeCount && type == UINT32_MAX; ++i) if (req.memoryTypeBits & (1u << i)) type = i;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        return type != UINT32_MAX && f.vkAllocateMemory(f.device, &ai, nullptr, &into) == VK_SUCCESS;
    }
    bool Hold(Buffer &b, VkDeviceSize size, bool host)
    {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = size; bi.usage = host ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        Sharing(bi.sharingMode, bi.queueFamilyIndexCount, bi.pQueueFamilyIndices);
        if (f.vkCreateBuffer(f.device, &bi, nullptr, &b.buffer) != VK_SUCCESS) { b.buffer = VK_NULL_HANDLE; return false; }
        VkMemoryRequirements req = {};
        f.vkGetBufferMemoryRequirements(f.device, b.buffer, &req);
        return Room(b.memory, req, host) && f.vkBindBufferMemory(f.device, b.buffer, b.memory, 0) == VK_SUCCESS &&
               (!host || f.vkMapMemory(f.device, b.memory, 0, size, 0, &b.data) == VK_SUCCESS);
    }
    bool Buffers()
    {
        VkPhysicalDeviceProperties props = {};
        f.vkGetPhysicalDeviceProperties(f.physical, &props);
        const VkDeviceSize room = arena_halves * 2, all = weights.size() * 2;
        if (room > props.limits.maxStorageBufferRange || all > props.limits.maxStorageBufferRange) return No("this card's buffers are too small for it");
        if (!Hold(arena, room, false) || !Hold(numbers, all, false) || !Hold(staging, all, true)) return No("there is no room for it on the card");
        memcpy(staging.data, weights.data(), static_cast<size_t>(all));
        staged = all;
        return true;
    }
    bool Can(VkFormat format)
    {
        VkFormatProperties props = {};
        f.vkGetPhysicalDeviceFormatProperties(f.physical, format, &props);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        return (props.optimalTilingFeatures & need) == need;
    }
    bool Draw(Picture &p, uint32_t w, uint32_t h, VkFormat format)
    {
        VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D; ii.format = format; ii.extent = {w, h, 1}; ii.mipLevels = 1; ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling = VK_IMAGE_TILING_OPTIMAL; ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        Sharing(ii.sharingMode, ii.queueFamilyIndexCount, ii.pQueueFamilyIndices);
        if (f.vkCreateImage(f.device, &ii, nullptr, &p.image) != VK_SUCCESS) { p.image = VK_NULL_HANDLE; return false; }
        VkMemoryRequirements req = {};
        f.vkGetImageMemoryRequirements(f.device, p.image, &req);
        if (!Room(p.memory, req, false) || f.vkBindImageMemory(f.device, p.image, p.memory, 0) != VK_SUCCESS) return false;
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = p.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = format; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (f.vkCreateImageView(f.device, &vi, nullptr, &p.view) != VK_SUCCESS) { p.view = VK_NULL_HANDLE; return false; }
        p.format = format; p.w = w; p.h = h;
        return true;
    }
    bool Pictures()
    {
        const VkFormat four = VK_FORMAT_R16G16B16A16_SFLOAT, two = Can(VK_FORMAT_R16G16_SFLOAT) ? VK_FORMAT_R16G16_SFLOAT : four, eight = Can(VK_FORMAT_R8_UNORM) ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        if (!Draw(answer, kW, kH, four) || !Draw(trust, kW, kH, four) || !Draw(holds, kW, kH, two) || !Draw(fine, kW, kH, four) || !Draw(sum[0], kW, kH, four) || !Draw(sum[1], kW, kH, four) ||
            !Draw(sum[2], kW, kH, eight) || !Draw(middle, kMidW, kMidH, VK_FORMAT_R8G8B8A8_UNORM)) return No("there is no room for its pictures on the card");
        const VkDescriptorPoolSize sizes[4] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 * kSets}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSets}, {VK_DESCRIPTOR_TYPE_SAMPLER, kSets}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 * kSets}};
        VkDescriptorPoolCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        di.maxSets = kSets; di.poolSizeCount = 4; di.pPoolSizes = sizes;
        if (f.vkCreateDescriptorPool(f.device, &di, nullptr, &pool) != VK_SUCCESS) { pool = VK_NULL_HANDLE; return No("its descriptors"); }
        const std::vector<VkDescriptorSetLayout> all(kSets, set_layout);
        VkDescriptorSetAllocateInfo si = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        si.descriptorPool = pool; si.descriptorSetCount = kSets; si.pSetLayouts = all.data();
        if (f.vkAllocateDescriptorSets(f.device, &si, sets) != VK_SUCCESS) return No("its descriptors");
        const VkDescriptorBufferInfo whole[4] = {{arena.buffer, 0, VK_WHOLE_SIZE}, {numbers.buffer, 0, VK_WHOLE_SIZE}, {arena.buffer, 0, VK_WHOLE_SIZE}, {arena.buffer, 0, VK_WHOLE_SIZE}};
        const VkDescriptorImageInfo images[5] = {{VK_NULL_HANDLE, middle.view, VK_IMAGE_LAYOUT_GENERAL}, {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED}, {VK_NULL_HANDLE, answer.view, VK_IMAGE_LAYOUT_GENERAL},
                                                 {VK_NULL_HANDLE, trust.view, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, holds.view, VK_IMAGE_LAYOUT_GENERAL}};
        for (VkDescriptorSet set : sets)
        {
            VkWriteDescriptorSet w[9] = {};
            for (uint32_t i = 0; i < 9; ++i)
            {
                w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w[i].dstSet = set; w[i].dstBinding = i; w[i].descriptorCount = 1;
                w[i].descriptorType = i < 4 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : i == 4 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : i == 5 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                if (i < 4) w[i].pBufferInfo = &whole[i]; else w[i].pImageInfo = &images[i - 4];
            }
            f.vkUpdateDescriptorSets(f.device, 9, w, 0, nullptr);
        }
        return true;
    }
    bool Drawing(VkPipelineLayout layout, VkPipelineLayout wide)
    {
        mid = Pass("MidMain", layout); nudge = Pass("NudgeMain", layout); words = Pass("WordsMain", layout); hold = Pass("HoldMain", layout); sums = Pass("SumsMain", wide);
        bool all = mid && nudge && words && hold && sums;
        for (uint32_t i = 0; i < kAtOnce && all; ++i)
        {
            plain[i] = Pass("Plain" + std::to_string(i + 1) + "Main", wide); held[i] = Pass("Held" + std::to_string(i + 1) + "Main", wide);
            all = plain[i] && held[i];
        }
        return all;
    }

    // ---- recording
    void Wait(VkCommandBuffer cb, VkPipelineStageFlags done, VkAccessFlags wrote, VkPipelineStageFlags next, VkAccessFlags uses)
    {
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = wrote; mb.dstAccessMask = uses;
        f.vkCmdPipelineBarrier(cb, done, next, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    // The first pair: the numbers copied to where the card reads them fast, the arena made zeros (the borders stay so), the pictures' first layout.
    void Begin(VkCommandBuffer cb)
    {
        if (begun++ == 0)
        {
            VkImageMemoryBarrier to[8];
            uint32_t n = 0;
            for (const Picture *p : {&answer, &trust, &holds, &middle, &sum[0], &sum[1], &sum[2], &fine})
            {
                to[n] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                to[n].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                to[n].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; to[n].newLayout = VK_IMAGE_LAYOUT_GENERAL;
                to[n].srcQueueFamilyIndex = to[n].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                to[n].image = p->image; to[n].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                ++n;
            }
            f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, n, to);
            const VkBufferCopy whole = {0, 0, staged};
            f.vkCmdCopyBuffer(cb, staging.buffer, numbers.buffer, 1, &whole);
            f.vkCmdFillBuffer(cb, arena.buffer, 0, VK_WHOLE_SIZE, 0);
            Wait(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        }
        else if (begun == 100) Drop(staging);       // (long done with)
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, own_layout, 0, 1, &sets[0], 0, nullptr);
    }
    void Record(VkCommandBuffer cb, const Step &s)
    {
        f.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipe);
        f.vkCmdPushConstants(cb, own_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Numbers), &s.n);
        f.vkCmdDispatch(cb, s.x, s.y, s.z);
        if (stamp) stamp(cb, s.name.c_str());
        if (s.wait) Wait(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    void Run(VkCommandBuffer cb, const std::vector<Step> &steps) { for (const Step &s : steps) Record(cb, s); }

    // A real frame looked at: made the network's size, its features and what the match asks by, into place k.
    void Eyes(VkCommandBuffer cb, VkImageView frame, uint32_t full_w, uint32_t full_h, bool linear, int k)
    {
        const VkDescriptorSet set = sets[1 + turn];
        turn = (turn + 1) % (kSets - 1);
        const VkDescriptorImageInfo image = {VK_NULL_HANDLE, frame, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set; w.dstBinding = 4; w.descriptorCount = 1; w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; w.pImageInfo = &image;
        f.vkUpdateDescriptorSets(f.device, 1, &w, 0, nullptr);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, own_layout, 0, 1, &set, 0, nullptr);
        Step s = prep[k];
        s.n.f[0] = std::clamp(std::ceil(std::max(static_cast<float>(full_w) / kW, static_cast<float>(full_h) / kH) - 0.01f), 1.0f, 4.0f);
        s.n.f[1] = linear ? 1.0f : 0.0f;
        Record(cb, s);
        f.vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, own_layout, 0, 1, &sets[0], 0, nullptr);
        Run(cb, eyes[k]);
    }
};
