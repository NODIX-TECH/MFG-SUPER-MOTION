// smai_vk.hlsl (1.1.6) - SMAI 1.2's network in the Linux engine's own passes. On Windows its layers go through DirectML (Engine\msm_ai12n.h);
// here there is none, so they are done by these, on any card Vulkan 1.1 runs on. Made into SPIR-V by Linux\tools\build_smai_spirv.py, run by
// smai_vk.inl. What lies between the layers (the match, the reads where the motion says, the answer made pictures) is msm_ai12n.h's and
// msm_ai12.h's, number for number.
//
// A map lies in the one large buffer (the arena) place by place, all of a place's channels together, in half floats; round it a border of one
// place that is never written: the zeros a layer finds beyond the picture's edge. Every place of a map's own begins at a multiple of sixteen
// half floats, and a map may be some of the channels of a wider one (in_one, out_one: from one place to the next) - so what the network joins
// side by side is written side by side at once. All of the numbers below count half floats.
struct Numbers
{
    uint2 size;                         // the places of the map written (AlikeMain: of the two frames' places)
    uint in_row, in_one, in_from;       // the map read: from one row to the next, from one place to the next, where its place 0, 0 is (a layer: the place of its first number)
    uint out_row, out_one, out_from;    // the map written
    uint eights, act, w_from;           // a layer: its channels in, by eight (by the card's matrix units: by sixteen); 1: its LeakyReLU after it; its numbers
    uint b_from;                        // a second map, laid out as the first
    uint m_row, m_one, m_from;          // a third, of its own size
    uint pad;
    float4 f;
};
[[vk::push_constant]] Numbers n;

#ifdef COOP
// ---- a layer by the card's matrix units: sixteen places by sixteen channels, times sixteen channels by sixteen outputs. A subgroup of 32 does
// NA such runs of places of one row and NB of outputs at once. The last run of a row begins sixteen places before its end (it may do some of
// the run before's again: the same numbers in the same places).
#include "vk/khr/cooperative_matrix.h"
[[vk::binding(0)]] StructuredBuffer<float16_t> In;
[[vk::binding(1)]] StructuredBuffer<float16_t> Weights;
[[vk::binding(2)]] RWStructuredBuffer<float16_t> Out;
#define SCOPE vk::ScopeSubgroup
#define ROWS_FIRST vk::CooperativeMatrixLayoutRowMajorKHR
#define COLUMNS_FIRST vk::CooperativeMatrixLayoutColumnMajorKHR
typedef vk::khr::CooperativeMatrixA<float16_t, SCOPE, 16, 16> MatrixA;
typedef vk::khr::CooperativeMatrixB<float16_t, SCOPE, 16, 16> MatrixB;
typedef vk::khr::CooperativeMatrixAccumulator<float16_t, SCOPE, 16, 16> MatrixC;

