// lf_fsr4.inl - 1.1.4 (the owner: "FSR 4 upscaler, working as DLSS 5 and the other upscalers do"): AMD FidelityFX
// Super Resolution 4 on the picture as it is taken, upscaler kind 8. AMD's own libraries (FSR SDK 2.4 - Engine\
// third_party\ffx for the API, the signed amd_fidelityfx_loader_dx12.dll and amd_fidelityfx_upscaler_dx12.dll
// (FSR Upscaling 4.1.2) beside the engine in fsr\) are called through the FidelityFX API; nothing of FSR is built here.
//
// Where it runs: as DLSS 5 does (lf_dlss5.inl, Dlss5Run) - in the loop, on each real frame, the picture itself, before
// the generator: every frame in between is made from what FSR made, and the engine's own scaler takes it to the
// screen as with any upscaler (the window made borderless as always). FSR is a temporal upscaler: it is given the
// motion DLSS 5 is given (the engine's own estimate between this frame and the one before - dlss5::PrepareDlss5Motion,
// pixels, from the frame to the one before it), a flat depth, and its history goes on from frame to frame (reset at a
// scene cut or a new picture size). It works at the picture's own size (native AA - FSR's reconstruction of the frame).
//
// FSR 4's network runs on AMD's Radeon RX 9000 and RX 6000 / 7000 cards and the newest Ryzen AI graphics (SDK 2.4);
// on any other card the library offers FSR 3.1 only: then the engine says so once and the picture goes on as taken
// (the engine's own scaler, as "FSR 1.0"). (SM_FSR_ANY=1, tests: FSR 3.1 taken too - the calls tried on any card.)

#include "third_party/ffx/dx12/ffx_api_dx12.h"
#include "third_party/ffx/ffx_upscale.h"

static struct FsrState
{
    HMODULE loader = nullptr;
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;
    bool failed = false;                 // no FSR 4 here (this run): the picture goes on as taken
    ffxContext context = nullptr;
    UINT w = 0, h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D12Resource *color = nullptr;     // the frame as taken (NON_PIXEL_SHADER_RESOURCE at rest)
    ID3D12Resource *depth = nullptr;     // flat (zeros), R32_FLOAT
    ID3D12Resource *out = nullptr;       // FSR's frame (UNORDERED_ACCESS at rest)
    UINT64 last_fence = 0;
    LARGE_INTEGER last = {};
    char version[32] = "";
    bool told = false;
} g_fsr;

static bool Fsr4Wanted()
{
    return smOpt.upscaler.load() == 8 && !g_fsr.failed;
}

