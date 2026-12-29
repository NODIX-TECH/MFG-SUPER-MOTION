// msm_ai12n.h (1.1.5) - SMAI 1.2's network run by the engine itself. Read inside msm_ai.h's namespace, after msm_ai12.h.
//
// ONNX Runtime hands the layers of smai12.onnx to DirectML; but what lies between them - reading both frames' features where the motion
// says, the match's last step - it does by steps of its own that cost a fifth of the whole, it looks at both frames every pair though one
// of them was the last pair's, and it sends the work to the card in lists of its own. Here the numbers are taken out of the same file as
// they are, the layers compiled by DirectML as five pieces, and everything is recorded into the engine's own list:
//   the eyes       of the frame after (the frame before's are there from the last pair); with them every place of the one frame against
//                  every place of the other - one matrix product
//   BestMain       (ours) the match's last step: each place's motions out of that, their softmax, the mean motion and how sure. A tiled
//                  floor looks like itself at many motions: of motions as good as each other the nearer is preferred, and it is asked
//                  twice - the second time each place leans to what the places around it surely found (LeanMain, ours)
//   the thoughts   at 1/16, 1/8, 1/4, and the last look: four pieces; before the last three, ReadMain (ours) reads both frames'
//                  features where the motion so far says
// The same calculation in half floats: the same frames as they are judged (ai learning\smai-1.2\RESULTS.md). Not possible on a card: ONNX
// Runtime runs the file, as before (SM_AI12=straight:0 for tests).

    static const char kStraightHlsl[] = R"(
