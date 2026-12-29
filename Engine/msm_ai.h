// msm_ai.h - SMFG AI (round 52): SMFG's frames in between made by a neural network on the card's AI units.
//
// What SMFG 1.1 does by searching blocks (msm_fg.h), this does with RIFE (Practical-RIFE 4.25 lite, MIT,
// hzwer/Practical-RIFE): a small network that, given two frames and a moment between them, says where every pixel
// of the frame at that moment comes from in each of the two (its "flow") and how much of each to take (its "mask").
// Its convolutions run through ONNX Runtime with DirectML - Microsoft's way to a card's matrix units on any maker's
// card: NVIDIA's tensor cores (RTX), AMD's AI accelerators (RDNA 3 and later), Intel's XMX (Arc); a card without
// them runs them on its shaders. In half floats, the matrix units' own.
//
// Measured before it was built (tests\msmtruth.exe truth=1, ai\score.py; RTX 3060, 2560x1440): the share of pixels
// clearly wrong - street tilting 1.44% (SMFG 1.1) -> 1.31%, driving 1.95% -> 1.66%, a photograph rushing past a car
// standing on the screen 0.52% -> 0.21%; pixels off by themselves (a picture "coming apart") 3 to 10 times fewer.
//
// The network whole, through DirectML, took 24 ms a frame on an RTX 3060: its convolutions are cheap, but between
// them it moves, scales and joins pictures at full size, which DirectML does slowly. So it is cut (ai\split_rife.py,
// checked to give the network's own flow and mask to the last bit): DirectML runs only the convolutions - an
// encoder once a real frame (head) and five stages at 1/32, 1/16, 1/8, 1/4 and the whole of the network's size
// (block0..4) - and the engine does the rest in its own passes:
//   Prep   each real frame into the network's size (kModelW x kModelH, the picture fitted in, the rest its edge).
//   Gather a stage's input: both frames and their features moved by the flow so far, the moment, the mask and the
//          features so far, and the flow itself - all scaled down to the stage's size (as the network's own
//          bilinear resize does).
//   Up     a stage's output scaled up to the network's size: its flow added to the flow so far, its mask, its
//          features.
//   Warp   each frame in between at the picture's full size: both real frames moved by the flow (scaled up) and
//          mixed by the mask. Nothing of the frames is made small - only where things go.
// 6.4 ms of the RTX 3060 a frame in between where the whole network took 24 (the encoder 1.7 of it, once a frame).
// Live (tests\pace.ps1, x2, a stand-in game sharing the card): 10 ms of the card a pair against SMFG 1.1's 1.7 - the game
// kept 69 FPS of 148 (SMFG 1.1: 144) at a light load, 50 of 84 at a heavy one: for strong cards, x2 or x3.
//
// The engine's list is sent before the network runs (it runs after it on the same queue), and the passes between
// its stages go in small lists of this file's own, sent in turn on that queue. Files (the engine's folder, ai\):
// onnxruntime.dll (MIT), DirectML.dll (Microsoft's, may be shipped with an application), smfg-ai-head.onnx and
// smfg-ai-block0..4.onnx (RIFE's network, its licence beside them). Any of them missing, or refused on this card:
// SMFG 1.1 makes the frames, and the log says why.
//
// Round 87, SMFG Net (msm_ai 1; RIFE is msm_ai 2 now): the engine's own network, learnt on the owner's recordings
// (ai learning\smfg-net: 243 thousand numbers, 23 times fewer than RIFE). It is run ONCE A PAIR, whole, through
// DirectML (its warps are small - a quarter of its 640x360): from the two real frames it says how every place moves
// both ways and how far each frame can be trusted there, at 160x90. Every frame in between is then drawn from that
// at the picture's full size and at its own moment by one pass (NetWarp, the training's between()): x6 costs the
// network no more than x2. On the frames kept for judging (never learnt from): SMFG Net 30.79 dB, RIFE 29.58, the
// two frames mixed 26.72; through DirectML in half floats 1.37 ms a pair on an RTX 3060 (alone).
//
// 1.1.5, SMAI 1.2 (msm_ai 1 too, ai_model 4 and 5; msm_ai12.h): a network of another shape, asked at 640x384, that answers for the
// middle of the pair - run by the engine itself, in its own list (msm_ai12n.h; here, as SMAI 1.1's is, where a card will not have
// that), its frames drawn by passes of their own.
//
// 1.1.4, SMFG Flow Net (msm_ai 3; msm_flow.h): SMAI's answer - the motion both ways and the trust at 640x360 - made by
// the engine's own compute passes instead of a network through DirectML: no ONNX Runtime, no DirectML, any DirectX 12
// card. The frames in between are drawn from it as SMAI's (NetWarp / NetWarpAll, SMFG's marks); each real frame's
// features made once, in the engine's list, no list of this file's own and nothing sent before it.

#include "include/ort/onnxruntime_c_api.h"
#include "include/ort/dml_provider_factory.h"
#ifndef DML_TARGET_VERSION
#define DML_TARGET_VERSION 0x5000
#endif
#include "include/ort/DirectML.h"
#include <array>
#include <deque>
#include <functional>
#include <map>
#include "msm_flow.h"

namespace msmai
{
    static constexpr UINT kModelW = 1280, kModelH = 768;    // the size the network was cut for (multiples of 128)
    static constexpr UINT kMost = 11;                         // frames in between a pair at most (x12; 1.1.4, SMAI 1.1)
    static constexpr UINT kRifeMost = 5;                      // RIFE's (msm_ai 2): x6, as before
    static constexpr UINT kStages = 5;
    static constexpr UINT kScale[kStages] = { 32, 16, 8, 4, 1 };
    static constexpr UINT kTables = 512;                      // descriptor tables in turn (passes in flight)
    static constexpr UINT kSlots = 31;                        // a table: 2 frames, 8 buffers read, the marks (round 88d), the field and its trust
                                                              // as textures (1.1.4); 4 written, 1 picture written, the field and its trust written;
                                                              // the 11 frames in between NetWarpAll writes (1.1.4)
    static constexpr UINT kConstants = 28;                    // a, b, c, d and NetWarpAll's moments m0..m2
    static constexpr UINT kLists = 32;                        // this file's own lists in turn
    static constexpr UINT kNetW = 640, kNetH = 360;           // SMFG Net's size (what it was learnt and written at)

