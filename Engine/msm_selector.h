// Optional SMFG selector. Prepared with the other shaders so a live switch
// does no compilation, allocation or readback on the presentation path.
#include "msm_net_features.h"
#include "smfg_net_weights.h"

static const char kMsmSelectorHlsl[] = R"hlsl(
cbuffer SelectorWeights : register(b1) { float4 coeff[181]; };
groupshared float4 totals[64];
groupshared float travel[64];

// Use both tracking directions and the alignment error across the whole field.
// On long moves the real frames are poor substitutes if the warp already fits.
[numthreads(8,8,1)]
void CoverageMain(uint lane : SV_GroupIndex)
{
    float4 sum = 0;
    float distance = 0;
    [unroll] for (uint i=0; i<9; ++i)
    {
        uint j = lane + 64*i;
        int2 cell = int2((float2(j%32,j/32)+0.5f)*m.xy/float2(32,18));
        float2 uv = (float2(cell)+0.5f)*m.zw;
        float2 motion = t2.Load(int3(cell,0)).xy;
        distance += length(clamp(motion,-64,64));
        float2 d = motion*inv_a;
        float2 a = uv-k.x*d, b = uv+(1-k.x)*d;
        sum += float4(NetInside(a) ? t4.SampleLevel(lin,a,0).z : 0,
                      NetInside(b) ? t5.SampleLevel(lin,b,0).z : 0,
                      NetDifference(t0.SampleLevel(lin,uv,0).rgb,t1.SampleLevel(lin,uv,0).rgb),
                      NetDifference(t0.SampleLevel(lin,a,0).rgb,t1.SampleLevel(lin,b,0).rgb));
    }
    totals[lane] = sum;
    travel[lane] = distance;
    [unroll] for (uint stride=32; stride>0; stride>>=1)
    {
        GroupMemoryBarrierWithGroupSync();
        if (lane<stride) { totals[lane] += totals[lane+stride]; travel[lane] += travel[lane+stride]; }
    }
    if (!lane)
    {
        float4 v = totals[0]/576;
        float farMotion = saturate((travel[0]/576-8)/8);
        float poorFit = saturate(5*v.w/max(v.z,0.001f)-4);
        float gain = saturate(2-3*max(v.x,v.y))*saturate((v.w-0.16f)*8)*lerp(1,poorFit,farMotion);
        // Below 1/64 total blend, ordinary differences mostly round away in SDR.
        // Avoid isolated one-code changes as the field crosses the threshold.
        out0[uint2(0,0)] = float4(gain < 1.0f/32 ? 0 : gain,v.xyz);
    }
}

groupshared float4 tileA[100], tileB[100];
[numthreads(8,8,1)]
void SelectorMain(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    float gain = t3.Load(int3(0,0,0)).x;
    // Every thread reaches the barrier, including the one-cell border.
    [branch] if (gain>0) for (uint j=lane; j<100; j+=64)
    {
        int2 cell = int2(group.xy*8) + int2(j%10,j/10) - 1;
        float4 a,b,c;
        NetFeatures(clamp(cell,0,int2(m.xy)-1),a,b,c);
        float4 lo=coeff[24], hi=coeff[25];
        [unroll] for (int r=0; r<4; ++r)
        {
            lo[r] += dot(a,coeff[3*r])+dot(b,coeff[3*r+1])+dot(c,coeff[3*r+2]);
            hi[r] += dot(a,coeff[12+3*r])+dot(b,coeff[13+3*r])+dot(c,coeff[14+3*r]);
        }
        tileA[j] = max(0,lo);
        tileB[j] = max(0,hi);
    }
    GroupMemoryBarrierWithGroupSync();
    [branch] if (gain<=0) { out0[id.xy]=0; return; }
    float4 u=coeff[170], v=coeff[171];
    [unroll] for (int p=0; p<9; ++p)
    {
        uint index = lane%8+10*(lane/8)+p%3+10*(p/3);
        float4 a=tileA[index], b=tileB[index];
        [unroll] for (int r=0; r<4; ++r)
        {
            int off = 26+18*r+2*p;
            u[r] += dot(a,coeff[off])+dot(b,coeff[off+1]);
            v[r] += dot(a,coeff[off+72])+dot(b,coeff[off+73]);
        }
    }
    u=max(u,0); v=max(v,0);
    float4 w=coeff[180];
    [unroll] for (int r=0; r<4; ++r)
        w[r] += dot(u,coeff[172+2*r])+dot(v,coeff[173+2*r]);
    w=max(w,0);
    out0[id.xy] = gain*w/max(1,2*dot(w,float4(1,1,1,1)));
}