static void FsrMessage(uint32_t type, const wchar_t *message)
{
    if (!message) return;
    char text[512] = {};
    WideCharToMultiByte(CP_UTF8, 0, message, -1, text, sizeof(text) - 1, nullptr, nullptr);
    Trace("[fsr] %s: %s", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

static void FsrRelease(ID3D12Resource *&r)
{
    if (r) { r->Release(); r = nullptr; }
}

static void FsrCloseTargets()
{
    if (g_fsr.context && g_fsr.destroy) g_fsr.destroy(&g_fsr.context, nullptr);
    g_fsr.context = nullptr;
    FsrRelease(g_fsr.color);
    FsrRelease(g_fsr.depth);
    FsrRelease(g_fsr.out);
    g_fsr.w = g_fsr.h = 0;
}

static void FsrFail(const char *why)
{
    Trace("[fsr] unavailable: %s - the picture goes on as taken (the engine's own scaler)", why);
    FsrCloseTargets();
    g_fsr.failed = true;
}

// The FidelityFX loader beside the engine (fsr\), once.
static bool FsrLoad()
{
    if (g_fsr.loader) return true;
    if (g_fsr.failed) return false;
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (auto slash = wcsrchr(path, L'\\')) *(slash + 1) = 0;
    const std::wstring folder = std::wstring(path) + L"fsr\\";
    // (The loader looks for the upscaler by its name where Windows looks for any library - beside the program, not
    // beside itself: taken first from its own path, the loader finds it loaded already.)
    LoadLibraryExW((folder + L"amd_fidelityfx_upscaler_dx12.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    g_fsr.loader = LoadLibraryExW((folder + L"amd_fidelityfx_loader_dx12.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_fsr.loader) { FsrFail("amd_fidelityfx_loader_dx12.dll not found beside the engine"); return false; }
    g_fsr.create = reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(g_fsr.loader, "ffxCreateContext"));
    g_fsr.destroy = reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(g_fsr.loader, "ffxDestroyContext"));
    g_fsr.query = reinterpret_cast<PfnFfxQuery>(GetProcAddress(g_fsr.loader, "ffxQuery"));
    g_fsr.dispatch = reinterpret_cast<PfnFfxDispatch>(GetProcAddress(g_fsr.loader, "ffxDispatch"));
    if (!g_fsr.create || !g_fsr.destroy || !g_fsr.query || !g_fsr.dispatch) { FsrFail("the FidelityFX loader has not the calls it should"); return false; }
    // Which FSRs the library offers this card: 4.x where its network runs, else 3.1 and older only.
    uint64_t count = 16, ids[16] = {};
    const char *names[16] = {};
    ffxQueryDescGetVersions versions = {};
    versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    versions.device = lfCore.device;
    versions.outputCount = &count;
    versions.versionIds = ids;
    versions.versionNames = names;
    bool four = false;
    if (g_fsr.query(nullptr, &versions.header) == FFX_API_RETURN_OK)
        for (uint64_t i = 0; i < count && i < 16; ++i)
            if (names[i])
            {
                if (i == 0) strncpy_s(g_fsr.version, names[i], _TRUNCATE);
                if (names[i][0] >= '4' && names[i][0] <= '9') four = true;
            }
    static const bool any = [] { char v[4] = {}; return GetEnvironmentVariableA("SM_FSR_ANY", v, 4) > 0 && v[0] == '1'; }();
    if (!four && !any)
    {
        char why[160] = {};
        sprintf_s(why, "this card is offered FSR %s, not FSR 4 (AMD Radeon RX 9000 / 7000 / 6000)", g_fsr.version[0] ? g_fsr.version : "none");
        FsrFail(why);
        return false;
    }
    return true;
}

static ID3D12Resource *FsrTexture(UINT w, UINT h, DXGI_FORMAT format, bool uav, D3D12_RESOURCE_STATES state)
{
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = w; desc.Height = h; desc.DepthOrArraySize = 1; desc.MipLevels = 1;
    desc.Format = format; desc.SampleDesc.Count = 1;
    desc.Flags = uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    ID3D12Resource *r = nullptr;
    // (Committed resources start zeroed: the flat depth needs nothing written.)
    if (FAILED(lfCore.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)))) return nullptr;
    return r;
}

