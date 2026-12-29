// msm_flow.h - SMFG Flow Net: the motion SMAI finds, made by the engine's own compute passes - no DirectML, no ONNX
// Runtime, no matrix units needed. A small network (ai learning\smfg-flow: flownet.py, learnt from the owner's
// recordings and from SMAI 1.1 itself) written out as passes by make_hlsl.py into smfg_flow.h (the HLSL, its pictures and
// passes) and ai\smfg-flow.bin (its weights). Its answer is SMAI's: the motion both ways and the trust at 640x360, into
// msm_ai.h's field and trust textures - every frame in between is then drawn by SMAI's own passes (NetWarp / NetWarpAll,
// SMFG's marks for the HUD). Each real frame's features are made once (the frame after of a pair is the frame before of
// the next), then the steps; a pair costs about as much as SMFG's own search (Engine\tests\flowbench.exe).
// Engine option msm_ai=3 (msm_ai.h Frames). check_hlsl.py / check_steps.py set the passes against PyTorch.
#pragma once
#include "smfg_flow.h"

namespace msmflow
{
    using Net = smfgflow_engine_t;
    static constexpr size_t kPasses = sizeof(Net::kPasses) / sizeof(Net::kPasses[0]);
    static constexpr size_t kArrays = sizeof(Net::kArrays) / sizeof(Net::kArrays[0]);
    static constexpr UINT kTable = 13;                   // a pass's table: t0..t6 read, u0..u5 written
    static constexpr UINT kPrepTables = 64;              // PrepMain's tables in turn (its frame changes every time)
    static constexpr UINT kConstants = 12;               // b1: gBase, gCount, two unused, gA, gB

    struct Pic
    {
        winrt::com_ptr<ID3D12Resource> res;
        D3D12_RESOURCE_STATES st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        DXGI_FORMAT fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
        UINT slices = 1;
    };

    static struct State
    {
        bool tried = false, ok = false;
        winrt::com_ptr<ID3D12RootSignature> root;
        winrt::com_ptr<ID3D12PipelineState> pso[kPasses], prep;
        winrt::com_ptr<ID3D12DescriptorHeap> heap;
        Pic pics[kArrays];
        winrt::com_ptr<ID3D12Resource> weights;
        ID3D12Resource *field = nullptr, *trust = nullptr;   // msm_ai.h's, at rest NON_PIXEL_SHADER_RESOURCE
        UINT prep_at = 0;
    } g;

    static bool Fail(const char *what)
    {
        Trace("[flow] SMFG Flow Net unavailable: %s", what);
        g.ok = false;
        return false;
    }

    // A picture of the table: an array of the network's, the field or trust, or none. Slot of the frame before: 0 (its
    // features in the "A" arrays) or 1 ("B").
    static Pic *Of(int ref, int before)
    {
        if (ref < 0 || ref >= 3000) return nullptr;
        if (ref >= 2000) return &g.pics[(before ? Net::kEA : Net::kEB)[ref - 2000]];      // the frame after
        if (ref >= 1000) return &g.pics[(before ? Net::kEB : Net::kEA)[ref - 1000]];      // the frame before
        return &g.pics[ref];
    }