[numthreads(8,8,1)]
void BlendMain(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy;
    float2 uv = (pixel+0.5f)*inv_out;
    float3 base = t4.Load(int3(pixel,0)).rgb;
    float4 w = t3.SampleLevel(lin,uv,0);
    [branch] if (any(w>0) && !(landed_a.Load(int3(pixel,0)) & 128u))
    {
        float2 d = t2.SampleLevel(lin,uv,0).xy*inv_a;
        float4 a = NetMoved(t0,uv-k.x*d);
        float4 b = NetMoved(t1,uv+(1-k.x)*d);
        // Missing taps return their share to SMFG. Never clip scRGB here.
        base = base + w.x*(t0.Load(int3(pixel,0)).rgb-base) + w.y*(t1.Load(int3(pixel,0)).rgb-base)
                    + w.z*a.w*(a.rgb-base) + w.w*b.w*(b.rgb-base);
    }
    out0[pixel] = float4(base,1);
}
)hlsl";

// Warm-up jobs hold source pointers until their background threads finish.
static const std::string &MsmSelectorSource()
{
    static const auto *source = new std::string(std::string(kMsmHlsl) + kMsmNetFeatures + kMsmSelectorHlsl);
    return *source;
}

struct MsmSelector
{
    winrt::com_ptr<ID3D12RootSignature> root;
    winrt::com_ptr<ID3D12PipelineState> coverage, select, blend;
    winrt::com_ptr<ID3D12Resource> constants, gain, base;
    bool active = false;

    bool Prepare(D3D12_ROOT_SIGNATURE_DESC desc, ID3D12RootSignature *ordinary)
    {
        D3D12_ROOT_PARAMETER params[3] = {desc.pParameters[0],desc.pParameters[1]};
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor.ShaderRegister = 1;
        desc.NumParameters = 3;
        desc.pParameters = params;
        winrt::com_ptr<ID3DBlob> signature, errors;
        if (FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,signature.put(),errors.put())) ||
            FAILED(lfCore.device->CreateRootSignature(0,signature->GetBufferPointer(),signature->GetBufferSize(),IID_PPV_ARGS(root.put()))))
            return false;
        const std::string &source = MsmSelectorSource();
        struct { const char *entry; winrt::com_ptr<ID3D12PipelineState> *state; } passes[] = {
            {"CoverageMain",&coverage},{"SelectorMain",&select},{"BlendMain",&blend}};
        for (auto &pass : passes)
        {
            winrt::com_ptr<ID3DBlob> code, error;
            if (FAILED(CachedCompile(source.data(),source.size(),"smfg-selector.hlsl",nullptr,nullptr,pass.entry,
                       "cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code.put(),error.put())))
            {
                if (error) Trace("[msm] %s",static_cast<const char *>(error->GetBufferPointer()));
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
            pso.pRootSignature = pass.state == &blend ? ordinary : root.get();
            pso.CS = {code->GetBufferPointer(),code->GetBufferSize()};
            if (FAILED(lfCore.device->CreateComputePipelineState(&pso,IID_PPV_ARGS(pass.state->put())))) return false;
        }
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC d = {};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = (sizeof(kSmfgWeights)+255u)&~255u;
        d.Height = d.DepthOrArraySize = d.MipLevels = d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(lfCore.device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,
                   D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(constants.put())))) return false;
        void *data = nullptr;
        D3D12_RANGE none = {};
        if (FAILED(constants->Map(0,&none,&data))) return false;
        memcpy(data,kSmfgWeights,sizeof(kSmfgWeights));
        constants->Unmap(0,nullptr);
        return true;
    }
};
