// aml_layer.h - round 74, MFG SUPER MOTION for Linux: Adaptive Motion Learning and the wide look for a fast turn, the
// Windows engine's own files (Engine\sm_learn.inl, sm_guard.inl, sm_wide.h) built into the layer as they are.
// What those files lean on in the engine is given here, small:
//   - smOpt: the four options they read (aml, game, aml_flow, aml_guide) and the guard's (off);
//   - Trace (the layer's log), Status (its word kept for the status file), BannerSay (no lines on the game here -
//     the study goes on unseen, as with "Study guide" off on Windows);
//   - the small luma of the newest real frame (lfLuma, 320 across as the Windows capture makes it), and the blocks'
//     word of where the picture went (g_fg_prior) that sm_guard.inl fills.
// The layer hands each real frame's luma in a few frames late (read back from the card with no wait) with the moment
// the game presented it: AmlFrame. What the generator is told comes out of AmlExpect and AmlHud.
#pragma once
#include "aml_compat.h"
#include <atomic>
#include <climits>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <vector>

static void Log(const char *format, ...);

static struct
{
    std::atomic<int> aml{0}, game{0}, aml_flow{1}, aml_guide{0}, guard{0};
} smOpt;
static std::atomic<int> g_learn_flow{0};

static void Trace(const char *format, ...)
{
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    Log("%s", line);
}

// The engine's lines to the app ("@aml learning 40"): the last one, for the status file.
static std::mutex g_aml_said_lock;
static std::string g_aml_said = "off";
static void Status(const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (strncmp(line, "@aml ", 5) == 0)
    {
        std::lock_guard<std::mutex> hold(g_aml_said_lock);
        g_aml_said = line + 5;
    }
}
static void BannerSay(const wchar_t *, const wchar_t *) {}

static struct { const BYTE *view = nullptr; UINT w = 0, h = 0; bool mapped = false; } lfLuma;
static struct { bool luma_ok = false; } lfCap;
static struct { bool ready = false; } g_rebuild;
struct RebuildPrior
{
    static constexpr int kAcross = 6, kDown = 4;
    float moved[kAcross * kDown][2] = {};
};
static RebuildPrior g_fg_prior;

#include "sm_guard.inl"
#include "sm_learn.inl"

// One real frame's luma (w x h, a byte a pixel), the moment the game presented it, and whether it follows the one
// before (false after a pause, at the first frame): the block count, the wide look, and what AML learns from it.
static void AmlFrame(const unsigned char *luma, int w, int h, double stamp, bool follows)
{
    lfLuma.view = luma; lfLuma.w = static_cast<UINT>(w); lfLuma.h = static_cast<UINT>(h); lfLuma.mapped = true;
    lfCap.luma_ok = true;
    GuardTooFast(!follows);
    LearnLooked(luma, w, h, stamp);
    LearnFrame(stamp, !follows, g_fg_prior.moved, RebuildPrior::kAcross * RebuildPrior::kDown);
    LearnSeen(luma, w, h);
    lfLuma.mapped = false;
}

// Where the picture as a whole goes in the pair at hand, pixels of a picture `full_w` wide: AML's word (the hand,
// under the game's delay), else the wide look's of the last pair seen (a fast turn going on). False: none.
static bool AmlExpect(unsigned full_w, float &x, float &y)
{
    float across = 0.0f, down = 0.0f;
    if (LearnExpect(across, down) || GuardWideShift(across, down)) { x = across * full_w; y = down * full_w; return true; }
    return false;
}