#ifdef ALIKE
// Every place of the one frame (rows) against every place of the other (columns): both `size`.x places, one after the other.
[numthreads(32, 1, 1)]
void AlikeMain(uint3 group : SV_GroupID)
{
    MatrixC sum[NA][NB];
    uint a, b;
    [unroll] for (a = 0; a < NA; ++a) [unroll] for (b = 0; b < NB; ++b) sum[a][b] = MatrixC::Splat((float16_t)0.0);
    const uint row = group.x * NA * 16, column = group.y * NB * 16;
    [loop] for (uint i = 0; i < n.eights; ++i)
    {
        MatrixB other[NB];
        [unroll] for (b = 0; b < NB; ++b) other[b] = MatrixB::Load<COLUMNS_FIRST>(In, n.b_from + (column + b * 16) * n.in_one + i * 16, n.in_one);
        [unroll] for (a = 0; a < NA; ++a)
        {
            const MatrixA own = MatrixA::Load<ROWS_FIRST>(In, n.in_from + (row + a * 16) * n.in_one + i * 16, n.in_one);
            [unroll] for (b = 0; b < NB; ++b) sum[a][b] = vk::khr::cooperativeMatrixMultiplyAdd(own, other[b], sum[a][b]);
        }
    }
    [unroll] for (a = 0; a < NA; ++a) [unroll] for (b = 0; b < NB; ++b) sum[a][b].Store<ROWS_FIRST>(Out, n.out_from + (row + a * 16) * n.out_row + column + b * 16, n.out_row);
}
#else
[numthreads(32, 1, 1)]
void LayerMain(uint3 group : SV_GroupID)
{
    uint x[NA], a, b;
    [unroll] for (a = 0; a < NA; ++a) x[a] = min((group.x * NA + a) * 16, n.size.x - 16);
    uint w = n.w_from + group.z * NB * (256 + n.eights * TAPS * TAPS * 256);
    MatrixC sum[NA][NB];
    [unroll] for (b = 0; b < NB; ++b)
    {
        const MatrixC bias = MatrixC::Load<ROWS_FIRST>(Weights, w + b * 256, 16);
        [unroll] for (a = 0; a < NA; ++a) sum[a][b] = bias;
    }
    w += NB * 256;
    uint from = n.in_from + group.y * STRIDE * n.in_row;
    [loop] for (uint i = 0; i < n.eights; ++i)
    {
        [unroll] for (uint t = 0; t < TAPS * TAPS; ++t)
        {
            MatrixB k[NB];
            [unroll] for (b = 0; b < NB; ++b) k[b] = MatrixB::Load<ROWS_FIRST>(Weights, w + (t * NB + b) * 256, 16);
            [unroll] for (a = 0; a < NA; ++a)
            {
                const MatrixA v = MatrixA::Load<ROWS_FIRST>(In, from + (t / TAPS) * n.in_row + (t % TAPS + x[a] * STRIDE) * n.in_one, STRIDE * n.in_one);
                [unroll] for (b = 0; b < NB; ++b) sum[a][b] = vk::khr::cooperativeMatrixMultiplyAdd(v, k[b], sum[a][b]);
            }
        }
        from += 16; w += TAPS * TAPS * NB * 256;
    }
    const uint to = n.out_from + group.y * n.out_row + group.z * NB * 16;
    [unroll] for (a = 0; a < NA; ++a)
        [unroll] for (b = 0; b < NB; ++b)
        {
            if (n.act != 0)
            {
                const uint many = MatrixC::GetLength();
                for (uint e = 0; e < many; ++e) { const float16_t v = sum[a][b].Get(e); sum[a][b].Set(max(v, v * (float16_t)0.1), e); }
            }
            sum[a][b].Store<ROWS_FIRST>(Out, to + x[a] * n.out_one + b * 16, n.out_one);
        }
}
#endif

#else       // ---- on any card
[[vk::binding(0)]] StructuredBuffer<uint4> In;          // the arena, eight half floats at a time
[[vk::binding(1)]] StructuredBuffer<uint4> Weights;
[[vk::binding(2)]] RWStructuredBuffer<uint4> Out;       // the arena
[[vk::binding(3)]] RWByteAddressBuffer Bytes;           // the arena
[[vk::binding(4)]] Texture2D<float4> Frame;
[[vk::binding(5)]] SamplerState Lin;
[[vk::binding(6)]] [[vk::image_format("unknown")]] RWTexture2D<float4> FieldOut;    // (as msm_ai12.h's FieldMain has them)
[[vk::binding(7)]] [[vk::image_format("unknown")]] RWTexture2D<float4> TrustOut;
[[vk::binding(8)]] [[vk::image_format("unknown")]] RWTexture2D<float2> HoldOut;

float4 Four(uint2 v) { return float4(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y), f16tof32(v.y >> 16)); }     // (f16tof32: of the low half)
uint2 Bits(float4 v) { const uint4 h = f32tof16(v); return uint2(h.x | h.y << 16, h.z | h.w << 16); }

#ifdef HALF
#if HALF
#define real float16_t
#define real4 float16_t4
[[vk::ext_capability(/*Float16*/ 9)]] [[vk::ext_instruction(/*OpBitcast*/ 124)]] float16_t4 Halves(uint2 v);
[[vk::ext_instruction(/*OpBitcast*/ 124)]] uint2 HalvesBits(float16_t4 v);
#else           // (a card that does not calculate in half floats)
#define real float
#define real4 float4
#define Halves Four
#define HalvesBits Bits
#endif