    static D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT table)
    {
        D3D12_CPU_DESCRIPTOR_HANDLE h = g.heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(table) * kTable * lfCore.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        return h;
    }
    static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT table)
    {
        D3D12_GPU_DESCRIPTOR_HANDLE h = g.heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(table) * kTable * lfCore.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        return h;
    }

    // One table: the pictures read (t0..t5), the frame (t6, PrepMain), the pictures written (u0..u3), field and trust (u4, u5).
    static void Table(UINT table, const int *srv, const int *uav, int before, ID3D12Resource *frame, Pic *img)
    {
        const UINT step = lfCore.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_CPU_DESCRIPTOR_HANDLE h = Cpu(table);
        for (int s = 0; s < 6; ++s, h.ptr += step)
        {
            Pic *p = srv ? Of(srv[s], before) : nullptr;
            D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
            v.Format = p ? p->fmt : DXGI_FORMAT_R16G16B16A16_FLOAT;
            v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            v.Texture2DArray.MipLevels = 1; v.Texture2DArray.ArraySize = p ? p->slices : 1;
            lfCore.device->CreateShaderResourceView(p ? p->res.get() : nullptr, &v, h);
        }
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
            v.Format = DXGI_FORMAT_R8G8B8A8_UNORM; v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; v.Texture2D.MipLevels = 1;
            lfCore.device->CreateShaderResourceView(frame, frame ? nullptr : &v, h);
            h.ptr += step;
        }
        for (int u = 0; u < 6; ++u, h.ptr += step)
        {
            ID3D12Resource *r = nullptr;
            D3D12_UNORDERED_ACCESS_VIEW_DESC v = {};
            if (u < 4)
            {
                Pic *p = img && u == 0 ? img : uav ? Of(uav[u], before) : nullptr;
                r = p ? p->res.get() : nullptr;
                v.Format = p ? p->fmt : DXGI_FORMAT_R16G16B16A16_FLOAT;
                v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY; v.Texture2DArray.ArraySize = p ? p->slices : 1;
            }
            else
            {
                r = uav && uav[u] == 3000 + (u - 4) ? (u == 4 ? g.field : g.trust) : nullptr;
                v.Format = u == 4 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R16G16_FLOAT;
                v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            }
            lfCore.device->CreateUnorderedAccessView(r, nullptr, &v, h);
        }
    }

    // Once (on the network's setting-up thread): the passes, the pictures, the weights from <dir>smfg-flow.bin. field and
    // trust: msm_ai.h's textures (640x360, R16G16B16A16 / R16G16, unordered access, at rest NON_PIXEL_SHADER_RESOURCE).
    static bool Start(ID3D12Resource *field, ID3D12Resource *trust, const std::wstring &dir)
    {
        if (g.tried) return g.ok;
        g.tried = true;
        g.field = field; g.trust = trust;
        const double t0 = LatencyNow();
        // The weights.
        std::vector<float> w(size_t(Net::kRows) * 4);
        {
            FILE *f = nullptr;
            if (_wfopen_s(&f, (dir + L"smfg-flow.bin").c_str(), L"rb") || !f) return Fail("ai\\smfg-flow.bin is missing");
            const size_t got = fread(w.data(), 16, Net::kRows, f);
            fclose(f);
            if (got != Net::kRows) return Fail("ai\\smfg-flow.bin is not the one this engine reads");
        }
        // The passes.
        D3D12_DESCRIPTOR_RANGE ranges[2] = {};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; ranges[0].NumDescriptors = 7;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; ranges[1].NumDescriptors = 6; ranges[1].OffsetInDescriptorsFromTableStart = 7;
        D3D12_ROOT_PARAMETER params[3] = {};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable.NumDescriptorRanges = 2; params[0].DescriptorTable.pDescriptorRanges = ranges;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 0;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[2].Constants.ShaderRegister = 1;
        params[2].Constants.Num32BitValues = kConstants;
        D3D12_STATIC_SAMPLER_DESC samp = {};
        samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp.MaxLOD = D3D12_FLOAT32_MAX;
        D3D12_ROOT_SIGNATURE_DESC rsd = { 3, params, 1, &samp, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        winrt::com_ptr<ID3DBlob> sig, errors;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, sig.put(), errors.put())) ||
            FAILED(lfCore.device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(g.root.put()))))
            return Fail("its root signature");
        const size_t hlsl = strlen(Net::kHlsl);
        auto make = [&](const char *entry, winrt::com_ptr<ID3D12PipelineState> &into) {
            winrt::com_ptr<ID3DBlob> code, err;
            if (FAILED(CachedCompile(Net::kHlsl, hlsl, "smfg-flow.hlsl", nullptr, nullptr, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                     code.put(), err.put())))
            {
                Trace("[flow] %s did not compile: %s", entry, err ? static_cast<const char *>(err->GetBufferPointer()) : "?");
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
            pd.pRootSignature = g.root.get(); pd.CS = { code->GetBufferPointer(), code->GetBufferSize() };
            return SUCCEEDED(lfCore.device->CreateComputePipelineState(&pd, IID_PPV_ARGS(into.put())));
        };
        if (!make("PrepMain", g.prep)) return Fail("its passes");
        for (size_t i = 0; i < kPasses; ++i) if (!make(Net::kPasses[i].entry, g.pso[i])) return Fail("its passes");
        // The pictures.
        UINT64 bytes = 0;
        for (size_t i = 0; i < kArrays; ++i)
        {
            const auto &a = Net::kArrays[i];
            Pic &p = g.pics[i];
            p.fmt = a.f32 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
            p.slices = a.slices;
            D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT };
            D3D12_RESOURCE_DESC d = {};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = a.w; d.Height = a.h; d.DepthOrArraySize = UINT16(a.slices);
            d.MipLevels = 1; d.Format = p.fmt; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (FAILED(lfCore.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, p.st, nullptr, IID_PPV_ARGS(p.res.put()))))
                return Fail("a picture on the card");
            bytes += UINT64(a.w) * a.h * a.slices * (a.f32 ? 16 : 8);
        }
        // The tables: every pass for each slot of the frame before, then PrepMain's in turn.
        D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, UINT(kPasses * 2 + kPrepTables) * kTable,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
        if (FAILED(lfCore.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(g.heap.put())))) return Fail("its descriptor heap");
        for (int before = 0; before < 2; ++before)
            for (size_t i = 0; i < kPasses; ++i)
                Table(UINT(before * kPasses + i), Net::kPasses[i].srv, Net::kPasses[i].uav, before, nullptr, nullptr);
        // The weights onto the card (constant buffer views of them: 4096 rows of zeros after the last block, in the file).
        {
            D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_DEFAULT }, up = { D3D12_HEAP_TYPE_UPLOAD };
            D3D12_RESOURCE_DESC d = {};
            d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = w.size() * 4; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
            d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            winrt::com_ptr<ID3D12Resource> staging;
            winrt::com_ptr<ID3D12CommandAllocator> alloc;
            winrt::com_ptr<ID3D12GraphicsCommandList> list;
            winrt::com_ptr<ID3D12Fence> fence;
            void *map = nullptr;
            if (FAILED(lfCore.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(g.weights.put()))) ||
                FAILED(lfCore.device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(staging.put()))) ||
                FAILED(staging->Map(0, nullptr, &map)))
                return Fail("its weights on the card");
            memcpy(map, w.data(), w.size() * 4);
            staging->Unmap(0, nullptr);
            if (FAILED(lfCore.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(alloc.put()))) ||
                FAILED(lfCore.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.get(), nullptr, IID_PPV_ARGS(list.put()))) ||
                FAILED(lfCore.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.put()))))
                return Fail("its weights on the card");
            list->CopyBufferRegion(g.weights.get(), 0, staging.get(), 0, w.size() * 4);
            D3D12_RESOURCE_BARRIER b = Barrier(g.weights.get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
            list->ResourceBarrier(1, &b);
            list->Close();
            ID3D12CommandList *lists[] = { list.get() };
            lfCore.direct_queue->ExecuteCommandLists(1, lists);
            HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            lfCore.direct_queue->Signal(fence.get(), 1);
            fence->SetEventOnCompletion(1, done);
            WaitForSingleObject(done, 30000);
            CloseHandle(done);
        }
        g.ok = true;
        Trace("[flow] SMFG Flow Net ready: %zu passes, %.1f MB of pictures, %u weight rows (%.2f s to set up)", kPasses + 1, bytes / 1e6,
              Net::kRows, LatencyNow() - t0);
        return true;
    }

    // The passes of one stage ('A' / 'B': a frame's features into that slot's arrays; 'D': the steps and the field, the
    // frame before in slot `before`), recorded into the engine's list; the pictures' states as each needs them.
    static void Stage(ID3D12GraphicsCommandList *list, char stage, int before)
    {
        ID3D12DescriptorHeap *heaps[] = { g.heap.get() };
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(g.root.get());
        const UINT none[kConstants] = {};
        for (size_t i = 0; i < kPasses; ++i)
        {
            const auto &p = Net::kPasses[i];
            if (p.stage != stage) continue;
            D3D12_RESOURCE_BARRIER b[16];
            UINT n = 0;
            auto to = [&](Pic *pic, D3D12_RESOURCE_STATES st) {
                if (pic && pic->st != st && n < 16) { b[n++] = Barrier(pic->res.get(), pic->st, st); pic->st = st; }
            };
            for (int s = 0; s < 6; ++s) to(Of(p.srv[s], before), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            for (int u = 0; u < 4; ++u) to(Of(p.uav[u], before), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            const bool fields = p.uav[4] == 3000;
            if (fields)
            {
                b[n++] = Barrier(g.field, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                b[n++] = Barrier(g.trust, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            if (n) list->ResourceBarrier(n, b);
            list->SetComputeRootDescriptorTable(0, Gpu(UINT((stage == 'D' ? before : 0) * kPasses + i)));
            list->SetPipelineState(g.pso[i].get());
            if (!p.chunks)
            {
                list->SetComputeRootConstantBufferView(1, g.weights->GetGPUVirtualAddress());
                list->SetComputeRoot32BitConstants(2, kConstants, none, 0);
                list->Dispatch(p.gx, p.gy, p.gz);
            }
            for (unsigned c = 0; c < p.chunks; ++c)
            {
                const auto &ch = Net::kChunks[p.chunk + c];
                const UINT groups[kConstants] = { ch.base, ch.count };
                list->SetComputeRootConstantBufferView(1, g.weights->GetGPUVirtualAddress() + UINT64(ch.row) * 16);
                list->SetComputeRoot32BitConstants(2, kConstants, groups, 0);
                list->Dispatch(p.gx, p.gy, ch.gz);
            }
            if (fields)
            {
                D3D12_RESOURCE_BARRIER back[2] = { Barrier(g.field, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                                                   Barrier(g.trust, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) };
                list->ResourceBarrier(2, back);
            }
        }
    }

    // A real frame (readable as a shader resource) into the network's input and its features into `slot`'s arrays.
    // sw, sh: the picture's size inside 640x360; taps: samples a side; linear: an scRGB frame (msm_ai.h Prep's numbers).
    static void Encode(ID3D12GraphicsCommandList *list, ID3D12Resource *frame, int slot, float sw, float sh, float taps, bool linear)
    {
        Pic &img = g.pics[Net::kImg];
        const UINT table = UINT(kPasses * 2) + (g.prep_at++ % kPrepTables);
        Table(table, nullptr, nullptr, 0, frame, &img);
        ID3D12DescriptorHeap *heaps[] = { g.heap.get() };
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(g.root.get());
        if (img.st != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        {
            D3D12_RESOURCE_BARRIER b = Barrier(img.res.get(), img.st, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->ResourceBarrier(1, &b);
            img.st = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        float k[kConstants] = {};
        k[4] = sw; k[5] = sh; k[6] = float(Net::kNetW); k[7] = float(Net::kNetH);
        k[10] = taps; k[11] = linear ? 1.0f : 0.0f;
        list->SetComputeRootDescriptorTable(0, Gpu(table));
        list->SetComputeRootConstantBufferView(1, g.weights->GetGPUVirtualAddress());
        list->SetComputeRoot32BitConstants(2, kConstants, k, 0);
        list->SetPipelineState(g.prep.get());
        list->Dispatch((Net::kNetW + 7) / 8, (Net::kNetH + 7) / 8, 1);
        Stage(list, slot ? 'B' : 'A', 0);
    }

    // The steps and the field: the frame before's features in slot `before`, the frame after's in the other.
    static void Decode(ID3D12GraphicsCommandList *list, int before)
    {
        Stage(list, 'D', before);
    }
}
