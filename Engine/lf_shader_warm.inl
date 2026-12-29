// lf_shader_warm.inl - the shaders this run will need, compiled on background
// threads from the worker's first moment (round 24; lf_shader_cache.inl).
//
// The card, NGX and the network take about 1.3 s to come up, and none of it
// keeps the processor busy - that time now compiles, at below-normal priority,
// what LIVE FLOW otherwise compiled inside its first frames: the Denoiser, the
// finish, the rim reduction, the still check, Flow Super Resolution, the
// capture's own small passes, and FLOW MFG's kernels and motion estimate when
// FLOW MFG is asked for. From the cache files (every start after the first) it
// is a few milliseconds.
//
// Each job is exactly the call its feature makes (same source, entry point,
// profile and flags), so the feature finds it done - or, if it asks while a
// job is still running, waits for that job instead of compiling it twice.

struct ShaderJob
{
    const char *source;
    size_t size;
    const char *name;
    const char *entry;
    UINT flags;
    const char *target = "cs_5_0";
};

// SMFG's passes (msm_fg.h, MsmReady): those every way of it has, then the light form's (1.1.5) - the drawing before it and the selector
// that works on that are compiled only where they are asked for (tune light=0, a card without the light form).
static void ShaderWarmMsm(std::vector<ShaderJob> &jobs)
{
    const UINT o3 = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    for (const char *entry : { "SearchMain", "RefineMain", "RelaxMain", "FarMain", "SubpelMain", "FillMain", "LargeMain", "MarkMain", "CrossMain",
                                "CrossSplatMain", "LumaMain", "HalveMain", "ClearMain" })
        jobs.push_back({ kMsmHlsl, sizeof(kMsmHlsl) - 1, "msm-fg.hlsl", entry, o3 });
    for (const MsmLightEntry &light : kMsmLightEntries)
        jobs.push_back({ kMsmHlsl, sizeof(kMsmHlsl) - 1, "msm-fg.hlsl", light.entry, o3, light.target });
}

// 1.1.5: SMAI 1.2's (msm_ai12.h) - while SMAI is the generator, and with every other for the cache.
static void ShaderWarmTwelve(std::vector<ShaderJob> &jobs)
{
    const UINT o3 = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    jobs.push_back({ msmai::kTwelveFieldHlsl, sizeof(msmai::kTwelveFieldHlsl) - 1, "smai12-field.hlsl", "FieldMain", o3 });
    const std::string &source = msmai::TwelveSource();
    for (const auto &pass : msmai::kTwelveEntries) jobs.push_back({ source.data(), source.size(), "msm-ai12.hlsl", pass.entry, o3, pass.target });
    for (const char *entry : msmai::kStraightEntries) jobs.push_back({ msmai::kStraightHlsl, sizeof(msmai::kStraightHlsl) - 1, "smai12-net.hlsl", entry, o3 });
}