#ifdef ALIKE
// Every place of the one frame (rows) against every place of the other (columns): eight by eight of them a thread.
[numthreads(8, 8, 1)]
void AlikeMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy * 8 >= n.size.xx)) return;
    real4 sum[8][2];
    uint r, c;
    [unroll] for (r = 0; r < 8; ++r) { sum[r][0] = (real)0.0; sum[r][1] = (real)0.0; }
    const uint one = n.in_one >> 3;
    uint a = (n.in_from >> 3) + id.y * 8 * one, b = (n.b_from >> 3) + id.x * 8 * one;
    [loop] for (uint i = 0; i < n.eights; ++i, ++a, ++b)
    {
        real4 own[8][2], other[8][2];
        [unroll] for (r = 0; r < 8; ++r)
        {
            const uint4 u = In[a + r * one], v = In[b + r * one];
            own[r][0] = Halves(u.xy); own[r][1] = Halves(u.zw); other[r][0] = Halves(v.xy); other[r][1] = Halves(v.zw);
        }
        [unroll] for (r = 0; r < 8; ++r)
            [unroll] for (c = 0; c < 8; ++c) sum[r][c / 4][c % 4] += dot(own[r][0], other[c][0]) + dot(own[r][1], other[c][1]);
    }
    [unroll] for (r = 0; r < 8; ++r) Out[((n.out_from + (id.y * 8 + r) * n.out_row) >> 3) + id.x] = uint4(HalvesBits(sum[r][0]), HalvesBits(sum[r][1]));
}
#else
// A layer: PX by PY places and eight outputs a thread; the threads of a group share the outputs, so the numbers they read. (LX by LY of them:
// together they are a whole number of the smallest map, 40 by 24, or of a larger one.)
#define ACROSS (STRIDE * (PX - 1) + TAPS)
#define DOWN (STRIDE * (PY - 1) + TAPS)
[numthreads(LX, LY, 1)]
void LayerMain(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID)
{
    const uint2 at = (group.xy * uint2(LX, LY) + id.xy) * uint2(PX, PY);
    if (any(at >= n.size)) return;
    const uint in_row = n.in_row >> 3, in_one = n.in_one >> 3, out_row = n.out_row >> 3, out_one = n.out_one >> 3;
    real4 sum[PX * PY][2];
    uint p, i, t, j, w = (n.w_from >> 3) + group.z * (n.eights * TAPS * TAPS * 8 + 1);
    {
        const uint4 bias = Weights[w++];
        [unroll] for (p = 0; p < PX * PY; ++p) { sum[p][0] = Halves(bias.xy); sum[p][1] = Halves(bias.zw); }
    }
    uint from = (n.in_from >> 3) + at.y * STRIDE * in_row + at.x * STRIDE * in_one;
    [loop] for (i = 0; i < n.eights; ++i)
    {
        real4 v[ACROSS * DOWN][2];
        [unroll] for (p = 0; p < ACROSS * DOWN; ++p) { const uint4 b = In[from + (p / ACROSS) * in_row + (p % ACROSS) * in_one]; v[p][0] = Halves(b.xy); v[p][1] = Halves(b.zw); }
        [unroll] for (t = 0; t < TAPS * TAPS; ++t)
            [unroll] for (j = 0; j < 8; ++j)
            {
                const uint4 b = Weights[w + t * 8 + j];
                const real4 k0 = Halves(b.xy), k1 = Halves(b.zw);
                [unroll] for (p = 0; p < PX * PY; ++p)
                {
                    const real s = v[((p / PX) * STRIDE + t / TAPS) * ACROSS + (p % PX) * STRIDE + t % TAPS][j / 4][j % 4];
                    sum[p][0] += s * k0; sum[p][1] += s * k1;
                }
            }
        ++from; w += TAPS * TAPS * 8;
    }
    const uint to = (n.out_from >> 3) + at.y * out_row + at.x * out_one + group.z;
    [unroll] for (p = 0; p < PX * PY; ++p)
    {
        real4 a = sum[p][0], b = sum[p][1];
        if (n.act != 0) { a = max(a, a * (real)0.1); b = max(b, b * (real)0.1); }
        Out[to + (p / PX) * out_row + (p % PX) * out_one] = uint4(HalvesBits(a), HalvesBits(b));
    }
}
#endif

