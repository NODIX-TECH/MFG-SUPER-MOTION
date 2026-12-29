// Shared by the offline sampler and the field selector. Append after kMsmHlsl.
static const char kMsmNetFeatures[] = R"hlsl(
// k.x is the moment. inv_a is one luma texel in UV units.
float NetDifference(float3 a, float3 b)
{
    return min(4.0f, 8.0f * dot(abs(a - b), kLuma));
}
bool NetInside(float2 uv)
{
    return all(uv >= 0.0f) && all(uv < 1.0f);
}
void NetFeatures(int2 cell, out float4 first, out float4 second, out float4 third)
{
    float2 uv = (float2(cell) + 0.5f) * inv_out;
    float4 v = t2.Load(int3(cell, 0));
    float2 d = v.xy * inv_a;
    float2 sa = uv - k.x * d, sb = uv + (1.0f - k.x) * d;
    float4 a = t4.SampleLevel(lin, sa, 0), b = t5.SampleLevel(lin, sb, 0);
    first = float4(clamp(v.xy / 16.0f, -4.0f, 4.0f), k.x, min(v.w / 4.0f, 4.0f));
    second = float4(NetInside(sa) ? a.z : 0.0f, NetInside(sb) ? b.z : 0.0f,
                    min(length(a.xy - v.xy) / 4.0f, 4.0f), min(length(b.xy + v.xy) / 4.0f, 4.0f));
    float3 ca = t0.SampleLevel(lin, uv, 0).rgb, cb = t1.SampleLevel(lin, uv, 0).rgb;
    third = float4(NetDifference(ca, cb),
                   NetDifference(t0.SampleLevel(lin, sa, 0).rgb, t1.SampleLevel(lin, sb, 0).rgb),
                   NetDifference(ca, t1.SampleLevel(lin, uv + d, 0).rgb),
                   NetDifference(cb, t0.SampleLevel(lin, uv - d, 0).rgb));
}
float4 NetMoved(Texture2D<float4> src, float2 pos)
{
    if (!NetInside(pos) || (landed_a.Load(int3(int2(pos / inv_out), 0)) & 128u)) return 0.0f;
    return float4(src.SampleLevel(lin, pos, 0).rgb, 1.0f);
}
)hlsl";