cbuffer K : register(b0) { uint2 size; uint channels; uint k3; float cell, near, lean, pad; };
RWByteAddressBuffer A : register(u0);       // the frame before's features (half floats, a plane for each channel); BestMain, asked again: LeanMain's
RWByteAddressBuffer B : register(u1);       // the frame after's
RWByteAddressBuffer M : register(u2);       // ReadMain: the motion at half this size (planes: to the frame before x, y, to the frame after x, y); BestMain: all pairs; LeanMain: what BestMain found
RWByteAddressBuffer Into : register(u3);
float Half(RWByteAddressBuffer b, uint i) { const uint v = b.Load((i >> 1) << 2); return f16tof32((i & 1) ? v >> 16 : v & 0xffff); }
float2 Pair(RWByteAddressBuffer b, uint i) { const uint2 v = b.Load2((i >> 1) << 2); return (i & 1) ? f16tof32(uint2(v.x >> 16, v.y & 0xffff)) : f16tof32(uint2(v.x & 0xffff, v.x >> 16)); }
float4 Motion(int2 p)
{
    const uint2 h = size / 2;
    p = clamp(p, 0, int2(h) - 1);
    float4 v;
    [unroll] for (uint c = 0; c < 4; ++c) v[c] = Half(M, (c * h.y + p.y) * h.x + p.x);
    return v;
}
void Corners(float2 at, out uint2 p, out float2 f) { at = clamp(at, 0.0, float2(size) - 1.0); p = min(uint2(at), size - 2); f = at - float2(p); }
// Both frames' features where the motion says, side by side. (Two neighbours along a row at once: they share the words they are written to.)
[numthreads(8, 4, 1)]
void ReadMain(uint3 id : SV_DispatchThreadID)
{
    uint2 pa[2], pb[2];
    float2 fa[2], fb[2];
    uint n;
    [unroll] for (n = 0; n < 2; ++n)
    {
        const uint2 here = uint2(id.x * 2 + n, id.y);
        const float2 u = (float2(here) + 0.5) * 0.5 - 0.5, f = u - floor(u);
        const int2 i = int2(floor(u));
        const float4 v = lerp(lerp(Motion(i), Motion(i + int2(1, 0)), f.x), lerp(Motion(i + int2(0, 1)), Motion(i + 1), f.x), f.y);
        Corners(float2(here) + v.xy * cell, pa[n], fa[n]);
        Corners(float2(here) + v.zw * cell, pb[n], fb[n]);
    }
    [loop] for (uint c = 0; c < channels; ++c)
    {
        const uint base = c * size.y;
        uint2 a, b;
        [unroll] for (n = 0; n < 2; ++n)
        {
            uint i = (base + pa[n].y) * size.x + pa[n].x;
            float2 t = Pair(A, i), l = Pair(A, i + size.x);
            a[n] = f32tof16(lerp(lerp(t.x, t.y, fa[n].x), lerp(l.x, l.y, fa[n].x), fa[n].y));
            i = (base + pb[n].y) * size.x + pb[n].x;
            t = Pair(B, i); l = Pair(B, i + size.x);
            b[n] = f32tof16(lerp(lerp(t.x, t.y, fb[n].x), lerp(l.x, l.y, fb[n].x), fb[n].y));
        }
        Into.Store(((base + id.y) * size.x + id.x * 2) * 2, a.x | a.y << 16);
        Into.Store(((base + channels * size.y + id.y) * size.x + id.x * 2) * 2, b.x | b.y << 16);
    }
}
// For each place of the middle of the pair and each motion through it (16 cells across each way, 7 down): how alike the place it came from in
// the frame before and the one it goes to in the frame after are (M) - the mean motion by their softmax, and the most sure one's share.
// Each cell of a motion costs `near`, each cell it is away from what the places around found (A; asked the second time) `lean`.
// (Four places by a group, a thread for each row of motions of each: a thread waits for its 33 numbers, not for 495.)
groupshared float tops[60];
groupshared float3 sums[60];
[numthreads(15, 4, 1)]
void BestMain(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    const int w = int(size.x), h = int(size.y), y = int(id.x) - 7, px = int(group.x) * 4 + int(id.y), ay = int(group.y) - (y >> 1), by = ay + y;
    const bool rows = ay >= 0 && by >= 0 && ay < h && by < h;
    const float2 beside = lean > 0.0 ? asfloat(A.Load2((group.y * size.x + uint(px)) * 8)) : 0.0;
    float v[33], top = -1e9;
    [unroll] for (int i = 0; i < 33; ++i)
    {
        const int x = i - 16, ax = px - (x >> 1), bx = ax + x;
        const bool there = rows && ax >= 0 && bx >= 0 && ax < w && bx < w;
        const float e = Half(M, there ? uint(ay * w + ax) * uint(w * h) + uint(by * w + bx) : 0);
        const float2 goes = float2(x, y);
        v[i] = there ? e - near * length(goes) - lean * length(goes - beside) : -1e9;
        top = max(top, v[i]);
    }
    tops[index] = top;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint r = 0; r < 15; ++r) top = max(top, tops[id.y * 15 + r]);
    float2 sum = 0.0;
    [unroll] for (int k = 0; k < 33; ++k) { const float e = exp(v[k] - top); sum += e * float2(k - 16, 1.0); }
    sums[index] = float3(sum.x, sum.y * y, sum.y);
    GroupMemoryBarrierWithGroupSync();
    if (id.x != 0 || (id.y & 1) != 0) return;
    float3 a = 0.0, b = 0.0;
    [unroll] for (uint q = 0; q < 15; ++q) { a += sums[id.y * 15 + q]; b += sums[id.y * 15 + 15 + q]; }
    const float3 m0 = float3(a.xy, 1.0) / a.z, m1 = float3(b.xy, 1.0) / b.z;
    [unroll] for (uint c = 0; c < 3; ++c) Into.Store(((c * uint(h) + group.y) * uint(w) + uint(px)) * 2, f32tof16(m0[c]) | f32tof16(m1[c]) << 16);
}
// What the places around each one surely found (smai12.py's beside_sure): their mean motion, each counted by how sure it is (the fourth power)
// and how near (a bell, 3 cells wide); where nothing near is sure, what the whole picture found. -> two numbers a place.
static const float kBell[10] = { 0.1331760, 0.1259791, 0.1066390, 0.0807753, 0.0547503, 0.0332077, 0.0180234, 0.0087535, 0.0038042, 0.0014795 };
groupshared float3 around[26 * 26];
groupshared float3 shares[64];
float3 Sure(uint i) { const uint n = size.x * size.y; float s = 4.0 * Half(M, 2 * n + i); s *= s; s *= s; return float3(Half(M, i), Half(M, n + i), 1.0) * s; }
[numthreads(8, 8, 1)]
void LeanMain(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    const uint many = size.x * size.y;
    const int2 corner = int2(group.xy) * 8 - 9;
    float3 whole = 0.0, sum = 0.0;
    uint i;
    [loop] for (i = index; i < many; i += 64) whole += Sure(i);
    shares[index] = whole;
    [loop] for (i = index; i < 26 * 26; i += 64)
    {
        // (Nothing is read outside the buffer, not even to be thrown away: bound by its address alone it has no end to be stopped at, and the
        // card is lost.)
        const int2 p = corner + int2(i % 26, i / 26);
        const bool there = p.x >= 0 && p.y >= 0 && p.x < int(size.x) && p.y < int(size.y);
        around[i] = Sure(there ? uint(p.y) * size.x + uint(p.x) : 0) * (there ? 1.0 : 0.0);
    }
    GroupMemoryBarrierWithGroupSync();
    whole = 0.0;
    [unroll] for (i = 0; i < 64; ++i) whole += shares[i];
    whole /= float(many);
    [loop] for (uint r = 0; r < 19; ++r)
    {
        float3 row = 0.0;
        [unroll] for (uint q = 0; q < 19; ++q) row += around[(id.y + r) * 26 + id.x + q] * kBell[abs(int(q) - 9)];
        sum += row * kBell[abs(int(r) - 9)];
    }
    const uint2 here = group.xy * 8 + id.xy;
    if (here.x < size.x && here.y < size.y) Into.Store2((here.y * size.x + here.x) * 8, asuint((sum.xy + whole.xy / (whole.z + 1e-4) * 0.25) / (sum.z + 0.25)));
}
)";
    static const char *const kStraightEntries[] = { "ReadMain", "BestMain", "LeanMain" };

    // The tensors of an ONNX file by name, where their numbers lie in it. (Protobuf's own few rules: ModelProto's graph is 7, a graph's
    // initializers 5; a tensor's dims 1, kind of number 2, name 8, raw numbers 9.)
    struct Tensor { std::vector<UINT> dims; int kind = 0; const uint8_t *raw = nullptr; size_t bytes = 0; };
    static bool Tensors(const uint8_t *at, const uint8_t *end, std::map<std::string, Tensor> &into)
    {
        struct Field { uint32_t number = 0, wire = 0; uint64_t value = 0; const uint8_t *from = nullptr, *to = nullptr; };
        auto number = [](const uint8_t *&p, const uint8_t *e, uint64_t &v) { v = 0; for (int s = 0; p < e && s < 64; s += 7) { const uint8_t c = *p++; v |= uint64_t(c & 127) << s; if (!(c & 128)) return true; } return false; };
        auto next = [&](const uint8_t *&p, const uint8_t *e, Field &f) {
            uint64_t key = 0;
            if (!number(p, e, key)) return false;
            f = {}; f.number = uint32_t(key >> 3); f.wire = uint32_t(key & 7);
            if (f.wire == 0) return number(p, e, f.value);
            uint64_t n = f.wire == 1 ? 8 : f.wire == 5 ? 4 : 0;
            if (f.wire == 2 && !number(p, e, n)) return false;
            if ((f.wire != 1 && f.wire != 2 && f.wire != 5) || n > uint64_t(e - p)) return false;
            f.from = p; f.to = p += n;
            return true;
        };
        for (Field m; at < end;)
        {
            if (!next(at, end, m)) return false;
            if (m.number != 7 || m.wire != 2) continue;
            for (const uint8_t *p = m.from; p < m.to;)
            {
                Field f;
                if (!next(p, m.to, f)) return false;
                if (f.number != 5 || f.wire != 2) continue;
                Tensor t;
                std::string name;
                for (const uint8_t *q = f.from; q < f.to;)
                {
                    Field v;
                    if (!next(q, f.to, v)) return false;
                    if (v.number == 1 && v.wire == 0) t.dims.push_back(UINT(v.value));
                    else if (v.number == 1 && v.wire == 2) for (const uint8_t *d = v.from; d < v.to;) { uint64_t n = 0; if (!number(d, v.to, n)) return false; t.dims.push_back(UINT(n)); }
                    else if (v.number == 2 && v.wire == 0) t.kind = int(v.value);
                    else if (v.number == 8 && v.wire == 2) name.assign(reinterpret_cast<const char *>(v.from), v.to - v.from);
                    else if (v.number == 9 && v.wire == 2) { t.raw = v.from; t.bytes = v.to - v.from; }
                }
                into[name] = t;
            }
        }
        return !into.empty();
    }

    // One piece of the network: layers and what joins them, compiled by DirectML as one.
    struct Piece
    {
        struct Shape { UINT c = 0, h = 0, w = 0; UINT64 bytes() const { return (UINT64(c) * h * w * 2 + 3) & ~3ull; } };
        struct T { int node = -1, input = -1; Shape s; };                       // (what a step answers, or what goes into the piece)
        struct In { UINT64 bytes; const Tensor *weights; };
        std::vector<In> ins;
        std::vector<Shape> outs;
        std::vector<winrt::com_ptr<IDMLOperator>> ops;
        std::vector<DML_INPUT_GRAPH_EDGE_DESC> ie;
        std::vector<DML_OUTPUT_GRAPH_EDGE_DESC> oe;
        std::vector<DML_INTERMEDIATE_GRAPH_EDGE_DESC> me;
        winrt::com_ptr<IDMLCompiledOperator> made;
        winrt::com_ptr<ID3D12Resource> keep;            // (its weights, as the card wants them)
        DML_BINDING_PROPERTIES needs = {};
        IDMLDevice1 *dml = nullptr;
        bool good = true;

        struct Descs                                    // (what a step's description points to, while it is made)
        {
            std::deque<std::array<UINT, 4>> sizes;
            std::deque<DML_BUFFER_TENSOR_DESC> buffers;
            DML_TENSOR_DESC operator()(UINT n, UINT c, UINT h, UINT w, bool own = false)
            {
                sizes.push_back({n, c, h, w});
                DML_BUFFER_TENSOR_DESC d = {};
                d.DataType = DML_TENSOR_DATA_TYPE_FLOAT16; d.Flags = own ? DML_TENSOR_FLAG_OWNED_BY_DML : DML_TENSOR_FLAG_NONE;
                d.DimensionCount = 4; d.Sizes = sizes.back().data(); d.TotalTensorSizeInBytes = (UINT64(n) * c * h * w * 2 + 3) & ~3ull;
                buffers.push_back(d);
                return { DML_TENSOR_TYPE_BUFFER, &buffers.back() };
            }
            DML_TENSOR_DESC operator()(const Shape &s) { return (*this)(1, s.c, s.h, s.w); }
        };
        T In_(Shape s) { ins.push_back({ s.bytes(), nullptr }); T t; t.input = int(ins.size()) - 1; t.s = s; return t; }
        void Wire(const T &t, UINT node, UINT slot)
        {
            if (t.node < 0) ie.push_back({ UINT(t.input), node, slot, nullptr });
            else me.push_back({ UINT(t.node), 0, node, slot, nullptr });
        }
        T Step(DML_OPERATOR_TYPE type, const void *what, Shape s)
        {
            const DML_OPERATOR_DESC d = { type, what };
            winrt::com_ptr<IDMLOperator> op;
            good = good && SUCCEEDED(dml->CreateOperator(&d, IID_PPV_ARGS(op.put())));
            ops.push_back(op);
            T t; t.node = int(ops.size()) - 1; t.s = s;
            return t;
        }
        // A layer: the file's numbers `name`.weight and .bias (none there: none); s: its stride; act: its LeakyReLU joined to it.
        T Layer(T x, const std::map<std::string, Tensor> &file, const std::string &name, UINT s, bool act)
        {
            const auto w = file.find(name + ".weight"), b = file.find(name + ".bias");
            if (w == file.end() || w->second.kind != 10 || w->second.dims.size() != 4 || w->second.dims[1] != x.s.c || w->second.dims[2] != w->second.dims[3] ||
                w->second.bytes != size_t(w->second.dims[0]) * x.s.c * w->second.dims[2] * w->second.dims[2] * 2) { good = false; return x; }
            const UINT o = w->second.dims[0], k = w->second.dims[2];
            const bool bias = b != file.end() && b->second.kind == 10 && b->second.bytes == o * 2;
            const Shape to = { o, x.s.h / s, x.s.w / s };
            Descs d;
            const DML_TENSOR_DESC it = d(x.s), ft = d(o, x.s.c, k, k, true), bt = d(1, o, 1, 1, true), ot = d(to);
            const UINT strides[2] = {s, s}, ones[2] = {1, 1}, pads[2] = {k / 2, k / 2}, none[2] = {};
            const DML_ACTIVATION_LEAKY_RELU_OPERATOR_DESC leaky = { nullptr, nullptr, 0.1f };
            const DML_OPERATOR_DESC a = { DML_OPERATOR_ACTIVATION_LEAKY_RELU, &leaky };
            const DML_CONVOLUTION_OPERATOR_DESC c = { &it, &ft, bias ? &bt : nullptr, &ot, DML_CONVOLUTION_MODE_CROSS_CORRELATION, DML_CONVOLUTION_DIRECTION_FORWARD, 2, strides, ones, pads, pads, none, 1, act ? &a : nullptr };
            const T t = Step(DML_OPERATOR_CONVOLUTION, &c, to);
            Wire(x, UINT(t.node), 0);
            auto weights = [&](const Tensor &from, UINT slot) { ins.push_back({ (from.bytes + 3) & ~3ull, &from }); ie.push_back({ UINT(ins.size()) - 1, UINT(t.node), slot, nullptr }); };
            weights(w->second, 1);
            if (bias) weights(b->second, 2);
            return t;
        }
        // (Layers named `name`.0.0, .1.0 ...: as many as the file has.)
        T Layers(T x, const std::map<std::string, Tensor> &file, const std::string &name) { for (int k = 0; file.count(name + "." + std::to_string(k) + ".0.weight"); ++k) x = Layer(x, file, name + "." + std::to_string(k) + ".0", 1, true); return x; }
        T Join(const std::vector<T> &x)
        {
            Descs d;
            std::vector<DML_TENSOR_DESC> from;
            Shape s = x[0].s; s.c = 0;
            for (const T &t : x) { from.push_back(d(t.s)); s.c += t.s.c; }
            const DML_TENSOR_DESC to = d(s);
            const DML_JOIN_OPERATOR_DESC j = { UINT(from.size()), from.data(), &to, 1 };
            const T t = Step(DML_OPERATOR_JOIN, &j, s);
            for (UINT k = 0; k < x.size(); ++k) Wire(x[k], UINT(t.node), k);
            return t;
        }
        T Add(T a, T b) { Descs d; const DML_TENSOR_DESC x = d(a.s), y = d(a.s), o = d(a.s); const DML_ELEMENT_WISE_ADD_OPERATOR_DESC e = { &x, &y, &o }; const T t = Step(DML_OPERATOR_ELEMENT_WISE_ADD, &e, a.s); Wire(a, UINT(t.node), 0); Wire(b, UINT(t.node), 1); return t; }
        T First(T a, UINT c)
        {
            Descs d;
            const Shape s = { c, a.s.h, a.s.w };
            const DML_TENSOR_DESC x = d(a.s), o = d(s);
            const UINT from[4] = {}, sizes[4] = {1, c, a.s.h, a.s.w}, strides[4] = {1, 1, 1, 1};
            const DML_SLICE_OPERATOR_DESC e = { &x, &o, 4, from, sizes, strides };
            const T t = Step(DML_OPERATOR_SLICE, &e, s);
            Wire(a, UINT(t.node), 0);
            return t;
        }
        T Twice(T a)
        {
            Descs d;
            const Shape s = { a.s.c, a.s.h * 2, a.s.w * 2 };
            const DML_TENSOR_DESC x = d(a.s), o = d(s);
            const FLOAT scales[4] = {1, 1, 2, 2}, in[4] = {0.5f, 0.5f, 0.5f, 0.5f}, out[4] = {-0.5f, -0.5f, -0.5f, -0.5f};
            const DML_RESAMPLE1_OPERATOR_DESC e = { &x, &o, DML_INTERPOLATION_MODE_LINEAR, 4, scales, in, out };
            const T t = Step(DML_OPERATOR_RESAMPLE1, &e, s);
            Wire(a, UINT(t.node), 0);
            return t;
        }
        // Every place of a against every place of b.
        T Alike(T a, T b)
        {
            Descs d;
            const UINT n = a.s.h * a.s.w;
            const DML_TENSOR_DESC x = d(1, 1, a.s.c, n), y = d(1, 1, a.s.c, n), o = d(1, 1, n, n);
            const DML_GEMM_OPERATOR_DESC e = { &x, &y, nullptr, &o, DML_MATRIX_TRANSFORM_TRANSPOSE, DML_MATRIX_TRANSFORM_NONE, 1.0f, 0.0f, nullptr };
            const T t = Step(DML_OPERATOR_GEMM, &e, { 1, n, n });
            Wire(a, UINT(t.node), 0); Wire(b, UINT(t.node), 1);
            return t;
        }
        void Out(T t) { oe.push_back({ UINT(t.node), 0, UINT(outs.size()), nullptr }); outs.push_back(t.s); }
        bool Compile()
        {
            if (!good) return false;
            std::vector<DML_OPERATOR_GRAPH_NODE_DESC> steps;
            for (auto &o : ops) steps.push_back({ o.get(), nullptr });
            std::vector<DML_GRAPH_NODE_DESC> n;
            for (auto &s : steps) n.push_back({ DML_GRAPH_NODE_TYPE_OPERATOR, &s });
            std::vector<DML_GRAPH_EDGE_DESC> i, o, m;
            for (auto &e : ie) i.push_back({ DML_GRAPH_EDGE_TYPE_INPUT, &e });
            for (auto &e : oe) o.push_back({ DML_GRAPH_EDGE_TYPE_OUTPUT, &e });
            for (auto &e : me) m.push_back({ DML_GRAPH_EDGE_TYPE_INTERMEDIATE, &e });
            const DML_GRAPH_DESC whole = { UINT(ins.size()), UINT(outs.size()), UINT(n.size()), n.data(), UINT(i.size()), i.data(), UINT(o.size()), o.data(), UINT(m.size()), m.data() };
            if (FAILED(dml->CompileGraph(&whole, DML_EXECUTION_FLAG_DESCRIPTORS_VOLATILE, IID_PPV_ARGS(made.put())))) return false;
            needs = made->GetBindingProperties();
            return true;
        }
    };

    static struct Straight
    {
        winrt::com_ptr<IDMLDevice1> dml;
        winrt::com_ptr<IDMLCommandRecorder> recorder;
        winrt::com_ptr<ID3D12DescriptorHeap> heap;
        UINT step = 0, used = 0;
        winrt::com_ptr<ID3D12RootSignature> root;
        winrt::com_ptr<ID3D12PipelineState> passes[3];          // (kStraightEntries)
        Piece pieces[5];                                        // the eyes, the thoughts at 1/16, 1/8, 1/4, the last look (none in the light network)
        winrt::com_ptr<IDMLBindingTable> tables[5][2];          // each for both turns of the two frames' places (by which of them the frame after has)
        // Of each frame: its features at 1/2, 1/4, 1/16, what the match asks by. Of the pair: every place against every place; what the match
        // found, and around each place; what each thought hands on; the features read where the motion says; the last thought itself. And room to
        // work in.
        winrt::com_ptr<ID3D12Resource> half[2], quarter[2], small_[2], asks[2], pairs, found, beside, up0, up1, seen1, seen0, thought, room;
        UINT c_half = 0, c_quarter = 0;
        float leans[2] = {};                                    // (what a cell of motion costs in the match, and a cell away from what is around)
        bool closer = false, made = false, wanted = true;
    } g12n;

    static winrt::com_ptr<ID3D12Resource> StraightBuffer(UINT64 bytes, D3D12_HEAP_TYPE type = D3D12_HEAP_TYPE_DEFAULT)
    {
        winrt::com_ptr<ID3D12Resource> r;
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = type;
        D3D12_RESOURCE_DESC d = {};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = (bytes + 16 + 255) & ~255ull;         // (room behind its end: two numbers are read at once, the last one with what follows it)
        d.Height = d.DepthOrArraySize = d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const bool upload = type == D3D12_HEAP_TYPE_UPLOAD;
        d.Flags = upload ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        lfCore.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, upload ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(r.put()));
        return r;
    }

    static winrt::com_ptr<IDMLBindingTable> StraightTable(IDMLDispatchable *what, UINT count)
    {
        winrt::com_ptr<IDMLBindingTable> t;
        const UINT at = g12n.used;
        g12n.used += count;
        const DML_BINDING_TABLE_DESC d = { what, { g12n.heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(at) * g12n.step }, { g12n.heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(at) * g12n.step }, count };
        g12n.dml->CreateBindingTable(&d, IID_PPV_ARGS(t.put()));
        return t;
    }

    // The network of `path` made ready to be recorded: its numbers read, its pieces compiled, their weights laid out on the card (waited for).
    // False: not on this card, or not a file it knows - ONNX Runtime runs it then.
    static bool StraightMake(const std::wstring &path)
    {
        Straight &n = g12n;
        if (n.made) return true;
        char ask[64] = {};
        if (GetEnvironmentVariableA("SM_AI12", ask, sizeof(ask)) > 0 && strstr(ask, "straight:0")) { n.wanted = false; Trace("[ai] SMAI 1.2 (SM_AI12): run by ONNX Runtime"); return false; }
        const double t0 = LatencyNow();
        auto no = [&](const char *why) { Trace("[ai] SMAI 1.2 cannot be run by the engine itself (%s) - ONNX Runtime runs it", why); n.wanted = false; return false; };
        std::vector<uint8_t> file;
        {
            FILE *f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return no("its file");
            _fseeki64(f, 0, SEEK_END);
            file.resize(size_t(_ftelli64(f)));
            _fseeki64(f, 0, SEEK_SET);
            const bool all = fread(file.data(), 1, file.size(), f) == file.size();
            fclose(f);
            if (!all) return no("its file");
        }
        std::map<std::string, Tensor> t;
        if (!Tensors(file.data(), file.data() + file.size(), t)) return no("its file is not one this engine reads");
        if (!g.dml_device || FAILED(g.dml_device->QueryInterface(IID_PPV_ARGS(n.dml.put()))) || FAILED(n.dml->CreateCommandRecorder(IID_PPV_ARGS(n.recorder.put())))) return no("DirectML");
        auto width = [&](const char *name) { const auto i = t.find(name); return i == t.end() || i->second.dims.empty() ? 0u : i->second.dims[0]; };
        const UINT e1 = width("n.eyes.0.1.0.weight"), e2 = width("n.eyes.1.1.0.weight"), e4 = width("n.eyes.3.1.0.weight"), asks = width("q.weight"), g0 = width("n.hand.0.weight"), g1 = width("n.hand.1.weight");
        n.closer = width("n.closer.0.weight") != 0;
        const UINT w2 = width("n.think.2.0.0.weight");
        const auto at = t.find("at");                     // (the match's table: which two places each middle place and motion ask for)
        if (at == t.end() || at->second.dims != std::vector<UINT>{ (kTwelveW / 16) * (kTwelveH / 16), 33 * 15 }) return no("its match is not the one expected");
        const auto leans = t.find("leans");
        if (leans == t.end() || leans->second.kind != 1 || leans->second.bytes != sizeof(n.leans)) return no("it does not say how its match leans");
        memcpy(n.leans, leans->second.raw, sizeof(n.leans));
        if (!e1 || !e2 || !e4 || !asks || !g0 || !g1 || !w2 || width("n.last.weight") != kFine || width("n.near.1.0.weight") == 0 || (n.closer && width("n.turn.weight") != 4)) return no("its layers are not the ones expected");
        n.c_half = e1; n.c_quarter = e2;
        constexpr UINT H = kTwelveH, W = kTwelveW, sh = H / 16, sw = W / 16;
        using S = Piece::Shape;
        const S picture = {3, H, W}, half = {e1, H / 2, W / 2}, quarter = {e2, H / 4, W / 4}, small_ = {e4, sh, sw}, ask_s = {asks, sh, sw}, found = {32, sh, sw}, found3 = {3, sh, sw}, up0 = {g0, H / 8, W / 8}, up1 = {g1, H / 4, W / 4},
                seen1 = {2 * e2, H / 4, W / 4}, seen0 = {2 * e1, H / 2, W / 2}, thought = {w2, H / 4, W / 4};
        for (Piece &p : n.pieces) p.dml = n.dml.get();
        {
            Piece &p = n.pieces[0];
            auto x = p.In_(picture), before = p.In_(ask_s);
            std::vector<Piece::T> f;
            for (int k = 0; k < 4; ++k) { const std::string e = "n.eyes." + std::to_string(k); x = p.Layer(x, t, e + ".0.0", 2, true); for (int j = 1; t.count(e + "." + std::to_string(j) + ".0.weight"); ++j) x = p.Layer(x, t, e + "." + std::to_string(j) + ".0", 1, true); f.push_back(x); }
            auto q = p.Layer(x, t, "q", 1, false);
            p.Out(f[0]); p.Out(f[1]); p.Out(f[3]); p.Out(q); p.Out(p.Alike(before, q));
        }
        {
            Piece &p = n.pieces[1];
            auto a = p.In_(small_), b = p.In_(small_), m = p.In_(found), m3 = p.In_(found3);
            auto x = p.Layers(p.Join({a, b, m}), t, "n.think.0");
            p.Out(p.Twice(p.Add(p.Layer(x, t, "n.hand.0", 1, false), p.Layer(m3, t, "found", 1, false))));
        }
        {
            Piece &p = n.pieces[2];
            auto s = p.In_(seen1), u = p.In_(up0);
            auto x = p.Layers(p.Join({p.Layer(s, t, "n.near.0.0", 2, true), u}), t, "n.think.1");
            p.Out(p.Twice(p.Add(p.Layer(x, t, "n.hand.1", 1, false), p.Layer(u, t, "keep", 1, false))));
        }
        {
            Piece &p = n.pieces[3];
            auto s = p.In_(seen0), u = p.In_(up1), a = p.In_(quarter), b = p.In_(quarter);
            auto x = p.Layers(p.Join({p.Layer(s, t, "n.near.1.0", 2, true), u, a, b}), t, "n.think.2"), m = p.First(u, 4);
            if (n.closer) { p.Out(p.Add(m, p.Layer(x, t, "n.turn", 1, false))); p.Out(x); }
            else { p.Out(m); p.Out(p.Layer(x, t, "n.last", 1, false)); }
        }
        if (n.closer)
        {
            Piece &p = n.pieces[4];
            auto s = p.In_(seen0), y = p.In_(thought);
            p.Out(p.Layer(p.Layers(p.Join({p.Layer(s, t, "n.closer.0", 2, true), y}), t, "n.after"), t, "n.last", 1, false));
        }
        const int count = n.closer ? 5 : 4;
        UINT descriptors = 0;
        UINT64 room = 0, weights = 0;
        for (int k = 0; k < count; ++k)
        {
            Piece &p = n.pieces[k];
            if (!p.Compile()) return no("a piece of it did not compile on this card");
            descriptors += 2 * p.needs.RequiredDescriptorCount;
            room = std::max(room, p.needs.TemporaryResourceSize);
            for (const auto &i : p.ins) if (i.weights) weights += (i.bytes + 255) & ~255ull;
        }
        // The weights: copied up, then laid out by DirectML's own first run of each piece.
        IDMLCompiledOperator *raw[5] = {};
        for (int k = 0; k < count; ++k) raw[k] = n.pieces[k].made.get();
        winrt::com_ptr<IDMLOperatorInitializer> first;
        if (FAILED(n.dml->CreateOperatorInitializer(count, raw, IID_PPV_ARGS(first.put())))) return no("its weights");
        const DML_BINDING_PROPERTIES first_needs = first->GetBindingProperties();
        D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, descriptors + first_needs.RequiredDescriptorCount, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE };
        if (FAILED(lfCore.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(n.heap.put())))) return no("its descriptors");
        n.step = lfCore.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const winrt::com_ptr<ID3D12Resource> up = StraightBuffer(weights, D3D12_HEAP_TYPE_UPLOAD), there = StraightBuffer(weights);
        n.room = StraightBuffer(std::max(room, first_needs.TemporaryResourceSize));
        if (!up || !there || !n.room) return no("room on the card");
        {
            uint8_t *into = nullptr;
            if (FAILED(up->Map(0, nullptr, reinterpret_cast<void **>(&into)))) return no("its weights");
            UINT64 at = 0;
            std::vector<std::vector<DML_BUFFER_BINDING>> b(count);
            std::vector<DML_BUFFER_ARRAY_BINDING> arrays(count);
            std::vector<DML_BUFFER_BINDING> keeps(count);
            std::vector<DML_BINDING_DESC> in(count), out(count);
            for (int k = 0; k < count; ++k)
            {
                Piece &p = n.pieces[k];
                for (const auto &i : p.ins)
                {
                    if (!i.weights) { b[k].push_back({}); continue; }
                    memcpy(into + at, i.weights->raw, i.weights->bytes);
                    b[k].push_back({ there.get(), at, i.bytes });
                    at += (i.bytes + 255) & ~255ull;
                }
                arrays[k] = { UINT(b[k].size()), b[k].data() };
                in[k] = { DML_BINDING_TYPE_BUFFER_ARRAY, &arrays[k] };
                out[k] = { DML_BINDING_TYPE_NONE, nullptr };
                if (p.needs.PersistentResourceSize)
                {
                    p.keep = StraightBuffer(p.needs.PersistentResourceSize);
                    if (!p.keep) { up->Unmap(0, nullptr); return no("room on the card"); }
                    keeps[k] = { p.keep.get(), 0, p.needs.PersistentResourceSize };
                    out[k] = { DML_BINDING_TYPE_BUFFER, &keeps[k] };
                }
            }
            up->Unmap(0, nullptr);
            // (A queue of its own: this may be another thread than the engine's.)
            winrt::com_ptr<ID3D12CommandQueue> queue;
            winrt::com_ptr<ID3D12CommandAllocator> alloc;
            winrt::com_ptr<ID3D12GraphicsCommandList> list;
            winrt::com_ptr<ID3D12Fence> fence;
            D3D12_COMMAND_QUEUE_DESC qd = {};
            if (FAILED(lfCore.device->CreateCommandQueue(&qd, IID_PPV_ARGS(queue.put()))) || FAILED(lfCore.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(alloc.put()))) ||
                FAILED(lfCore.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.get(), nullptr, IID_PPV_ARGS(list.put()))) || FAILED(lfCore.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.put())))) return no("a list of its own");
            D3D12_RESOURCE_BARRIER turn = Barrier(there.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
            list->ResourceBarrier(1, &turn);
            list->CopyBufferRegion(there.get(), 0, up.get(), 0, weights);
            std::swap(turn.Transition.StateBefore, turn.Transition.StateAfter);
            list->ResourceBarrier(1, &turn);
            const auto table = StraightTable(first.get(), first_needs.RequiredDescriptorCount);
            if (!table) return no("its weights");
            table->BindInputs(UINT(in.size()), in.data());
            table->BindOutputs(UINT(out.size()), out.data());
            const DML_BUFFER_BINDING rb = { n.room.get(), 0, first_needs.TemporaryResourceSize };
            const DML_BINDING_DESC rd = { DML_BINDING_TYPE_BUFFER, &rb };
            if (first_needs.TemporaryResourceSize) table->BindTemporaryResource(&rd);
            ID3D12DescriptorHeap *heaps[] = { n.heap.get() };
            list->SetDescriptorHeaps(1, heaps);
            n.recorder->RecordDispatch(list.get(), first.get(), table.get());
            if (FAILED(list->Close())) return no("its weights");
            ID3D12CommandList *lists[] = { list.get() };
            queue->ExecuteCommandLists(1, lists);
            queue->Signal(fence.get(), 1);
            const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            fence->SetEventOnCompletion(1, event);
            const bool done = WaitForSingleObject(event, 20000) == WAIT_OBJECT_0;
            CloseHandle(event);
            if (!done || FAILED(lfCore.device->GetDeviceRemovedReason())) return no("its weights were not laid out");
        }
        // What it works with.
        for (int k = 0; k < 2; ++k) { n.half[k] = StraightBuffer(half.bytes()); n.quarter[k] = StraightBuffer(quarter.bytes()); n.small_[k] = StraightBuffer(small_.bytes()); n.asks[k] = StraightBuffer(ask_s.bytes()); if (!n.half[k] || !n.quarter[k] || !n.small_[k] || !n.asks[k]) return no("room on the card"); }
        n.pairs = StraightBuffer(UINT64(sh * sw) * (sh * sw) * 2); n.found = StraightBuffer(found.bytes()); n.beside = StraightBuffer(sh * sw * 8); n.up0 = StraightBuffer(up0.bytes()); n.up1 = StraightBuffer(up1.bytes());
        n.seen1 = StraightBuffer(seen1.bytes()); n.seen0 = StraightBuffer(seen0.bytes()); n.thought = StraightBuffer(thought.bytes());
        if (!n.pairs || !n.found || !n.beside || !n.up0 || !n.up1 || !n.seen1 || !n.seen0 || !n.thought) return no("room on the card");
        for (int a = 0; a < 2; ++a)                             // (a: the place the frame after has)
        {
            const int b = 1 - a;
            const std::vector<ID3D12Resource *> in[5] = { { g.net_img[a].res.get(), n.asks[b].get() }, { n.small_[b].get(), n.small_[a].get(), n.found.get(), n.found.get() }, { n.seen1.get(), n.up0.get() },
                                                          { n.seen0.get(), n.up1.get(), n.quarter[b].get(), n.quarter[a].get() }, { n.seen0.get(), n.thought.get() } },
                                            out[5] = { { n.half[a].get(), n.quarter[a].get(), n.small_[a].get(), n.asks[a].get(), n.pairs.get() }, { n.up0.get() }, { n.up1.get() },
                                                       { g.net_move.res.get(), n.closer ? n.thought.get() : g.net_fine.res.get() }, { g.net_fine.res.get() } };
            for (int k = 0; k < count; ++k)
            {
                Piece &p = n.pieces[k];
                auto &table = n.tables[k][a];
                table = StraightTable(p.made.get(), p.needs.RequiredDescriptorCount);
                if (!table) return no("its tables");
                std::vector<DML_BUFFER_BINDING> bi(p.ins.size()), bo(p.outs.size());
                std::vector<DML_BINDING_DESC> di, dn;
                size_t at = 0;
                for (size_t i = 0; i < p.ins.size(); ++i)
                    if (p.ins[i].weights) di.push_back({ DML_BINDING_TYPE_NONE, nullptr });
                    else { bi[i] = { in[k][at++], 0, p.ins[i].bytes }; di.push_back({ DML_BINDING_TYPE_BUFFER, &bi[i] }); }
                for (size_t i = 0; i < p.outs.size(); ++i) { bo[i] = { out[k][i], 0, p.outs[i].bytes() }; dn.push_back({ DML_BINDING_TYPE_BUFFER, &bo[i] }); }
                table->BindInputs(UINT(di.size()), di.data());
                table->BindOutputs(UINT(dn.size()), dn.data());
                const DML_BUFFER_BINDING kb = { p.keep.get(), 0, p.needs.PersistentResourceSize }, rb = { n.room.get(), 0, p.needs.TemporaryResourceSize };
                const DML_BINDING_DESC kd = { DML_BINDING_TYPE_BUFFER, &kb }, rd = { DML_BINDING_TYPE_BUFFER, &rb };
                if (p.keep) table->BindPersistentResource(&kd);
                if (p.needs.TemporaryResourceSize) table->BindTemporaryResource(&rd);
            }
        }
        // The engine's own passes.
        {
            D3D12_ROOT_PARAMETER p[5] = {};
            p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            p[0].Constants.Num32BitValues = 8;
            for (UINT i = 0; i < 4; ++i) { p[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[1 + i].Descriptor.ShaderRegister = i; }
            const D3D12_ROOT_SIGNATURE_DESC d = { 5, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            winrt::com_ptr<ID3DBlob> s, e;
            if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, s.put(), e.put())) ||
                FAILED(lfCore.device->CreateRootSignature(0, s->GetBufferPointer(), s->GetBufferSize(), IID_PPV_ARGS(n.root.put())))) return no("its passes");
            for (int i = 0; i < 3; ++i)
            {
                winrt::com_ptr<ID3DBlob> code, errors;
                if (FAILED(CachedCompile(kStraightHlsl, sizeof(kStraightHlsl) - 1, "smai12-net.hlsl", nullptr, nullptr, kStraightEntries[i], "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put())))
                    return no(errors ? static_cast<const char *>(errors->GetBufferPointer()) : "its passes");
                D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
                pso.pRootSignature = n.root.get();
                pso.CS = { code->GetBufferPointer(), code->GetBufferSize() };
                if (FAILED(lfCore.device->CreateComputePipelineState(&pso, IID_PPV_ARGS(n.passes[i].put())))) return no("its passes");
            }
        }
        n.made = true;
        Trace("[ai] SMAI 1.2: its layers compiled by DirectML in %d pieces and recorded by the engine itself (%.2f s; %.0f MB of weights)", count, LatencyNow() - t0, double(weights) / 1048576.0);
        return true;
    }

    // The network recorded into the engine's list: the frame before's features are there (known) or made first; the two frames already in its
    // size (net_img). Its answer: net_move, net_fine, as ONNX Runtime leaves them.
    static void StraightNet(ID3D12GraphicsCommandList *list, UINT b_slot, UINT a_slot, bool known)
    {
        Straight &n = g12n;
        D3D12_RESOURCE_BARRIER all = {};
        all.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        // (Once: the engine's own passes here ask for no heap.)
        ID3D12DescriptorHeap *heaps[] = { n.heap.get() };
        list->SetDescriptorHeaps(1, heaps);
        auto piece = [&](int k, UINT slot) {
            n.recorder->RecordDispatch(list, n.pieces[k].made.get(), n.tables[k][slot].get());
            list->ResourceBarrier(1, &all);
        };
        enum { kRead, kBest, kLean };
        auto own = [&](int pass, UINT w, UINT h, UINT channels, float cell, ID3D12Resource *a, ID3D12Resource *b, ID3D12Resource *m, ID3D12Resource *into, UINT across_each, UINT down_each, float near_ = 0.0f, float lean = 0.0f) {
            const struct { UINT w, h, c, d; float cell, near_, lean, pad; } k = { w, h, channels, 0, cell, near_, lean, 0.0f };
            list->SetComputeRootSignature(n.root.get());
            list->SetPipelineState(n.passes[pass].get());
            list->SetComputeRoot32BitConstants(0, 8, &k, 0);
            ID3D12Resource *const r[4] = { a, b, m, into };
            for (UINT i = 0; i < 4; ++i) list->SetComputeRootUnorderedAccessView(1 + i, r[i]->GetGPUVirtualAddress());
            list->Dispatch((w + across_each - 1) / across_each, (h + down_each - 1) / down_each, 1);
            list->ResourceBarrier(1, &all);
        };
        if (!known) piece(0, b_slot);
        piece(0, a_slot);
        const auto best = [&](float lean) { own(kBest, kTwelveW / 16, kTwelveH / 16, 0, 0.0f, n.beside.get(), n.asks[a_slot].get(), n.pairs.get(), n.found.get(), 4, 1, n.leans[0], lean); };
        best(0.0f);
        if (n.leans[1] > 0.0f)
        {
            own(kLean, kTwelveW / 16, kTwelveH / 16, 0, 0.0f, n.asks[b_slot].get(), n.asks[a_slot].get(), n.found.get(), n.beside.get(), 8, 8);
            best(n.leans[1]);
        }
        piece(1, a_slot);
        own(kRead, kTwelveW / 4, kTwelveH / 4, n.c_quarter, 4.0f, n.quarter[b_slot].get(), n.quarter[a_slot].get(), n.up0.get(), n.seen1.get(), 16, 4);
        piece(2, a_slot);
        own(kRead, kTwelveW / 2, kTwelveH / 2, n.c_half, 8.0f, n.half[b_slot].get(), n.half[a_slot].get(), n.up1.get(), n.seen0.get(), 16, 4);
        piece(3, a_slot);
        if (n.closer)
        {
            own(kRead, kTwelveW / 2, kTwelveH / 2, n.c_half, 8.0f, n.half[b_slot].get(), n.half[a_slot].get(), g.net_move.res.get(), n.seen0.get(), 16, 4);
            piece(4, a_slot);
        }
    }
    // Is a pair's whole work - the network and the frames - in the engine's one list? (Then nothing of it goes to the card before that list does.)
    static bool OneList() { return g.net_ready.load() && g.twelve && g12n.made && smOpt.msm_ai.load() == 1; }