#else       // ---- what lies between the layers
// The frame into the network's size (msm_ai.h's PrepMain). f.x: reads across for each place; f.y: linear light (1).
[numthreads(8, 8, 1)]
void PrepMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= n.size)) return;
    const int taps = max(1, (int)n.f.x);
    float3 sum = 0.0;
    for (int j = 0; j < taps; ++j)
        for (int i = 0; i < taps; ++i) sum += Frame.SampleLevel(Lin, (float2(id.xy) + (float2(i, j) + 0.5) / taps) / float2(n.size), 0).rgb;
    float3 v = sum / (taps * taps);
    if (n.f.y > 0.5) { v = max(v, 0.0); v = pow(v / (1.0 + v), 1.0 / 2.2); }
    Out[(n.out_from + id.y * n.out_row + id.x * n.out_one) >> 3] = uint4(Bits(float4(saturate(v), 0.0)), 0, 0);
}

// Two maps side by side into one: the first's channels, then the second's (`eights` each).
[numthreads(8, 8, 1)]
void SideMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= n.size)) return;
    const uint place = id.y * n.in_row + id.x * n.in_one, a = (n.in_from + place) >> 3, b = (n.b_from + place) >> 3, to = (n.out_from + id.y * n.out_row + id.x * n.out_one) >> 3;
    [loop] for (uint i = 0; i < n.eights; ++i) { Out[to + i] = In[a + i]; Out[to + n.eights + i] = In[b + i]; }
}

// The first four channels of two maps added up.
[numthreads(8, 8, 1)]
void AddMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= n.size)) return;
    const uint a = n.in_from + id.y * n.in_row + id.x * n.in_one, b = n.m_from + id.y * n.m_row + id.x * n.m_one;
    Bytes.Store2((n.out_from + id.y * n.out_row + id.x * n.out_one) * 2, Bits(Four(Bytes.Load2(a * 2)) + Four(Bytes.Load2(b * 2))));
}

// Two maps added up and made twice the size, plainly (half a place's shift at the edges, the edge going on). size: of what is written.
[numthreads(8, 8, 1)]
void TwiceMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= n.size)) return;
    const float2 u = (float2(id.xy) + 0.5) * 0.5 - 0.5, f = u - floor(u);
    const int2 last = int2(n.size / 2) - 1;
    const uint2 p = uint2(clamp(int2(floor(u)), 0, last)), q = uint2(clamp(int2(floor(u)) + 1, 0, last));
    const uint a = (p.y * n.in_row + p.x * n.in_one) >> 3, b = (p.y * n.in_row + q.x * n.in_one) >> 3, c = (q.y * n.in_row + p.x * n.in_one) >> 3, d = (q.y * n.in_row + q.x * n.in_one) >> 3,
               one = n.in_from >> 3, two = n.b_from >> 3, to = (n.out_from + id.y * n.out_row + id.x * n.out_one) >> 3;
    const float4 w = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    [loop] for (uint i = 0; i < n.eights; ++i)
    {
        const uint4 a1 = In[one + a + i], b1 = In[one + b + i], c1 = In[one + c + i], d1 = In[one + d + i], a2 = In[two + a + i], b2 = In[two + b + i], c2 = In[two + c + i], d2 = In[two + d + i];
        Out[to + i] = uint4(Bits(w.x * (Four(a1.xy) + Four(a2.xy)) + w.y * (Four(b1.xy) + Four(b2.xy)) + w.z * (Four(c1.xy) + Four(c2.xy)) + w.w * (Four(d1.xy) + Four(d2.xy))),
                            Bits(w.x * (Four(a1.zw) + Four(a2.zw)) + w.y * (Four(b1.zw) + Four(b2.zw)) + w.z * (Four(c1.zw) + Four(c2.zw)) + w.w * (Four(d1.zw) + Four(d2.zw))));
    }
}

