// layer.cpp - MFG SUPER MOTION for Linux: SMFG frame generation as a Vulkan layer (VK_LAYER_MFGSM_frame_generation).
//
// On Linux a program cannot reliably take another program's window and draw over it (Wayland does not allow it), so
// the generator goes where the frames are made: into the game itself, as a Vulkan layer the Vulkan loader puts between
// the game and the driver. Native Vulkan games and every game run by Proton (DXVK, VKD3D-Proton: DirectX 9 to 12 made
// Vulkan) present through it. It is on for a game when MFGSM=1 is in its environment (Steam: launch options
// "MFGSM=1 %command%"); the app (MFG SUPER MOTION for Linux) installs it and writes its settings.
//
// What it does at each of the game's presents:
//   1. the game's frame is copied into a picture of the layer's own (the frame after);
//   2. SMFG (msm_vk.h - the Windows engine's own generator, its passes made SPIR-V) makes the frames between the last
//      real frame and this one, into pictures of the layer's own;
//   3. a presenter thread of its own shows them, each at its moment plus one delay - the frames between at even steps
//      across the pair (or on an even beat: adaptive), then the real one - so the game's thread is never held for
//      the pacing. For a frame between it takes an image of the game's swapchain (made with more images) only at the
//      frame's moment and copies the frame in: at x6 the game still finds images of its own.
// The game's queue is shared with that thread: every call on it goes through one lock (Vulkan asks it of whoever
// uses a queue from two threads).
//
// Settings: a file of key=value lines (Linux: ~/.config/mfgsm/mfgsm.conf; MFGSM_CONFIG names another), read when a
// swapchain is made and every second after: enabled (1/0), mode (0 fixed: the multiplier; 1 adaptive: the target),
// multiplier (1 off, 2..6), target (adaptive: frames shown a second), flow (25..100, percent), search (0 full, 1 fast);
// 1.1.4: counter (the FPS counter in the frame: 0 off, 1 on, 2 with the frame time line), counter_size (50..200,
// percent), counter_pos (its corner: 0 top left, 1 top right, 2 bottom left, 3 bottom right), scene_cuts (1: no frames
// in between across a cut - videos). Status for the app (~/.cache/mfgsm/status, each second): the game, its FPS, the FPS shown.
// Log: ~/.cache/mfgsm/layer.log (MFGSM_LOG names another).
//
// Built for Linux (CMakeLists.txt: libmfgsm_vk.so) and - for testing on Windows with the same code - as a DLL
// (build-win.cmd: mfgsm_vk.dll, an explicit layer named in VK_INSTANCE_LAYERS).
#include "vk_fns.h"
#include <vulkan/vk_layer.h>
#include "msm_vk.h"
#include "smsr_vk.h"
#include "counter_vk.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#define MFGSM_EXPORT extern "C" __declspec(dllexport)
// (vk_layer.h declares this one already, without dllexport: it is exported by name instead.)
#define MFGSM_NEGOTIATE extern "C"
#pragma comment(linker, "/EXPORT:vkNegotiateLoaderLayerInterfaceVersion")
#pragma comment(lib, "winmm.lib")
#else
#include <unistd.h>
#define MFGSM_EXPORT extern "C" __attribute__((visibility("default")))
#define MFGSM_NEGOTIATE MFGSM_EXPORT
// Round 74: Adaptive Motion Learning and the wide look for a fast turn (aml_layer.h - the Windows engine's own files),
// Linux only. What they include is included here, outside the layer's own names (X11's words that are the engine's
// names put away at once).
#define MFGSM_AML 1
#include "aml_compat.h"
#include <immintrin.h>
#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
#undef Status
#undef None
#undef Bool
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;
static double Now() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

// ---- files: settings, status, log
// A file of the layer's: named by `variable`, or - Linux - in ~/.config/mfgsm (config) or ~/.cache/mfgsm (the XDG
// folders when set); Windows (tests): %LOCALAPPDATA%\mfgsm.
static std::string HomeFile(const char *variable, bool config, const char *name)
{
    if (const char *named = getenv(variable)) if (*named) return named;
#ifdef _WIN32
    const char *base = getenv("LOCALAPPDATA");
    return std::string(base ? base : ".") + "\\mfgsm\\" + name;
#else
    const char *xdg = getenv(config ? "XDG_CONFIG_HOME" : "XDG_CACHE_HOME");
    if (xdg && *xdg) return std::string(xdg) + "/mfgsm/" + name;
    const char *home = getenv("HOME");
    return std::string(home ? home : ".") + (config ? "/.config/mfgsm/" : "/.cache/mfgsm/") + name;
#endif
}
static std::string ConfigPath() { return HomeFile("MFGSM_CONFIG", true, "mfgsm.conf"); }
static std::string StatusPath() { return HomeFile("MFGSM_STATUS", false, "status"); }
static std::string LogPath() { return HomeFile("MFGSM_LOG", false, "layer.log"); }

static void MakeFolderOf(const std::string &file)
{
    std::string part;
    for (size_t i = 0; i < file.size(); ++i)
    {
        const char c = file[i];
        if ((c == '/' || c == '\\') && i > 0)
        {
#ifdef _WIN32
            CreateDirectoryA(file.substr(0, i).c_str(), nullptr);
#else
            mkdir(file.substr(0, i).c_str(), 0755);
#endif
        }
    }
}

static std::mutex g_log_lock;
static void Log(const char *format, ...)
{
    std::lock_guard<std::mutex> hold(g_log_lock);
    static FILE *file = nullptr;
    static bool tried = false;
    if (!tried)
    {
        tried = true;
        const std::string path = LogPath();
        MakeFolderOf(path);
        file = fopen(path.c_str(), "a");
    }
    if (!file) return;
    va_list args;
    va_start(args, format);
    const double now = Now();
    fprintf(file, "%10.3f  ", now - 100000.0 * floor(now / 100000.0));
    vfprintf(file, format, args);
    fprintf(file, "\n");
    fflush(file);
    va_end(args);
}

static std::string ProgramName()
{
#ifdef _WIN32
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    const char *name = strrchr(path, '\\');
    return name ? name + 1 : path;
#else
    // (The process's own name: a Proton game's is its .exe's, where /proc/self/exe is Wine's.)
    char name[256] = {};
    if (FILE *comm = fopen("/proc/self/comm", "r")) { if (fgets(name, sizeof(name), comm)) name[strcspn(name, "\r\n")] = 0; fclose(comm); }
    return name[0] ? name : "game";
#endif
}

#ifdef MFGSM_AML
#include "aml_layer.h"
#endif

struct Settings
{
    bool enabled = true;
    int multiplier = 2;     // 1: off
    int flow = 35;
    int search = 1;         // 1 fast (the app's default), 0 full
    int mode = 0;           // 0 fixed (the multiplier), 1 adaptive (frames shown on an even beat, `target` a second)
    int target = 120;
    int aml = 0;            // round 74: Adaptive Motion Learning (aml_layer.h)
    int aml_flow = 1;       // ... and Adaptive Flow Scale with it
    int game = 0;           // the kind of game picked in the app (the study's steps go by it)
    int smsr = 0;           // round 88n: SMSR 1.0 - the game draws at half the screen's size, the layer makes it whole
    int smsr_strength = 100;    // round 88o: its detail, percent
    int tri = 0;            // round 101: "Triangle Mesh" - SMFG's frames by a mesh of triangles (tri_vk.inl, Engine\msm_tri.h)
    // Round 114: SMT's own numbers from the app's gear, as the Windows engine's tri_* (-1: what the layer has is kept).
    int tri_pitch = -1, tri_rounds = -1, tri_fine = -1, tri_full = -1, tri_home = -1, tri_top = -1, tri_exact = -1, tri_relax = -1;
    // Issue #89: Windows features ported to Linux.
    int smooth = 0, fixed_beat = 1, low_latency = 1, vrr = 0, hdr = 0, screen_limit = 0;
    // 1.1.4: the FPS counter in the frame (counter_vk.h: 0 off, 1 on, 2 with the frame time line; its size, percent;
    // its corner) and "Scene cuts" (GitHub 130: videos - no frames in between across a cut).
    int counter = 0, counter_size = 100, counter_pos = 0, scene_cuts = 0;
};

static Settings ReadSettings()
{
    Settings s;
    FILE *file = fopen(ConfigPath().c_str(), "r");
    if (!file) return s;
    char line[256];
    while (fgets(line, sizeof(line), file))
    {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        const int value = atoi(eq + 1);
        if (strcmp(line, "enabled") == 0) s.enabled = value != 0;
        else if (strcmp(line, "multiplier") == 0) s.multiplier = std::clamp(value, 1, 6);
        else if (strcmp(line, "flow") == 0) s.flow = std::clamp(value, 25, 100);
        else if (strcmp(line, "search") == 0) s.search = value != 0 ? 1 : 0;
        else if (strcmp(line, "mode") == 0) s.mode = value == 1 ? 1 : 0;
        else if (strcmp(line, "target") == 0) s.target = std::clamp(value, 30, 1000);
        else if (strcmp(line, "aml") == 0) s.aml = value != 0 ? 1 : 0;
        else if (strcmp(line, "aml_flow") == 0) s.aml_flow = value != 0 ? 1 : 0;
        else if (strcmp(line, "game") == 0) s.game = std::clamp(value, 0, 7);
        else if (strcmp(line, "smsr") == 0) s.smsr = value != 0 ? 1 : 0;
        else if (strcmp(line, "smsr_strength") == 0) s.smsr_strength = std::clamp(value, 0, 200);
        else if (strcmp(line, "tri") == 0) s.tri = value != 0 ? 1 : 0;
        else if (strcmp(line, "tri_pitch") == 0) s.tri_pitch = value;
        else if (strcmp(line, "tri_rounds") == 0) s.tri_rounds = value;
        else if (strcmp(line, "tri_fine") == 0) s.tri_fine = value;
        else if (strcmp(line, "tri_full") == 0) s.tri_full = value;
        else if (strcmp(line, "tri_home") == 0) s.tri_home = value;
        else if (strcmp(line, "tri_top") == 0) s.tri_top = value;
        else if (strcmp(line, "tri_exact") == 0) s.tri_exact = value;
        else if (strcmp(line, "tri_relax") == 0) s.tri_relax = value;
        else if (strcmp(line, "smooth") == 0) s.smooth = value != 0 ? 1 : 0;
        else if (strcmp(line, "fixed_beat") == 0) s.fixed_beat = value != 0 ? 1 : 0;
        else if (strcmp(line, "low_latency") == 0) s.low_latency = value != 0 ? 1 : 0;
        else if (strcmp(line, "vrr") == 0) s.vrr = value != 0 ? 1 : 0;
        else if (strcmp(line, "hdr") == 0) s.hdr = value != 0 ? 1 : 0;
        else if (strcmp(line, "screen_limit") == 0) s.screen_limit = value != 0 ? 1 : 0;
        else if (strcmp(line, "counter") == 0) s.counter = std::clamp(value, 0, 2);
        else if (strcmp(line, "counter_size") == 0) s.counter_size = std::clamp(value, 50, 200);
        else if (strcmp(line, "counter_pos") == 0) s.counter_pos = std::clamp(value, 0, 3);
        else if (strcmp(line, "scene_cuts") == 0) s.scene_cuts = value != 0 ? 1 : 0;
    }
    fclose(file);
    return s;
}

static long long FileTime(const std::string &path)
{
    struct stat st = {};
    if (stat(path.c_str(), &st) != 0) return -1;
    return static_cast<long long>(st.st_mtime);
}

// ---- what the layer keeps of instances, devices, queues and swapchains
template <typename T> static void *Key(T handle) { return *reinterpret_cast<void **>(handle); }

struct InstanceData
{
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkDestroyInstance destroy = nullptr;
    PFN_vkCreateDevice create_device = nullptr;
    PFN_vkGetPhysicalDeviceFeatures features = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties families = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR surface_caps = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR surface_caps2 = nullptr;
};

struct SwapchainData;

// ---- Round 88n: SMSR 1.0 in play. With "SMSR 1.0" picked in the app, the game is told its window is half the size
// (the surface's currentExtent - a game draws at the size it is told), it draws into pictures of the layer's at that
// size (GetSwapchainImagesKHR), and each present makes its frame twice as large into the real swapchain image, the
// window's own size (SmsrPresent); SMFG and the presenter go on from that image as before. As gamescope's FSR does it -
// a Linux layer has no window of its own to show a small game larger in, as the Windows engine has. A game shown
// fullscreen at 1280x720 on a 2560x1440 screen (DXVK and VKD3D-Proton scale their own picture to the window's size)
// is drawn at its own size and SMSR takes it to the screen's. Only where the size is the window's (X11, XWayland -
// not native Wayland, which leaves it to the game) and both sides are even.
static std::mutex g_smsr_lock;
static std::set<VkPhysicalDevice> g_smsr_cards;          // a game's device made on them (CreateDevice: usable)
static bool SmsrAsked()
{
    static double looked = -10.0;
    static long long when = -2;
    static bool on = false;
    std::lock_guard<std::mutex> hold(g_smsr_lock);
    if (Now() - looked < 1.0) return on;
    looked = Now();
    const long long t = FileTime(ConfigPath());
    if (t != when) { when = t; on = ReadSettings().smsr != 0; }
    return on;
}
static bool SmsrFits(VkExtent2D e)
{
    return e.width != UINT32_MAX && e.width >= 640 && e.height >= 360 && e.width <= 8192 && e.height <= 8192 && e.width % 2 == 0 && e.height % 2 == 0;
}
static VkExtent2D SmsrHalf(VkExtent2D e) { return {e.width / 2, e.height / 2}; }
static void SmsrShrinkCaps(VkPhysicalDevice physical, VkSurfaceCapabilitiesKHR &caps)
{
    if (!SmsrFits(caps.currentExtent) || !SmsrAsked()) return;
    {
        std::lock_guard<std::mutex> hold(g_smsr_lock);
        if (!g_smsr_cards.count(physical)) return;
    }
    const VkExtent2D half = SmsrHalf(caps.currentExtent);
    static uint32_t said_w = 0, said_h = 0;
    if (said_w != caps.currentExtent.width || said_h != caps.currentExtent.height)
    {
        said_w = caps.currentExtent.width; said_h = caps.currentExtent.height;
        Log("[smsr] SMSR 1.1: the game is told its %ux%u window is %ux%u - it draws at that size, the layer makes it whole", said_w, said_h, half.width, half.height);
    }
    caps.currentExtent = half;
    caps.minImageExtent.width = std::min(caps.minImageExtent.width, half.width);
    caps.minImageExtent.height = std::min(caps.minImageExtent.height, half.height);
}

