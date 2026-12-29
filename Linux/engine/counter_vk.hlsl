// counter_vk.hlsl - the FPS counter's card onto a patch of the frame (Linux/engine/counter_vk.h). The patch is the
// frame's own bits copied out where the card goes: R32_UINT for a frame of 32 bits a pixel (8-bit or 10-bit, as
// `packing` says), RGBA16F for scRGB (WIDE). The card is premultiplied RGBA8 (R in the low byte), w x h from `base`
// in its buffer. As the Windows engine blends it (lf_counter.inl, kCounterHlsl): over the frame, the frame's alpha kept -
// as it is, or, in HDR10 (encoding 1) and scRGB (2), in the light its colours stand for, white at `white` times 80 nits,
// and as much of the frame seen through it as on an SDR frame (1.1.6: its codes were taken for light itself - dim, on a box
// that let nothing through). Compiled by Linux/tools/build_counter_spirv.py into spirv/counter_spirv.h.
ByteAddressBuffer card : register(t0);
#ifdef WIDE
[[vk::image_format("rgba16f")]] RWTexture2D<float4> patch : register(u0);
#else
RWTexture2D<uint> patch : register(u0);
#endif

struct Numbers { uint w; uint h; uint base; uint packing; uint encoding; float white; };
[[vk::push_constant]] Numbers pc;

// The card's pixel (premultiplied, an SDR picture's codes) in the frame's own encoding.
void InFrame(inout float3 c, inout float a)
{
    if (pc.encoding == 0 || a <= 0.0) return;
    const float3 code = saturate(c / a);
    float3 light = pc.white * lerp(pow((code + 0.055) / 1.055, 2.4), code / 12.92, step(code, 0.04045));
    const float through = pow(saturate(1.0 - a), pc.encoding == 1 ? 0.53 : 2.2);
    if (pc.encoding == 1)
    {
        const float3 wide = float3(dot(light, float3(0.627404, 0.329283, 0.043313)), dot(light, float3(0.069097, 0.919540, 0.011362)),
                                   dot(light, float3(0.016391, 0.088013, 0.895595)));
        const float3 n = pow(wide * 0.008, 0.1593017578125);
        light = pow((0.8359375 + 18.8515625 * n) / (1.0 + 18.6875 * n), 78.84375);
    }
    a = 1.0 - through;
    c = light * a;
}

[numthreads(8, 8, 1)]
void StampMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= pc.w || id.y >= pc.h) return;
    const uint g = card.Load(pc.base + (id.y * pc.w + id.x) * 4);
    if (g == 0) return;
    float a = float(g >> 24) / 255.0;
    float3 src = float3(g & 255, (g >> 8) & 255, (g >> 16) & 255) / 255.0;
    InFrame(src, a);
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