// Both frames' features where the motion says (msm_ai12n.h's ReadMain): in_from the frame before's, b_from the frame after's, the motion a map of
// half this size (its first four channels: to the frame before x, y, to the frame after x, y), f.x this map's places in a cell of it.
float4 Motion(int2 p)
{
    p = clamp(p, 0, int2(n.size / 2) - 1);
    return Four(Bytes.Load2((n.m_from + uint(p.y) * n.m_row + uint(p.x) * n.m_one) * 2));
}
uint Corner(float2 at, out float4 w)
{
    at = clamp(at, 0.0, float2(n.size) - 1.0);
    const uint2 p = min(uint2(at), n.size - 2);
    const float2 f = at - float2(p);
    w = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    return (p.y * n.in_row + p.x * n.in_one) >> 3;
}
uint4 Between(uint at, float4 w)
{
    const uint one = n.in_one >> 3, row = n.in_row >> 3;
    const uint4 a = In[at], b = In[at + one], c = In[at + row], d = In[at + row + one];
    return uint4(Bits(w.x * Four(a.xy) + w.y * Four(b.xy) + w.z * Four(c.xy) + w.w * Four(d.xy)), Bits(w.x * Four(a.zw) + w.y * Four(b.zw) + w.z * Four(c.zw) + w.w * Four(d.zw)));
}
[numthreads(8, 8, 1)]
void ReadMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= n.size)) return;
    const float2 here = float2(id.xy), u = (here + 0.5) * 0.5 - 0.5, f = u - floor(u);
    const int2 i = int2(floor(u));
    const float4 v = lerp(lerp(Motion(i), Motion(i + int2(1, 0)), f.x), lerp(Motion(i + int2(0, 1)), Motion(i + 1), f.x), f.y);
    float4 wa, wb;
    const uint a = (n.in_from >> 3) + Corner(here + v.xy * n.f.x, wa), b = (n.b_from >> 3) + Corner(here + v.zw * n.f.x, wb), to = (n.out_from + id.y * n.out_row + id.x * n.out_one) >> 3;
    [loop] for (uint c = 0; c < n.eights; ++c) { Out[to + c] = Between(a + c, wa); Out[to + n.eights + c] = Between(b + c, wb); }
}