struct DeviceData
{
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    InstanceData *instance = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_vkSetDeviceLoaderData set_loader_data = nullptr;
    PFN_vkQueueSubmit2 submit2 = nullptr, submit2_khr = nullptr;
    PFN_vkQueueBindSparse bind_sparse = nullptr;
    PFN_vkDestroyDevice destroy = nullptr;
    VkFns fns;
    bool usable = false;                        // every call there and storage without format on
    std::vector<VkQueueFamilyProperties> families;
    std::map<VkQueue, uint32_t> queue_family;
    std::map<VkQueue, std::unique_ptr<std::mutex>> queue_lock;
    std::mutex lock;                            // the two maps above
    std::map<VkSwapchainKHR, SwapchainData *> swapchains;
    std::mutex *QueueLock(VkQueue queue)
    {
        std::lock_guard<std::mutex> hold(lock);
        auto &slot = queue_lock[queue];
        if (!slot) slot = std::make_unique<std::mutex>();
        return slot.get();
    }
};

static std::mutex g_lock;
static std::map<void *, InstanceData *> g_instances;
static std::map<void *, DeviceData *> g_devices;
static std::map<VkPhysicalDevice, InstanceData *> g_physical;

static InstanceData *InstanceOf(void *key) { std::lock_guard<std::mutex> hold(g_lock); auto it = g_instances.find(key); return it == g_instances.end() ? nullptr : it->second; }
static DeviceData *DeviceOf(void *key) { std::lock_guard<std::mutex> hold(g_lock); auto it = g_devices.find(key); return it == g_devices.end() ? nullptr : it->second; }

// The format the frames are worked in: the swapchain's own with its colours as numbers (an sRGB one's linear twin -
// the same bits, read and written as they are, as the Windows engine reads its captures).
static VkFormat Twin(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return format;
    }
}

// ---- a swapchain the layer makes frames for
struct PresentItem
{
    uint32_t image = 0;
    VkSemaphore wait = VK_NULL_HANDLE;
    double when = 0.0;          // seconds, Now()'s clock
    bool real = false;
    const MsmImage *from = nullptr;     // a frame between: the layer's picture it is in (the image is taken at its moment)
    int set = -1;
    // Round 88f (GitHub 78: Proton games froze on RADV, native Vulkan ones did not): what the game's own present carried
    // beside its frame - its number (VK_KHR_present_id, id2) and its fence and mode (swapchain maintenance) - given
    // with the layer's present of that frame. DXVK and VKD3D-Proton wait for their frames' numbers to reach the screen
    // (VK_KHR_present_wait); presented without them a strict driver never says so, and the game waits for ever.
    uint64_t present_id = 0, present_id2 = 0;
    bool has_id = false, has_id2 = false;
    VkFence present_fence = VK_NULL_HANDLE;
    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    bool has_mode = false;
    // 1.1.4: a frame between with the FPS counter put on it, at this corner (counter_vk.h).
    bool stamp = false;
    int corner = 0;
    // 1.1.4, "Scene cuts" (GitHub 130): the turns whose small lumas tell whether this pair is across a cut (the frame
    // after's, the frame before's; -1: not looked for), and the pair it is of.
    int cut_turn = -1, cut_prev = -1;
    unsigned pair_id = 0;
};

// (Round 88f: the game's present's own extras, for the layer's present of its frame.)
static void TakeExtras(const VkPresentInfoKHR *info, PresentItem &item)
{
    for (auto *c = reinterpret_cast<const VkBaseInStructure *>(info->pNext); c; c = c->pNext)
    {
        if (c->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR)
        {
            auto *p = reinterpret_cast<const VkPresentIdKHR *>(c);
            if (p->swapchainCount && p->pPresentIds) { item.present_id = p->pPresentIds[0]; item.has_id = true; }
        }
        else if (c->sType == VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR)
        {
            auto *p = reinterpret_cast<const VkPresentId2KHR *>(c);
            if (p->swapchainCount && p->pPresentIds) { item.present_id2 = p->pPresentIds[0]; item.has_id2 = true; }
        }
        else if (c->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT)
        {
            auto *p = reinterpret_cast<const VkSwapchainPresentFenceInfoEXT *>(c);
            if (p->swapchainCount && p->pFences) item.present_fence = p->pFences[0];
        }
        else if (c->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT)
        {
            auto *p = reinterpret_cast<const VkSwapchainPresentModeInfoEXT *>(c);
            if (p->swapchainCount && p->pPresentModes) { item.present_mode = p->pPresentModes[0]; item.has_mode = true; }
        }
    }
}

struct SwapchainData
{
    DeviceData *dev = nullptr;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED, work = VK_FORMAT_UNDEFINED, out_format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent = {};
    std::vector<VkImage> images;
    uint32_t extra = 0;                         // images asked for beyond the game's
    MsmVk msm;
    bool msm_ok = false;
    // The frames between are drawn into pictures of the layer's own, two sets (one pair's are shown while the next
    // pair's are made); [5]: the game's own image drawn again at its beat (adaptive). pending: frames of a set the
    // presenter has still to copy out.
    MsmImage real[2], out[2][6];
    int set = 0;
    std::atomic<int> pending[2]{{0}, {0}};
    int cur = 0;                                // real[cur] is the newest real frame
    bool have_before = false;
    // GPU work: a ring of command buffers, each with its fence.
    static constexpr int kRing = 4;
    VkCommandPool pool = VK_NULL_HANDLE;
    uint32_t pool_family = UINT32_MAX;
    VkCommandBuffer cb[kRing] = {};
    VkFence fence[kRing] = {};
    bool fence_used[kRing] = {};
    int ring = 0;
    // The presenter's own: the copies of the frames between into the images it takes, a ring with their fences.
    static constexpr int kCopies = 16;
    VkCommandPool copy_pool = VK_NULL_HANDLE;
    VkCommandBuffer copy_cb[kCopies] = {};
    VkFence copy_fence[kCopies] = {};
    bool copy_used[kCopies] = {};
    int copy_ring = 0;
    // Semaphores: one an image for "drawn, may be shown" (free again when the image is acquired again), and the
    // presenter's acquire semaphores handed round (the one an image was acquired with is taken back when it is
    // acquired the next time).
    std::vector<VkSemaphore> done, acquired_with;
    std::vector<VkSemaphore> spare;
    // The presenter.
    std::thread presenter;
    std::mutex items_lock;
    std::condition_variable items_wake;
    std::deque<PresentItem> items;
    std::atomic<bool> stop{false};
    // (Round 88h: the swapchain itself - every acquire and present on it, the game's and the presenter's, one at a time:
    // the spec asks it of whoever uses a swapchain from two threads; the presenter is a second thread the game knows
    // nothing of. Taken before a queue's lock, never after.)
    std::mutex chain_lock;
    VkQueue present_queue = VK_NULL_HANDLE;
    std::atomic<VkResult> last_result{VK_SUCCESS};
    // Pacing: the game's presents, their usual gap, and when the last real frame is to be shown.
    double last_call = 0.0, usual = 0.0, last_real_at = 0.0;
    double next_beat = 0.0;                     // adaptive: when the next frame is due
    // 1.1.3 (GitHub 122): what the game takes for a frame by itself - its gaps less the time the layer held it (in its
    // acquire, waiting for an image the presenter's frames hold, and in its present, for the presenter's backlog) -
    // and adaptive's credit of frames between it may add. Adaptive put frames on every beat of `target` the pair
    // spanned: a game that could draw `target` itself on a screen of `target` Hz left no room for them, each one it
    // added held the game, the longer pair spanned more beats, and so on down - 32 of the game's 144 shown on a
    // 144 Hz screen, a game that held 144 alone. Now it adds only as many as the game leaves room for.
    std::atomic<double> held{0.0};
    double held_present = 0.0, own = 0.0, credit = 0.0;
    // Settings and status.
    Settings settings;
    std::string config_path;
    long long config_time = -2;
    double config_looked = 0.0;
    int game_frames = 0, shown_frames = 0, pairs = 0;
    double status_at = 0.0;
    std::string program;
    // Round 74: each real frame's small luma (320 across, as the Windows engine's) for Adaptive Motion Learning and
    // the wide look - the frame halved by blits down to it, read back with the turn's work and taken up when that
    // turn's fence is waited for again (a few frames on: no wait). luma_ok: the card can blit these formats.
    bool luma_ok = false;
    uint32_t luma_w = 0, luma_h = 0;
    std::vector<MsmImage> luma_steps;            // the halvings, the last one luma_w x luma_h (RGBA, 8 bits)
    VkBuffer luma_buffer[kRing] = {};
    VkDeviceMemory luma_memory[kRing] = {};
    unsigned char *luma_mapped[kRing] = {};
    bool luma_pending[kRing] = {}, luma_follows[kRing] = {};
    double luma_stamp[kRing] = {};
    std::vector<unsigned char> luma;
    // Round 88n, SMSR 1.0 in play: the game's own pictures at half the size (what GetSwapchainImagesKHR gives it), a
    // semaphore an image for "made whole", and SMSR's passes with their command buffers (a pool of their own: the
    // game's present thread records them).
    bool smsr = false, smsr_tried = false, smsr_vk_ok = false, smsr_told = false;
    bool smsr_asked = false;                    // SMSR picked when the swapchain was made (a change since: SUBOPTIMAL, once)
    VkExtent2D game_extent = {};
    std::vector<MsmImage> virt;
    std::vector<VkSemaphore> smsr_done;
    SmsrVk smsr_vk;
    VkCommandPool smsr_pool = VK_NULL_HANDLE;
    uint32_t smsr_family = UINT32_MAX;
    static constexpr int kSmsrRing = 4;
    VkCommandBuffer smsr_cb[kSmsrRing] = {};
    VkFence smsr_fence[kSmsrRing] = {};
    bool smsr_used[kSmsrRing] = {};
    int smsr_ring = 0;
    // 1.1.4: the FPS counter in the frame (counter_vk.h). Counted where the frames are shown - every present (shown),
    // every real frame's (base) - over the last second in quarter-second steps, as the Windows engine counts; with
    // "Advanced", the gaps between the presents (ms) for the line. The card is drawn by the game's thread when what it
    // says changes. `alone`: the game's frames when no frames are made (frame generation off) - the card put on by a
    // submit of its own before the game's present.
    VkColorSpaceKHR space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    CounterVk counter;
    bool counter_tried = false, counter_drawn = false;
    std::atomic<unsigned> counted_shown{0}, counted_real{0};
    unsigned quarter_shown[4] = {}, quarter_real[4] = {};
    double quarter_span[4] = {}, quarter_since = 0.0;
    unsigned quarter_at = 0, quarters = 0;
    int base_fps = -1, shown_fps = -1;
    CounterCard card;
    uint64_t card_key = 0;
    double card_at = 0.0;
    std::atomic<bool> gaps_wanted{false};
    std::mutex gaps_lock;
    std::deque<float> gaps;
    double gaps_last = 0.0;
    static constexpr int kAlone = 4;
    VkCommandPool alone_pool = VK_NULL_HANDLE;
    uint32_t alone_family = UINT32_MAX;
    VkCommandBuffer alone_cb[kAlone] = {};
    VkFence alone_fence[kAlone] = {};
    bool alone_used[kAlone] = {};
    int alone_ring = 0;
    // 1.1.4, "Scene cuts": the turn whose small luma is the real frame before's (-1: none), the pairs' number, the pair
    // the presenter last looked at and what it found, and "the generator starts fresh" for the game's next pair.
    int luma_prev_turn = -1;
    unsigned pair_serial = 0, cut_pair = 0;
    bool cut_now = false, cuts_told = false;
    double cut_said = 0.0;
    std::atomic<bool> forget_next{false};
};

// (1.1.4: a present counted for the FPS counter - and with "Advanced", its gap from the one before.)
static void CounterCount(SwapchainData *s, bool real)
{
    s->counted_shown.fetch_add(1, std::memory_order_relaxed);
    if (real) s->counted_real.fetch_add(1, std::memory_order_relaxed);
    if (!s->gaps_wanted.load(std::memory_order_relaxed)) return;
    const double now = Now();
    std::lock_guard<std::mutex> hold(s->gaps_lock);
    if (s->gaps_last > 0.0 && now - s->gaps_last < 0.5)
    {
        s->gaps.push_back(static_cast<float>((now - s->gaps_last) * 1000.0));
        while (s->gaps.size() > static_cast<size_t>(CounterCard::kGaps)) s->gaps.pop_front();
    }
    s->gaps_last = now;
}

static void Present(SwapchainData *s, const PresentItem &item)
{
    DeviceData *d = s->dev;
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = item.wait ? 1 : 0;
    pi.pWaitSemaphores = &item.wait;
    pi.swapchainCount = 1; pi.pSwapchains = &s->swapchain; pi.pImageIndices = &item.image;
    // (Round 88f: the game's own extras with its frame - TakeExtras.)
    VkPresentIdKHR id = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR, nullptr, 1, &item.present_id};
    VkPresentId2KHR id2 = {VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, nullptr, 1, &item.present_id2};
    VkSwapchainPresentFenceInfoEXT fence = {VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT, nullptr, 1, &item.present_fence};
    VkSwapchainPresentModeInfoEXT mode = {VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT, nullptr, 1, &item.present_mode};
    const void *chain = nullptr;
    if (item.has_id) { id.pNext = chain; chain = &id; }
    if (item.has_id2) { id2.pNext = chain; chain = &id2; }
    if (item.present_fence) { fence.pNext = chain; chain = &fence; }
    if (item.has_mode) { mode.pNext = chain; chain = &mode; }
    pi.pNext = chain;
    VkResult r;
    {
        std::lock_guard<std::mutex> chain(s->chain_lock);
        std::lock_guard<std::mutex> hold(*d->QueueLock(s->present_queue));
        r = d->fns.vkQueuePresentKHR(s->present_queue, &pi);
    }
    if (r != VK_SUCCESS) s->last_result = r;
    ++s->shown_frames;
    CounterCount(s, item.real);
    // MFGSM_TRACE=<file> (tests): each present - when it was made, when it was meant for, real or between.
    static FILE *trace = [] { const char *path = getenv("MFGSM_TRACE"); return path && *path ? fopen(path, "w") : nullptr; }();
    if (trace) { fprintf(trace, "%.6f %.6f %c\n", Now(), item.when, item.real ? 'R' : 'm'); fflush(trace); }
}

