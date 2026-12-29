// sm_front.inl - the graphics driver told that the output window is the one in front (round 51).
//
// VRR "not reaching the screen" on most users' PCs (GitHub #7, #27, #28, #30 - G-SYNC on for windowed programs, the
// driver's own indicator saying "VRR Requested: No"): NVIDIA's driver lets the screen follow a window's frames only
// when that window is the one in front - and the output window never is: it lets clicks through to the game, which
// keeps the keyboard and the focus. A user found it (Discord, "Evil Quaint") and showed it working by having the
// driver's question - GetForegroundWindow - answered with the output window. The same answer ends the driver's
// "Background Application Max Frame Rate" holding the engine at 20 FPS (#8).
//
// Done here in the engine's own process only, and only for the driver: the import tables of the modules Windows
// loaded from the driver store (the graphics driver's own - NVIDIA's, AMD's, Intel's user-mode drivers, all of which
// import GetForegroundWindow from user32) are pointed at DriverForeground. Nothing of the game's is touched, and the
// engine's own code - which asks the same question to know whether the game is in front - still gets the true answer.
// While the output window is not shown the true answer is given to the driver too.
//   SM_FRONT=0 leaves the driver's question alone (to compare).

#include <psapi.h>

static int NvVrrSetting(const char **why);     // lf_vrr.inl

namespace front
{
    static std::atomic<HWND> g_ours{nullptr};
    static std::atomic<unsigned> g_asked{0}, g_told{0};
    using ForegroundFn = HWND(WINAPI *)();
    static ForegroundFn g_real = nullptr;

    // 1.1.3 (the owner, American Truck Simulator capped at 50, x2): "VRR" off in the app is off for the driver too. Told
    // the output window was in front, the driver let the screen follow its frames with VRR off ("[vrr] VRR is working"):
    // at x2, 100 frames a second, the screen refreshed 100 times a second, and Windows Graphics Capture - which takes the
    // game's window at the screen's refreshes - lost 3 to 9 of the game's 50 frames a second (x3 and above lost none).
    // With the true answer the screen keeps its fixed rate: 50.6 of 50 taken, two runs (Lossless Scaling with its VRR
    // support off: 50 too).
    // 1.1.6 (GitHub 156: the driver's "Background Application Max Frame Rate" - 20 there - holding the output again, which
    // it had not in 1.1.2): with VRR off the true answer is given only where it is of use, where the driver lets the
    // screen follow a window's frames at all: G-SYNC on "for windowed and full screen mode" (lf_vrr.inl, NvVrrSetting).
    // Where it is off or for full screen only - there the app has VRR off by itself - nothing could follow our frames,
    // and the driver is told the output window is in front, as in 1.1.2.
    // Where it is on and VRR was turned off by hand, a driver that holds the frames back shows it (Presented, below),
    // and is told so then: a screen that follows our frames rather than an output held at 20.
    static std::atomic<int> g_windowed{-1};         // G-SYNC reaches a window: 1, not: 0; -1: not known (another card's driver)
    static std::atomic<bool> g_held{false};
    static double g_waited = 0.0;                   // what the presenter waited for the screen before a Present (lf_dlssg.inl, waitForPresent)
    static HWND WINAPI DriverForeground()
    {
        const HWND real = g_real ? g_real() : nullptr;
        ++g_asked;
        if (smOpt.vrr.load() == 0 && g_windowed.load() != 0 && !g_held.load()) return real;
        const HWND ours = g_ours.load();
        if (ours != nullptr && real != ours && IsWindowVisible(ours)) { ++g_told; return ours; }
        return real;
    }

    static bool Wanted()
    {
        char v[8] = {};
        return !(GetEnvironmentVariableA("SM_FRONT", v, sizeof(v)) > 0 && v[0] == '0');
    }

    // After each Present (whichever thread presents): `least` is the shortest step that is not the screen's own turn. A
    // limiter's mark, second after second: Present and the wait before it take most of the time, and no two frames come
    // closer than the limit lets them. Measured (SM_DIAG=1, SMFG x2 of 60): 2% of the time as ever, 0 - 1% under a card
    // that is far behind, 93 - 99% under a limit of 20 and of 60.
    static void Presented(double called, double returned, double least)
    {
        static double since = 0.0, last = 0.0, held = 0.0, closest = 1.0;
        static int steps = 0, seconds = 0;
        const double step = returned - last, waited = g_waited;
        last = returned;
        g_waited = 0.0;
        if (smOpt.vrr.load() != 0 || g_windowed.load() == 0 || g_held.load() || !g_real || g_ours.load() == nullptr) { since = 0.0; return; }
        if (since <= 0.0 || step > 0.5) { since = returned; held = 0.0; closest = 1.0; steps = seconds = 0; return; }    // the first, or after a pause
        ++steps;
        held += returned - called + waited;
        closest = std::min(closest, step);
        const double span = returned - since;
        if (span < 1.0) return;
        const double mean = span / steps;
        static const bool diag = [] { char v[4] = {}; return GetEnvironmentVariableA("SM_DIAG", v, sizeof(v)) > 0 && v[0] == '1'; }();
        if (diag) Trace("[diag] presents: %d in %.2f s, %.0f%% of it inside Present, the closest two %.1f ms apart, %.1f on average", steps, span, 100.0 * held / span, closest * 1000.0, mean * 1000.0);
        seconds = held > 0.5 * span && closest > least && closest > 0.5 * mean ? seconds + 1 : 0;
        since = returned; held = 0.0; steps = 0;
        const double beat = closest;
        closest = 1.0;
        if (seconds < 3) return;
        g_held = true;
        Trace("[front] something holds the output at %.0f frames a second (the graphics driver's limit for programs in the background?) - "
              "the driver is told the output window is in front from here on, with VRR off too", 1.0 / beat);
    }