// The match's last step (msm_ai12n.h's BestMain): for each place of the middle of the pair and each motion through it - 16 cells across each
// way, 7 down - how alike the place it came from in the frame before and the one it goes to in the frame after are (in_from: AlikeMain's) - the
// mean motion by their softmax, and the most sure one's share. Each cell of a motion costs f.x, each cell it is away from what the places around
// found (b_from, asked the second time) f.y. Three numbers a place.
float HalfAt(uint i) { const uint v = Bytes.Load((i >> 1) << 2); return f16tof32((i & 1) ? v >> 16 : v & 0xffff); }
groupshared float tops[60];
groupshared float3 sums[60];
[numthreads(15, 4, 1)]
void BestMain(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    const int w = int(n.size.x), h = int(n.size.y), y = int(id.x) - 7, px = int(group.x) * 4 + int(id.y), ay = int(group.y) - (y >> 1), by = ay + y;
    const float near = n.f.x, lean = n.f.y;
    const bool rows = ay >= 0 && by >= 0 && ay < h && by < h;
    const float2 beside = lean > 0.0 ? asfloat(Bytes.Load2(n.b_from * 2 + (group.y * n.size.x + uint(px)) * 8)) : 0.0;
    float v[33], top = -1e9;
    [unroll] for (int i = 0; i < 33; ++i)
    {
        const int x = i - 16, ax = px - (x >> 1), bx = ax + x;
        const bool there = rows && ax >= 0 && bx >= 0 && ax < w && bx < w;
        const float e = HalfAt(n.in_from + (there ? uint(ay * w + ax) * n.in_row + uint(by * w + bx) : 0));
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
    if (id.x != 0 || px >= w) return;
    float3 a = 0.0;
    [unroll] for (uint q = 0; q < 15; ++q) a += sums[id.y * 15 + q];
    Bytes.Store2((n.out_from + group.y * n.out_row + uint(px) * n.out_one) * 2, Bits(float4(a.xy / a.z, 1.0 / a.z, 0.0)));
}

// What the places around each one surely found (msm_ai12n.h's LeanMain): their mean motion, each counted by how sure it is (the fourth power) and
// how near (a bell, 3 cells wide); where nothing near is sure, what the whole picture found. Two whole floats a place, one place after the other.
static const float kBell[10] = { 0.1331760, 0.1259791, 0.1066390, 0.0807753, 0.0547503, 0.0332077, 0.0180234, 0.0087535, 0.0038042, 0.0014795 };
groupshared float3 around[26 * 26];
groupshared float3 shares[64];
float3 Sure(uint2 p)
{
    const float4 found = Four(Bytes.Load2((n.in_from + p.y * n.in_row + p.x * n.in_one) * 2));
    float s = 4.0 * found.z;
    s *= s; s *= s;
    return float3(found.xy, 1.0) * s;
}
[numthreads(8, 8, 1)]
void LeanMain(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    const uint many = n.size.x * n.size.y;
    const int2 corner = int2(group.xy) * 8 - 9;
    float3 whole = 0.0, sum = 0.0;
    uint i;
    [loop] for (i = index; i < many; i += 64) whole += Sure(uint2(i % n.size.x, i / n.size.x));
    shares[index] = whole;
    [loop] for (i = index; i < 26 * 26; i += 64)
    {
        const int2 p = corner + int2(i % 26, i / 26);
        const bool there = p.x >= 0 && p.y >= 0 && p.x < int(n.size.x) && p.y < int(n.size.y);
        around[i] = Sure(there ? uint2(p) : uint2(0, 0)) * (there ? 1.0 : 0.0);         // (nothing is read outside the map)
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
    if (here.x < n.size.x && here.y < n.size.y) Bytes.Store2(n.out_from * 2 + (here.y * n.size.x + here.x) * 8, asuint((sum.xy + whole.xy / (whole.z + 1e-4) * 0.25) / (sum.z + 0.25)));
}

// The network's answer into three pictures (msm_ai12.h's FieldMain): the motion (m_from: four channels) and the 120 numbers beside it (in_from), both
// of a fourth of `size` each way.
groupshared float4 motions[16];
groupshared float2 changes[16];
[numthreads(8, 8, 1)]
void FieldMain(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint index : SV_GroupIndex)
{
    const int cw = int(n.size.x / 4), ch = int(n.size.y / 4);
    const int2 corner = int2(group.xy) * 2 - 1;
    if (index < 16)
    {
        const uint2 p = uint2(clamp(corner.x + int(index & 3), 0, cw - 1), clamp(corner.y + int(index >> 2), 0, ch - 1));
        const uint fine = (n.in_from + p.y * n.in_row + p.x * n.in_one) * 2, move = (n.m_from + p.y * n.m_row + p.x * n.m_one) * 2;
        motions[index] = clamp(Four(Bytes.Load2(move)) + Four(Bytes.Load2(fine)), -40.0, 40.0);
        changes[index] = Four(Bytes.Load2(fine + 116 * 2)).xy;
    }
    GroupMemoryBarrierWithGroupSync();
    const int x = int(id.x) >> 2, y = int(id.y) >> 2, q = int(id.x) & 3, r = int(id.y) & 3, sub = 4 * r + q;
    const uint at = (n.in_from + uint(y) * n.in_row + uint(x) * n.in_one) * 2;
    // The motion: a mix of the 2 x 2 nearest coarse places, its shares the network's own (a softmax of four).
    float4 w = Four(Bytes.Load2(at + (4 + 4 * sub) * 2));
    w = exp(w - max(max(w.x, w.y), max(w.z, w.w)));
    w /= dot(w, 1.0);
    const int near = (y - corner.y + (r >> 1) - 1) * 4 + x - corner.x + (q >> 1) - 1;
    const float4 m = w.x * motions[near] + w.y * motions[near + 1] + w.z * motions[near + 4] + w.w * motions[near + 5];
    const float2 share = 4.0 / float2(n.size) * 4.0;        // (in cells of 16 pixels of the network's picture)
    FieldOut[id.xy] = float4((m.zw - m.xy) * share, (m.zw + m.xy) * share);
    // The trusts' changes: plainly made finer.
    const float2 s = (float2(id.xy) + 0.5) * 0.25 - 0.5, f = s - floor(s);
    const int2 i = int2(floor(s)) - corner;
    const int c = i.y * 4 + i.x;
    const float2 change = lerp(lerp(changes[c], changes[c + 1], f.x), lerp(changes[c + 4], changes[c + 5], f.x), f.y);
    const uint pick = at + (sub & ~1) * 2, half = (sub & 1) * 16;
    TrustOut[id.xy] = float4(f16tof32(Bytes.Load(pick + 68 * 2) >> half), f16tof32(Bytes.Load(pick + 84 * 2) >> half), change);
    HoldOut[id.xy] = float2(f16tof32(Bytes.Load(pick + 100 * 2) >> half), 0.0);
}
#endif
#endif