static void SleepUntil(double when)
{
    for (;;)
    {
        const double left = when - Now();
        if (left <= 0.0) return;
        if (left > 0.002) std::this_thread::sleep_for(std::chrono::microseconds(static_cast<long long>((left - 0.0015) * 1e6)));
        else std::this_thread::yield();
    }
}

static bool TakeAndDraw(SwapchainData *s, PresentItem &item);
#ifdef MFGSM_AML
static bool SceneCut(SwapchainData *s, const PresentItem &item);
#endif

static void PresenterLoop(SwapchainData *s)
{
#ifdef _WIN32
    timeBeginPeriod(1);
#endif
    for (;;)
    {
        PresentItem item;
        {
            std::unique_lock<std::mutex> hold(s->items_lock);
            s->items_wake.wait(hold, [&] { return s->stop.load() || !s->items.empty(); });
            if (s->items.empty()) break;
            item = s->items.front();
            s->items.pop_front();
        }
        // A frame between: an image taken and the frame copied in a little before its moment (an image is held only
        // from then until it has been on the screen - the game's own are never short of one).
        if (item.from)
        {
            SleepUntil(item.when - 0.003);
#ifdef MFGSM_AML
            // (1.1.4, "Scene cuts": a pair across a cut has no frames in between - the frame before stays until the
            // real one after.)
            if (item.cut_turn >= 0 && SceneCut(s, item)) { --s->pending[item.set]; continue; }
#endif
            const bool drawn = TakeAndDraw(s, item);
            --s->pending[item.set];
            if (!drawn) continue;
        }
        SleepUntil(item.when);
        Present(s, item);
    }
#ifdef _WIN32
    timeEndPeriod(1);
#endif
}

static void Hand(SwapchainData *s, const PresentItem &item)
{
    {
        std::lock_guard<std::mutex> hold(s->items_lock);
        s->items.push_back(item);
    }
    s->items_wake.notify_one();
}

static void StatusWrite(SwapchainData *s)
{
    const double now = Now();
    if (now - s->status_at < 1.0) return;
    const double span = s->status_at > 0.0 ? now - s->status_at : 1.0;
    const int game = static_cast<int>(s->game_frames / span + 0.5), shown = static_cast<int>(s->shown_frames / span + 0.5);
    s->game_frames = 0; s->shown_frames = 0;
    s->status_at = now;
    const std::string path = StatusPath();
    MakeFolderOf(path);
    const std::string temporary = path + ".new";
    if (FILE *file = fopen(temporary.c_str(), "w"))
    {
        fprintf(file, "program=%s\ngame_fps=%d\nshown_fps=%d\nmultiplier=%d\nmode=%d\nworking=%d\nsize=%ux%u\ntime=%lld\n", s->program.c_str(), game, shown,
                s->settings.enabled ? s->settings.multiplier : 1, s->settings.mode, s->msm_ok ? 1 : 0, s->extent.width, s->extent.height,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()));
#ifdef MFGSM_AML
        // Adaptive Motion Learning, as the Windows engine says it to the app: off | learning <percent> | learned <percent> <delay ms>.
        {
            std::lock_guard<std::mutex> hold(g_aml_said_lock);
            fprintf(file, "aml=%s\nflow=%d\n", g_aml_said.c_str(), s->msm.full_w ? static_cast<int>(100.0 * s->msm.w / s->msm.full_w + 0.5) : 0);
        }
#endif
        fclose(file);
        remove(path.c_str());
        rename(temporary.c_str(), path.c_str());
    }
}

static void SettingsLook(SwapchainData *s)
{
    const double now = Now();
    if (now - s->config_looked < 1.0 && s->config_time != -2) return;
    s->config_looked = now;
    const long long t = FileTime(s->config_path);
    if (t == s->config_time) return;
    s->config_time = t;
    const Settings before = s->settings;
    s->settings = ReadSettings();
#ifdef MFGSM_AML
    smOpt.aml = s->settings.aml; smOpt.aml_flow = s->settings.aml_flow; smOpt.game = s->settings.game;
    if (before.aml != s->settings.aml) Log("[settings] Adaptive Motion Learning %s", s->settings.aml ? "on" : "off");
#endif
    if (before.multiplier != s->settings.multiplier || before.enabled != s->settings.enabled || before.flow != s->settings.flow ||
        before.mode != s->settings.mode || before.target != s->settings.target)
    {
        if (s->settings.mode == 1) Log("[settings] %s, adaptive to %d a second, flow %d%%", s->settings.enabled ? "on" : "off", s->settings.target, s->settings.flow);
        else Log("[settings] %s, x%d, flow %d%%", s->settings.enabled ? "on" : "off", s->settings.multiplier, s->settings.flow);
    }
    if (before.counter != s->settings.counter)
        Log("[counter] the FPS counter is %s", s->settings.counter == 0 ? "off" : s->settings.counter == 2 ? "on, with the frame time line" : "on");
    if (before.scene_cuts != s->settings.scene_cuts)
        Log("[option] scene cuts %s", s->settings.scene_cuts ? "as in videos (from 0.24): no frames in between across a cut" : "off");
}

// The share of the picture SMFG looks for the motion at: Adaptive Flow Scale's pick for the game when it has one (and
// both switches are on), else the app's (sm_options.h: FlowShare).
static int FlowOf(const SwapchainData *s)
{
#ifdef MFGSM_AML
    if (s->settings.aml && s->settings.aml_flow && g_learn_flow.load() > 0) return g_learn_flow.load();
#endif
    return s->settings.flow;
}

#ifdef MFGSM_AML
// The game's own name for Adaptive Motion Learning's file: the program it was started as (/proc/self/cmdline - a
// Proton game's .exe with its whole Windows path, which the 15 letters of /proc/self/comm cut short).
static std::string AmlProgram()
{
    std::string name;
    if (FILE *cmd = fopen("/proc/self/cmdline", "rb"))
    {
        int c;
        while ((c = fgetc(cmd)) > 0 && name.size() < 1024) name += static_cast<char>(c);
        fclose(cmd);
    }
    const size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    return name.empty() ? ProgramName() : name;
}

// The small luma's pictures and buffers (false: this card cannot blit these formats - no learning, no wide look).
static bool LumaReady(SwapchainData *s)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    VkFormatProperties from = {}, mid = {};
    f.vkGetPhysicalDeviceFormatProperties(d->physical, s->work, &from);
    f.vkGetPhysicalDeviceFormatProperties(d->physical, VK_FORMAT_R8G8B8A8_UNORM, &mid);
    const VkFormatFeatureFlags src = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((from.optimalTilingFeatures & src) != src || (mid.optimalTilingFeatures & (src | VK_FORMAT_FEATURE_BLIT_DST_BIT)) != (src | VK_FORMAT_FEATURE_BLIT_DST_BIT))
    {
        Log("[aml] the card cannot scale this format down by blits - no Adaptive Motion Learning, no wide look");
        return false;
    }
    // Halved while that leaves it 640 across or more, then to 320 (as the Windows capture's).
    uint32_t w = s->extent.width, h = s->extent.height;
    s->luma_w = 320; s->luma_h = std::max(36u, static_cast<uint32_t>(std::lround(320.0 * h / w)));
    while (w / 2 >= 640)
    {
        w /= 2; h = std::max(1u, h / 2);
        s->luma_steps.emplace_back();
        if (!s->msm.MakeImage(w, h, VK_FORMAT_R8G8B8A8_UNORM, s->luma_steps.back(), VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
            return false;
    }
    s->luma_steps.emplace_back();
    if (!s->msm.MakeImage(s->luma_w, s->luma_h, VK_FORMAT_R8G8B8A8_UNORM, s->luma_steps.back(), VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return false;
    VkPhysicalDeviceMemoryProperties mp = {};
    f.vkGetPhysicalDeviceMemoryProperties(d->physical, &mp);
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(s->luma_w) * s->luma_h * 4;
    for (int i = 0; i < SwapchainData::kRing; ++i)
    {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = bytes; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (f.vkCreateBuffer(d->device, &bi, nullptr, &s->luma_buffer[i]) != VK_SUCCESS) return false;
        VkMemoryRequirements req = {};
        f.vkGetBufferMemoryRequirements(d->device, s->luma_buffer[i], &req);
        const VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & (need | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) == (need | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) type = t;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & need) == need) type = t;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        void *mapped = nullptr;
        if (type == UINT32_MAX || f.vkAllocateMemory(d->device, &ai, nullptr, &s->luma_memory[i]) != VK_SUCCESS ||
            f.vkBindBufferMemory(d->device, s->luma_buffer[i], s->luma_memory[i], 0) != VK_SUCCESS ||
            f.vkMapMemory(d->device, s->luma_memory[i], 0, bytes, 0, &mapped) != VK_SUCCESS) return false;
        s->luma_mapped[i] = static_cast<unsigned char *>(mapped);
    }
    s->luma.resize(static_cast<size_t>(s->luma_w) * s->luma_h);
    LearnGame(AmlProgram().c_str(), s->extent.width, s->extent.height);
    return true;
}

// The game's frame (real[at], just copied in) halved down to the small luma and read back into this turn's buffer.
static void LumaRecord(SwapchainData *s, VkCommandBuffer cb, const MsmImage &frame, int turn)
{
    const VkFns &f = s->dev->fns;
    VkMemoryBarrier step = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    step.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; step.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    const MsmImage *from = &frame;
    for (MsmImage &to : s->luma_steps)
    {
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &step, 0, nullptr, 0, nullptr);
        VkImageBlit blit = {};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(from->w), static_cast<int32_t>(from->h), 1};
        blit.dstOffsets[1] = {static_cast<int32_t>(to.w), static_cast<int32_t>(to.h), 1};
        f.vkCmdBlitImage(cb, from->image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        from = &to;
    }
    f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &step, 0, nullptr, 0, nullptr);
    VkBufferImageCopy region = {};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {s->luma_w, s->luma_h, 1};
    f.vkCmdCopyImageToBuffer(cb, from->image, VK_IMAGE_LAYOUT_GENERAL, s->luma_buffer[turn], 1, &region);
}

// A turn's luma, read back, taken up: its brightness (as the Windows capture's: 0.299 R + 0.587 G + 0.114 B) to the
// block count, the wide look and Adaptive Motion Learning.
static void LumaTake(SwapchainData *s, int turn)
{
    if (!s->luma_pending[turn]) return;
    s->luma_pending[turn] = false;
    const unsigned char *p = s->luma_mapped[turn];
    for (size_t i = 0; i < s->luma.size(); ++i, p += 4) s->luma[i] = static_cast<unsigned char>((p[0] * 77u + p[1] * 150u + p[2] * 29u + 128u) >> 8);
    AmlFrame(s->luma.data(), static_cast<int>(s->luma_w), static_cast<int>(s->luma_h), s->luma_stamp[turn], s->luma_follows[turn]);
}
#endif

