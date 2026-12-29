// small_vk.hlsl - 1.1.6: a real frame made small (320 across) and into brightness, for Adaptive Motion Learning, the wide look for a
// fast turn and "Scene cuts" (Linux/engine/small_vk.h). Before, the frame was halved by blits, which only a graphics queue does; the
// layer's work now runs on a queue that computes beside the game. Each small pixel is the mean of the pixels it covers (as the
// halvings gave it), as eight-bit colours, then its brightness as the Windows capture's: 0.299 R + 0.587 G + 0.114 B. Four pixels a
// word, left to right. Compiled by Linux/tools/build_small_spirv.py into spirv/small_spirv.h.
Texture2D<float4> frame : register(t0);
RWByteAddressBuffer small : register(u0);
SamplerState between : register(s0);

struct Numbers { uint w; uint h; uint taps_x; uint taps_y; };
[[vk::push_constant]] Numbers pc;

[numthreads(8, 8, 1)]
void SmallLumaMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x * 4 >= pc.w || id.y >= pc.h) return;
    const float2 taps = float2(pc.taps_x, pc.taps_y), size = float2(pc.w, pc.h);
    uint four = 0;
    for (uint i = 0; i < 4; ++i)
    {
        float3 sum = 0.0;
        for (uint y = 0; y < pc.taps_y; ++y)
            for (uint x = 0; x < pc.taps_x; ++x)
                sum += saturate(frame.SampleLevel(between, (float2(id.x * 4 + i, id.y) + (float2(x, y) + 0.5) / taps) / size, 0).rgb);
        const uint3 c = uint3(sum / (taps.x * taps.y) * 255.0 + 0.5);
        four |= ((c.r * 77 + c.g * 150 + c.b * 29 + 128) >> 8) << (8 * i);
    }
    small.Store(id.y * pc.w + id.x * 4, four);
}
