// counter_vk.hlsl - the FPS counter's card onto a patch of the frame (Linux/engine/counter_vk.h). The patch is the
// frame's own bits copied out where the card goes: R32_UINT for a frame of 32 bits a pixel (8-bit or 10-bit, as
// `packing` says), RGBA16F for scRGB (WIDE). The card is premultiplied RGBA8 (R in the low byte), w x h from `base`
// in its buffer. As the Windows engine blends it (lf_counter.inl, kCounterHlsl): the card's colour times the level of
// the frame's own white - 1 as it is, HDR10's PQ at 203 nits, scRGB `white` times 80 nits - over the frame, the
// frame's alpha kept. Compiled by Linux/tools/build_counter_spirv.py into spirv/counter_spirv.h.
ByteAddressBuffer card : register(t0);
#ifdef WIDE
[[vk::image_format("rgba16f")]] RWTexture2D<float4> patch : register(u0);
#else
RWTexture2D<uint> patch : register(u0);
#endif

struct Numbers { uint w; uint h; uint base; uint packing; uint encoding; float white; };
[[vk::push_constant]] Numbers pc;

float3 Level(float3 c)
{
    if (pc.encoding == 1)
    {
        const float n = pow(203.0 / 10000.0, 0.1593017578125);
        return c * pow((0.8359375 + 18.8515625 * n) / (1.0 + 18.6875 * n), 78.84375);
    }
    if (pc.encoding == 2) return c * pc.white;
    return c;
}

[numthreads(8, 8, 1)]
void StampMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= pc.w || id.y >= pc.h) return;
    const uint g = card.Load(pc.base + (id.y * pc.w + id.x) * 4);
    if (g == 0) return;
    const float a = float(g >> 24) / 255.0;
    const float3 src = Level(float3(g & 255, (g >> 8) & 255, (g >> 16) & 255) / 255.0);
#ifdef WIDE
    float4 d = patch[id.xy];
    patch[id.xy] = float4(src + d.rgb * (1.0 - a), d.a);
#else
    const uint p = patch[id.xy];
    float3 d;
    uint kept;
    if (pc.packing == 0)      { d = float3((p >> 16) & 255, (p >> 8) & 255, p & 255) / 255.0;    kept = p & 0xFF000000u; }   // B8G8R8A8
    else if (pc.packing == 1) { d = float3(p & 255, (p >> 8) & 255, (p >> 16) & 255) / 255.0;    kept = p & 0xFF000000u; }   // R8G8B8A8
    else if (pc.packing == 2) { d = float3(p & 1023, (p >> 10) & 1023, (p >> 20) & 1023) / 1023.0; kept = p & 0xC0000000u; } // A2B10G10R10
    else                      { d = float3((p >> 20) & 1023, (p >> 10) & 1023, p & 1023) / 1023.0; kept = p & 0xC0000000u; } // A2R10G10B10
    d = saturate(src + d * (1.0 - a));
    uint q;
    if (pc.packing <= 1)
    {
        const uint3 v = uint3(d * 255.0 + 0.5);
        q = pc.packing == 0 ? (v.b | (v.g << 8) | (v.r << 16)) : (v.r | (v.g << 8) | (v.b << 16));
    }
    else
    {
        const uint3 v = uint3(d * 1023.0 + 0.5);
        q = pc.packing == 2 ? (v.r | (v.g << 10) | (v.b << 20)) : (v.b | (v.g << 10) | (v.r << 20));
    }
    patch[id.xy] = q | kept;
#endif
}