// Everything the swapchain's frames are made with (or false: the game's presents go through as they are).
static bool SwapchainReady(SwapchainData *s, VkQueue queue)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    uint32_t family = UINT32_MAX;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->queue_family.find(queue);
        if (it != d->queue_family.end()) family = it->second;
    }
    if (family == UINT32_MAX || family >= d->families.size() || !(d->families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) return false;
    if (s->pool && s->pool_family == family) return s->msm_ok;
    s->present_queue = queue;
    VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; ci.queueFamilyIndex = family;
    if (f.vkCreateCommandPool(d->device, &ci, nullptr, &s->pool) != VK_SUCCESS) return false;
    s->pool_family = family;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = s->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = SwapchainData::kRing;
    if (f.vkAllocateCommandBuffers(d->device, &ai, s->cb) != VK_SUCCESS) return false;
    for (int i = 0; i < SwapchainData::kRing; ++i)
    {
        if (d->set_loader_data) d->set_loader_data(d->device, s->cb[i]);
        else *reinterpret_cast<void **>(s->cb[i]) = *reinterpret_cast<void **>(d->device);
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (f.vkCreateFence(d->device, &fi, nullptr, &s->fence[i]) != VK_SUCCESS) return false;
    }
    // The presenter's (a pool of its own: a pool is used by one thread at a time).
    if (f.vkCreateCommandPool(d->device, &ci, nullptr, &s->copy_pool) != VK_SUCCESS) return false;
    ai.commandPool = s->copy_pool; ai.commandBufferCount = SwapchainData::kCopies;
    if (f.vkAllocateCommandBuffers(d->device, &ai, s->copy_cb) != VK_SUCCESS) return false;
    for (int i = 0; i < SwapchainData::kCopies; ++i)
    {
        if (d->set_loader_data) d->set_loader_data(d->device, s->copy_cb[i]);
        else *reinterpret_cast<void **>(s->copy_cb[i]) = *reinterpret_cast<void **>(d->device);
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (f.vkCreateFence(d->device, &fi, nullptr, &s->copy_fence[i]) != VK_SUCCESS) return false;
    }
    // SMFG, and its pictures: the two real frames, and twice the frames between it can make.
    if (!s->msm.Init(f, [](const char *line) { Log("%s", line); })) return false;
    s->msm.tune = MsmTune();
    if (!s->msm.Ready(s->extent.width, s->extent.height, FlowOf(s))) return false;
    VkFormatProperties props = {};
    f.vkGetPhysicalDeviceFormatProperties(d->physical, s->work, &props);
    s->out_format = (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ? s->work : VK_FORMAT_R8G8B8A8_UNORM;
    for (auto &image : s->real)
        if (!s->msm.MakeImage(s->extent.width, s->extent.height, s->work, image,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return false;
    for (auto &set : s->out)
        for (auto &image : set)
            if (!s->msm.MakeImage(s->extent.width, s->extent.height, s->out_format, image,
                                  VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    Log("[layer] frames made for %s: %ux%u, swapchain format %d (worked in %d, written as %d), %zu images (%u of them the layer's)",
        s->program.c_str(), s->extent.width, s->extent.height, s->format, s->work, s->out_format, s->images.size(), s->extra);
#ifdef MFGSM_AML
    s->luma_ok = LumaReady(s);
#endif
    s->msm_ok = true;
    return true;
}

static VkSemaphore NewSemaphore(DeviceData *d)
{
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore sem = VK_NULL_HANDLE;
    d->fns.vkCreateSemaphore(d->device, &si, nullptr, &sem);
    return sem;
}

static void ImageBarrier(const VkFns &f, VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                         VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src; b.dstAccessMask = dst; b.oldLayout = from; b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    f.vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

static void CopyInto(SwapchainData *s, VkCommandBuffer cb, const MsmImage &from, VkImage to)
{
    const VkFns &f = s->dev->fns;
    if (from.format == s->work)
    {
        VkImageCopy region = {};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {s->extent.width, s->extent.height, 1};
        f.vkCmdCopyImage(cb, from.image, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    else
    {
        VkImageBlit blit = {};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = blit.dstOffsets[1] = {static_cast<int32_t>(s->extent.width), static_cast<int32_t>(s->extent.height), 1};
        f.vkCmdBlitImage(cb, from.image, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    }
}

// The presenter's part of a frame between: an image of the swapchain taken, the frame copied in from the layer's
// picture (drawn by the game's turn, handed in before on the same queue: the barrier below waits for it). False: no
// image could be had - the frame is not shown.
static bool TakeAndDraw(SwapchainData *s, PresentItem &item)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    VkSemaphore sem = VK_NULL_HANDLE;
    if (!s->spare.empty()) { sem = s->spare.back(); s->spare.pop_back(); } else sem = NewSemaphore(d);
    uint32_t index = 0;
    // (Round 88h: up to 50 ms as before, in tries of 2 ms - the game's own acquire and present get the swapchain between.)
    VkResult got = VK_TIMEOUT;
    for (const double give_up = Now() + 0.05;;)
    {
        {
            std::lock_guard<std::mutex> chain(s->chain_lock);
            got = f.vkAcquireNextImageKHR(d->device, s->swapchain, 2000000ull, sem, VK_NULL_HANDLE, &index);
        }
        if ((got != VK_TIMEOUT && got != VK_NOT_READY) || Now() >= give_up || s->stop) break;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    if (got != VK_SUCCESS && got != VK_SUBOPTIMAL_KHR) { s->spare.push_back(sem); return false; }
    if (s->acquired_with[index]) s->spare.push_back(s->acquired_with[index]);
    s->acquired_with[index] = sem;
    const int c = s->copy_ring;
    s->copy_ring = (c + 1) % SwapchainData::kCopies;
    if (s->copy_used[c]) { f.vkWaitForFences(d->device, 1, &s->copy_fence[c], VK_TRUE, 1000000000ull); f.vkResetFences(d->device, 1, &s->copy_fence[c]); }
    VkCommandBuffer cb = s->copy_cb[c];
    f.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    f.vkBeginCommandBuffer(cb, &bi);
    VkMemoryBarrier drawn = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    drawn.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; drawn.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &drawn, 0, nullptr, 0, nullptr);
    ImageBarrier(f, cb, s->images[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    CopyInto(s, cb, *item.from, s->images[index]);
    if (item.stamp) s->counter.Stamp(cb, s->images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s->extent.width, s->extent.height, item.corner, 1);
    ImageBarrier(f, cb, s->images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    f.vkEndCommandBuffer(cb);
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1; si.pWaitSemaphores = &sem; si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s->done[index];
    VkResult r;
    {
        std::lock_guard<std::mutex> hold(*d->QueueLock(s->present_queue));
        r = f.vkQueueSubmit(s->present_queue, 1, &si, s->copy_fence[c]);
    }
    s->copy_used[c] = r == VK_SUCCESS;
    item.image = index;
    item.wait = s->done[index];
    return r == VK_SUCCESS;
}

#ifdef MFGSM_AML
// 1.1.4, "Scene cuts" (GitHub 130: a video's cuts warped one scene into the next) - the Windows engine's SceneCutNow
// with the app's switch on: a pair whose frames differ by more than 0.24 of full scale (the mean difference of their
// small lumas, as lf_own_motion.inl measures it) is across a cut, and has no frames in between. Asked by the presenter
// at the pair's first frame between, once a pair: the pair's work and its luma are waited for first (a probe of the
// presenter's own behind them on the queue - its first frame could not be shown before that work is done anyway). Only
// with the switch on: games leave it off, and nothing here is waited for then.
static bool SceneCut(SwapchainData *s, const PresentItem &item)
{
    if (item.pair_id == s->cut_pair) return s->cut_now;
    s->cut_pair = item.pair_id;
    s->cut_now = false;
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    const int c = s->copy_ring;
    s->copy_ring = (c + 1) % SwapchainData::kCopies;
    if (s->copy_used[c]) { f.vkWaitForFences(d->device, 1, &s->copy_fence[c], VK_TRUE, 1000000000ull); f.vkResetFences(d->device, 1, &s->copy_fence[c]); }
    VkCommandBuffer cb = s->copy_cb[c];
    f.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    f.vkBeginCommandBuffer(cb, &bi);
    VkMemoryBarrier read = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; read.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, nullptr, 0, nullptr);
    f.vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    VkResult r;
    {
        std::lock_guard<std::mutex> hold(*d->QueueLock(s->present_queue));
        r = f.vkQueueSubmit(s->present_queue, 1, &si, s->copy_fence[c]);
    }
    s->copy_used[c] = r == VK_SUCCESS;
    // (A quarter of a second at most: on a slow card - llvmpipe - a tenth was sometimes too short, and the cut went by.)
    const VkResult waited = r == VK_SUCCESS ? f.vkWaitForFences(d->device, 1, &s->copy_fence[c], VK_TRUE, 250000000ull) : r;
    static const bool traced = getenv("MFGSM_CUT_TRACE") != nullptr;     // (tests: each pair's look in the log)
    if (traced) Log("[cut-trace] pair %u: turns %d/%d, waited %d", item.pair_id, item.cut_prev, item.cut_turn, waited);
    if (waited != VK_SUCCESS) return false;
    const unsigned char *a = s->luma_mapped[item.cut_prev], *b = s->luma_mapped[item.cut_turn];
    const size_t n = static_cast<size_t>(s->luma_w) * s->luma_h;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i, a += 4, b += 4)
    {
        const int ya = static_cast<int>((a[0] * 77u + a[1] * 150u + a[2] * 29u + 128u) >> 8);
        const int yb = static_cast<int>((b[0] * 77u + b[1] * 150u + b[2] * 29u + 128u) >> 8);
        sum += static_cast<uint64_t>(ya > yb ? ya - yb : yb - ya);
    }
    const double change = n ? static_cast<double>(sum) / (255.0 * static_cast<double>(n)) : 0.0;
    if (traced) Log("[cut-trace] pair %u: change %.3f", item.pair_id, change);
    if (change <= 0.24) return false;
    s->cut_now = true;
    s->forget_next = true;
    const double now = Now();
    if (now - s->cut_said >= 1.0) { s->cut_said = now; Log("[history] scene cut (%.2f of full scale) - no frames in between across it, the generator starts fresh", change); }
    return true;
}
#endif

// 1.1.4: the FPS counter - made when first wanted, its figures rolled each quarter second and its card drawn again when
// what it says changes (with "Advanced" twenty times a second at most, as on Windows). By the game's thread, at each of
// its presents. False: no counter on this frame.
static bool CounterReady(SwapchainData *s)
{
    s->gaps_wanted = s->settings.counter == 2;
    if (s->settings.counter == 0) return false;
    if (!s->counter_tried)
    {
        s->counter_tried = true;
        if (s->counter.Init(s->dev->fns, s->format, s->space, [](const char *line) { Log("%s", line); }))
            Log("[counter] the FPS counter is drawn in the frame (format %d, colour space %d)", s->format, s->space);
    }
    if (!s->counter.ok()) return false;
    const double now = Now();
    if (s->quarter_since <= 0.0) s->quarter_since = now;
    if (now - s->quarter_since >= 0.25)
    {
        const unsigned q = s->quarter_at;
        s->quarter_shown[q] = s->counted_shown.exchange(0);
        s->quarter_real[q] = s->counted_real.exchange(0);
        s->quarter_span[q] = now - s->quarter_since;
        s->quarter_since = now;
        s->quarter_at = (q + 1) % 4;
        s->quarters = std::min(s->quarters + 1, 4u);
        unsigned shown = 0, real = 0;
        double span = 0.0;
        for (unsigned i = 0; i < s->quarters; ++i) { shown += s->quarter_shown[i]; real += s->quarter_real[i]; span += s->quarter_span[i]; }
        if (span > 0.0) { s->base_fps = static_cast<int>(real / span + 0.5); s->shown_fps = static_cast<int>(shown / span + 0.5); }
    }
    CounterFigures c;
    c.base = s->base_fps; c.shown = s->shown_fps;
    c.both = s->settings.enabled && (s->settings.mode == 1 || s->settings.multiplier > 1);
    c.advanced = s->settings.counter == 2;
    c.screen_h = static_cast<int>(s->extent.height);
    c.size = s->settings.counter_size;
    c.multiplier = s->settings.multiplier;
    c.adaptive = s->settings.mode == 1 ? s->settings.target : 0;
    c.smsr = s->smsr;
    uint64_t key = 14695981039346656037ull;
    for (int v : {c.base, c.shown, int(c.both), int(c.advanced), c.screen_h, c.size, c.multiplier, c.adaptive, int(c.smsr)})
        key = (key ^ static_cast<uint32_t>(v)) * 1099511628211ull;
    if (!s->counter_drawn || key != s->card_key || (c.advanced && now - s->card_at >= 0.05))
    {
        if (c.advanced)
        {
            std::lock_guard<std::mutex> hold(s->gaps_lock);
            c.gaps.assign(s->gaps.begin(), s->gaps.end());
        }
        s->card.Draw(c);
        s->counter.Publish(s->card);
        s->counter_drawn = true;
        s->card_key = key;
        s->card_at = now;
    }
    return true;
}

// MFGSM_COUNTER_PROOF=<file> (tests): once, some seconds in, the card as the game's thread last put it on a frame - read
// back from its patch, written as .ppm (8-bit and 10-bit frames).
static void CounterProof(SwapchainData *s, VkQueue queue)
{
    static const char *path = getenv("MFGSM_COUNTER_PROOF");
    static double first = 0.0;
    static bool done = false;
    if (!path || !*path || done) return;
    const double now = Now();
    if (first == 0.0) first = now;
    if (now - first < 3.0) return;
    done = true;
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    uint32_t family = UINT32_MAX;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->queue_family.find(queue);
        if (it != d->queue_family.end()) family = it->second;
    }
    if (family == UINT32_MAX) return;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(CounterCard::kMaxW) * CounterCard::kMaxH * 8;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (f.vkCreateBuffer(d->device, &bi, nullptr, &buffer) != VK_SUCCESS) return;
    VkMemoryRequirements req = {};
    f.vkGetBufferMemoryRequirements(d->device, buffer, &req);
    VkPhysicalDeviceMemoryProperties mp = {};
    f.vkGetPhysicalDeviceMemoryProperties(d->physical, &mp);
    uint32_t type = UINT32_MAX;
    const VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
        if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & need) == need) type = t;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size; ai.memoryTypeIndex = type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = family;
    VkCommandBufferAllocateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    uint32_t w = 0, h = 0, how = 0;
    bool read = false;
    if (type != UINT32_MAX && f.vkAllocateMemory(d->device, &ai, nullptr, &memory) == VK_SUCCESS &&
        f.vkBindBufferMemory(d->device, buffer, memory, 0) == VK_SUCCESS && f.vkCreateCommandPool(d->device, &pi, nullptr, &pool) == VK_SUCCESS &&
        f.vkCreateFence(d->device, &fi, nullptr, &fence) == VK_SUCCESS)
    {
        ci.commandPool = pool; ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ci.commandBufferCount = 1;
        if (f.vkAllocateCommandBuffers(d->device, &ci, &cb) == VK_SUCCESS)
        {
            if (d->set_loader_data) d->set_loader_data(d->device, cb); else *reinterpret_cast<void **>(cb) = *reinterpret_cast<void **>(d->device);
            VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            f.vkBeginCommandBuffer(cb, &begin);
            const bool recorded = s->counter.ReadBack(cb, buffer, w, h, how);
            f.vkEndCommandBuffer(cb);
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1; si.pCommandBuffers = &cb;
            VkResult r = VK_ERROR_UNKNOWN;
            if (recorded)
            {
                std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
                r = f.vkQueueSubmit(queue, 1, &si, fence);
            }
            read = r == VK_SUCCESS && f.vkWaitForFences(d->device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS;
        }
    }
    void *mapped = nullptr;
    if (read && f.vkMapMemory(d->device, memory, 0, bytes, 0, &mapped) == VK_SUCCESS && mapped)
    {
        if (FILE *file = fopen(path, "wb"))
        {
            fprintf(file, "P6\n%u %u\n255\n", w, h);
            const uint32_t *p = static_cast<const uint32_t *>(mapped);
            // (RGBA16F: each half's value 0..1 as a byte, as it is - no curve.)
            auto half = [](uint32_t bits) -> unsigned char {
                const int e = static_cast<int>((bits >> 10) & 31);
                const float v = e == 0 ? 0.0f : std::ldexp(1.0f + (bits & 1023) / 1024.0f, e - 15);
                return static_cast<unsigned char>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
            };
            for (uint32_t i = 0; i < w * h; ++i)
            {
                const uint32_t v = p[how == 4 ? 2 * i : i];
                unsigned char rgb[3];
                if (how == 4) { rgb[0] = half(v & 0xFFFF); rgb[1] = half(v >> 16); rgb[2] = half(p[2 * i + 1] & 0xFFFF); }
                else if (how == 0) { rgb[0] = (v >> 16) & 255; rgb[1] = (v >> 8) & 255; rgb[2] = v & 255; }
                else if (how == 1) { rgb[0] = v & 255; rgb[1] = (v >> 8) & 255; rgb[2] = (v >> 16) & 255; }
                else if (how == 2) { rgb[0] = ((v & 1023) * 255 + 511) / 1023; rgb[1] = (((v >> 10) & 1023) * 255 + 511) / 1023; rgb[2] = (((v >> 20) & 1023) * 255 + 511) / 1023; }
                else { rgb[0] = (((v >> 20) & 1023) * 255 + 511) / 1023; rgb[1] = (((v >> 10) & 1023) * 255 + 511) / 1023; rgb[2] = ((v & 1023) * 255 + 511) / 1023; }
                fwrite(rgb, 1, 3, file);
            }
            fclose(file);
            Log("[counter] proof written: %ux%u (packing %u) to %s", w, h, how, path);
        }
        f.vkUnmapMemory(d->device, memory);
    }
    if (fence) f.vkDestroyFence(d->device, fence, nullptr);
    if (pool) f.vkDestroyCommandPool(d->device, pool, nullptr);
    if (memory) f.vkFreeMemory(d->device, memory, nullptr);
    f.vkDestroyBuffer(d->device, buffer, nullptr);
}

// (1.1.4: the game's frame as it is - no frames made - with the FPS counter put on it first: a submit of its own after
// what the game's present waits for; `done` is what the present then waits for instead.)
static bool CounterAlone(SwapchainData *s, VkQueue queue, const VkPresentInfoKHR *info, VkSemaphore &done)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    const uint32_t i = info->pImageIndices[0];
    if (i >= s->images.size() || !s->counter.Fits(s->extent.width, s->extent.height)) return false;
    uint32_t family = UINT32_MAX;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->queue_family.find(queue);
        if (it != d->queue_family.end()) family = it->second;
    }
    if (family == UINT32_MAX || family >= d->families.size() || !(d->families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) return false;
    if (s->alone_family != family)
    {
        for (int k = 0; k < SwapchainData::kAlone; ++k)
        {
            if (s->alone_used[k]) f.vkWaitForFences(d->device, 1, &s->alone_fence[k], VK_TRUE, 1000000000ull);
            if (s->alone_fence[k]) f.vkDestroyFence(d->device, s->alone_fence[k], nullptr);
            s->alone_fence[k] = VK_NULL_HANDLE; s->alone_used[k] = false;
        }
        if (s->alone_pool) f.vkDestroyCommandPool(d->device, s->alone_pool, nullptr);
        s->alone_pool = VK_NULL_HANDLE;
        s->alone_family = UINT32_MAX;
        VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; ci.queueFamilyIndex = family;
        if (f.vkCreateCommandPool(d->device, &ci, nullptr, &s->alone_pool) != VK_SUCCESS) return false;
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = s->alone_pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = SwapchainData::kAlone;
        if (f.vkAllocateCommandBuffers(d->device, &ai, s->alone_cb) != VK_SUCCESS) return false;
        for (int k = 0; k < SwapchainData::kAlone; ++k)
        {
            if (d->set_loader_data) d->set_loader_data(d->device, s->alone_cb[k]);
            else *reinterpret_cast<void **>(s->alone_cb[k]) = *reinterpret_cast<void **>(d->device);
            VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            if (f.vkCreateFence(d->device, &fi, nullptr, &s->alone_fence[k]) != VK_SUCCESS) return false;
        }
        s->alone_family = family;
    }
    const int k = s->alone_ring;
    s->alone_ring = (k + 1) % SwapchainData::kAlone;
    if (s->alone_used[k]) { f.vkWaitForFences(d->device, 1, &s->alone_fence[k], VK_TRUE, 1000000000ull); f.vkResetFences(d->device, 1, &s->alone_fence[k]); }
    s->alone_used[k] = false;
    VkCommandBuffer cb = s->alone_cb[k];
    f.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    f.vkBeginCommandBuffer(cb, &bi);
    const VkImage image = s->images[i];
    // (From the stage the game's semaphores are waited at: the change of layout comes after them.)
    ImageBarrier(f, cb, image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    s->counter.Stamp(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->extent.width, s->extent.height, s->settings.counter_pos, 0);
    ImageBarrier(f, cb, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    f.vkEndCommandBuffer(cb);
    std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = info->waitSemaphoreCount; si.pWaitSemaphores = info->pWaitSemaphores; si.pWaitDstStageMask = stages.data();
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s->done[i];
    VkResult r;
    {
        std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
        r = f.vkQueueSubmit(queue, 1, &si, s->alone_fence[k]);
    }
    if (r != VK_SUCCESS) return false;
    s->alone_used[k] = true;
    done = s->done[i];
    return true;
}

// MFGSM_DUMP=<folder> (tests): pictures written as .ppm - read back through a buffer the CPU sees, at a moment when the
// device is done with them. Only 8-bit four-channel formats.
static void Dump(SwapchainData *s, const MsmImage *const *images, const char *const *names, int count, int pair)
{
    const char *folder = getenv("MFGSM_DUMP");
    if (!folder || !*folder) return;
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(s->extent.width) * s->extent.height * 4;
    VkPhysicalDeviceMemoryProperties mp = {};
    f.vkGetPhysicalDeviceMemoryProperties(d->physical, &mp);
    for (int i = 0; i < count; ++i)
    {
        const MsmImage &image = *images[i];
        const bool bgra = image.format == VK_FORMAT_B8G8R8A8_UNORM || image.format == VK_FORMAT_B8G8R8A8_SRGB;
        const bool rgba = image.format == VK_FORMAT_R8G8B8A8_UNORM || image.format == VK_FORMAT_R8G8B8A8_SRGB ||
                          image.format == VK_FORMAT_A8B8G8R8_UNORM_PACK32;
        if (!bgra && !rgba) continue;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = bytes; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkBuffer buffer = VK_NULL_HANDLE;
        if (f.vkCreateBuffer(d->device, &bi, nullptr, &buffer) != VK_SUCCESS) return;
        VkMemoryRequirements req = {};
        f.vkGetBufferMemoryRequirements(d->device, buffer, &req);
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                                                    (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) type = t;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (type == UINT32_MAX || f.vkAllocateMemory(d->device, &ai, nullptr, &memory) != VK_SUCCESS) { f.vkDestroyBuffer(d->device, buffer, nullptr); return; }
        f.vkBindBufferMemory(d->device, buffer, memory, 0);
        VkCommandBufferAllocateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ci.commandPool = s->pool; ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ci.commandBufferCount = 1;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        f.vkAllocateCommandBuffers(d->device, &ci, &cb);
        if (d->set_loader_data) d->set_loader_data(d->device, cb); else *reinterpret_cast<void **>(cb) = *reinterpret_cast<void **>(d->device);
        VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        f.vkBeginCommandBuffer(cb, &begin);
        VkBufferImageCopy region = {};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {s->extent.width, s->extent.height, 1};
        f.vkCmdCopyImageToBuffer(cb, image.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &region);
        f.vkEndCommandBuffer(cb);
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence fence = VK_NULL_HANDLE;
        f.vkCreateFence(d->device, &fi, nullptr, &fence);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1; si.pCommandBuffers = &cb;
        {
            std::lock_guard<std::mutex> hold(*d->QueueLock(s->present_queue));
            f.vkQueueSubmit(s->present_queue, 1, &si, fence);
        }
        f.vkWaitForFences(d->device, 1, &fence, VK_TRUE, 5000000000ull);
        void *mapped = nullptr;
        if (f.vkMapMemory(d->device, memory, 0, bytes, 0, &mapped) == VK_SUCCESS && mapped)
        {
            char path[1024];
            snprintf(path, sizeof(path), "%s/pair%05d-%s.ppm", folder, pair, names[i]);
            if (FILE *file = fopen(path, "wb"))
            {
                fprintf(file, "P6\n%u %u\n255\n", s->extent.width, s->extent.height);
                const unsigned char *p = static_cast<const unsigned char *>(mapped);
                std::vector<unsigned char> row(static_cast<size_t>(s->extent.width) * 3);
                for (uint32_t y = 0; y < s->extent.height; ++y)
                {
                    for (uint32_t x = 0; x < s->extent.width; ++x, p += 4)
                    {
                        row[x * 3 + 0] = bgra ? p[2] : p[0];
                        row[x * 3 + 1] = p[1];
                        row[x * 3 + 2] = bgra ? p[0] : p[2];
                    }
                    fwrite(row.data(), 1, row.size(), file);
                }
                fclose(file);
            }
            f.vkUnmapMemory(d->device, memory);
        }
        f.vkDestroyFence(d->device, fence, nullptr);
        f.vkFreeCommandBuffers(d->device, s->pool, 1, &cb);
        f.vkFreeMemory(d->device, memory, nullptr);
        f.vkDestroyBuffer(d->device, buffer, nullptr);
    }
    Log("[dump] pair %d written to %s", pair, folder);
}

// The game's present, with frames between: false when it should go through as it is. counter: the FPS counter is put
// on every frame shown (CounterReady said so).
static bool PresentWithFrames(SwapchainData *s, VkQueue queue, const VkPresentInfoKHR *info, VkResult *result, bool counter)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    SettingsLook(s);
    const double now = Now();
    const double gap = s->last_call > 0.0 ? now - s->last_call : 0.0;
    s->last_call = now;
    const double alpha = s->settings.smooth ? 0.04 : (s->settings.fixed_beat ? 0.10 : 0.25);
    if (gap > 0.0 && gap < 0.25) s->usual = s->usual > 0.0 ? s->usual + alpha * (gap - s->usual) : gap;
    {
        // (1.1.3, GitHub 122: the game's own time for a frame - see SwapchainData::own.)
        const double held = s->held.exchange(0.0) + s->held_present;
        s->held_present = 0.0;
        const double own = std::max(gap - held, 0.0005);
        if (gap > 0.0 && gap < 0.25) s->own = s->own > 0.0 ? s->own + 0.10 * (own - s->own) : own;
    }
    struct HeldHere { SwapchainData *s; double from; bool on; ~HeldHere() { if (on) s->held_present = Now() - from; } } held_here{s, now, false};
    ++s->game_frames;
    StatusWrite(s);
    if (!s->settings.enabled || s->extent.width == 0 || !SwapchainReady(s, queue)) return false;
#ifdef MFGSM_AML
    LearnTell();
#endif
    if (s->msm.full_w != s->extent.width || !s->msm.Ready(s->extent.width, s->extent.height, FlowOf(s))) return false;
    const uint32_t game_image = info->pImageIndices[0];
    const bool adaptive = s->settings.mode == 1;
    int between = adaptive ? 5 : std::min(std::max(s->settings.multiplier, 1) - 1, 5);
    if (!adaptive && s->settings.screen_limit && s->usual > 0.0 && s->settings.target >= 30)
    {
        const int fit = std::max(0, static_cast<int>(std::floor(s->settings.target * s->usual * 1.05)) - 1);
        between = std::min(between, fit);
    }
    // A long pause (a menu, loading): the frame before is too old to make frames from.
    const bool pair = s->have_before && between > 0 && gap > 0.0 && gap < 0.25;
    // When each is shown: the real frame one usual gap and a little after it came; the frames between at even steps
    // after the real frame before it (fixed), or on an even beat of `target` a second whatever the game's pace
    // (adaptive - each drawn at its own moment of the pair, and the game's own image, shown on the pair's last beat,
    // drawn again at that beat's moment when it falls before the real frame's).
    const double usual = s->usual > 0.0 ? s->usual : 1.0 / 60.0;
    const double cushion = s->settings.smooth ? 0.004 : (s->settings.low_latency ? 0.001 : 0.002);
    const double real_at = std::max(now + usual + cushion, s->last_real_at + 0.001);
    const double from = s->last_real_at > 0.0 && real_at - s->last_real_at < 0.25 ? s->last_real_at : real_at - usual;
    std::vector<double> when;
    std::vector<float> moments;
    double game_at = real_at;
    float game_moment = 1.0f;
    if (pair && adaptive)
    {
        const double beat = 1.0 / static_cast<double>(s->settings.target);
        if (s->next_beat <= from || s->next_beat > from + beat + 1e-6) s->next_beat = from + beat;
        std::vector<double> beats;
        for (double b = s->next_beat; b <= real_at + 0.0002; b += beat) beats.push_back(b);
        if (!beats.empty())
        {
            s->next_beat = beats.back() + beat;
            game_at = beats.back();
            game_moment = static_cast<float>(std::clamp((game_at - from) / (real_at - from), 0.0, 1.0));
            if (game_moment > 0.97f) game_moment = 1.0f;
            beats.pop_back();
            if (beats.size() > 5) beats.erase(beats.begin(), beats.end() - 5);
            // (1.1.3, GitHub 122: only as many frames between as the game leaves room for at `target` a second - the
            // ones nearest its own frame kept.)
            if (s->own > 0.0)
            {
                s->credit = std::clamp(s->credit + s->own * static_cast<double>(s->settings.target) - 1.005, 0.0, 6.0);
                const size_t room = static_cast<size_t>(s->credit);
                if (beats.size() > room) beats.erase(beats.begin(), beats.end() - room);
                s->credit -= static_cast<double>(beats.size());
            }
            for (double b : beats) { when.push_back(b); moments.push_back(static_cast<float>((b - from) / (real_at - from))); }
        }
    }
    else if (pair)
        for (int i = 0; i < between; ++i)
        {
            moments.push_back(static_cast<float>(i + 1) / static_cast<float>(between + 1));
            when.push_back(from + (real_at - from) * moments.back());
        }
    // The set of pictures this pair's frames between are drawn into: free once the presenter has taken the frames of
    // the pair before last out of it (it is behind: this pair goes without).
    const int set = s->set;
    if (!when.empty())
    {
        const double give_up = Now() + 0.1;
        while (s->pending[set].load() > 0 && Now() < give_up) std::this_thread::sleep_for(std::chrono::microseconds(200));
        if (s->pending[set].load() > 0) { when.clear(); moments.clear(); }
    }
    const size_t count = when.size();
    // The command buffer of this turn, once the device is done with it.
    const int r = s->ring;
    s->ring = (s->ring + 1) % SwapchainData::kRing;
    if (s->fence_used[r]) { f.vkWaitForFences(d->device, 1, &s->fence[r], VK_TRUE, 1000000000ull); f.vkResetFences(d->device, 1, &s->fence[r]); }
#ifdef MFGSM_AML
    // (This turn's luma of a few frames ago is read back now: what was learnt from it holds for the pair at hand.)
    if (s->luma_ok && s->fence_used[r]) LumaTake(s, r);
    s->luma_pending[r] = false;
#endif
    const bool redraw = pair && adaptive && game_moment < 1.0f;
    VkCommandBuffer cb = s->cb[r];
    f.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    f.vkBeginCommandBuffer(cb, &bi);
    s->msm.Settle(cb);
    // 1. The game's frame into the frame after.
    const int after = 1 - s->cur;
    VkImage shown = s->images[game_image];
    ImageBarrier(f, cb, shown, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy region = {};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {s->extent.width, s->extent.height, 1};
    f.vkCmdCopyImage(cb, shown, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->real[after].image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
#ifdef MFGSM_AML
    if (s->luma_ok) LumaRecord(s, cb, s->real[after], r);
#endif
    // (1.1.4: the FPS counter onto the game's frame - after it was copied out: SMFG never sees the card.)
    if (!redraw && counter && s->counter.Stamp(cb, shown, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->extent.width, s->extent.height, s->settings.counter_pos, 0))
        ImageBarrier(f, cb, shown, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    else if (!redraw)
        ImageBarrier(f, cb, shown, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    VkMemoryBarrier copied = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; copied.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
    // 2. The pair's work and its frames between, into the layer's own pictures (the presenter copies each into an
    // image of the swapchain it takes at its moment). (The barrier above also keeps these from being written before
    // the presenter's copies out of the same pictures, two pairs ago, are done: they were handed in before.)
    MsmImage *outs = s->out[set];
    // (1.1.4, "Scene cuts": the pair before was across a cut - this one is not chained to it.)
    if (s->forget_next.exchange(false)) s->msm.Forget();
    if (count > 0 || redraw)
    {
        MsmAsk ask;
        ask.fast = s->settings.search != 0;
#ifdef MFGSM_AML
        // Where the picture as a whole goes (Adaptive Motion Learning's word, else the wide look's: a fast turn), and the
        // read-outs learnt for the game whenever there is a new map of them - as the Windows engine tells SMFG.
        if (s->luma_ok) AmlExpect(s->msm.full_w, ask.expected_x, ask.expected_y);
        {
            static std::vector<unsigned char> cells;
            int cells_w = 0, cells_h = 0;
            if (LearnHudTake(cells, cells_w, cells_h)) s->msm.Hud(cells, cells_w, cells_h);
        }
#endif
        s->msm.TriSet(s->settings.tri != 0);       // (round 101: "Triangle Mesh", also turned on and off while it runs)
        {
            const Settings &t = s->settings;        // (round 114: and its own numbers, from the app's gear)
            s->msm.TriTune(t.tri_pitch, t.tri_rounds, t.tri_fine, t.tri_full, t.tri_home, t.tri_top, t.tri_exact, t.tri_relax);
        }
        s->msm.Pair(cb, s->real[s->cur], s->real[after], ask);
        if (redraw)
        {
            s->msm.Frame(cb, s->real[s->cur], s->real[after], outs[5], game_moment);
            ImageBarrier(f, cb, shown, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                         VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            CopyInto(s, cb, outs[5], shown);
            if (counter) s->counter.Stamp(cb, shown, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s->extent.width, s->extent.height, s->settings.counter_pos, 0);
            ImageBarrier(f, cb, shown, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        }
        for (size_t i = 0; i < count; ++i) s->msm.Frame(cb, s->real[s->cur], s->real[after], outs[i], moments[i]);
    }
    else s->msm.Forget();
    f.vkEndCommandBuffer(cb);
    // Waits: the game's own semaphores (what its present would have waited for); signal: the game's image "drawn".
    std::vector<VkSemaphore> waits(info->pWaitSemaphores, info->pWaitSemaphores + info->waitSemaphoreCount);
    std::vector<VkPipelineStageFlags> stages(waits.size(), VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = static_cast<uint32_t>(waits.size()); si.pWaitSemaphores = waits.data(); si.pWaitDstStageMask = stages.data();
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s->done[game_image];
    VkResult submitted;
    {
        std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
        submitted = f.vkQueueSubmit(queue, 1, &si, s->fence[r]);
    }
    s->fence_used[r] = submitted == VK_SUCCESS;
#ifdef MFGSM_AML
    if (s->luma_ok && submitted == VK_SUCCESS) { s->luma_pending[r] = true; s->luma_stamp[r] = now; s->luma_follows[r] = s->have_before && gap > 0.0 && gap < 0.25; }
#endif
    // (Round 88h: the game's frame then goes through as it is - before, it was never shown, and a game waiting for it to
    // be on the screen waited for ever.)
    if (submitted != VK_SUCCESS) { Log("[layer] the frames' work was refused (%d) - frames go through as they are", submitted); s->msm_ok = false; s->have_before = false; s->luma_prev_turn = -1; return false; }
    if (count > 0 && ++s->pairs % 300 == 60 && getenv("MFGSM_DUMP"))
    {
        f.vkWaitForFences(d->device, 1, &s->fence[r], VK_TRUE, 5000000000ull);
        const MsmImage *images[3] = {&s->real[s->cur], &outs[0], &s->real[after]};
        const char *names[3] = {"0-before", "1-made", "2-after"};
        Dump(s, images, names, 3, s->pairs);
    }
    // 3. Each to the presenter, with its moment (1.1.4: and the counter, and whether to look for a scene cut first - the
    // small lumas of this turn and the one before: the frame after and the frame before).
    const bool timed = count > 0 || (pair && adaptive);
    bool cuts = false;
#ifdef MFGSM_AML
    cuts = s->settings.scene_cuts && s->luma_ok && s->luma_prev_turn >= 0 && count > 0;
    if (s->settings.scene_cuts && !s->luma_ok && !s->cuts_told)
    {
        s->cuts_told = true;
        Log("[history] scene cuts asked for, but this card cannot make the frames small (no blits of this format) - frames in between go on across cuts");
    }
#endif
    ++s->pair_serial;
    for (size_t i = 0; i < count; ++i)
    {
        ++s->pending[set];
        PresentItem item;
        item.when = when[i]; item.from = &outs[i]; item.set = set;
        item.stamp = counter; item.corner = s->settings.counter_pos;
        item.cut_turn = cuts ? r : -1; item.cut_prev = s->luma_prev_turn; item.pair_id = s->pair_serial;
        Hand(s, item);
    }
#ifdef MFGSM_AML
    s->luma_prev_turn = s->luma_ok ? r : -1;
#endif
    if (count > 0 || redraw) s->set = 1 - set;
    PresentItem real;
    real.image = game_image; real.wait = s->done[game_image]; real.when = timed ? game_at : now; real.real = true;
    TakeExtras(info, real);
    Hand(s, real);
    s->last_real_at = timed ? real_at : now;
    // (Never more than two pairs' frames waiting to be shown: the presenter's backlog holds the game here.)
    for (;;)
    {
        size_t waiting;
        {
            std::lock_guard<std::mutex> hold(s->items_lock);
            waiting = s->items.size();
        }
        if (waiting <= (s->settings.low_latency ? (count + 2) : 2 * (count + 1)) || s->stop) break;
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    s->cur = after;
    s->have_before = true;
    *result = s->last_result.exchange(VK_SUCCESS);
    held_here.on = true;
    return true;
}

// ---- the calls the layer stands in for
static PFN_vkVoidFunction Mine(const char *name);

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc, VkInstance *instance)
{
    auto *chain = reinterpret_cast<VkLayerInstanceCreateInfo *>(const_cast<void *>(info->pNext));
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO))
        chain = reinterpret_cast<VkLayerInstanceCreateInfo *>(const_cast<void *>(chain->pNext));
    if (!chain) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    const VkResult r = create(info, alloc, instance);
    if (r != VK_SUCCESS) return r;
    auto *data = new InstanceData();
    data->instance = *instance;
    data->gipa = gipa;
    data->destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(*instance, "vkDestroyInstance"));
    data->create_device = reinterpret_cast<PFN_vkCreateDevice>(gipa(*instance, "vkCreateDevice"));
    data->features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(gipa(*instance, "vkGetPhysicalDeviceFeatures"));
    data->families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(*instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    data->surface_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(gipa(*instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    data->surface_caps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(gipa(*instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(*instance, "vkEnumeratePhysicalDevices"));
    std::lock_guard<std::mutex> hold(g_lock);
    g_instances[Key(*instance)] = data;
    uint32_t count = 0;
    if (enumerate && enumerate(*instance, &count, nullptr) == VK_SUCCESS && count)
    {
        std::vector<VkPhysicalDevice> all(count);
        enumerate(*instance, &count, all.data());
        for (VkPhysicalDevice p : all) g_physical[p] = data;
    }
    Log("[layer] %s: MFG SUPER MOTION layer loaded (SMFG 1.4, Vulkan)", ProgramName().c_str());
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance instance, const VkAllocationCallbacks *alloc)
{
    InstanceData *data = InstanceOf(Key(instance));
    if (!data) return;
    data->destroy(instance, alloc);
    std::lock_guard<std::mutex> hold(g_lock);
    g_instances.erase(Key(instance));
    for (auto it = g_physical.begin(); it != g_physical.end();) it = it->second == data ? g_physical.erase(it) : std::next(it);
    delete data;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *device)
{
    InstanceData *inst = nullptr;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        auto it = g_physical.find(physical);
        if (it != g_physical.end()) inst = it->second;
    }
    auto *chain = reinterpret_cast<VkLayerDeviceCreateInfo *>(const_cast<void *>(info->pNext));
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO))
        chain = reinterpret_cast<VkLayerDeviceCreateInfo *>(const_cast<void *>(chain->pNext));
    if (!chain || !inst) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr gdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    // The loader's own callback for objects a layer makes (command buffers).
    PFN_vkSetDeviceLoaderData set_loader_data = nullptr;
    for (auto *c = reinterpret_cast<const VkLayerDeviceCreateInfo *>(info->pNext); c; c = reinterpret_cast<const VkLayerDeviceCreateInfo *>(c->pNext))
        if (c->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && c->function == VK_LOADER_DATA_CALLBACK) set_loader_data = c->u.pfnSetDeviceLoaderData;
    // SMFG writes its pictures without naming their format: that must be on.
    VkPhysicalDeviceFeatures have = {};
    if (inst->features) inst->features(physical, &have);
    VkDeviceCreateInfo changed = *info;
    VkPhysicalDeviceFeatures wanted = {};
    bool storage = have.shaderStorageImageWriteWithoutFormat == VK_TRUE;
    if (storage)
    {
        VkPhysicalDeviceFeatures2 *in_chain = nullptr;
        for (auto *c = reinterpret_cast<VkBaseOutStructure *>(const_cast<void *>(info->pNext)); c; c = c->pNext)
            if (c->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) in_chain = reinterpret_cast<VkPhysicalDeviceFeatures2 *>(c);
        if (in_chain) in_chain->features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
        else
        {
            if (info->pEnabledFeatures) wanted = *info->pEnabledFeatures;
            wanted.shaderStorageImageWriteWithoutFormat = VK_TRUE;
            changed.pEnabledFeatures = &wanted;
        }
    }
    auto create = reinterpret_cast<PFN_vkCreateDevice>(gipa(inst->instance, "vkCreateDevice"));
    VkResult r = create(physical, &changed, alloc, device);
    if (r != VK_SUCCESS && storage) { storage = false; r = create(physical, info, alloc, device); }
    if (r != VK_SUCCESS) return r;
    auto *data = new DeviceData();
    data->device = *device;
    data->physical = physical;
    data->instance = inst;
    data->gdpa = gdpa;
    data->set_loader_data = set_loader_data;
    data->destroy = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(*device, "vkDestroyDevice"));
    data->submit2 = reinterpret_cast<PFN_vkQueueSubmit2>(gdpa(*device, "vkQueueSubmit2"));
    data->submit2_khr = reinterpret_cast<PFN_vkQueueSubmit2>(gdpa(*device, "vkQueueSubmit2KHR"));
    data->bind_sparse = reinterpret_cast<PFN_vkQueueBindSparse>(gdpa(*device, "vkQueueBindSparse"));
    const bool whole = VkFnsLoad(data->fns, inst->instance, *device, gipa, gdpa);
    data->fns.physical = physical;
    // Round 88 (a user's log: the layer in Steam's own window - CrBrowserMain, CrGpuMain, steamwebhelper - and in
    // Proton's helpers - explorer.exe, xalia.exe - when MFGSM=1 is set for all of Steam): those are no games; their
    // frames go through as they are.
    const std::string program = ProgramName();
    static const char *const kNotGames[] = { "steamwebhelper", "CrBrowserMain", "CrGpuMain", "CrUtilityMain", "CrRendererMain", "steam",
                                             "explorer.exe", "xalia.exe", "services.exe", "winedevice.exe", "plugplay.exe", "rpcss.exe",
                                             "tabtip.exe", "vulkandriverque", "vulkaninfo", "fossilize_repl" };
    bool game = true;
    for (const char *name : kNotGames) if (program == name) game = false;
    data->usable = whole && storage && game;
    uint32_t count = 0;
    inst->families(physical, &count, nullptr);
    data->families.resize(count);
    inst->families(physical, &count, data->families.data());
    {
        std::lock_guard<std::mutex> hold(g_lock);
        g_devices[Key(*device)] = data;
    }
    if (data->usable) { std::lock_guard<std::mutex> hold(g_smsr_lock); g_smsr_cards.insert(physical); }
    if (data->usable) Log("[layer] device made: frames can be made");
    else if (!game) Log("[layer] device made in %s - not a game: frames go through as they are", program.c_str());
    else if (!storage) Log("[layer] device made: the card cannot write pictures without their format - frames go through as they are");
    // (A second device of a game - DXVK's or VKD3D-Proton's for its own work, never shown - often has no swapchain
    // calls: harmless, the device the game shows its frames with is another.)
    else Log("[layer] device made without %s - this device's frames go through as they are (a game's second device often has no swapchain)",
             data->fns.missing ? data->fns.missing : "a call");
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
    DeviceData *data = DeviceOf(Key(device));
    if (!data) return;
#ifdef MFGSM_AML
    // (What was learnt is kept, and the hand no longer listened to, before the game goes.)
    LearnClose();
#endif
    data->destroy(device, alloc);
    std::lock_guard<std::mutex> hold(g_lock);
    g_devices.erase(Key(device));
    delete data;
}

static void RememberQueue(DeviceData *d, VkQueue queue, uint32_t family)
{
    std::lock_guard<std::mutex> hold(d->lock);
    d->queue_family[queue] = family;
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue)
{
    DeviceData *d = DeviceOf(Key(device));
    d->fns.vkGetDeviceQueue(device, family, index, queue);
    if (*queue) RememberQueue(d, *queue, family);
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2 *info, VkQueue *queue)
{
    DeviceData *d = DeviceOf(Key(device));
    auto next = reinterpret_cast<PFN_vkGetDeviceQueue2>(d->gdpa(device, "vkGetDeviceQueue2"));
    next(device, info, queue);
    if (*queue) RememberQueue(d, *queue, info->queueFamilyIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
    DeviceData *d = DeviceOf(Key(queue));
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    return d->fns.vkQueueSubmit(queue, count, submits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
    DeviceData *d = DeviceOf(Key(queue));
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    return d->submit2(queue, count, submits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2KHR(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
    DeviceData *d = DeviceOf(Key(queue));
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    return (d->submit2_khr ? d->submit2_khr : d->submit2)(queue, count, submits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL QueueBindSparse(VkQueue queue, uint32_t count, const VkBindSparseInfo *binds, VkFence fence)
{
    DeviceData *d = DeviceOf(Key(queue));
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    return d->bind_sparse(queue, count, binds, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL QueueWaitIdle(VkQueue queue)
{
    DeviceData *d = DeviceOf(Key(queue));
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    return d->fns.vkQueueWaitIdle(queue);
}

VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice device)
{
    DeviceData *d = DeviceOf(Key(device));
    std::vector<std::mutex *> locks;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        for (auto &kv : d->queue_lock) locks.push_back(kv.second.get());
    }
    for (auto *l : locks) l->lock();
    const VkResult r = d->fns.vkDeviceWaitIdle(device);
    for (auto *l : locks) l->unlock();
    return r;
}

static void SwapchainFree(SwapchainData *s)
{
    DeviceData *d = s->dev;
    {
        std::lock_guard<std::mutex> hold(s->items_lock);
        s->stop = true;
    }
    s->items_wake.notify_all();
    if (s->presenter.joinable()) s->presenter.join();
    if (s->present_queue)
    {
        std::lock_guard<std::mutex> hold(*d->QueueLock(s->present_queue));
        d->fns.vkQueueWaitIdle(s->present_queue);
    }
    const VkFns &f = d->fns;
    for (auto &image : s->real) s->msm.Free(image);
    for (auto &set : s->out) for (auto &image : set) s->msm.Free(image);
#ifdef MFGSM_AML
    for (auto &image : s->luma_steps) s->msm.Free(image);
    for (int i = 0; i < SwapchainData::kRing; ++i)
    {
        if (s->luma_memory[i]) f.vkFreeMemory(d->device, s->luma_memory[i], nullptr);
        if (s->luma_buffer[i]) f.vkDestroyBuffer(d->device, s->luma_buffer[i], nullptr);
    }
    if (s->luma_ok) LearnSave();
#endif
    // (Round 88n: SMSR's - its last frames done first.)
    for (int i = 0; i < SwapchainData::kSmsrRing; ++i)
        if (s->smsr_used[i]) f.vkWaitForFences(d->device, 1, &s->smsr_fence[i], VK_TRUE, 1000000000ull);
    s->smsr_vk.Destroy(s->msm);
    for (MsmImage &v : s->virt)
    {
        if (v.view) f.vkDestroyImageView(d->device, v.view, nullptr);
        if (v.image) f.vkDestroyImage(d->device, v.image, nullptr);
        if (v.memory) f.vkFreeMemory(d->device, v.memory, nullptr);
    }
    for (VkSemaphore sem : s->smsr_done) if (sem) f.vkDestroySemaphore(d->device, sem, nullptr);
    for (int i = 0; i < SwapchainData::kSmsrRing; ++i) if (s->smsr_fence[i]) f.vkDestroyFence(d->device, s->smsr_fence[i], nullptr);
    if (s->smsr_pool) f.vkDestroyCommandPool(d->device, s->smsr_pool, nullptr);
    // (1.1.4: the FPS counter's - its own submits done first.)
    for (int i = 0; i < SwapchainData::kAlone; ++i)
    {
        if (s->alone_used[i]) f.vkWaitForFences(d->device, 1, &s->alone_fence[i], VK_TRUE, 1000000000ull);
        if (s->alone_fence[i]) f.vkDestroyFence(d->device, s->alone_fence[i], nullptr);
    }
    if (s->alone_pool) f.vkDestroyCommandPool(d->device, s->alone_pool, nullptr);
    s->counter.Destroy();
    s->msm.Destroy();
    for (int i = 0; i < SwapchainData::kRing; ++i) if (s->fence[i]) f.vkDestroyFence(d->device, s->fence[i], nullptr);
    if (s->pool) f.vkDestroyCommandPool(d->device, s->pool, nullptr);
    for (int i = 0; i < SwapchainData::kCopies; ++i) if (s->copy_fence[i]) f.vkDestroyFence(d->device, s->copy_fence[i], nullptr);
    if (s->copy_pool) f.vkDestroyCommandPool(d->device, s->copy_pool, nullptr);
    for (VkSemaphore sem : s->done) if (sem) f.vkDestroySemaphore(d->device, sem, nullptr);
    for (VkSemaphore sem : s->acquired_with) if (sem) f.vkDestroySemaphore(d->device, sem, nullptr);
    for (VkSemaphore sem : s->spare) if (sem) f.vkDestroySemaphore(d->device, sem, nullptr);
    delete s;
}

// (Round 88n: the game's own pictures for an SMSR swapchain - its format, usage and size, readable by SMSR in the working
// format; one "made whole" semaphore each.)
static bool SmsrImages(SwapchainData *s, const VkSwapchainCreateInfoKHR *info)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    VkPhysicalDeviceMemoryProperties mp = {};
    f.vkGetPhysicalDeviceMemoryProperties(d->physical, &mp);
    const VkFormat view_format = Twin(info->imageFormat);
    const bool mutable_format = view_format != info->imageFormat || (info->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR);
    std::vector<VkFormat> formats;
    bool listed = false;
    for (auto *c = reinterpret_cast<const VkBaseInStructure *>(info->pNext); c; c = c->pNext)
        if (c->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO)
        {
            auto *l = reinterpret_cast<const VkImageFormatListCreateInfo *>(c);
            formats.assign(l->pViewFormats, l->pViewFormats + l->viewFormatCount);
            listed = true;
        }
    if (listed && std::find(formats.begin(), formats.end(), view_format) == formats.end()) formats.push_back(view_format);
    VkImageFormatListCreateInfo list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    list.viewFormatCount = static_cast<uint32_t>(formats.size()); list.pViewFormats = formats.data();
    for (size_t i = 0; i < s->images.size(); ++i)
    {
        VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.pNext = listed ? &list : nullptr;
        ii.flags = mutable_format ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
        ii.imageType = VK_IMAGE_TYPE_2D; ii.format = info->imageFormat;
        ii.extent = {s->game_extent.width, s->game_extent.height, 1}; ii.mipLevels = 1; ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = info->imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ii.sharingMode = info->imageSharingMode;
        ii.queueFamilyIndexCount = info->imageSharingMode == VK_SHARING_MODE_CONCURRENT ? info->queueFamilyIndexCount : 0;
        ii.pQueueFamilyIndices = info->imageSharingMode == VK_SHARING_MODE_CONCURRENT ? info->pQueueFamilyIndices : nullptr;
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        MsmImage v;
        if (f.vkCreateImage(d->device, &ii, nullptr, &v.image) != VK_SUCCESS) return false;
        s->virt.push_back(v);
        MsmImage &at = s->virt.back();
        VkMemoryRequirements req = {};
        f.vkGetImageMemoryRequirements(d->device, at.image, &req);
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = t;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        if (type == UINT32_MAX || f.vkAllocateMemory(d->device, &ai, nullptr, &at.memory) != VK_SUCCESS ||
            f.vkBindImageMemory(d->device, at.image, at.memory, 0) != VK_SUCCESS) return false;
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = at.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = view_format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (f.vkCreateImageView(d->device, &vi, nullptr, &at.view) != VK_SUCCESS) return false;
        at.format = view_format; at.w = s->game_extent.width; at.h = s->game_extent.height;
        s->smsr_done.push_back(NewSemaphore(d));
    }
    return true;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *info, const VkAllocationCallbacks *alloc, VkSwapchainKHR *swapchain)
{
    DeviceData *d = DeviceOf(Key(device));
    Settings settings = ReadSettings();
    if (!d->usable) return d->fns.vkCreateSwapchainKHR(device, info, alloc, swapchain);
    // More images (the frames between are shown from them), and copies into and out of them.
    VkSwapchainCreateInfoKHR changed = *info;
    VkSurfaceCapabilitiesKHR caps = {};
    uint32_t extra = 5;
    const bool got_caps = d->instance->surface_caps && d->instance->surface_caps(d->physical, info->surface, &caps) == VK_SUCCESS;
    if (got_caps)
    {
        if (caps.maxImageCount) extra = std::min<uint32_t>(extra, caps.maxImageCount > info->minImageCount ? caps.maxImageCount - info->minImageCount : 0);
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) extra = 0;
    }
    // (Round 88n: SMSR - the game asked for the half size it was told: the real swapchain is the window's own size, and
    // the game draws into pictures of the layer's.)
    const bool smsr = settings.smsr && got_caps && SmsrFits(caps.currentExtent) && info->imageArrayLayers == 1 &&
                      info->imageExtent.width == SmsrHalf(caps.currentExtent).width && info->imageExtent.height == SmsrHalf(caps.currentExtent).height &&
                      (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    if (extra == 0 && !smsr) return d->fns.vkCreateSwapchainKHR(device, info, alloc, swapchain);
    if (smsr) changed.imageExtent = caps.currentExtent;
    changed.minImageCount += extra;
    changed.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult r = d->fns.vkCreateSwapchainKHR(device, &changed, alloc, swapchain);
    if (r != VK_SUCCESS) return d->fns.vkCreateSwapchainKHR(device, info, alloc, swapchain);
    auto *s = new SwapchainData();
    s->dev = d;
    s->swapchain = *swapchain;
    s->format = info->imageFormat;
    s->space = info->imageColorSpace;
    s->work = Twin(info->imageFormat);
    s->extent = smsr ? caps.currentExtent : info->imageExtent;
    s->game_extent = info->imageExtent;
    s->smsr = smsr;
    s->smsr_told = false;
    s->smsr_asked = settings.smsr != 0;
    s->extra = extra;
    s->settings = settings;
#ifdef MFGSM_AML
    smOpt.aml = settings.aml; smOpt.aml_flow = settings.aml_flow; smOpt.game = settings.game;
#endif
    s->config_path = ConfigPath();
    s->config_time = FileTime(s->config_path);
    s->program = ProgramName();
    uint32_t count = 0;
    d->fns.vkGetSwapchainImagesKHR(device, *swapchain, &count, nullptr);
    s->images.resize(count);
    d->fns.vkGetSwapchainImagesKHR(device, *swapchain, &count, s->images.data());
    s->done.resize(count);
    for (auto &sem : s->done) sem = NewSemaphore(d);
    s->acquired_with.assign(count, VK_NULL_HANDLE);
    if (smsr && !SmsrImages(s, info))
    {
        // (Without its pictures the game would draw into a quarter of the window's: it is not made at all.)
        Log("[smsr] the game's pictures could not be made - the swapchain is refused");
        for (MsmImage &v : s->virt)
        {
            if (v.view) d->fns.vkDestroyImageView(device, v.view, nullptr);
            if (v.image) d->fns.vkDestroyImage(device, v.image, nullptr);
            if (v.memory) d->fns.vkFreeMemory(device, v.memory, nullptr);
        }
        for (VkSemaphore sem : s->smsr_done) if (sem) d->fns.vkDestroySemaphore(device, sem, nullptr);
        for (auto &sem : s->done) if (sem) d->fns.vkDestroySemaphore(device, sem, nullptr);
        d->fns.vkDestroySwapchainKHR(device, *swapchain, alloc);
        delete s;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (smsr) Log("[smsr] swapchain %ux%u for the window, the game draws %ux%u into %zu pictures of the layer's", s->extent.width, s->extent.height,
                  s->game_extent.width, s->game_extent.height, s->virt.size());
    s->presenter = std::thread(PresenterLoop, s);
    {
        std::lock_guard<std::mutex> hold(d->lock);
        d->swapchains[*swapchain] = s;
    }
    Log("[layer] swapchain %ux%u, %u images (%u more for the frames between), present mode %d, x%d %s",
        info->imageExtent.width, info->imageExtent.height, count, extra, info->presentMode, settings.multiplier, settings.enabled ? "on" : "off");
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks *alloc)
{
    DeviceData *d = DeviceOf(Key(device));
    SwapchainData *s = nullptr;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->swapchains.find(swapchain);
        if (it != d->swapchains.end()) { s = it->second; d->swapchains.erase(it); }
    }
    if (s) SwapchainFree(s);
    d->fns.vkDestroySwapchainKHR(device, swapchain, alloc);
}

// (Round 88n: an SMSR swapchain's images are the layer's pictures the game draws into.)
VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t *count, VkImage *images)
{
    DeviceData *d = DeviceOf(Key(device));
    SwapchainData *s = nullptr;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->swapchains.find(swapchain);
        if (it != d->swapchains.end()) s = it->second;
    }
    if (!s || !s->smsr) return d->fns.vkGetSwapchainImagesKHR(device, swapchain, count, images);
    const uint32_t n = static_cast<uint32_t>(s->virt.size());
    if (!images) { *count = n; return VK_SUCCESS; }
    const uint32_t k = std::min(*count, n);
    for (uint32_t i = 0; i < k; ++i) images[i] = s->virt[i].image;
    *count = k;
    return k < n ? VK_INCOMPLETE : VK_SUCCESS;
}

// (Round 88n: the game's frame made whole into the real image it is to be shown in - after what its present waits
// for; `done` is what the present then waits for instead. SMSR where it can be, else a plain scaling.)
static bool SmsrPresent(SwapchainData *s, VkQueue queue, const VkPresentInfoKHR *info, VkSemaphore &done)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    const uint32_t i = info->pImageIndices[0];
    if (i >= s->virt.size() || i >= s->images.size()) return false;
    uint32_t family = UINT32_MAX;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->queue_family.find(queue);
        if (it != d->queue_family.end()) family = it->second;
    }
    if (family == UINT32_MAX || family >= d->families.size()) return false;
    if (s->smsr_family != family)
    {
        for (int k = 0; k < SwapchainData::kSmsrRing; ++k)
        {
            if (s->smsr_used[k]) f.vkWaitForFences(d->device, 1, &s->smsr_fence[k], VK_TRUE, 1000000000ull);
            if (s->smsr_fence[k]) f.vkDestroyFence(d->device, s->smsr_fence[k], nullptr);
            s->smsr_fence[k] = VK_NULL_HANDLE; s->smsr_used[k] = false;
        }
        if (s->smsr_pool) f.vkDestroyCommandPool(d->device, s->smsr_pool, nullptr);
        s->smsr_pool = VK_NULL_HANDLE;
        VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; ci.queueFamilyIndex = family;
        if (f.vkCreateCommandPool(d->device, &ci, nullptr, &s->smsr_pool) != VK_SUCCESS) return false;
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = s->smsr_pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = SwapchainData::kSmsrRing;
        if (f.vkAllocateCommandBuffers(d->device, &ai, s->smsr_cb) != VK_SUCCESS) return false;
        for (int k = 0; k < SwapchainData::kSmsrRing; ++k)
        {
            if (d->set_loader_data) d->set_loader_data(d->device, s->smsr_cb[k]);
            else *reinterpret_cast<void **>(s->smsr_cb[k]) = *reinterpret_cast<void **>(d->device);
            VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            if (f.vkCreateFence(d->device, &fi, nullptr, &s->smsr_fence[k]) != VK_SUCCESS) return false;
        }
        s->smsr_family = family;
    }
    if (!s->smsr_tried)
    {
        s->smsr_tried = true;
        std::string why = "this format, or the queue, is not one it works with";
        VkFormatProperties props = {};
        f.vkGetPhysicalDeviceFormatProperties(d->physical, s->work, &props);
        const bool eight = s->work == VK_FORMAT_B8G8R8A8_UNORM || s->work == VK_FORMAT_R8G8B8A8_UNORM || s->work == VK_FORMAT_A8B8G8R8_UNORM_PACK32;
        const bool compute = (d->families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
        s->smsr_vk_ok = eight && compute && (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
                        s->msm.Init(f, [](const char *line) { Log("%s", line); }) &&
                        s->smsr_vk.Init(f, s->msm, s->game_extent.width, s->game_extent.height, why, s->work, SwapchainData::kSmsrRing);
        if (s->smsr_vk_ok) Log("[smsr] SMSR 1.1 in play: each frame the game draws (%ux%u) made %ux%u, before SMFG", s->game_extent.width, s->game_extent.height,
                               s->extent.width, s->extent.height);
        else Log("[smsr] SMSR 1.1 is not here (%s) - the game's frames are scaled up plainly", why.c_str());
    }
    SettingsLook(s);
    s->smsr_vk.strength = s->settings.smsr_strength;
    const int k = s->smsr_ring;
    s->smsr_ring = (k + 1) % SwapchainData::kSmsrRing;
    if (s->smsr_used[k]) { f.vkWaitForFences(d->device, 1, &s->smsr_fence[k], VK_TRUE, 1000000000ull); f.vkResetFences(d->device, 1, &s->smsr_fence[k]); }
    s->smsr_used[k] = false;
    VkCommandBuffer cb = s->smsr_cb[k];
    f.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    f.vkBeginCommandBuffer(cb, &bi);
    s->msm.Settle(cb);
    const MsmImage &v = s->virt[i];
    const VkImage real = s->images[i];
    ImageBarrier(f, cb, v.image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
    ImageBarrier(f, cb, real, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    if (s->smsr_vk_ok)
    {
        s->smsr_vk.Begin(k);
        s->smsr_vk.Run(cb, v);
        VkImageCopy region = {};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {std::min(s->smsr_vk.out.w, s->extent.width), std::min(s->smsr_vk.out.h, s->extent.height), 1};
        f.vkCmdCopyImage(cb, s->smsr_vk.out.image, VK_IMAGE_LAYOUT_GENERAL, real, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    else
    {
        VkImageBlit blit = {};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<int32_t>(v.w), static_cast<int32_t>(v.h), 1};
        blit.dstOffsets[1] = {static_cast<int32_t>(s->extent.width), static_cast<int32_t>(s->extent.height), 1};
        f.vkCmdBlitImage(cb, v.image, VK_IMAGE_LAYOUT_GENERAL, real, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    ImageBarrier(f, cb, real, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    ImageBarrier(f, cb, v.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT, 0,
                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    f.vkEndCommandBuffer(cb);
    std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = info->waitSemaphoreCount; si.pWaitSemaphores = info->pWaitSemaphores; si.pWaitDstStageMask = stages.data();
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s->smsr_done[i];
    VkResult r;
    {
        std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
        r = f.vkQueueSubmit(queue, 1, &si, s->smsr_fence[k]);
    }
    if (r != VK_SUCCESS) { Log("[smsr] its work was refused (%d)", r); return false; }
    s->smsr_used[k] = true;
    done = s->smsr_done[i];
    return true;
}

// (Round 88n: the size a window is - halved for the game while SMSR is picked: SmsrShrinkCaps.)
VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice physical, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *caps)
{
    InstanceData *inst = nullptr;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        auto it = g_physical.find(physical);
        if (it != g_physical.end()) inst = it->second;
    }
    if (!inst || !inst->surface_caps) return VK_ERROR_SURFACE_LOST_KHR;
    const VkResult r = inst->surface_caps(physical, surface, caps);
    if (r == VK_SUCCESS) SmsrShrinkCaps(physical, *caps);
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice physical, const VkPhysicalDeviceSurfaceInfo2KHR *info, VkSurfaceCapabilities2KHR *caps)
{
    InstanceData *inst = nullptr;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        auto it = g_physical.find(physical);
        if (it != g_physical.end()) inst = it->second;
    }
    if (!inst || !inst->surface_caps2) return VK_ERROR_EXTENSION_NOT_PRESENT;
    const VkResult r = inst->surface_caps2(physical, info, caps);
    if (r == VK_SUCCESS) SmsrShrinkCaps(physical, caps->surfaceCapabilities);
    return r;
}

static VkResult QueuePresentInner(VkQueue queue, const VkPresentInfoKHR *info);

VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *info)
{
    // (Round 88n: SMSR - the game's frame made whole first, the present then waits for that; and a swapchain made before
    // SMSR was picked or left is told it is no longer the best one, once, so the game makes it again at the size it is
    // now told.)
    DeviceData *d = DeviceOf(Key(queue));
    SwapchainData *s = nullptr;
    if (info->swapchainCount == 1)
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->swapchains.find(info->pSwapchains[0]);
        if (it != d->swapchains.end()) s = it->second;
    }
    VkPresentInfoKHR whole_info;
    VkSemaphore whole = VK_NULL_HANDLE;
    if (s && s->smsr && SmsrPresent(s, queue, info, whole))
    {
        whole_info = *info;
        whole_info.waitSemaphoreCount = 1; whole_info.pWaitSemaphores = &whole;
        info = &whole_info;
    }
    VkResult r = QueuePresentInner(queue, info);
    if (s && !s->smsr_told && r == VK_SUCCESS && SmsrAsked() != s->smsr_asked)
    {
        s->smsr_told = true;
        r = VK_SUBOPTIMAL_KHR;
        if (info->pResults) info->pResults[0] = r;
        Log("[smsr] SMSR 1.1 %s - the game is asked to make its swapchain again", s->smsr_asked ? "left" : "picked");
    }
    return r;
}

static VkResult QueuePresentInner(VkQueue queue, const VkPresentInfoKHR *info)
{
    DeviceData *d = DeviceOf(Key(queue));
    SwapchainData *s = nullptr;
    if (info->swapchainCount == 1)
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->swapchains.find(info->pSwapchains[0]);
        if (it != d->swapchains.end()) s = it->second;
    }
    if (s)
    {
        VkResult result = VK_SUCCESS;
        SettingsLook(s);
        const bool counter = CounterReady(s);
        if (PresentWithFrames(s, queue, info, &result, counter))
        {
            if (counter) CounterProof(s, queue);
            if (info->pResults) info->pResults[0] = result;
            return result;
        }
        // (As it is - but behind what the presenter still has to show.)
        {
            std::unique_lock<std::mutex> hold(s->items_lock);
            if (!s->items.empty())
            {
                hold.unlock();
                while (true) { std::this_thread::sleep_for(std::chrono::microseconds(200)); std::lock_guard<std::mutex> again(s->items_lock); if (s->items.empty()) break; }
            }
        }
        s->have_before = false;
        ++s->shown_frames;
        // (1.1.4: the FPS counter on the game's frame as it is.)
        VkPresentInfoKHR stamped_info;
        VkSemaphore stamped = VK_NULL_HANDLE;
        if (counter && CounterAlone(s, queue, info, stamped))
        {
            stamped_info = *info;
            stamped_info.waitSemaphoreCount = 1; stamped_info.pWaitSemaphores = &stamped;
            info = &stamped_info;
            CounterProof(s, queue);
        }
        CounterCount(s, true);
        std::lock_guard<std::mutex> chain(s->chain_lock);
        std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
        return d->fns.vkQueuePresentKHR(queue, info);
    }
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    return d->fns.vkQueuePresentKHR(queue, info);
}

// The game takes an image: where the layer's own presenter still holds several (taken for frames between, waiting
// their turn), the driver may answer "not ready" even to a game that waits for ever - then the layer waits for its
// presenter and asks again, within the game's own timeout.
VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t *index)
{
    DeviceData *d = DeviceOf(Key(device));
    SwapchainData *s = nullptr;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        auto it = d->swapchains.find(swapchain);
        if (it != d->swapchains.end()) s = it->second;
    }
    const double until = timeout == UINT64_MAX ? 1e300 : Now() + static_cast<double>(timeout) / 1e9;
    // (1.1.3, GitHub 122: the time the game waits here is the layer's - SwapchainData::own.)
    struct Held { SwapchainData *s; double from; ~Held() { if (s) s->held = s->held.load() + (Now() - from); } } held{s, Now()};
    for (;;)
    {
        VkResult r;
        if (s)
        {
            // (Round 88h: the layer's swapchain - under its lock, in tries of 2 ms, the presenter's own acquires and
            // presents between; a game asking not to wait is asked once.)
            const uint64_t left = timeout == 0 ? 0 : timeout == UINT64_MAX ? 2000000ull :
                                  static_cast<uint64_t>(std::max(0.0, std::min(until - Now(), 0.002)) * 1e9);
            std::lock_guard<std::mutex> chain(s->chain_lock);
            r = d->fns.vkAcquireNextImageKHR(device, swapchain, left, semaphore, fence, index);
        }
        else r = d->fns.vkAcquireNextImageKHR(device, swapchain, timeout == UINT64_MAX ? 100000000ull : timeout, semaphore, fence, index);
        if ((r != VK_NOT_READY && r != VK_TIMEOUT) || timeout == 0 || Now() >= until) return r;
        std::this_thread::sleep_for(std::chrono::microseconds(s ? 200 : 500));
    }
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char *name)
{
    if (PFN_vkVoidFunction mine = Mine(name)) return mine;
    DeviceData *d = DeviceOf(Key(device));
    return d ? d->gdpa(device, name) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (PFN_vkVoidFunction mine = Mine(name)) return mine;
    if (!instance) return nullptr;
    InstanceData *data = InstanceOf(Key(instance));
    return data ? data->gipa(instance, name) : nullptr;
}

static PFN_vkVoidFunction Mine(const char *name)
{
#define MFGSM_MINE(api, fn) if (strcmp(name, api) == 0) return reinterpret_cast<PFN_vkVoidFunction>(fn);
    MFGSM_MINE("vkGetInstanceProcAddr", GetInstanceProcAddr)
    MFGSM_MINE("vkGetDeviceProcAddr", GetDeviceProcAddr)
    MFGSM_MINE("vkCreateInstance", CreateInstance)
    MFGSM_MINE("vkDestroyInstance", DestroyInstance)
    MFGSM_MINE("vkCreateDevice", CreateDevice)
    MFGSM_MINE("vkDestroyDevice", DestroyDevice)
    MFGSM_MINE("vkGetDeviceQueue", GetDeviceQueue)
    MFGSM_MINE("vkGetDeviceQueue2", GetDeviceQueue2)
    MFGSM_MINE("vkQueueSubmit", QueueSubmit)
    MFGSM_MINE("vkQueueSubmit2", QueueSubmit2)
    MFGSM_MINE("vkQueueSubmit2KHR", QueueSubmit2KHR)
    MFGSM_MINE("vkQueueBindSparse", QueueBindSparse)
    MFGSM_MINE("vkQueueWaitIdle", QueueWaitIdle)
    MFGSM_MINE("vkDeviceWaitIdle", DeviceWaitIdle)
    MFGSM_MINE("vkCreateSwapchainKHR", CreateSwapchainKHR)
    MFGSM_MINE("vkDestroySwapchainKHR", DestroySwapchainKHR)
    MFGSM_MINE("vkQueuePresentKHR", QueuePresentKHR)
    MFGSM_MINE("vkAcquireNextImageKHR", AcquireNextImageKHR)
    MFGSM_MINE("vkGetSwapchainImagesKHR", GetSwapchainImagesKHR)
    MFGSM_MINE("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", GetPhysicalDeviceSurfaceCapabilitiesKHR)
    MFGSM_MINE("vkGetPhysicalDeviceSurfaceCapabilities2KHR", GetPhysicalDeviceSurfaceCapabilities2KHR)
#undef MFGSM_MINE
    return nullptr;
}

} // namespace

MFGSM_NEGOTIATE VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *version)
{
    if (!version || version->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) return VK_ERROR_INITIALIZATION_FAILED;
    if (version->loaderLayerInterfaceVersion > 2) version->loaderLayerInterfaceVersion = 2;
    version->pfnGetInstanceProcAddr = GetInstanceProcAddr;
    version->pfnGetDeviceProcAddr = GetDeviceProcAddr;
    version->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

MFGSM_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL mfgsm_vkGetInstanceProcAddr(VkInstance instance, const char *name) { return GetInstanceProcAddr(instance, name); }
MFGSM_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL mfgsm_vkGetDeviceProcAddr(VkDevice device, const char *name) { return GetDeviceProcAddr(device, name); }