    // The module's import entries that hold user32's GetForegroundWindow, pointed at DriverForeground. How many.
    static int PatchModule(HMODULE module)
    {
        auto *base = reinterpret_cast<unsigned char *>(module);
        auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
        auto *nt = reinterpret_cast<IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
        const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (dir.VirtualAddress == 0 || dir.Size == 0) return 0;
        int patched = 0;
        for (auto *imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); imp->Name != 0; ++imp)
        {
            if (imp->FirstThunk == 0) continue;
            for (auto *slot = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imp->FirstThunk); slot->u1.Function != 0; ++slot)
            {
                // (By the address it holds - the import may name user32 or one of Windows' API sets.)
                if (slot->u1.Function != reinterpret_cast<ULONG_PTR>(g_real)) continue;
                DWORD was = 0;
                if (!VirtualProtect(&slot->u1.Function, sizeof(ULONG_PTR), PAGE_READWRITE, &was)) continue;
                slot->u1.Function = reinterpret_cast<ULONG_PTR>(&DriverForeground);
                VirtualProtect(&slot->u1.Function, sizeof(ULONG_PTR), was, &was);
                ++patched;
            }
        }
        return patched;
    }

    // The driver's modules loaded so far (called once the output window's swap chain is made - the user-mode drivers
    // are in by then; again for a later one: a module already pointed here is passed over).
    static void Hook(HWND output)
    {
        g_ours = output;
        if (!Wanted()) return;
        if (!g_real) g_real = reinterpret_cast<ForegroundFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetForegroundWindow"));
        if (!g_real) return;
        // (Is G-SYNC on for windows - asked once, beside everything else: reading the driver's settings takes 0.2 s.
        // SM_TEST_WINDOWED=0 / 1, tests: as if it were not / were.)
        static bool asked = false;
        if (!asked)
        {
            asked = true;
            std::thread([] {
                const char *why = "a test";
                char test[4] = {};
                const int on = GetEnvironmentVariableA("SM_TEST_WINDOWED", test, sizeof(test)) > 0 ? test[0] - '0' : NvVrrSetting(&why);
                g_windowed = on;
                if (on == 0) Trace("[front] G-SYNC does not reach a window on this PC (%s): the driver is told the output window is in front with VRR off too", why);
            }).detach();
        }
        static std::set<std::wstring> done;
        HMODULE modules[1024];
        DWORD bytes = 0;
        if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &bytes)) return;
        const HMODULE self = GetModuleHandleW(nullptr);
        for (DWORD i = 0; i < bytes / sizeof(HMODULE); ++i)
        {
            if (modules[i] == self) continue;
            wchar_t path[MAX_PATH] = {};
            if (!GetModuleFileNameW(modules[i], path, MAX_PATH)) continue;
            std::wstring lower(path);
            for (auto &c : lower) c = static_cast<wchar_t>(towlower(c));
            if (lower.find(L"\\driverstore\\") == std::wstring::npos || done.count(lower)) continue;
            done.insert(lower);
            const int n = PatchModule(modules[i]);
            if (n > 0)
            {
                const wchar_t *name = wcsrchr(path, L'\\');
                Trace("[front] %ls: the graphics driver is told the output window is in front (VRR, its background frame limit)",
                      name ? name + 1 : path);
            }
        }
    }

    // The output window gone: the driver gets the true answer again.
    static void Release() { g_ours = nullptr; }

    // For the log, once in a while: how often the driver asked, and was told ours.
    static void Tell()
    {
        static ULONGLONG last = 0;
        const ULONGLONG now = GetTickCount64();
        if (!g_real || now - last < 30000) return;
        last = now;
        const unsigned asked = g_asked.exchange(0), told = g_told.exchange(0);
        if (asked) Trace("[front] the graphics driver asked which window is in front %u times - the output window %u of them", asked, told);
    }
}