    static const char kHlsl[] = R"(
cbuffer K : register(b0) { float4 a; float4 b; float4 c; float4 d; float4 m0; float4 m1; float4 m2; };   // (m0..m2, 1.1.4: NetWarpAll's moments)
Texture2D<float4> Frame0 : register(t0);
Texture2D<float4> Frame1 : register(t1);
Buffer<float> B0 : register(t2);
Buffer<float> B1 : register(t3);
Buffer<float> B2 : register(t4);
Buffer<float> B3 : register(t5);
Buffer<float> B4 : register(t6);
Buffer<float> B5 : register(t7);
Buffer<float> B6 : register(t8);
Buffer<float> B7 : register(t9);
Texture2D<uint> Marks : register(t10);     // round 88d: SMFG's marks for SMAI (msm_fg.h, MarkMain)
Texture2D<float4> FieldTex : register(t11);  // 1.1.4: SMFG Net's field (the motion both ways) as a texture - FieldMain writes it
Texture2D<float2> TrustTex : register(t12);  // 1.1.4: and its trust (before the sigmoid)
RWBuffer<float> U0 : register(u0);
RWBuffer<float> U1 : register(u1);
RWBuffer<float> U2 : register(u2);
RWBuffer<float> U3 : register(u3);
RWTexture2D<float4> Into : register(u4);
RWTexture2D<float4> FieldOut : register(u5);
RWTexture2D<float2> TrustOut : register(u6);
RWTexture2D<float4> Outs[11] : register(u7);   // 1.1.4: NetWarpAll's frames in between (cs_5_1)
SamplerState Lin : register(s0);

// Prep. a: content w, h (the picture inside the network's size), network w, h; b: frame w, h, taps across, linear
// light (1). Writes U0: three planes of the network's size.
[numthreads(8, 8, 1)]
void PrepMain(uint3 id : SV_DispatchThreadID)
{
    const uint mw = (uint)a.z, mh = (uint)a.w;
    if (id.x >= mw || id.y >= mh) return;
    const float cx = min((float)id.x, a.x - 1.0), cy = min((float)id.y, a.y - 1.0);
    const int n = max(1, (int)b.z);
    float3 sum = 0;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
        {
            const float2 at = float2((cx + (i + 0.5) / n) / a.x, (cy + (j + 0.5) / n) / a.y);
            sum += Frame0.SampleLevel(Lin, at, 0).rgb;
        }
    float3 v = sum / (n * n);
    if (b.w > 0.5) { v = max(v, 0); v = pow(v / (1.0 + v), 1.0 / 2.2); }
    v = saturate(v);
    const uint plane = mw * mh, at = id.y * mw + id.x;
    U0[at] = v.r; U0[plane + at] = v.g; U0[2 * plane + at] = v.b;
}

// The network's size, for Gather and Up.
#define MW ((int)a.x)
#define MH ((int)a.y)
#define PL (MW * MH)
#define AT(x, y) ((y) * MW + (x))

// Bilinear, at a place in pixels of the network's size, its edge going on (grid_sample: border, corners aligned).
#define SAMPLER(name, buf) \
float name(int plane, float2 p) \
{ \
    p = clamp(p, float2(0, 0), float2(MW - 1, MH - 1)); \
    const int x0 = (int)floor(p.x), y0 = (int)floor(p.y); \
    const int x1 = min(x0 + 1, MW - 1), y1 = min(y0 + 1, MH - 1); \
    const float fx = p.x - x0, fy = p.y - y0; \
    const int o = plane * PL; \
    return lerp(lerp(buf[o + AT(x0, y0)], buf[o + AT(x1, y0)], fx), lerp(buf[o + AT(x0, y1)], buf[o + AT(x1, y1)], fx), fy); \
}
SAMPLER(Img0, B0)
SAMPLER(Img1, B1)
SAMPLER(Feat0, B2)
SAMPLER(Feat1, B3)

// Gather (a stage's input). a: network w, h, stage w, h; b: scale s, first stage (1), moment t.
// Reads B0, B1 the frames (3 planes), B2, B3 their features (4), B4 the flow so far (4), B5 the mask so far (1),
// B6 the features so far (8). Writes U0: 15 planes (the first stage) or 28, of the stage's size.
void Source(int2 q, bool first, float t, float s, inout float v[28])
{
    const float2 at = (float2)q;
    if (first)
    {
        int k = 0;
        [unroll] for (int i = 0; i < 3; ++i) v[k++] = Img0(i, at);
        [unroll] for (int i = 0; i < 3; ++i) v[k++] = Img1(i, at);
        [unroll] for (int i = 0; i < 4; ++i) v[k++] = Feat0(i, at);
        [unroll] for (int i = 0; i < 4; ++i) v[k++] = Feat1(i, at);
        v[k] = t;
        return;
    }
    const int o = AT(q.x, q.y);
    const float4 fl = float4(B4[o], B4[PL + o], B4[2 * PL + o], B4[3 * PL + o]);
    const float2 p0 = at + fl.xy, p1 = at + fl.zw;
    int k = 0;
    [unroll] for (int i = 0; i < 3; ++i) v[k++] = Img0(i, p0);
    [unroll] for (int i = 0; i < 3; ++i) v[k++] = Img1(i, p1);
    [unroll] for (int i = 0; i < 4; ++i) v[k++] = Feat0(i, p0);
    [unroll] for (int i = 0; i < 4; ++i) v[k++] = Feat1(i, p1);
    v[k++] = t;
    v[k++] = B5[o];
    [unroll] for (int i = 0; i < 8; ++i) v[k++] = B6[i * PL + o];
    v[k++] = fl.x / s; v[k++] = fl.y / s; v[k++] = fl.z / s; v[k] = fl.w / s;
}
[numthreads(8, 8, 1)]
void GatherMain(uint3 id : SV_DispatchThreadID)
{
    const int sw = (int)a.z, sh = (int)a.w;
    if ((int)id.x >= sw || (int)id.y >= sh) return;
    const float s = b.x;
    const bool first = b.y > 0.5;
    const int channels = first ? 15 : 28;
    // (A resize to 1/s, bilinear, corners not aligned - the network's own F.interpolate.)
    const float sx = max((id.x + 0.5) * s - 0.5, 0.0), sy = max((id.y + 0.5) * s - 0.5, 0.0);
    const int x0 = min((int)floor(sx), MW - 1), y0 = min((int)floor(sy), MH - 1);
    const int x1 = min(x0 + 1, MW - 1), y1 = min(y0 + 1, MH - 1);
    const float fx = sx - x0, fy = sy - y0;
    float v00[28], v10[28], v01[28], v11[28];
    [unroll] for (int i = 0; i < 28; ++i) { v00[i] = 0; v10[i] = 0; v01[i] = 0; v11[i] = 0; }
    Source(int2(x0, y0), first, b.z, s, v00);
    Source(int2(x1, y0), first, b.z, s, v10);
    Source(int2(x0, y1), first, b.z, s, v01);
    Source(int2(x1, y1), first, b.z, s, v11);
    const int plane = sw * sh, at = id.y * sw + id.x;
    [unroll] for (int i = 0; i < 28; ++i)
        if (i < channels) U0[i * plane + at] = lerp(lerp(v00[i], v10[i], fx), lerp(v01[i], v11[i], fx), fy);
}

// Up (a stage's output into the network's size). a: network w, h, stage w, h; b: scale s, first stage (1).
// Reads B0: the stage's 13 planes. Writes U0 the flow (4 planes: added to, or anew at the first stage), U1 the mask,
// U2 the features (8).
[numthreads(8, 8, 1)]
void UpMain(uint3 id : SV_DispatchThreadID)
{
    if ((int)id.x >= MW || (int)id.y >= MH) return;
    const int sw = (int)a.z, sh = (int)a.w;
    const float s = b.x;
    const float sx = max((id.x + 0.5) / s - 0.5, 0.0), sy = max((id.y + 0.5) / s - 0.5, 0.0);
    const int x0 = min((int)floor(sx), sw - 1), y0 = min((int)floor(sy), sh - 1);
    const int x1 = min(x0 + 1, sw - 1), y1 = min(y0 + 1, sh - 1);
    const float fx = sx - x0, fy = sy - y0;
    const int plane = sw * sh;
    float v[13];
    [unroll] for (int i = 0; i < 13; ++i)
    {
        const int o = i * plane;
        v[i] = lerp(lerp(B0[o + y0 * sw + x0], B0[o + y0 * sw + x1], fx), lerp(B0[o + y1 * sw + x0], B0[o + y1 * sw + x1], fx), fy);
    }
    const int o = AT(id.x, id.y);
    const bool first = b.y > 0.5;
    [unroll] for (int i = 0; i < 4; ++i) U0[i * PL + o] = (first ? 0.0 : U0[i * PL + o]) + v[i] * s;
    U1[o] = v[4];
    [unroll] for (int i = 0; i < 8; ++i) U2[i * PL + o] = v[5 + i];
}

// Warp (a frame in between at full size). a: frame w, h, content w, h; b: network w, h.
// Reads B0 the flow (4 planes of the network's size), B1 the mask (1, before its sigmoid).
float FlowAt(int plane, int x, int y)
{
    x = clamp(x, 0, (int)a.z - 1); y = clamp(y, 0, (int)a.w - 1);
    return B0[plane * (int)b.x * (int)b.y + y * (int)b.x + x];
}
float MaskAt(int x, int y)
{
    x = clamp(x, 0, (int)a.z - 1); y = clamp(y, 0, (int)a.w - 1);
    return B1[y * (int)b.x + x];
}
[numthreads(8, 8, 1)]
void WarpMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)a.x || id.y >= (uint)a.y) return;
    const float kx = a.z / a.x, ky = a.w / a.y;
    const float mx = (id.x + 0.5) * kx - 0.5, my = (id.y + 0.5) * ky - 0.5;
    const int x0 = (int)floor(mx), y0 = (int)floor(my);
    const float fx = mx - x0, fy = my - y0;
    float4 f; float m;
    {
        float4 v00 = float4(FlowAt(0, x0, y0), FlowAt(1, x0, y0), FlowAt(2, x0, y0), FlowAt(3, x0, y0));
        float4 v10 = float4(FlowAt(0, x0 + 1, y0), FlowAt(1, x0 + 1, y0), FlowAt(2, x0 + 1, y0), FlowAt(3, x0 + 1, y0));
        float4 v01 = float4(FlowAt(0, x0, y0 + 1), FlowAt(1, x0, y0 + 1), FlowAt(2, x0, y0 + 1), FlowAt(3, x0, y0 + 1));
        float4 v11 = float4(FlowAt(0, x0 + 1, y0 + 1), FlowAt(1, x0 + 1, y0 + 1), FlowAt(2, x0 + 1, y0 + 1), FlowAt(3, x0 + 1, y0 + 1));
        f = lerp(lerp(v00, v10, fx), lerp(v01, v11, fx), fy);
        m = lerp(lerp(MaskAt(x0, y0), MaskAt(x0 + 1, y0), fx), lerp(MaskAt(x0, y0 + 1), MaskAt(x0 + 1, y0 + 1), fx), fy);
    }
    m = 1.0 / (1.0 + exp(-m));
    // The flow is in pixels of the network's size: in pixels of the frame, scaled up.
    const float2 up = float2(1.0 / kx, 1.0 / ky);
    const float2 p = id.xy + 0.5;
    const float2 inv = float2(1.0 / a.x, 1.0 / a.y);
    const float4 c0 = Frame0.SampleLevel(Lin, (p + f.xy * up) * inv, 0);
    const float4 c1 = Frame1.SampleLevel(Lin, (p + f.zw * up) * inv, 0);
    Into[id.xy] = float4(lerp(c1.rgb, c0.rgb, m), 1.0);
}

)"
    // (1.1.4: two raw literals side by side - MSVC takes at most 16 KB in one.)
    R"(// NetWarp (SMFG Net: a frame in between at full size, at moment t). a: frame w, h, content w, h (the picture inside
// the network's size); b: field w, h, moment t, the network's pixels a field's pixel (4, or 2 for one answering finer). Reads B0 the motion both ways (4 planes of the field: frame 0 -> 1,
// 1 -> 0, in the field's pixels), B1 the two frames' trust (2, before their sigmoid). As the training's between():
// the field to the network's size (corners not aligned) and its motion to pixels of the frame; the motion to moment
// t from both ways' (Super SloMo's form, a body moving evenly); each frame weighed by its nearness and its trust.
// (1.1.4: read from FieldTex / TrustTex, four places of a plane by one Gather - the same numbers and the same
// arithmetic as the 24 loads from the planes in buffers it was before; the frames come out the same to the bit.
// A Gather at the corner the four places share gives them as w (x0, y0), z (x1, y0), x (x0, y1), y (x1, y1); at the
// field's last column or row the sampler's clamp gives the place itself, where the weight of the one after is 0.)
float4 FieldAt(float2 q)
{
    const int fw = (int)b.x, fh = (int)b.y;
    q = clamp(q, float2(0, 0), float2(fw - 1, fh - 1));
    const int x0 = (int)floor(q.x), y0 = (int)floor(q.y);
    const float fx = q.x - x0, fy = q.y - y0;
    const float2 at = float2(x0 + 1, y0 + 1) / float2(fw, fh);
    const float4 r = FieldTex.GatherRed(Lin, at), g = FieldTex.GatherGreen(Lin, at);
    const float4 s = FieldTex.GatherBlue(Lin, at), u = FieldTex.GatherAlpha(Lin, at);
    const float4 v00 = float4(r.w, g.w, s.w, u.w), v10 = float4(r.z, g.z, s.z, u.z);
    const float4 v01 = float4(r.x, g.x, s.x, u.x), v11 = float4(r.y, g.y, s.y, u.y);
    return lerp(lerp(v00, v10, fx), lerp(v01, v11, fx), fy);
}
float2 TrustAt(float2 q)
{
    const int fw = (int)b.x, fh = (int)b.y;
    q = clamp(q, float2(0, 0), float2(fw - 1, fh - 1));
    const int x0 = (int)floor(q.x), y0 = (int)floor(q.y);
    const float fx = q.x - x0, fy = q.y - y0;
    const float2 at = float2(x0 + 1, y0 + 1) / float2(fw, fh);
    const float4 r = TrustTex.GatherRed(Lin, at), g = TrustTex.GatherGreen(Lin, at);
    return lerp(lerp(float2(r.w, g.w), float2(r.z, g.z), fx), lerp(float2(r.x, g.x), float2(r.y, g.y), fx), fy);
}