// The context and the textures for a w x h picture of this format, made again when either changes.
static bool FsrTargets(UINT w, UINT h, DXGI_FORMAT format)
{
    if (g_fsr.context && w == g_fsr.w && h == g_fsr.h && format == g_fsr.format) return true;
    CmdDrain();
    g_fsr.last_fence = 0;
    FsrCloseTargets();
    const bool hdr = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    ffxCreateBackendDX12Desc backend = {};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = lfCore.device;
    ffxCreateContextDescUpscaleVersion api = {};       // (the API this engine was built against)
    api.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    api.header.pNext = &backend.header;
    api.version = FFX_UPSCALER_VERSION;
    ffxCreateContextDescUpscale desc = {};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    desc.header.pNext = &api.header;
    desc.flags = hdr ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
    desc.maxRenderSize = { w, h };
    desc.maxUpscaleSize = { w, h };
    desc.fpMessage = &FsrMessage;
    const ffxReturnCode_t made = g_fsr.create(&g_fsr.context, &desc.header, nullptr);
    if (made != FFX_API_RETURN_OK || !g_fsr.context)
    {
        g_fsr.context = nullptr;
        char why[96] = {};
        sprintf_s(why, "the upscaler's context was refused (%u)", made);
        FsrFail(why);
        return false;
    }
    g_fsr.color = FsrTexture(w, h, format, false, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    g_fsr.depth = FsrTexture(w, h, DXGI_FORMAT_R32_FLOAT, false, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    g_fsr.out = FsrTexture(w, h, format, true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (!g_fsr.color || !g_fsr.depth || !g_fsr.out) { FsrFail("its textures could not be made (this picture format)"); return false; }
    // (The engine's own motion estimate, as DLSS 5 has it, at the picture's size.)
    if (!dlss5::EnsureShaders() || !dlss5::EnsureMotionTargets(w, h)) { FsrFail("the motion estimate could not be made ready"); return false; }
    g_fsr.w = w; g_fsr.h = h; g_fsr.format = format;
    Trace("[fsr] FSR %s on the picture as taken: %ux%u, the engine's own motion, history kept%s", g_fsr.version, w, h, hdr ? " (HDR)" : "");
    return true;
}

// The picture of a real frame made by FSR, in place. False only when the card was lost (the caller ends then); FSR
// not there leaves the picture as taken.
static bool Fsr4Run(Pipeline &pipe, bool reset, bool wait_gpu)
{
    if (!Fsr4Wanted() || !pipe.picture.gpu_tex) return true;
    if (!FsrLoad()) return true;
    const D3D12_RESOURCE_DESC pd = pipe.picture.gpu_tex->GetDesc();
    const UINT w = static_cast<UINT>(pd.Width), h = pd.Height;
    if (w < 64 || h < 64) return true;
    const bool fresh = !g_fsr.context || w != g_fsr.w || h != g_fsr.h || pd.Format != g_fsr.format;
    if (!FsrTargets(w, h, pd.Format)) return true;
    if (g_fsr.last_fence)
    {
        if (!AwaitMark(lfCore.timeline, g_fsr.last_fence, 10000)) return false;
        g_fsr.last_fence = 0;
    }
    if (!CmdOpen()) return false;
    // The frame as taken, kept: FSR's colour (and what the motion is found from).
    D3D12_RESOURCE_BARRIER save_in[] = {
        Barrier(pipe.picture.gpu_tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Barrier(g_fsr.color,          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    lfCore.cmd->ResourceBarrier(2, save_in);
    lfCore.cmd->CopyResource(g_fsr.color, pipe.picture.gpu_tex);
    D3D12_RESOURCE_BARRIER save_out[] = {
        Barrier(pipe.picture.gpu_tex, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        Barrier(g_fsr.color,          D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
    };
    lfCore.cmd->ResourceBarrier(2, save_out);
    // Where each pixel was a frame ago (pixels, from this frame to the one before - as DLSS 5 is given it).
    ID3D12Resource *motion = dlss5::PrepareDlss5Motion(g_fsr.color, reset || fresh, false);
    if (!motion) { DropCommands(); FsrFail("no motion field"); return true; }

    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const float delta_ms = g_fsr.last.QuadPart ? float(double(now.QuadPart - g_fsr.last.QuadPart) * 1000.0 / double(freq.QuadPart)) : 16.7f;
    g_fsr.last = now;

    ffxDispatchDescUpscale d = {};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = lfCore.cmd;
    d.color = ffxApiGetResourceDX12(g_fsr.color, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.depth = ffxApiGetResourceDX12(g_fsr.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = ffxApiGetResourceDX12(motion, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.output = ffxApiGetResourceDX12(g_fsr.out, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.jitterOffset = { 0.0f, 0.0f };
    d.motionVectorScale = { 1.0f, 1.0f };
    d.renderSize = { w, h };
    d.upscaleSize = { w, h };
    d.enableSharpening = false;          // (the Sharpness slider, on the way to the screen - as every upscaler)
    d.sharpness = 0.0f;
    d.frameTimeDelta = std::clamp(delta_ms, 1.0f, 100.0f);
    d.preExposure = 1.0f;
    d.reset = reset || fresh;
    d.cameraNear = 0.1f;
    d.cameraFar = 1000.0f;
    d.cameraFovAngleVertical = 1.0f;
    d.viewSpaceToMetersFactor = 1.0f;
    d.flags = g_fsr.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 0u : FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    const ffxReturnCode_t done = g_fsr.dispatch(&g_fsr.context, &d.header);
    if (done != FFX_API_RETURN_OK)
    {
        DropCommands();
        char why[80] = {};
        sprintf_s(why, "the upscaler refused a frame (%u)", done);
        FsrFail(why);
        return true;
    }
    // FSR's frame back into the picture.
    D3D12_RESOURCE_BARRIER copy_in[] = {
        Barrier(g_fsr.out,            D3D12_RESOURCE_STATE_UNORDERED_ACCESS,           D3D12_RESOURCE_STATE_COPY_SOURCE),
        Barrier(pipe.picture.gpu_tex, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    lfCore.cmd->ResourceBarrier(2, copy_in);
    lfCore.cmd->CopyResource(pipe.picture.gpu_tex, g_fsr.out);
    D3D12_RESOURCE_BARRIER copy_out[] = {
        Barrier(g_fsr.out,            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        Barrier(pipe.picture.gpu_tex, D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
    };
    lfCore.cmd->ResourceBarrier(2, copy_out);
    const UINT64 fence = CmdSubmit();
    if (!fence) return false;
    if (!g_fsr.told)
    {
        g_fsr.told = true;
        Trace("[fsr] first frame: %ux%u made by FSR %s", w, h, g_fsr.version);
    }
    if (!wait_gpu) { g_fsr.last_fence = fence; return true; }
    return AwaitMark(lfCore.timeline, fence, 10000);
}