static void ShaderWarmStart()
{
    static std::vector<ShaderJob> *jobs = new std::vector<ShaderJob>();
    static std::atomic<size_t> *next = new std::atomic<size_t>(0);
    static std::atomic<bool> *stop = new std::atomic<bool>(false);
    const UINT o3 = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    auto add = [&](const char *source, size_t size, const char *name, const char *entry, UINT flags) {
        jobs->push_back({ source, size, name, entry, flags });
    };
    // 1.1.4, SMFG Flow Net (msm_ai 3, msm_flow.h) first of all: its 45 passes are some 150 s of compiler time the very
    // first time (their loops written out) - on these threads, while SMFG makes the frames.
    if (MsmSelected() && smOpt.msm_ai.load() == 3)
    {
        add(smfgflow_engine::kHlsl, sizeof(smfgflow_engine::kHlsl) - 1, "smfg-flow.hlsl", "PrepMain", o3);
        for (const auto &pass : smfgflow_engine::kPasses)
            add(smfgflow_engine::kHlsl, sizeof(smfgflow_engine::kHlsl) - 1, "smfg-flow.hlsl", pass.entry, o3);
    }
    // The motion estimate's first: they are the longest.
    if (NgxSelected() || MotionGiven())
        for (const char *entry : { "FlowCheck", "FlowRefine", "FlowFinal", "FlowCoarse", "FlowSpread", "EstHalf", "EstBase" })
            add(kFlowEstimateHlsl, sizeof(kFlowEstimateHlsl) - 1, "flow_estimate.hlsl", entry, o3);
    if (MsmSelected()) ShaderWarmMsm(*jobs);
    if (MsmSelected() && smOpt.msm_ai.load() == 1) ShaderWarmTwelve(*jobs);
    add(kUpscaleHlsl, sizeof(kUpscaleHlsl) - 1, "upscale.hlsl", "ScaleMain", o3);
    add(kUpscaleHlsl, sizeof(kUpscaleHlsl) - 1, "upscale.hlsl", "SharpMain", o3);
    add(kUpscaleHlsl, sizeof(kUpscaleHlsl) - 1, "upscale.hlsl", "AnimePushMain", o3);
    add(kUpscaleHlsl, sizeof(kUpscaleHlsl) - 1, "upscale.hlsl", "AnimeGradMain", o3);
    // (Round 88k: SMSR 1.0's five passes when it is the Upscaler - about ten seconds the first time, a frozen picture
    // were they compiled at its first frame.)
    if (smOpt.upscaler.load() == 5)
        for (const char *entry : { "SmsrBody0Main", "SmsrBody1Main", "SmsrBody2Main", "SmsrTailMain", "SmsrHeadMain" })
            add(kSmsrHlsl, sizeof(kSmsrHlsl) - 1, "smsr.hlsl", entry, o3);
    add(kHdrInHlsl, sizeof(kHdrInHlsl) - 1, "lf-order.hlsl", "CSMain", 0);
    add(kLumaHlsl, sizeof(kLumaHlsl) - 1, "lf-luma.hlsl", "CSMain", 0);
    if (!MsmSelected()) add(kOfaGrow, sizeof(kOfaGrow) - 1, nullptr, "CSMain", o3);
    if (HdrSwitchOn()) add(kHdrOutHlsl, sizeof(kHdrOutHlsl) - 1, "lf-hdr-out", "CSMain", 0);

    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    const unsigned threads = std::clamp(cores / 2, 1u, 6u);
    static std::atomic<unsigned> *left = new std::atomic<unsigned>(threads);
    static const auto started = std::chrono::steady_clock::now();
    atexit([] { stop->store(true); });
    for (unsigned t = 0; t < threads; ++t)
    {
        try
        {
            std::thread([] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                for (;;)
                {
                    if (stop->load()) return;
                    const size_t at = next->fetch_add(1);
                    if (at >= jobs->size()) break;
                    const ShaderJob &job = (*jobs)[at];
                    ID3DBlob *code = nullptr, *errors = nullptr;
                    CachedCompile(job.source, job.size, job.name, nullptr, nullptr, job.entry, job.target, job.flags, 0,
                                  &code, &errors);
                    if (code) code->Release();
                    if (errors) errors->Release();
                }
                if (left->fetch_sub(1) == 1 && !stop->load())
                {
                    ShaderCacheState &sc = ShaderCache();
                    unsigned compiled = 0, from_file = 0;
                    double seconds = 0.0;
                    {
                        std::lock_guard<std::mutex> hold(sc.lock);
                        compiled = sc.compiled;
                        from_file = sc.hits_file;
                        seconds = sc.compile_seconds;
                    }
                    Trace("[shader] %zu shaders ready in %.2f s (%u from the cache, %u compiled, %.2f s of compiler time)",
                          jobs->size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
                          from_file, compiled, seconds);
                }
            }).detach();
        }
        catch (...)
        {
            left->fetch_sub(1);
        }
    }
}

// Round 84, "--warm-shaders" (the app, once after each update, on a thread of its own): every shader of every generator
// compiled into the cache now and the engine gone - SMFG's took some 13 s the first time it was asked for, and the
// owner's word was that the person must not take that for the app not working. Returns the count; the app shows a
// line while it runs.
static int ShaderWarmAll()
{
    std::vector<ShaderJob> jobs;
    const UINT o3 = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    ShaderWarmMsm(jobs);
    ShaderWarmTwelve(jobs);
    for (const char *entry : { "FlowCheck", "FlowRefine", "FlowFinal", "FlowCoarse", "FlowSpread", "EstHalf", "EstBase" })
        jobs.push_back({ kFlowEstimateHlsl, sizeof(kFlowEstimateHlsl) - 1, "flow_estimate.hlsl", entry, o3 });
    for (const char *entry : { "ScaleMain", "SharpMain", "AnimePushMain", "AnimeGradMain" })
        jobs.push_back({ kUpscaleHlsl, sizeof(kUpscaleHlsl) - 1, "upscale.hlsl", entry, o3 });
    jobs.push_back({ kHdrInHlsl, sizeof(kHdrInHlsl) - 1, "lf-order.hlsl", "CSMain", 0 });
    jobs.push_back({ kLumaHlsl, sizeof(kLumaHlsl) - 1, "lf-luma.hlsl", "CSMain", 0 });
    jobs.push_back({ kOfaGrow, sizeof(kOfaGrow) - 1, nullptr, "CSMain", o3 });
    jobs.push_back({ kHdrOutHlsl, sizeof(kHdrOutHlsl) - 1, "lf-hdr-out", "CSMain", 0 });
    std::atomic<size_t> next{0};
    const unsigned threads = std::clamp(std::max(1u, std::thread::hardware_concurrency()) / 2, 1u, 6u);
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back([&] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            for (size_t at; (at = next.fetch_add(1)) < jobs.size();)
            {
                ID3DBlob *code = nullptr, *errors = nullptr;
                CachedCompile(jobs[at].source, jobs[at].size, jobs[at].name, nullptr, nullptr, jobs[at].entry, jobs[at].target, jobs[at].flags, 0, &code, &errors);
                if (code) code->Release();
                if (errors) errors->Release();
            }
        });
    for (auto &t : pool) t.join();
    return static_cast<int>(jobs.size());
}