// FieldMain (1.1.4): SMFG Net's answer into FieldTex / TrustTex, once a pair, at the field's size. a: field w, h,
// mode; b: the half field's w, h (mode 1). Mode 0: the answer as the network gives it (B0 the motion both ways, 4
// planes; B1 the trust, 2). Mode 1: SMAI 1.1's last step, done here and no longer through DirectML (0.6 ms of an RTX
// 3060's 3.7 a pair, its slices, joins and sums at full size) - RAFT's convex upsampling as smai11.py convex_up has
// it: B0 the motion at half the size (4 planes), B2 the 36 weights of each place there (before their softmax: 9 for
// each of its four new places, as mask.view(1, 9, 2, 2, h, w)); each new place a mix of the 3x3 around it, the motion
// twice as long; and B1 the trust at half the size, made twice as large by bilinear (corners not aligned).
[numthreads(8, 8, 1)]
void FieldMain(uint3 id : SV_DispatchThreadID)
{
    const int fw = (int)a.x, fh = (int)a.y;
    if ((int)id.x >= fw || (int)id.y >= fh) return;
    if (a.z < 0.5)
    {
        const int pl = fw * fh, at = id.y * fw + id.x;
        FieldOut[id.xy] = float4(B0[at], B0[pl + at], B0[2 * pl + at], B0[3 * pl + at]);
        TrustOut[id.xy] = float2(B1[at], B1[pl + at]);
        return;
    }
    const int hw = (int)b.x, hh = (int)b.y, hpl = hw * hh;
    const int x = (int)id.x >> 1, y = (int)id.y >> 1, sub = ((int)id.y & 1) * 2 + ((int)id.x & 1);
    float w[9];
    float most = -1e30;
    [unroll] for (int k = 0; k < 9; ++k) { w[k] = B2[(k * 4 + sub) * hpl + y * hw + x]; most = max(most, w[k]); }
    float sum = 0.0;
    [unroll] for (int k2 = 0; k2 < 9; ++k2) { w[k2] = exp(w[k2] - most); sum += w[k2]; }
    float4 f = 0;
    [unroll] for (int dy = 0; dy < 3; ++dy)
        [unroll] for (int dx = 0; dx < 3; ++dx)
        {
            const int at = clamp(y + dy - 1, 0, hh - 1) * hw + clamp(x + dx - 1, 0, hw - 1);
            f += w[dy * 3 + dx] * float4(B0[at], B0[hpl + at], B0[2 * hpl + at], B0[3 * hpl + at]);
        }
    FieldOut[id.xy] = f * (2.0 / sum);
    const float2 s = max((float2(id.xy) + 0.5) * 0.5 - 0.5, 0.0);
    const int x0 = (int)floor(s.x), y0 = (int)floor(s.y), x1 = min(x0 + 1, hw - 1), y1 = min(y0 + 1, hh - 1);
    const float ax = s.x - x0, ay = s.y - y0;
#define T2(xx, yy) float2(B1[(yy) * hw + (xx)], B1[hpl + (yy) * hw + (xx)])
    TrustOut[id.xy] = lerp(lerp(T2(x0, y0), T2(x1, y0), ax), lerp(T2(x0, y1), T2(x1, y1), ax), ay);
#undef T2
}
// Round 87h: a frame read by a cubic (Keys, a = -0.75: PyTorch's bicubic), not bilinear - bilinear between pixels
// softens what is drawn; on the windows kept for judging +0.19 dB at 1/2, +0.25..0.30 at the moments of x3/x4
// (sharp4b.py, r8). Its overshoot is held within the 4 nearest pixels (no rings at hard edges, nothing below 0 in
// HDR). p: a place in the frame's pixels (pixel centres at +0.5); the frame's edge goes on (grid_sample: border).
float4 KeysW(float f)
{
    const float A = -0.75;
    const float x0 = 1.0 + f, x1 = f, x2 = 1.0 - f, x3 = 2.0 - f;
    return float4(((A * x0 - 5.0 * A) * x0 + 8.0 * A) * x0 - 4.0 * A, ((A + 2.0) * x1 - (A + 3.0)) * x1 * x1 + 1.0,
                  ((A + 2.0) * x2 - (A + 3.0)) * x2 * x2 + 1.0, ((A * x3 - 5.0 * A) * x3 + 8.0 * A) * x3 - 4.0 * A);
}
float3 CubicAt(Texture2D<float4> tex, float2 p)
{
    const int2 hi = int2((int)a.x - 1, (int)a.y - 1);
    const float2 q = clamp(p - 0.5, float2(0, 0), float2(hi));
    const float2 i = floor(q), f = q - i;
    const float4 wx = KeysW(f.x), wy = KeysW(f.y);
    const int2 o = int2(i);
    float3 sum = 0, lo = 1e30, mx = -1e30;
    [unroll] for (int j = 0; j < 4; ++j)
    {
        const int y = clamp(o.y + j - 1, 0, hi.y);
        float3 row = 0;
        [unroll] for (int k = 0; k < 4; ++k)
        {
            const float3 v = tex.Load(int3(clamp(o.x + k - 1, 0, hi.x), y, 0)).rgb;
            row += wx[k] * v;
            if ((j == 1 || j == 2) && (k == 1 || k == 2)) { lo = min(lo, v); mx = max(mx, v); }
        }
        sum += wy[j] * row;
    }
    return clamp(sum, lo, mx);
}
// Round 88d (the owner: SMAI "suffers a lot" with the HUD and what stays on the screen): SMFG's marks (c.x 1; Marks:
// MarkMain's, found from the network's motion) - as SMFG's WarpMain draws them: a mark is held where it is, both frames
// by the moment, where the two frames show it alike (c.y, brightness) or its shape stays; and a pixel the motion would
// take from a mark - the read-out, not the piece of picture sought - is taken from the other frame alone.
static const float3 kLumaW = float3(0.299, 0.587, 0.114);
bool IsMark(int2 at)
{
    const int2 hi = int2((int)a.x - 1, (int)a.y - 1);
    return (Marks.Load(int3(clamp(at, int2(0, 0), hi), 0)) & 128u) != 0u;
}
float EdgeOf(Texture2D<float4> tex, int2 at)
{
    const float around = dot(tex.Load(int3(at + int2(-1, 0), 0)).rgb + tex.Load(int3(at + int2(1, 0), 0)).rgb +
                             tex.Load(int3(at + int2(0, -1), 0)).rgb + tex.Load(int3(at + int2(0, 1), 0)).rgb, kLumaW);
    return dot(tex.Load(int3(at, 0)).rgb, kLumaW) - around * 0.25;
}
bool ShapeStaysAt(int2 at)
{
    const float e0 = EdgeOf(Frame0, at), e1 = EdgeOf(Frame1, at);
    return abs(e0) > 0.1 && abs(e1) > 0.1 && abs(e0 - e1) < 0.15 * max(abs(e0), abs(e1));
}
[numthreads(8, 8, 1)]
void NetWarpMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)a.x || id.y >= (uint)a.y) return;
    const float t = b.z;
    const bool marked = c.x > 0.5;
    if (marked && IsMark(int2(id.xy)))
    {
        const float3 s0 = Frame0.Load(int3(id.xy, 0)).rgb, s1 = Frame1.Load(int3(id.xy, 0)).rgb;
        if (c.y <= 0.0 || dot(abs(s0 - s1), kLumaW) <= c.y || ShapeStaysAt(int2(id.xy)))
        {
            Into[id.xy] = float4(lerp(s0, s1, t), 1.0);
            return;
        }
    }
    // A frame's pixel -> the network's (the picture fitted in) -> the field's (corners not aligned).
    const float2 k = a.zw / a.xy;
    const float2 m = (id.xy + 0.5) * k - 0.5;
    const float2 q = (m + 0.5) / b.w - 0.5;
    const float2 up = b.w / k;                     // the field's pixels in pixels of the frame
    const float4 f = FieldAt(q) * float4(up, up);
    const float2 tr = 1.0 / (1.0 + exp(-TrustAt(q)));
    const float2 f0 = -(1.0 - t) * t * f.xy + t * t * f.zw;
    const float2 f1 = (1.0 - t) * (1.0 - t) * f.xy - t * (1.0 - t) * f.zw;
    const float2 p = id.xy + 0.5;
    float w0 = (1.0 - t) * tr.x, w1 = t * tr.y;
    if (marked)
    {
        const bool m0 = dot(f0, f0) > 0.5 && IsMark(int2(floor(p + f0))), m1 = dot(f1, f1) > 0.5 && IsMark(int2(floor(p + f1)));
        if (m0 && m1)
        {
            Into[id.xy] = float4(lerp(Frame0.Load(int3(id.xy, 0)).rgb, Frame1.Load(int3(id.xy, 0)).rgb, t), 1.0);
            return;
        }
        if (m0) w0 = 0.0;
        else if (m1) w1 = 0.0;
    }
    const float3 c0 = CubicAt(Frame0, p + f0);
    const float3 c1 = CubicAt(Frame1, p + f1);
    Into[id.xy] = float4((w0 * c0 + w1 * c1) / (w0 + w1 + 1e-6), 1.0);
}

// NetWarpAll (1.1.4): NetWarp for every frame in between of a pair in one pass - c.z of them, their moments m0..m2 (4
// each), frame k into Outs[k]. What NetWarp works out the same for each frame (the field, the trust, the place's own
// mark, the frames' pixels there) is worked out once a pixel, not once a frame; each frame's own arithmetic is
// NetWarp's, step by step - its frames come out the same. (Compiled as cs_5_1: Outs is indexed by the frame.)
float MomentOf(int k)
{
    const float4 v = k < 4 ? m0 : (k < 8 ? m1 : m2);
    const int i = k & 3;
    return i == 0 ? v.x : (i == 1 ? v.y : (i == 2 ? v.z : v.w));
}
[numthreads(8, 8, 1)]
void NetWarpAllMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)a.x || id.y >= (uint)a.y) return;
    const int count = (int)c.z;
    const bool marked = c.x > 0.5;
    bool held = false;
    float3 s0 = 0, s1 = 0;
    if (marked && IsMark(int2(id.xy)))
    {
        s0 = Frame0.Load(int3(id.xy, 0)).rgb; s1 = Frame1.Load(int3(id.xy, 0)).rgb;
        held = c.y <= 0.0 || dot(abs(s0 - s1), kLumaW) <= c.y || ShapeStaysAt(int2(id.xy));
    }
    const float2 k = a.zw / a.xy;
    const float2 m = (id.xy + 0.5) * k - 0.5;
    const float2 q = (m + 0.5) / b.w - 0.5;
    const float2 up = b.w / k;
    const float4 f = FieldAt(q) * float4(up, up);
    const float2 tr = 1.0 / (1.0 + exp(-TrustAt(q)));
    const float2 p = id.xy + 0.5;
    for (int n = 0; n < count; ++n)
    {
        const float t = MomentOf(n);
        if (held) { Outs[n][id.xy] = float4(lerp(s0, s1, t), 1.0); continue; }
        const float2 f0 = -(1.0 - t) * t * f.xy + t * t * f.zw;
        const float2 f1 = (1.0 - t) * (1.0 - t) * f.xy - t * (1.0 - t) * f.zw;
        float w0 = (1.0 - t) * tr.x, w1 = t * tr.y;
        if (marked)
        {
            const bool k0 = dot(f0, f0) > 0.5 && IsMark(int2(floor(p + f0))), k1 = dot(f1, f1) > 0.5 && IsMark(int2(floor(p + f1)));
            if (k0 && k1)
            {
                Outs[n][id.xy] = float4(lerp(Frame0.Load(int3(id.xy, 0)).rgb, Frame1.Load(int3(id.xy, 0)).rgb, t), 1.0);
                continue;
            }
            if (k0) w0 = 0.0;
            else if (k1) w1 = 0.0;
        }
        const float3 c0 = CubicAt(Frame0, p + f0);
        const float3 c1 = CubicAt(Frame1, p + f1);
        Outs[n][id.xy] = float4((w0 * c0 + w1 * c1) / (w0 + w1 + 1e-6), 1.0);
    }
}

// NetWords (round 88, the owner: "let the AI only help - not make all of the frames"): SMFG Net's motion handed to
// SMFG 1.1 as one more word for each of its blocks; SMFG takes it only where it explains the two real frames better
// than its own search (msm_fg.h, FillMain) - its read-outs, still pixels and drawing stay its own. a, b: as NetWarp's;
// c: the search's size (texels), its blocks (w, h). Into, a texel a block: xy the way forward (frame 0 -> 1, from the
// block in frame 0), zw the way back (1 -> 0, from the block in frame 1), in texels of the search's size.
[numthreads(8, 8, 1)]
void NetWordsMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= (uint)c.z || id.y >= (uint)c.w) return;
    const float2 texel = a.xy / c.xy;                   // a texel of the search in pixels of the frame
    const float2 at = (id.xy * 2.0 + 1.0) * texel;      // the block's middle (where its four texels meet), from the frame's edge
    const float2 k = a.zw / a.xy;
    const float2 q = at * k / b.w - 0.5;
    const float2 up = b.w / k;
    Into[id.xy] = FieldAt(q) * float4(up, up) / float4(texel, texel);
}
)";

    // A buffer on the card; for the network, also its view of it (half floats).
    struct Buffer
    {
        winrt::com_ptr<ID3D12Resource> res;
        DXGI_FORMAT format = DXGI_FORMAT_R16_FLOAT;
        UINT count = 0;                     // numbers in it
        void *alloc = nullptr;              // DirectML's view of it
        OrtValue *value = nullptr;
    };

    static struct State
    {
        // (Round 87j: set up on a thread of its own - read by the engine's while it is - so these are atomic.)
        std::atomic<bool> tried{false}, failed{false};
        std::string why;
        HMODULE ort = nullptr, dml = nullptr;
        const OrtApi *api = nullptr;
        const OrtDmlApi *dml_api = nullptr;
        OrtEnv *env = nullptr;
        OrtSession *head = nullptr, *stage[kStages] = {};
        OrtMemoryInfo *gpu_mem = nullptr;
        OrtRunOptions *run = nullptr;
        IUnknown *dml_device = nullptr;
        winrt::com_ptr<ID3D12RootSignature> root;
        winrt::com_ptr<ID3D12PipelineState> prep, gather, up, warp, net_warp, net_words, field, net_warp_all;
        winrt::com_ptr<ID3D12DescriptorHeap> heap;
        UINT table = 0;
        // Which network (round 87): SMFG Net (msm_ai 1) or RIFE (2); each made ready the first time it is asked for.
        bool net = true;
        std::atomic<bool> rife_ready{false}, net_ready{false};
        bool net_warm = false, net_set = false;     // (net_ready: set up AND its first run done - only then used)
        std::atomic<bool> preparing{false};     // round 87j: being set up on its own thread (SMFG 1.1 makes the frames meanwhile)
        std::atomic<bool> in_place{false};      // round 87j: set up where asked, waited for (Super Video: every frame counts)
        UINT mw = kNetW, mh = kNetH;        // the size of the one in use
        // RIFE's buffers (half floats): the two real frames and their features; each stage's input and output.
        Buffer img[2], feat[2], x[kStages], tmp[kStages];
        // The engine's own (floats): the flow and mask of each frame in between, the features between stages.
        Buffer flow[kRifeMost], mask[kRifeMost], between;
        // SMFG Net's (half floats): the two real frames at its size; its answer - the motion both ways, the trust.
        OrtSession *net_session = nullptr;
        Buffer net_img[2], net_field, net_trust;
        UINT field_w = 0, field_h = 0;      // its answer's size (from the file)
        // 1.1.4: a network that leaves its last step to the engine (SMAI 1.1 and its lite: RAFT's convex upsampling,
        // FieldMain mode 1) answers the motion and the trust at half the size and the weights of the step; field_w x
        // field_h is then twice that. Every answer goes into the two textures NetWarp and NetWords read (FieldMain).
        bool convex = false;
        Buffer net_half, net_half_trust, net_convex;
        UINT half_w = 0, half_h = 0;
        winrt::com_ptr<ID3D12Resource> field_tex, trust_tex;
        const char *net_name = "SMAI";      // which network is in use, for the log
        // 1.1.5, SMAI 1.2 (msm_ai12.h): its answer (half floats) - the motion both ways from the middle of the pair, and what makes it finer.
        bool twelve = false;
        Buffer net_move, net_fine;
        // 1.1.4, SMFG Flow Net (msm_ai 3): its field and trust (640x360, as SMAI 1.1's), its passes (msm_flow.h).
        winrt::com_ptr<ID3D12Resource> flow_field, flow_trust;
        bool flow_set = false, libs_tried = false, libs_ok = false;
        std::atomic<bool> flow_ready{false};
        bool last_flow = false;             // the pair before was the Flow Net's (its frame before's features are its own)
        // This file's own lists.
        winrt::com_ptr<ID3D12CommandAllocator> allocs[kLists];
        winrt::com_ptr<ID3D12GraphicsCommandList> lists[kLists];
        winrt::com_ptr<ID3D12Fence> fence;
        UINT64 marks[kLists] = {}, fenced = 0;
        UINT list_at = 0;
        HANDLE event = nullptr;
        ID3D12Resource *last_after = nullptr;   // the real frame the last pair ended on (its input in last_slot)
        UINT last_slot = 0;
        UINT full_w = 0, full_h = 0, sw = 0, sh = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        // For the log.
        double cpu_ms = 0.0; unsigned pairs = 0; ULONGLONG told = 0;
    } g;

    // 1.1.5, SMAI 1.2 (msm_ai12.h): the sizes it is asked and answers at, its passes made once.
    static constexpr UINT kTwelveW = 640, kTwelveH = 384, kCoarseW = 160, kCoarseH = 96, kFine = 120;
    static bool TwelveMake();
    static bool StraightMake(const std::wstring &path);

    static bool Fail(const char *what, OrtStatus *status = nullptr)
    {
        g.failed = true;
        g.why = what;
        if (status && g.api) { g.why += ": "; g.why += g.api->GetErrorMessage(status); g.api->ReleaseStatus(status); }
        Trace("[ai] SMAI is not available (%s) - SMFG makes the frames", g.why.c_str());
        return false;
    }
#define AI_TRY(call, what) do { if (OrtStatus *st_ = (call)) return Fail(what, st_); } while (0)

    static std::wstring Folder()
    {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring dir(self);
        dir.resize(dir.find_last_of(L'\\') + 1);
        return dir + L"ai\\";
    }

    // A buffer of `count` numbers; `shape` given: the network's half floats, with its view of them.
    static bool Make(Buffer &b, UINT count, const int64_t *shape = nullptr, size_t dims = 0)
    {
        b.count = count;
        b.format = shape ? DXGI_FORMAT_R16_FLOAT : DXGI_FORMAT_R32_FLOAT;
        const UINT64 bytes = UINT64(count) * (shape ? 2 : 4);
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = (bytes + 255) & ~255ull;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(lfCore.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                                          IID_PPV_ARGS(b.res.put()))))
            return Fail("a buffer on the card");
        if (!shape) return true;
        AI_TRY(g.dml_api->CreateGPUAllocationFromD3DResource(b.res.get(), &b.alloc), "the network's view of a buffer");
        AI_TRY(g.api->CreateTensorWithDataAsOrtValue(g.gpu_mem, b.alloc, bytes, shape, dims, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, &b.value),
               "a tensor on the card");
        return true;
    }

    static bool Session(const std::wstring &file, OrtSession **into)
    {
        OrtSessionOptions *options = nullptr;
        AI_TRY(g.api->CreateSessionOptions(&options), "its options");
        g.api->DisableMemPattern(options);
        g.api->SetSessionExecutionMode(options, ORT_SEQUENTIAL);
        g.api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL);
        if (OrtStatus *st = g.dml_api->SessionOptionsAppendExecutionProvider_DML1(options, reinterpret_cast<IDMLDevice *>(g.dml_device), lfCore.direct_queue))
        { g.api->ReleaseSessionOptions(options); return Fail("DirectML on the engine's queue", st); }
        if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) { g.api->ReleaseSessionOptions(options); return Fail("a file of the network is missing in ai\\"); }
        OrtStatus *made = g.api->CreateSession(g.env, file.c_str(), options, into);
        g.api->ReleaseSessionOptions(options);
        if (made) return Fail("the network on this card", made);
        return true;
    }

    // RIFE on this card, the first time it is asked for: its six parts and its buffers.
    static bool StartRife()
    {
        if (g.rife_ready) return true;
        const std::wstring dir = Folder();
        const double t0 = LatencyNow();
        if (!Session(dir + L"smfg-ai-head.onnx", &g.head)) return false;
        for (UINT i = 0; i < kStages; ++i)
            if (!Session(dir + L"smfg-ai-block" + std::to_wstring(i) + L".onnx", &g.stage[i])) return false;
        const UINT plane = kModelW * kModelH;
        const int64_t image[4] = {1, 3, kModelH, kModelW}, features[4] = {1, 4, kModelH, kModelW};
        for (int i = 0; i < 2; ++i)
            if (!Make(g.img[i], 3 * plane, image, 4) || !Make(g.feat[i], 4 * plane, features, 4)) return false;
        for (UINT i = 0; i < kStages; ++i)
        {
            const int64_t w = kModelW / kScale[i], h = kModelH / kScale[i];
            const int64_t in[4] = {1, i == 0 ? 15 : 28, h, w}, out[4] = {1, 13, h, w};
            if (!Make(g.x[i], UINT(in[1] * h * w), in, 4) || !Make(g.tmp[i], UINT(13 * h * w), out, 4)) return false;
        }
        for (UINT k = 0; k < kRifeMost; ++k) if (!Make(g.flow[k], 4 * plane) || !Make(g.mask[k], plane)) return false;
        if (!Make(g.between, 8 * plane)) return false;
        g.rife_ready = true;
        Trace("[ai] SMFG AI: RIFE 4.25 lite (MIT) - its convolutions through DirectML, the rest the engine's own passes; at %ux%u "
              "(%.1f s to set up)", kModelW, kModelH, LatencyNow() - t0);
        return true;
    }

    // Round 87j: does the card have matrix units (NVIDIA RTX tensor cores, Intel Arc XMX, Radeon RX 7000 / 9000 AI
    // accelerators)? DirectML runs the network on any DirectX 12 card; these run its convolutions far faster.
    static bool Matrix(const DXGI_ADAPTER_DESC1 &card)
    {
        const wchar_t *name = card.Description;
        if (card.VendorId == 0x10DE) return wcsstr(name, L"RTX") || wcsstr(name, L"TITAN V");
        if (card.VendorId == 0x8086) return wcsstr(name, L"Arc") != nullptr;
        if (card.VendorId == 0x1002)
            for (const wchar_t *at = wcsstr(name, L"RX "); at; at = wcsstr(at + 3, L"RX "))
                if ((at[3] == L'7' || at[3] == L'9') && iswdigit(at[4]) && iswdigit(at[5]) && iswdigit(at[6])) return true;
        return false;
    }

    // Which SMFG Net (round 87j, the owner: "on the cards with tensor cores give them something that makes it better"):
    // a card with matrix units runs the full network (smfg-net.onnx); any other the light one (smfg-net-lite.onnx,
    // fewer numbers, less work) when it is there, else the full one. SM_AI_MODEL=full / lite: one or the other, for tests.
    // 1.1.4: smfg-net.onnx is SMAI 1.1 (ai learning\smai-1.1, field at 640x360); smfg-net-lite.onnx is SMAI 1.0 (r10) -
    // measured on the same 282 judge runs, SMAI 1.1's own light network was below 1.0 (30.50 vs 31.04 dB) and slower.
    // 1.1.5: SMAI 1.2 (smai12.onnx) and its lite (smai12-lite.onnx): ai_model 4 and 5 - and Auto's.
    // 1.1.4, later (the owner: "a choice between SMAI 1.1, 1.1 lite and the old 1.0 - Auto stays as it is"): the app's
    // ai_model - 0 Auto (the above), 1 SMAI 1.1, 2 SMAI 1.1 lite (smfg-net-11lite.onnx), 3 SMAI 1.0. One picked and not
    // installed: Auto's. (SMAI 1.1 and its lite now leave their last step to the engine - FieldMain - and are 0.6 ms a
    // pair faster on an RTX 3060 for it: 1.1 3.0 ms, 1.1 lite 2.3, 1.0 2.7, the networks alone.)
    static std::wstring Model()
    {
        DXGI_ADAPTER_DESC1 card = {};
        if (lfCard.adapter) lfCard.adapter->GetDesc1(&card);
        const std::wstring dir = Folder(), full = dir + L"smfg-net.onnx", lite = dir + L"smfg-net-lite.onnx", lite11 = dir + L"smfg-net-11lite.onnx",
                           full12 = dir + L"smai12.onnx", lite12 = dir + L"smai12-lite.onnx";
        auto there = [](const std::wstring &f) { return GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; };
        char force[8] = {};
        GetEnvironmentVariableA("SM_AI_MODEL", force, sizeof(force));
        const int picked = !strcmp(force, "full") ? 1 : !strcmp(force, "lite") ? 3 : !strcmp(force, "11lite") ? 2 : !strcmp(force, "12") ? 4 : !strcmp(force, "12lite") ? 5 : smOpt.ai_model.load();
        if (picked == 4 && there(full12)) { g.net_name = "SMAI 1.2"; Trace("[ai] SMFG Net: SMAI 1.2 (picked in the app)"); return full12; }
        if (picked == 5 && there(lite12)) { g.net_name = "SMAI 1.2 lite"; Trace("[ai] SMFG Net: SMAI 1.2 lite (picked in the app)"); return lite12; }
        if (picked == 1 && there(full)) { g.net_name = "SMAI 1.1"; Trace("[ai] SMFG Net: SMAI 1.1 (picked in the app)"); return full; }
        if (picked == 2 && there(lite11)) { g.net_name = "SMAI 1.1 lite"; Trace("[ai] SMFG Net: SMAI 1.1 lite (picked in the app)"); return lite11; }
        if (picked == 3 && there(lite)) { g.net_name = "SMAI 1.0"; Trace("[ai] SMFG Net: SMAI 1.0 (picked in the app)"); return lite; }
        if (picked != 0) Trace("[ai] SMFG Net: the network picked in the app (%d) is not installed - Auto's", picked);
        const bool matrix = Matrix(card);
        // 1.1.5: Auto is SMAI 1.2 - better than 1.1 on every one of the thirteen recordings kept for judging, and less of the card (RTX 3060, 1440p, x4:
        // 3.6 ms a pair for 4.1); on a card without matrix units its lite (Intel UHD 730: 35 ms for 1.0's 46). Not installed: as before.
        if (const std::wstring &twelve = matrix ? full12 : lite12; there(twelve))
        {
            g.net_name = matrix ? "SMAI 1.2" : "SMAI 1.2 lite";
            Trace("[ai] SMFG Net (Auto): %s", matrix ? "SMAI 1.2 (the card's matrix units)" : "SMAI 1.2 lite (no matrix units on this card)");
            return twelve;
        }
        const bool have_lite = there(lite);
        g.net_name = matrix || !have_lite ? "SMAI 1.1" : "SMAI 1.0";
        Trace("[ai] SMFG Net (Auto): %s", matrix ? "SMAI 1.1 (the card's matrix units)"
                                         : have_lite ? "SMAI 1.0 (no matrix units on this card)"
                                                     : "the full network (no matrix units on this card, and the light one is not installed)");
        return matrix || !have_lite ? full : lite;
    }

    // SMFG Net on this card, the first time it is asked for: one file, its buffers.
    static bool StartNet()
    {
        if (g.net_set) return true;
        const double t0 = LatencyNow();
        const std::wstring path = Model();
        // 1.1.5: SMAI 1.2's own buffers, and its network run by the engine itself where the card lets it (msm_ai12n.h).
        auto twelve = [&]() -> bool {
            const int64_t image[4] = {1, 3, kTwelveH, kTwelveW}, move[4] = {1, 4, kCoarseH, kCoarseW}, fine[4] = {1, kFine, kCoarseH, kCoarseW};
            for (int i = 0; i < 2; ++i) if (!g.net_img[i].res && !Make(g.net_img[i], 3 * kTwelveW * kTwelveH, image, 4)) return false;
            if ((!g.net_move.res && !Make(g.net_move, 4 * kCoarseW * kCoarseH, move, 4)) || (!g.net_fine.res && !Make(g.net_fine, kFine * kCoarseW * kCoarseH, fine, 4)) || !TwelveMake()) return false;
            g.twelve = true;
            g.field_w = kTwelveW; g.field_h = kTwelveH;
            return true;
        };
        auto set = [&]() -> bool {
            g.net_set = true;
            Trace("[ai] %s: whole through DirectML, once a pair, at %ux%u; its answer is the middle of the pair's, made %ux%u and drawn from by the engine "
                  "(%.1f s to set up)", g.net_name, kTwelveW, kTwelveH, kTwelveW, kTwelveH, LatencyNow() - t0);
            return true;
        };
        if (path.find(L"smai12", path.find_last_of(L'\\') + 1) != std::wstring::npos)       // (the file's name: its folder may be called so too)
        {
            if (!twelve()) return false;
            if (StraightMake(path)) return set();
        }
        if (!Session(path, &g.net_session)) return false;
        // Its answers as the file names them: flow and trust (its field: a quarter of its own size, or half, or whole), or
        // flow_half, trust_half and convex (1.1.4: SMAI 1.1's last step left to the engine - FieldMain mode 1).
        auto dims_of = [](size_t index, int64_t (&dims)[4], std::string &name) -> bool {
            OrtTypeInfo *type = nullptr;
            AI_TRY(g.api->SessionGetOutputTypeInfo(g.net_session, index, &type), "SMFG Net's answer");
            const OrtTensorTypeAndShapeInfo *tensor = nullptr;
            size_t count = 0;
            OrtStatus *st = g.api->CastTypeInfoToTensorInfo(type, &tensor);
            if (!st) st = g.api->GetDimensionsCount(tensor, &count);
            if (!st && count == 4) st = g.api->GetDimensions(tensor, dims, 4);
            g.api->ReleaseTypeInfo(type);
            if (st) return Fail("SMFG Net's answer", st);
            if (count != 4) return Fail("smfg-net.onnx is not one this engine reads");
            OrtAllocator *alloc = nullptr;
            char *text = nullptr;
            AI_TRY(g.api->GetAllocatorWithDefaultOptions(&alloc), "its allocator");
            AI_TRY(g.api->SessionGetOutputName(g.net_session, index, alloc, &text), "SMFG Net's answer's name");
            name = text;
            alloc->Free(alloc, text);
            return true;
        };
        size_t outputs = 0;
        AI_TRY(g.api->SessionGetOutputCount(g.net_session, &outputs), "SMFG Net's answers");
        int64_t dims[4] = {};
        std::string name;
        if (!dims_of(0, dims, name)) return false;
        // 1.1.5: SMAI 1.2 (msm_ai12.h) answers "move" and "fine".
        if (name == "move")
        {
            int64_t fd[4] = {};
            std::string fn;
            if (outputs != 2 || !dims_of(1, fd, fn)) return false;
            if (fn != "fine" || dims[1] != 4 || dims[2] != kCoarseH || dims[3] != kCoarseW || fd[1] != kFine || fd[2] != kCoarseH || fd[3] != kCoarseW)
                return Fail("smai12.onnx is not one this engine reads");
            return twelve() && set();
        }
        g.convex = outputs == 3;
        if (g.convex)
        {
            int64_t td[4] = {}, cd[4] = {};
            std::string tn, cn;
            if (!dims_of(1, td, tn) || !dims_of(2, cd, cn)) return false;
            if (name != "flow_half" || tn != "trust_half" || cn != "convex" || dims[1] != 4 || td[1] != 2 || cd[1] != 36 ||
                dims[3] * 2 != kNetW || dims[2] * 2 != kNetH || td[2] != dims[2] || td[3] != dims[3] || cd[2] != dims[2] || cd[3] != dims[3])
                return Fail("smfg-net.onnx is not one this engine reads");
            g.half_w = UINT(dims[3]); g.half_h = UINT(dims[2]);
            g.field_w = kNetW; g.field_h = kNetH;
        }
        else
        {
            if (outputs != 2 || dims[1] != 4 || dims[2] < 8 || dims[3] < 8 || kNetW % dims[3] || kNetH % dims[2] || kNetW / dims[3] != kNetH / dims[2])
                return Fail("smfg-net.onnx is not one this engine reads");
            g.field_w = UINT(dims[3]); g.field_h = UINT(dims[2]);
        }
        const int64_t image[4] = {1, 3, kNetH, kNetW};
        for (int i = 0; i < 2; ++i) if (!Make(g.net_img[i], 3 * kNetW * kNetH, image, 4)) return false;
        if (g.convex)
        {
            const int64_t half[4] = {1, 4, g.half_h, g.half_w}, trust[4] = {1, 2, g.half_h, g.half_w}, weights[4] = {1, 36, g.half_h, g.half_w};
            if (!Make(g.net_half, 4 * g.half_w * g.half_h, half, 4) || !Make(g.net_half_trust, 2 * g.half_w * g.half_h, trust, 4) ||
                !Make(g.net_convex, 36 * g.half_w * g.half_h, weights, 4))
                return false;
        }
        else
        {
            const int64_t field[4] = {1, 4, g.field_h, g.field_w}, trust[4] = {1, 2, g.field_h, g.field_w};
            if (!Make(g.net_field, 4 * g.field_w * g.field_h, field, 4) || !Make(g.net_trust, 2 * g.field_w * g.field_h, trust, 4)) return false;
        }
        // (The field and its trust as textures, read four places at a time - FieldMain writes them once a pair.)
        for (int i = 0; i < 2; ++i)
        {
            D3D12_HEAP_PROPERTIES heap = {};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc = {};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = g.field_w; desc.Height = g.field_h;
            desc.DepthOrArraySize = desc.MipLevels = 1;
            desc.Format = i ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.SampleDesc.Count = 1;
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (FAILED(lfCore.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                              nullptr, IID_PPV_ARGS((i ? g.trust_tex : g.field_tex).put()))))
                return Fail("a picture on the card");
        }
        g.net_set = true;
        Trace("[ai] %s: SMFG Net (the engine's own) - whole through DirectML, once a pair, at %ux%u, its answer at %ux%u%s; each frame "
              "in between drawn from it by the engine (SM_AI_HELP=1, for tests: it only helps SMFG) (%.1f s to set up)",
              g.net_name, kNetW, kNetH, g.field_w, g.field_h, g.convex ? " (its last step, the convex upsampling, the engine's)" : "",
              LatencyNow() - t0);
        return true;
    }

    // 1.1.4: SMFG Flow Net asked for (msm_ai 3) - SMAI's drawing, the engine's own passes for the motion.
    static bool FlowAsked() { return smOpt.msm_ai.load() == 3; }

    // SMFG Flow Net on this card, the first time it is asked for: its field and trust, its passes and weights.
    static bool StartFlow()
    {
        if (g.flow_set) return true;
        for (int i = 0; i < 2; ++i)
        {
            D3D12_HEAP_PROPERTIES heap = {};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc = {};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = kNetW; desc.Height = kNetH;
            desc.DepthOrArraySize = desc.MipLevels = 1;
            desc.Format = i ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.SampleDesc.Count = 1;
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (FAILED(lfCore.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                              nullptr, IID_PPV_ARGS((i ? g.flow_trust : g.flow_field).put()))))
                return Fail("a picture on the card");
        }
        static_assert(msmflow::Net::kNetW == kNetW && msmflow::Net::kNetH == kNetH, "SMFG Flow Net answers at SMAI's size");
        if (!msmflow::Start(g.flow_field.get(), g.flow_trust.get(), Folder()))
            return Fail("SMFG Flow Net could not be set up (ai\\smfg-flow.bin, or its passes on this card)");
        g.flow_set = true;
        return true;
    }

    // Once: the libraries and DirectML on this card (SMAI's networks through ONNX Runtime, RIFE) - not for the Flow Net.
    static bool Libraries()
    {
        if (g.libs_tried) return g.libs_ok;
        g.libs_tried = true;
        const std::wstring dir = Folder();
        // (DirectML first, by its full path: the one beside the runtime, not an older one of Windows'.)
        g.dml = LoadLibraryExW((dir + L"DirectML.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        g.ort = g.dml ? LoadLibraryExW((dir + L"onnxruntime.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) : nullptr;
        if (!g.dml || !g.ort) return Fail("ai\\DirectML.dll or ai\\onnxruntime.dll is missing");
        auto base = reinterpret_cast<const OrtApiBase *(ORT_API_CALL *)()>(GetProcAddress(g.ort, "OrtGetApiBase"));
        auto make_device = reinterpret_cast<HRESULT(WINAPI *)(ID3D12Device *, UINT, REFIID, void **)>(GetProcAddress(g.dml, "DMLCreateDevice"));
        if (!base || !make_device) return Fail("the libraries are not the ones expected");
        g.api = base()->GetApi(ORT_API_VERSION);
        if (!g.api) return Fail("ONNX Runtime too old");
        AI_TRY(g.api->GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void **>(&g.dml_api)), "DirectML in ONNX Runtime");
        // {6dbd6437-96fd-423f-a98c-ae5e7c2a573f}: IDMLDevice
        static const GUID kDmlDevice = {0x6dbd6437, 0x96fd, 0x423f, {0xa9, 0x8c, 0xae, 0x5e, 0x7c, 0x2a, 0x57, 0x3f}};
        if (FAILED(make_device(lfCore.device, 0, kDmlDevice, reinterpret_cast<void **>(&g.dml_device))) || !g.dml_device)
            return Fail("DirectML on this card");
        AI_TRY(g.api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "smfg-ai", &g.env), "its environment");
        AI_TRY(g.api->CreateMemoryInfo("DML", OrtDeviceAllocator, 0, OrtMemTypeDefault, &g.gpu_mem), "its memory");
        AI_TRY(g.api->CreateRunOptions(&g.run), "its run options");
        g.api->AddRunConfigEntry(g.run, "disable_synchronize_execution_providers", "1");
        DXGI_ADAPTER_DESC1 card = {};
        if (lfCard.adapter) lfCard.adapter->GetDesc1(&card);
        Trace("[ai] SMAI on %ls: DirectML in half floats, on the card's matrix units (tensor cores, AI accelerators, XMX) where it has them",
              card.Description);
        g.libs_ok = true;
        return true;
    }

    // Everything once: the passes - then the network asked for (the libraries first, but for the Flow Net). False: SMFG
    // 1.1 goes on.
    static bool Start(bool net, bool flow)
    {
        if (g.tried) return !g.failed && (flow ? StartFlow() : Libraries() && (net ? StartNet() : StartRife()));
        g.tried = true;
        if (!flow && !Libraries()) return false;
        // The passes.
        D3D12_DESCRIPTOR_RANGE ranges[3] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 13, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 7, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kMost, 7}};
        ranges[1].OffsetInDescriptorsFromTableStart = 13;
        ranges[2].OffsetInDescriptorsFromTableStart = 20;
        D3D12_ROOT_PARAMETER params[2] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = kConstants;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {3, ranges};
        D3D12_STATIC_SAMPLER_DESC sampler = {};
        sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxAnisotropy = 1; sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS; sampler.MaxLOD = D3D12_FLOAT32_MAX;
        D3D12_ROOT_SIGNATURE_DESC desc = {2, params, 1, &sampler};
        winrt::com_ptr<ID3DBlob> signature, errors;
        if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, signature.put(), errors.put())) ||
            FAILED(lfCore.device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(g.root.put()))))
            return Fail("its root signature");
        for (auto pass : { std::make_pair("PrepMain", &g.prep), std::make_pair("GatherMain", &g.gather), std::make_pair("UpMain", &g.up),
                           std::make_pair("WarpMain", &g.warp), std::make_pair("NetWarpMain", &g.net_warp),
                           std::make_pair("NetWordsMain", &g.net_words), std::make_pair("FieldMain", &g.field),
                           std::make_pair("NetWarpAllMain", &g.net_warp_all) })
        {
            winrt::com_ptr<ID3DBlob> code;
            errors = nullptr;
            const bool indexed = pass.second == &g.net_warp_all;     // (Outs[] indexed by the frame: shader model 5.1)
            if (FAILED(CachedCompile(kHlsl, sizeof(kHlsl) - 1, "smfg-ai.hlsl", nullptr, nullptr, pass.first, indexed ? "cs_5_1" : "cs_5_0",
                                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put())))
                return Fail(errors ? static_cast<const char *>(errors->GetBufferPointer()) : "a pass did not compile");
            D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
            pso.pRootSignature = g.root.get();
            pso.CS = {code->GetBufferPointer(), code->GetBufferSize()};
            if (FAILED(lfCore.device->CreateComputePipelineState(&pso, IID_PPV_ARGS(pass.second->put())))) return Fail("a pass's pipeline");
        }
        D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTables * kSlots, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        if (FAILED(lfCore.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(g.heap.put())))) return Fail("its descriptor heap");
        for (UINT i = 0; i < kLists; ++i)
            if (FAILED(lfCore.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(g.allocs[i].put()))) ||
                FAILED(lfCore.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocs[i].get(), nullptr, IID_PPV_ARGS(g.lists[i].put()))) ||
                FAILED(g.lists[i]->Close()))
                return Fail("its command lists");
        if (FAILED(lfCore.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(g.fence.put())))) return Fail("its fence");
        g.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return flow ? StartFlow() : net ? StartNet() : StartRife();
    }

    // A pass: what it reads and writes, its numbers.
    struct Pass
    {
        ID3D12Resource *frame[2] = {};
        const Buffer *read[8] = {}, *write[4] = {};
        ID3D12Resource *into = nullptr;
        ID3D12Resource *marks = nullptr;    // round 88d: SMFG's marks (R8_UINT), t10
        ID3D12Resource *field_tex = nullptr, *trust_tex = nullptr;      // 1.1.4: read (t11, t12)
        ID3D12Resource *field_out = nullptr, *trust_out = nullptr;      // 1.1.4: written (u5, u6)
        ID3D12Resource *outs[kMost] = {};                               // 1.1.4: NetWarpAll's frames (u7..)
        float k[kConstants] = {};
        UINT w = 0, h = 0;
    };
    static void Record(ID3D12GraphicsCommandList *list, ID3D12PipelineState *state, const Pass &p)
    {
        const UINT each = lfCore.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const UINT first = (g.table++ % kTables) * kSlots;
        D3D12_CPU_DESCRIPTOR_HANDLE at = g.heap->GetCPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = g.heap->GetGPUDescriptorHandleForHeapStart();
        at.ptr += static_cast<SIZE_T>(first) * each;
        gpu.ptr += static_cast<UINT64>(first) * each;
        D3D12_SHADER_RESOURCE_VIEW_DESC tex = {};
        tex.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        tex.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        tex.Texture2D.MipLevels = 1;
        tex.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        for (int i = 0; i < 2; ++i, at.ptr += each) lfCore.device->CreateShaderResourceView(p.frame[i], p.frame[i] ? nullptr : &tex, at);
        for (int i = 0; i < 8; ++i, at.ptr += each)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC buf = {};
            buf.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            buf.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            buf.Format = p.read[i] ? p.read[i]->format : DXGI_FORMAT_R32_FLOAT;
            buf.Buffer.NumElements = p.read[i] ? p.read[i]->count : 1;
            lfCore.device->CreateShaderResourceView(p.read[i] ? p.read[i]->res.get() : nullptr, &buf, at);
        }
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC mk = {};
            mk.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            mk.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            mk.Texture2D.MipLevels = 1;
            mk.Format = DXGI_FORMAT_R8_UINT;
            lfCore.device->CreateShaderResourceView(p.marks, p.marks ? nullptr : &mk, at);
            at.ptr += each;
        }
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC ft = {};
            ft.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            ft.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            ft.Texture2D.MipLevels = 1;
            ft.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            lfCore.device->CreateShaderResourceView(p.field_tex, p.field_tex ? nullptr : &ft, at);
            at.ptr += each;
            ft.Format = DXGI_FORMAT_R16G16_FLOAT;
            lfCore.device->CreateShaderResourceView(p.trust_tex, p.trust_tex ? nullptr : &ft, at);
            at.ptr += each;
        }
        for (int i = 0; i < 4; ++i, at.ptr += each)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC buf = {};
            buf.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            buf.Format = p.write[i] ? p.write[i]->format : DXGI_FORMAT_R32_FLOAT;
            buf.Buffer.NumElements = p.write[i] ? p.write[i]->count : 1;
            lfCore.device->CreateUnorderedAccessView(p.write[i] ? p.write[i]->res.get() : nullptr, nullptr, &buf, at);
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC utex = {};
        utex.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        utex.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        lfCore.device->CreateUnorderedAccessView(p.into, nullptr, p.into ? nullptr : &utex, at);
        at.ptr += each;
        utex.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        lfCore.device->CreateUnorderedAccessView(p.field_out, nullptr, p.field_out ? nullptr : &utex, at);
        at.ptr += each;
        utex.Format = DXGI_FORMAT_R16G16_FLOAT;
        lfCore.device->CreateUnorderedAccessView(p.trust_out, nullptr, p.trust_out ? nullptr : &utex, at);
        utex.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        for (UINT i = 0; i < kMost; ++i)
        {
            at.ptr += each;
            lfCore.device->CreateUnorderedAccessView(p.outs[i], nullptr, p.outs[i] ? nullptr : &utex, at);
        }
        ID3D12DescriptorHeap *heaps[] = { g.heap.get() };
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(g.root.get());
        list->SetPipelineState(state);
        list->SetComputeRoot32BitConstants(0, kConstants, p.k, 0);
        list->SetComputeRootDescriptorTable(1, gpu);
        list->Dispatch((p.w + 7) / 8, (p.h + 7) / 8, 1);
    }

    // Buffers read as shader resources between being written as unordered access (the state the network wants
    // them in): to be read, and back.
    static void Readable(ID3D12GraphicsCommandList *list, std::initializer_list<const Buffer *> buffers, bool to)
    {
        D3D12_RESOURCE_BARRIER b[16];
        UINT n = 0;
        for (const Buffer *r : buffers)
            b[n++] = to ? Barrier(r->res.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                        : Barrier(r->res.get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(n, b);
    }

#include "msm_ai12.h"
#include "msm_ai12n.h"

    // This file's next list, open; and sent.
    static ID3D12GraphicsCommandList *Open()
    {
        const UINT i = g.list_at++ % kLists;
        if (g.fence->GetCompletedValue() < g.marks[i])
        {
            g.fence->SetEventOnCompletion(g.marks[i], g.event);
            WaitForSingleObject(g.event, 2000);
        }
        g.allocs[i]->Reset();
        g.lists[i]->Reset(g.allocs[i].get(), nullptr);
        return g.lists[i].get();
    }
    static bool Send(ID3D12GraphicsCommandList *list)
    {
        if (FAILED(list->Close())) return false;
        ID3D12CommandList *lists[] = { list };
        lfCore.direct_queue->ExecuteCommandLists(1, lists);
        g.marks[(g.list_at - 1) % kLists] = ++g.fenced;
        return SUCCEEDED(lfCore.direct_queue->Signal(g.fence.get(), g.fenced));
    }

    static bool Run(OrtSession *session, const char *in, const Buffer &input, const char *out, const Buffer &output)
    {
        OrtIoBinding *binding = nullptr;
        AI_TRY(g.api->CreateIoBinding(session, &binding), "binding");
        OrtStatus *st = g.api->BindInput(binding, in, input.value);
        if (!st) st = g.api->BindOutput(binding, out, output.value);
        if (!st) st = g.api->RunWithBinding(session, g.run, binding);
        g.api->ReleaseIoBinding(binding);
        if (st) return Fail("the network's run", st);
        return true;
    }

    // The real frame into the network's input `slot` (frames readable as shader resources).
    static void Prep(ID3D12GraphicsCommandList *list, ID3D12Resource *frame, UINT slot)
    {
        Pass p;
        p.frame[0] = frame;
        p.write[0] = g.net ? &g.net_img[slot] : &g.img[slot];
        const float taps = std::ceil(std::max(float(g.full_w) / g.sw, float(g.full_h) / g.sh) - 0.01f);
        const bool linear = g.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        const float k[16] = { float(g.sw), float(g.sh), float(g.mw), float(g.mh), float(g.full_w), float(g.full_h), std::clamp(taps, 1.0f, 4.0f),
                              linear ? 1.0f : 0.0f };
        memcpy(p.k, k, sizeof(k));
        p.w = g.mw; p.h = g.mh;
        Record(list, g.prep.get(), p);
    }

    // The next pair does not go on from the last one (a cut, a rest, a frame let go): its frame before is prepared anew.
    static void Forget() { g.last_after = nullptr; }

    // The network's size for pictures of this size: the picture fitted in.
    static void Size(UINT full_w, UINT full_h, DXGI_FORMAT format, bool net)
    {
        if (g.full_w == full_w && g.full_h == full_h && g.format == format && g.net == net) return;
        g.net = net;
        const bool twelve = net && g.twelve;
        g.mw = twelve ? kTwelveW : net ? kNetW : kModelW; g.mh = twelve ? kTwelveH : net ? kNetH : kModelH;
        const float k = std::min(1.0f, std::min(float(g.mw) / full_w, float(g.mh) / full_h));
        g.full_w = full_w; g.full_h = full_h; g.format = format;
        g.sw = std::max(16u, std::min(g.mw, static_cast<UINT>(std::lround(full_w * k))));
        g.sh = std::max(16u, std::min(g.mh, static_cast<UINT>(std::lround(full_h * k))));
        if (twelve) { g.sw = g.mw; g.sh = g.mh; }       // (SMAI 1.2 is asked with the whole picture made its size, whatever its shape - as it was taught)
        g.last_after = nullptr;
        Trace("[ai] the picture %ux%u is looked at as %ux%u of %s's %ux%u", full_w, full_h, g.sw, g.sh, net ? g.net_name : "RIFE", g.mw, g.mh);
    }

    // SMFG Net's one run a pair: the two frames at its size in, the motion both ways and the trust out.
    // (Round 88b: the two bindings - frame 0 in slot 0 or in slot 1, the buffers never change - made once and kept,
    // not made, filled and let go every pair on the engine's thread.)
    static bool RunNet(UINT b_slot, UINT a_slot)
    {
        static OrtIoBinding *bound[2] = {};
        OrtIoBinding *&binding = bound[b_slot & 1];
        if (!binding)
        {
            OrtIoBinding *made = nullptr;
            AI_TRY(g.api->CreateIoBinding(g.net_session, &made), "binding");
            OrtStatus *st = g.api->BindInput(made, "frame0", g.net_img[b_slot].value);
            if (!st) st = g.api->BindInput(made, "frame1", g.net_img[a_slot].value);
            if (g.twelve)
            {
                if (!st) st = g.api->BindOutput(made, "move", g.net_move.value);
                if (!st) st = g.api->BindOutput(made, "fine", g.net_fine.value);
            }
            else if (g.convex)
            {
                if (!st) st = g.api->BindOutput(made, "flow_half", g.net_half.value);
                if (!st) st = g.api->BindOutput(made, "trust_half", g.net_half_trust.value);
                if (!st) st = g.api->BindOutput(made, "convex", g.net_convex.value);
            }
            else
            {
                if (!st) st = g.api->BindOutput(made, "flow", g.net_field.value);
                if (!st) st = g.api->BindOutput(made, "trust", g.net_trust.value);
            }
            if (st) { g.api->ReleaseIoBinding(made); return Fail("SMFG Net's binding", st); }
            binding = made;
        }
        if (OrtStatus *st = g.api->RunWithBinding(g.net_session, g.run, binding)) return Fail("SMFG Net's run", st);
        return true;
    }

    // 1.1.4: the network's answer, just run on the queue, into the field and trust textures NetWarp and NetWords read
    // (FieldMain - SMAI 1.1's last step too when it is left to the engine). Its buffers go back to the network's state.
    static void FieldPass(ID3D12GraphicsCommandList *list)
    {
        if (g.convex) Readable(list, { &g.net_half, &g.net_half_trust, &g.net_convex }, true);
        else Readable(list, { &g.net_field, &g.net_trust }, true);
        D3D12_RESOURCE_BARRIER to[2] = { Barrier(g.field_tex.get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                                         Barrier(g.trust_tex.get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS) };
        list->ResourceBarrier(2, to);
        Pass f;
        f.read[0] = g.convex ? &g.net_half : &g.net_field;
        f.read[1] = g.convex ? &g.net_half_trust : &g.net_trust;
        f.read[2] = g.convex ? &g.net_convex : nullptr;
        f.field_out = g.field_tex.get(); f.trust_out = g.trust_tex.get();
        const float k[16] = { float(g.field_w), float(g.field_h), g.convex ? 1.0f : 0.0f, 0.0f, float(g.half_w), float(g.half_h) };
        memcpy(f.k, k, sizeof(k));
        f.w = g.field_w; f.h = g.field_h;
        Record(list, g.field.get(), f);
        D3D12_RESOURCE_BARRIER back[2] = { Barrier(g.field_tex.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                                           Barrier(g.trust_tex.get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) };
        list->ResourceBarrier(2, back);
        if (g.convex) Readable(list, { &g.net_half, &g.net_half_trust, &g.net_convex }, false);
        else Readable(list, { &g.net_field, &g.net_trust }, false);
    }

    // SMFG Net's first run, on its own thread before it is used (round 87j): DirectML sets its work up on the first
    // run (15 ms of the engine's time on an RTX 3060, a hitch); its answer here is not used.
    static bool Warm()
    {
        if (g.net_warm) return true;
        const double t0 = LatencyNow();
        if (g.twelve && g12n.made)              // (1.1.5: the engine's own way of running it - in a list of this file's own, this once)
        {
            ID3D12GraphicsCommandList *list = Open();
            if (!list) return Fail("a list of its own");
            StraightNet(list, 0, 1, false);
            if (!Send(list)) return Fail("a list of its own");
        }
        else if (!RunNet(0, 1)) return false;
        g.net_warm = true;
        Trace("[ai] SMFG Net's first run done before use (%.0f ms)", (LatencyNow() - t0) * 1000.0);
        return true;
    }

    // One frame in between's flow and mask (into flow[k], mask[k]): the five stages, each with the engine's passes
    // around it in a list of this file's own.
    static bool Stages(UINT k, UINT b_slot, UINT a_slot, float moment)
    {
        for (UINT i = 0; i < kStages; ++i)
        {
            const float s = float(kScale[i]);
            const UINT w = kModelW / kScale[i], h = kModelH / kScale[i];
            ID3D12GraphicsCommandList *list = Open();
            // The stage before's output, scaled up (the flow added to).
            if (i > 0)
            {
                Readable(list, { &g.tmp[i - 1] }, true);
                Pass up;
                up.read[0] = &g.tmp[i - 1];
                up.write[0] = &g.flow[k]; up.write[1] = &g.mask[k]; up.write[2] = &g.between;
                const float ku[16] = { float(kModelW), float(kModelH), float(kModelW / kScale[i - 1]), float(kModelH / kScale[i - 1]),
                                       float(kScale[i - 1]), i == 1 ? 1.0f : 0.0f };
                memcpy(up.k, ku, sizeof(ku));
                up.w = kModelW; up.h = kModelH;
                Record(list, g.up.get(), up);
                Readable(list, { &g.tmp[i - 1] }, false);
                D3D12_RESOURCE_BARRIER all = {};
                all.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                list->ResourceBarrier(1, &all);
            }
            // This stage's input.
            Readable(list, { &g.img[b_slot], &g.img[a_slot], &g.feat[b_slot], &g.feat[a_slot], &g.flow[k], &g.mask[k], &g.between }, true);
            Pass gather;
            gather.read[0] = &g.img[b_slot]; gather.read[1] = &g.img[a_slot];
            gather.read[2] = &g.feat[b_slot]; gather.read[3] = &g.feat[a_slot];
            gather.read[4] = &g.flow[k]; gather.read[5] = &g.mask[k]; gather.read[6] = &g.between;
            gather.write[0] = &g.x[i];
            const float kg[16] = { float(kModelW), float(kModelH), float(w), float(h), s, i == 0 ? 1.0f : 0.0f, moment };
            memcpy(gather.k, kg, sizeof(kg));
            gather.w = w; gather.h = h;
            Record(list, g.gather.get(), gather);
            Readable(list, { &g.img[b_slot], &g.img[a_slot], &g.feat[b_slot], &g.feat[a_slot], &g.flow[k], &g.mask[k], &g.between }, false);
            if (!Send(list)) return Fail("a list of its own");
            if (!Run(g.stage[i], "x", g.x[i], "tmp", g.tmp[i])) return false;
        }
        // The last stage's output: the frame's flow and mask.
        ID3D12GraphicsCommandList *list = Open();
        Readable(list, { &g.tmp[kStages - 1] }, true);
        Pass up;
        up.read[0] = &g.tmp[kStages - 1];
        up.write[0] = &g.flow[k]; up.write[1] = &g.mask[k]; up.write[2] = &g.between;
        const float ku[16] = { float(kModelW), float(kModelH), float(kModelW), float(kModelH), 1.0f, 0.0f };
        memcpy(up.k, ku, sizeof(ku));
        up.w = kModelW; up.h = kModelH;
        Record(list, g.up.get(), up);
        Readable(list, { &g.tmp[kStages - 1] }, false);
        return Send(list) || Fail("a list of its own");
    }

    // Is the network asked for ready? Not yet: its setting up begins on a thread of its own (once), false meanwhile.
    static bool Ready(bool net)
    {
        if (g.tried && g.failed) return false;
        const bool flow = net && FlowAsked();
        if (flow ? g.flow_ready.load() : net ? g.net_ready.load() : g.rife_ready.load()) return true;
        if (g.in_place.load())
        {
            if (!Start(net, flow) || (net && !flow && !Warm())) return false;
            if (flow) g.flow_ready = true;
            else if (net) g.net_ready = true;
            return true;
        }
        bool idle = false;
        if (!g.preparing.compare_exchange_strong(idle, true)) return false;
        std::thread([net, flow] {
            const double t0 = LatencyNow();
            const bool ok = Start(net, flow) && (!net || flow || Warm());
            if (ok && flow) g.flow_ready = true;
            else if (ok && net) g.net_ready = true;
            if (ok) Trace("[ai] ready after %.2f s on its own thread - SMFG made the frames meanwhile", LatencyNow() - t0);
            g.preparing = false;
        }).detach();
        return false;
    }

    // For the log, every ten seconds: how long a pair takes the engine's thread.
    static void Told(double t0)
    {
        g.cpu_ms += (LatencyNow() - t0) * 1000.0; ++g.pairs;
        const ULONGLONG now = GetTickCount64();
        if (now - g.told >= 10000 && g.pairs)
        {
            Trace("[ai] %u pairs: %.2f ms of the engine's time a pair to send the network's work (the card's own time is in [card])", g.pairs, g.cpu_ms / g.pairs);
            g.told = now; g.cpu_ms = 0.0; g.pairs = 0;
        }
    }

    // A pair's frames in between. `submit` sends the engine's list recorded so far (the network runs after it on the
    // same queue); `reopen` gives a new one to record into (false: the card is lost). into[k]: frame k+1 of count,
    // written as an unordered-access picture and left in into_rest. False: nothing was made (SMFG 1.1 should).
    // moments[k]: frame k's moment between the two (0..1) - SMFG Net draws at any (Adaptive MFG's beat); RIFE and
    // none given: evenly.
    // Round 88d, SMAI with SMFG's marks: where the network's words for SMFG's blocks go (msm_fg.h's net_words, at rest
    // NON_PIXEL_SHADER_RESOURCE), the sizes they are for, what makes the marks from them (msm_fg.h, MsmMarksFromWords:
    // the marks, at rest NON_PIXEL_SHADER_RESOURCE, or null) and SMFG's mark_holds. None: drawn as before.
    struct MarksAsk
    {
        ID3D12Resource *words = nullptr;
        UINT search_w = 0, search_h = 0, blocks_w = 0, blocks_h = 0;
        float holds = 0.0f;
        std::function<ID3D12Resource *(ID3D12GraphicsCommandList *)> make;
    };
    template <typename Submit, typename Reopen>
    static bool Frames(ID3D12GraphicsCommandList *&list, ID3D12Resource *before, ID3D12Resource *after, D3D12_RESOURCE_STATES rest,
                       ID3D12Resource *const *into, D3D12_RESOURCE_STATES into_rest, UINT count, UINT full_w, UINT full_h,
                       DXGI_FORMAT format, Submit submit, Reopen reopen, const float *moments = nullptr, const MarksAsk *marks = nullptr)
    {
        const bool net = smOpt.msm_ai.load() != 2;
        if (!Ready(net) || count == 0) return false;
        // (1.1.4: SMFG Flow Net - its own field and trust, the same size as SMAI 1.1's; the option read once more, ready
        // or not, should it have changed meanwhile.)
        const bool flow = net && FlowAsked();
        if (flow ? !g.flow_ready.load() : net && !g.net_ready.load()) return false;
        ID3D12Resource *const field = flow ? g.flow_field.get() : g.field_tex.get(), *const trust = flow ? g.flow_trust.get() : g.trust_tex.get();
        const UINT field_w = flow ? kNetW : g.field_w, field_h = flow ? kNetH : g.field_h;
        count = std::min(count, net ? kMost : kRifeMost);
        Size(full_w, full_h, format, net);
        const double t0 = LatencyNow();
        const bool readable = (rest & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0;
        auto open = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
            if (readable) return;
            D3D12_RESOURCE_BARRIER b[2] = { Barrier(before, from, to), Barrier(after, from, to) };
            list->ResourceBarrier(2, b);
        };
        // The real frames into the network's size, in the engine's list. The frame before is the last pair's frame
        // after when the pairs follow one another: its input and features are there.
        open(rest, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        UINT b_slot = 0;
        if (flow != g.last_flow) { g.last_flow = flow; g.last_after = nullptr; }
        const bool known = g.last_after == before && before != nullptr;
        if (known) b_slot = g.last_slot;
        const UINT a_slot = 1u - b_slot;
        if (flow)
        {
            // SMFG Flow Net: each real frame into its input and its features, once (the frame before's are there when
            // the pairs follow one another) - Prep's numbers.
            const float taps = std::clamp(std::ceil(std::max(float(g.full_w) / g.sw, float(g.full_h) / g.sh) - 0.01f), 1.0f, 4.0f);
            const bool linear = g.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
            if (!known) msmflow::Encode(list, before, int(b_slot), float(g.sw), float(g.sh), taps, linear);
            msmflow::Encode(list, after, int(a_slot), float(g.sw), float(g.sh), taps, linear);
        }
        else
        {
            if (!known) Prep(list, before, b_slot);
            Prep(list, after, a_slot);
            D3D12_RESOURCE_BARRIER all = {};
            all.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            list->ResourceBarrier(1, &all);
        }
        open(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rest);
        g.last_after = after; g.last_slot = a_slot;
        // (1.1.4: SM_DIAG=1 - each step's time on the card in the engine's [cost] line, through msm_fg.h's g_msm_mark.)
        if (g_msm_mark) g_msm_mark(list, "ai prep");
        if (flow)
        {
            // SMFG Flow Net: its steps and its field, in the engine's list too - nothing sent before them.
            msmflow::Decode(list, int(b_slot));
        }
        else if (net && g.twelve && g12n.made) StraightNet(list, b_slot, a_slot, known);        // (1.1.5: in the engine's list - nothing sent before it)
        else
        {
            if (!submit()) return false;
            // SMFG Net: its one run. RIFE: the frames' features (the encoder), then each frame in between's flow and mask.
            bool ok = true;
            if (net) ok = RunNet(b_slot, a_slot);
            else
            {
                ok = (known || Run(g.head, "img", g.img[b_slot], "f", g.feat[b_slot])) && Run(g.head, "img", g.img[a_slot], "f", g.feat[a_slot]);
                for (UINT k = 0; ok && k < count; ++k) ok = Stages(k, b_slot, a_slot, float(k + 1) / float(count + 1));
            }
            if (!reopen() || !ok) { g.last_after = nullptr; return false; }
        }
        // Each frame in between at full size, in the engine's list.
        if (g_msm_mark) g_msm_mark(list, flow ? "ai flow" : net ? "ai net" : "ai rife");
        open(rest, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        // 1.1.5, SMAI 1.2: its answer into its own pictures and every frame drawn from them (msm_ai12.h).
        if (net && !flow && g.twelve)
        {
            float at[kMost] = {};
            for (UINT i = 0; i < count; ++i) at[i] = moments ? std::clamp(moments[i], 0.0f, 1.0f) : float(i + 1) / float(count + 1);
            TwelveField(list, g.net_move, g.net_fine);
            if (g_msm_mark) g_msm_mark(list, "ai field");
            const bool drawn = TwelveFrames(list, before, after, known, marks != nullptr, into, into_rest, at, count);
            open(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rest);
            if (!drawn) { g.last_after = nullptr; return false; }
            Told(t0);
            return true;
        }
        if (net && !flow) FieldPass(list);
        if (g_msm_mark) g_msm_mark(list, "ai field");
        // (Round 88d: SMFG's marks from the network's motion - its words for SMFG's blocks (NetWords), then SMFG's
        // MarkMain on them; the frames are readable here, and given to it as such.)
        ID3D12Resource *marks_now = nullptr;
        if (net && marks && marks->words && marks->make)
        {
            D3D12_RESOURCE_BARRIER to = Barrier(marks->words, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->ResourceBarrier(1, &to);
            Pass w;
            w.field_tex = field; w.trust_tex = trust;
            w.into = marks->words;
            const float kw[16] = { float(full_w), float(full_h), float(g.sw), float(g.sh), float(field_w), float(field_h), 0.0f,
                                   float(kNetW) / float(field_w), float(marks->search_w), float(marks->search_h), float(marks->blocks_w),
                                   float(marks->blocks_h) };
            memcpy(w.k, kw, sizeof(kw));
            w.w = marks->blocks_w; w.h = marks->blocks_h;
            Record(list, g.net_words.get(), w);
            D3D12_RESOURCE_BARRIER back = Barrier(marks->words, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            list->ResourceBarrier(1, &back);
            marks_now = marks->make(list);
            static bool told = false;
            if (marks_now && !told)
            {
                told = true;
                Trace("[ai] SMAI: SMFG's marks kept - read-outs (HUD) and what stays on the screen held where they are");
            }
            if (g_msm_mark) g_msm_mark(list, "ai marks");
        }
        // (1.1.4: every frame in between in one pass - NetWarpAll; on the owner's GTA V, SMAI 1.1 at 1440p, the frames'
        // drawing 3.60 -> 2.97 ms a pair at x6, 2.04 -> 1.67 at x4, 1.30 -> 1.20 at x3 - and 0.56 -> 0.62 at x2: one frame
        // alone is drawn by NetWarp, as before. The frames come out the same to the bit either way (tests\aibench.ps1).)
        if (net && count == 1)
        {
            D3D12_RESOURCE_BARRIER to = Barrier(into[0], into_rest, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->ResourceBarrier(1, &to);
            Pass p;
            p.frame[0] = before; p.frame[1] = after;
            p.field_tex = field; p.trust_tex = trust;
            p.into = into[0];
            p.marks = marks_now;
            const float moment = moments ? std::clamp(moments[0], 0.0f, 1.0f) : 0.5f;
            const float kk[16] = { float(full_w), float(full_h), float(g.sw), float(g.sh), float(field_w), float(field_h), moment,
                                    float(kNetW) / float(field_w), marks_now ? 1.0f : 0.0f, marks_now ? marks->holds : 0.0f };
            memcpy(p.k, kk, sizeof(kk));
            p.w = full_w; p.h = full_h;
            Record(list, g.net_warp.get(), p);
            D3D12_RESOURCE_BARRIER back = Barrier(into[0], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, into_rest);
            list->ResourceBarrier(1, &back);
        }
        else if (net)
        {
            D3D12_RESOURCE_BARRIER to[kMost], back[kMost];
            Pass p;
            p.frame[0] = before; p.frame[1] = after;
            p.field_tex = field; p.trust_tex = trust;
            p.marks = marks_now;
            const float kk[16] = { float(full_w), float(full_h), float(g.sw), float(g.sh), float(field_w), float(field_h), 0.0f,
                                    float(kNetW) / float(field_w), marks_now ? 1.0f : 0.0f, marks_now ? marks->holds : 0.0f, float(count) };
            memcpy(p.k, kk, sizeof(kk));
            for (UINT k = 0; k < count; ++k)
            {
                to[k] = Barrier(into[k], into_rest, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                back[k] = Barrier(into[k], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, into_rest);
                p.outs[k] = into[k];
                p.k[16 + k] = moments ? std::clamp(moments[k], 0.0f, 1.0f) : float(k + 1) / float(count + 1);
            }
            list->ResourceBarrier(count, to);
            p.w = full_w; p.h = full_h;
            Record(list, g.net_warp_all.get(), p);
            list->ResourceBarrier(count, back);
        }
        for (UINT k = 0; !net && k < count; ++k)
        {
            Readable(list, { &g.flow[k], &g.mask[k] }, true);
            D3D12_RESOURCE_BARRIER to = Barrier(into[k], into_rest, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->ResourceBarrier(1, &to);
            Pass p;
            p.frame[0] = before; p.frame[1] = after;
            p.read[0] = &g.flow[k]; p.read[1] = &g.mask[k];
            p.into = into[k];
            const float kk[16] = { float(full_w), float(full_h), float(g.sw), float(g.sh), float(kModelW), float(kModelH) };
            memcpy(p.k, kk, sizeof(kk));
            p.w = full_w; p.h = full_h;
            Record(list, g.warp.get(), p);
            D3D12_RESOURCE_BARRIER back = Barrier(into[k], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, into_rest);
            list->ResourceBarrier(1, &back);
            Readable(list, { &g.flow[k], &g.mask[k] }, false);
        }
        open(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rest);
        Told(t0);
        return true;
    }

    // Round 88, SMFG Net as SMFG 1.1's helper (the owner: the network making every frame alone was "very bad" in
    // quality, and the read-outs (HUD) were not kept: none of SMFG 1.1's marks ran). The network runs once a pair as
    // in Frames, and its motion is written as a word for each of SMFG 1.1's blocks into `words` (blocks_w x
    // blocks_h, R16G16B16A16_FLOAT, at rest NON_PIXEL_SHADER_RESOURCE and put back to it) - SMFG 1.1 then makes the
    // frames and takes a block's word only where it explains the two frames better (MsmAsk::net). search_w, search_h:
    // the size SMFG 1.1 looks for the motion at. False: no words this pair (not ready yet, or refused) - SMFG 1.1 alone.
    // Round 88b: `between` records what the card can do while the network is handed its work (SMFG 1.3's own search,
    // MsmPairSearch) - into the list sent just before the network, after its input; `searched` says it was called
    // (then MsmPairFinish follows, words or not; else MsmPair whole).
    template <typename Submit, typename Reopen, typename Between>
    static bool Words(ID3D12GraphicsCommandList *&list, ID3D12Resource *before, ID3D12Resource *after, D3D12_RESOURCE_STATES rest,
                      ID3D12Resource *words, UINT search_w, UINT search_h, UINT blocks_w, UINT blocks_h, UINT full_w, UINT full_h,
                      DXGI_FORMAT format, Submit submit, Reopen reopen, Between between, bool &searched)
    {
        searched = false;
        if (!words || !Ready(true) || g.twelve) return false;        // (SMAI 1.2's answer is not one it reads)
        Size(full_w, full_h, format, true);
        const double t0 = LatencyNow();
        const bool readable = (rest & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0;
        auto open = [&](D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
            if (readable) return;
            D3D12_RESOURCE_BARRIER b[2] = { Barrier(before, from, to), Barrier(after, from, to) };
            list->ResourceBarrier(2, b);
        };
        // (As in Frames: the real frames into the network's size, the frame before's kept from the last pair.)
        open(rest, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        UINT b_slot = 0;
        if (g.last_after == before && before != nullptr) b_slot = g.last_slot;
        else Prep(list, before, b_slot);
        const UINT a_slot = 1u - b_slot;
        Prep(list, after, a_slot);
        D3D12_RESOURCE_BARRIER all = {};
        all.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        list->ResourceBarrier(1, &all);
        open(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rest);
        g.last_after = after; g.last_slot = a_slot;
        const double b0 = LatencyNow();
        between();
        searched = true;
        const double spent_between = LatencyNow() - b0;     // (not the network's: left out of its time in the log)
        if (!submit()) { g.last_after = nullptr; return false; }
        const bool ok = RunNet(b_slot, a_slot);
        if (!reopen() || !ok) { g.last_after = nullptr; return false; }
        FieldPass(list);
        D3D12_RESOURCE_BARRIER to = Barrier(words, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(1, &to);
        Pass p;
        p.field_tex = g.field_tex.get(); p.trust_tex = g.trust_tex.get();
        p.into = words;
        const float kk[16] = { float(full_w), float(full_h), float(g.sw), float(g.sh), float(g.field_w), float(g.field_h), 0.0f,
                                float(kNetW) / float(g.field_w), float(search_w), float(search_h), float(blocks_w), float(blocks_h) };
        memcpy(p.k, kk, sizeof(kk));
        p.w = blocks_w; p.h = blocks_h;
        Record(list, g.net_words.get(), p);
        D3D12_RESOURCE_BARRIER back = Barrier(words, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &back);
        g.cpu_ms += (LatencyNow() - t0 - spent_between) * 1000.0; ++g.pairs;
        const ULONGLONG now = GetTickCount64();
        if (now - g.told >= 10000 && g.pairs)
        {
            Trace("[ai] %u pairs: SMFG Net helped SMFG - %.2f ms of the engine's time a pair to send the network's work (SMFG's search on "
                  "the card meanwhile)", g.pairs, g.cpu_ms / g.pairs);
            g.told = now; g.cpu_ms = 0.0; g.pairs = 0;
        }
        return true;
    }

    static bool Failed() { return g.tried && g.failed; }

    // Round 87j (the owner: "a small stop at the start, then it goes"): setting the network up took the engine's own
    // thread half a second (DirectML's session: 0.5 s on an RTX 3060) and its first run 15 ms more - the frames stood
    // still meanwhile. Now it is set up on a thread of its own, its first run done there too; until it is ready SMFG
    // 1.1 makes the frames (as when the network cannot run), then the network takes over - no stop. Super Video asks
    // for it in place (InPlace) - there every frame is made and none is waited for.
    static void InPlace(bool yes) { g.in_place = yes; }
}
