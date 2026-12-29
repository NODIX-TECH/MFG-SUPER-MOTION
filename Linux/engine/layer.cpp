// layer.cpp - MFG SUPER MOTION for Linux: SMFG frame generation as a Vulkan layer (VK_LAYER_MFGSM_frame_generation).
//
// On Linux a program cannot reliably take another program's window and draw over it (Wayland does not allow it), so
// the generator goes where the frames are made: into the game itself, as a Vulkan layer the Vulkan loader puts between
// the game and the driver. Native Vulkan games and every game run by Proton (DXVK, VKD3D-Proton: DirectX 9 to 12 made
// Vulkan) present through it. It is on for a game when MFGSM=1 is in its environment (Steam: launch options
// "MFGSM=1 %command%"); the app (MFG SUPER MOTION for Linux) installs it and writes its settings.
//
// What it does with the game's frames (layer_show.inl, rewritten for 1.1.6 - GitHub 122): the game draws into pictures of the layer's
// own; SMFG (msm_vk.h - the Windows engine's own generator, its passes made SPIR-V) makes the frames between the last real frame and
// this one; a thread shows them, each at its moment plus one delay - the frames between at even steps across the pair (or on an even
// beat: adaptive), then the real one -, in the window's own images. The making and the showing go on queues of the layer's own
// where the card has them, beside the game's work, and nothing of it holds the game.
// Every call on a queue goes through that queue's lock (Vulkan asks it of whoever uses a queue from two threads).
//
// The layer sits last in the chain of layers, next to the driver, wherever the loader put it (1.1.6, the end of this file): MangoHud,
// Steam's overlay and the like draw on the game's frames, on the game's queue, as they do without it - not on every frame shown, from
// our thread.
//
// Settings: a file of key=value lines (Linux: ~/.config/mfgsm/mfgsm.conf; MFGSM_CONFIG names another), read when a
// swapchain is made and every second after: enabled (1/0), mode (0 fixed: the multiplier; 1 adaptive: the target),
// multiplier (1 off, 2..12), target (adaptive: frames shown a second), flow (25..100, percent), search (0 full, 1 fast);
// 1.1.4: counter (the FPS counter in the frame: 0 off, 1 on, 2 with the frame time line, 3 its figures alone), counter_size (50..200,
// percent), counter_pos (its corner: 0 top left, 1 top right, 2 bottom left, 3 bottom right), scene_cuts (1: no frames
// in between across a cut - videos); 1.1.6: ai (1: SMAI makes the frames, smai_vk.h - its networks in ai/ beside the layer), ai_model (0 by
// the card, 4 SMAI 1.2, 5 its light one). Status for the app (~/.cache/mfgsm/status, each second): the game, its FPS, the FPS shown.
// Log: ~/.cache/mfgsm/layer.log (MFGSM_LOG names another).
//
// Built for Linux (CMakeLists.txt: libmfgsm_vk.so) and - for testing on Windows with the same code - as a DLL
// (build-win.cmd: mfgsm_vk.dll, an explicit layer named in VK_INSTANCE_LAYERS).
#include "vk_fns.h"
#include <vulkan/vk_layer.h>
#include "msm_vk.h"
#include "smai_card.h"
#include "smsr_vk.h"
#include "counter_vk.h"
#include "small_vk.h"
#include <atomic>
#include <chrono>
#include <cmath>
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
#include <sys/prctl.h>
#include <pthread.h>
#include <time.h>
#include <cerrno>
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
    int ai = 0;             // 1.1.6: SMAI makes the frames in between (smai_vk.h, smai_draw.inl)
    int ai_model = 0;       // ... which of its networks: 0 by the card, 4 SMAI 1.2, 5 SMAI 1.2 lite (the Windows engine's numbers)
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
        else if (strcmp(line, "multiplier") == 0) s.multiplier = std::clamp(value, 1, 12);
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
        else if (strcmp(line, "ai") == 0) s.ai = value != 0 ? 1 : 0;
        else if (strcmp(line, "ai_model") == 0) s.ai_model = std::clamp(value, 0, 5);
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
        else if (strcmp(line, "counter") == 0) s.counter = std::clamp(value, 0, 3);
        else if (strcmp(line, "counter_size") == 0) s.counter_size = std::clamp(value, 50, 200);
        else if (strcmp(line, "counter_pos") == 0) s.counter_pos = std::clamp(value, 0, 3);
        else if (strcmp(line, "scene_cuts") == 0) s.scene_cuts = value != 0 ? 1 : 0;
    }
    fclose(file);
    return s;
}

// Where SMAI's networks are: MFGSM_AI, or ai/ beside this library - as it was loaded, as it is (a container may load it through a link) - or
// beside the one the app installs.
static std::string SmaiFolder()
{
    if (const char *named = getenv("MFGSM_AI")) if (*named) return named;
    std::vector<std::string> places;
    auto beside = [&](const std::string &file) { const size_t slash = file.find_last_of("/\\"); if (slash != std::string::npos) places.push_back(file.substr(0, slash) + "/ai"); };
#ifdef _WIN32
    HMODULE self = nullptr;
    char path[MAX_PATH] = {};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const char *>(&SmaiFolder), &self) &&
        GetModuleFileNameA(self, path, MAX_PATH)) beside(path);
#else
    Dl_info info = {};
    if (dladdr(reinterpret_cast<void *>(&SmaiFolder), &info) && info.dli_fname)
    {
        beside(info.dli_fname);
        if (char *real = realpath(info.dli_fname, nullptr)) { beside(real); free(real); }
    }
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (data && *data) places.push_back(std::string(data) + "/mfg-super-motion/layer/ai");
    if (home) places.push_back(std::string(home) + "/.local/share/mfg-super-motion/layer/ai");
#endif
    for (const std::string &place : places)
        if (FILE *file = fopen((place + "/smai12-lite.onnx").c_str(), "rb")) { fclose(file); return place; }
    return places.empty() ? "ai" : places.front();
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
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR surface_support = nullptr;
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

struct QueueRef { VkQueue queue = VK_NULL_HANDLE; uint32_t family = UINT32_MAX; };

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
    PFN_vkWaitForPresentKHR wait_present = nullptr;
    PFN_vkWaitForPresent2KHR wait_present2 = nullptr;
    PFN_vkAcquireNextImage2KHR acquire2 = nullptr;
    PFN_vkReleaseSwapchainImagesEXT release_images = nullptr;
    VkFns fns;
    bool usable = false;                        // every call there and storage without format on
    std::vector<VkQueueFamilyProperties> families;
    int long_presents = 0;
    // 1.1.6: queues of the layer's own (AskQueues) - `make` for the frames in between, `draw` for them where they take the card's drawing
    // (the triangles) or a scaling, `show` for the copies into the window's images and the presents, `tell` for the word that a picture is
    // the game's again. None: not to be had.
    QueueRef make, draw, show, tell;
    std::atomic<bool> only_draws{false};        // (LongPresents: `draw` does the making)
    bool Draws(uint32_t family) const { return family < families.size() && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT); }
    std::vector<uint32_t> families_used;        // the families whose queues may use a picture of the layer's
    std::vector<std::unique_ptr<MsmVk>> spare_msm;      // generators a swapchain no longer needs, their passes made
    bool ai_cores = false;                              // (SmaiCard)
    int smai_picked = -1, smai_without = 0;             // SMAI: the app's choice, and what was found too slow for the game with it (SmaiTry)
    std::map<VkQueue, uint32_t> queue_family;
    std::map<VkQueue, std::unique_ptr<std::mutex>> queue_lock;
    std::mutex lock;                            // the maps above, the spare generators
    std::map<VkSwapchainKHR, SwapchainData *> swapchains;
    // (Every call on a queue is under its lock: Vulkan asks it of whoever uses a queue from two threads. NVIDIA's driver - 621.40, seen with no
    // layer at all: Linux/tests/vkgame.cpp, show= - loses the card when one thread hands work to a queue that draws while another is at one
    // that only computes, which Vulkan allows: there one lock is for all of them - LongPresents gives it up.)
    std::atomic<bool> one_lock{false};
    std::mutex all_queues;
    std::mutex *QueueLock(VkQueue queue)
    {
        if (one_lock) return &all_queues;
        std::lock_guard<std::mutex> hold(lock);
        auto &slot = queue_lock[queue];
        if (!slot) slot = std::make_unique<std::mutex>();
        return slot.get();
    }
    // What the loader asks of a layer for an object the layer made itself (a command buffer, a queue it took).
    void LoaderData(void *object) const
    {
        if (set_loader_data) set_loader_data(device, object);
        else *reinterpret_cast<void **>(object) = *reinterpret_cast<void **>(device);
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

#include "layer_show.inl"

// MFGSM_COUNTER_PROOF=<file> (tests): once, some seconds in, the card as it was last put on a frame - read
// back from its patch, written as .ppm (8-bit and 10-bit frames).
static void CounterProof(SwapchainData *s, QueueRef on)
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
    pi.queueFamilyIndex = on.family;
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
            d->LoaderData(cb);
            VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            f.vkBeginCommandBuffer(cb, &begin);
            const bool recorded = s->counter.ReadBack(cb, buffer, w, h, how);
            f.vkEndCommandBuffer(cb);
            VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1; si.pCommandBuffers = &cb;
            VkResult r = VK_ERROR_UNKNOWN;
            if (recorded) r = Submit(d, on.queue, &si, fence);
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

// MFGSM_DUMP=<folder> (tests): pictures written as .ppm - read back through a buffer the CPU sees, at a moment when the
// device is done with them. 8-bit four-channel formats; 1.1.6: 10-bit ones and half floats too (these as light, put on the screen's
// scale: 1 = white). MFGSM_DUMP_RAW=1 besides: 10-bit frames and half floats as they are, in Engine/tests' own form (width, height,
// DXGI's number of the format, a row's bytes, the rows - hdr-all.py reads it).
static float HalfOf(uint16_t h)
{
    const int e = (h >> 10) & 31, m = h & 1023;
    const float v = e == 31 ? 65504.0f : e ? std::ldexp(1.0f + m / 1024.0f, e - 15) : std::ldexp(m / 1024.0f, -14);
    return h & 0x8000 ? -v : v;
}
static void Dump(SwapchainData *s, const MsmImage *const *images, const char *const *names, int count, int pair, QueueRef on)
{
    const char *folder = getenv("MFGSM_DUMP");
    if (!folder || !*folder) return;
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    VkPhysicalDeviceMemoryProperties mp = {};
    f.vkGetPhysicalDeviceMemoryProperties(d->physical, &mp);
    for (int i = 0; i < count; ++i)
    {
        const MsmImage &image = *images[i];
        const bool ten_rgb = image.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32, ten_bgr = image.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
        const bool half = image.format == VK_FORMAT_R16G16B16A16_SFLOAT;
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(s->extent.width) * s->extent.height * (half ? 8 : 4);
        const bool bgra = image.format == VK_FORMAT_B8G8R8A8_UNORM || image.format == VK_FORMAT_B8G8R8A8_SRGB;
        const bool rgba = image.format == VK_FORMAT_R8G8B8A8_UNORM || image.format == VK_FORMAT_R8G8B8A8_SRGB ||
                          image.format == VK_FORMAT_A8B8G8R8_UNORM_PACK32;
        if (!bgra && !rgba && !ten_rgb && !ten_bgr && !half) continue;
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
        ci.commandPool = s->maker.pool; ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ci.commandBufferCount = 1;
        VkCommandBuffer cb = VK_NULL_HANDLE;
        f.vkAllocateCommandBuffers(d->device, &ci, &cb);
        d->LoaderData(cb);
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
        Submit(d, on.queue, &si, fence);
        f.vkWaitForFences(d->device, 1, &fence, VK_TRUE, 5000000000ull);
        void *mapped = nullptr;
        if (f.vkMapMemory(d->device, memory, 0, bytes, 0, &mapped) == VK_SUCCESS && mapped)
        {
            char path[1024];
            static const bool raw = getenv("MFGSM_DUMP_RAW") != nullptr;
            if (raw && (half || ten_rgb))
            {
                snprintf(path, sizeof(path), "%s/pair%05d-%s.raw", folder, pair, names[i]);
                const uint32_t head[4] = {s->extent.width, s->extent.height, half ? 10u : 24u, s->extent.width * (half ? 8u : 4u)};
                if (FILE *file = fopen(path, "wb")) { fwrite(head, 4, 4, file); fwrite(mapped, 1, static_cast<size_t>(bytes), file); fclose(file); }
            }
            snprintf(path, sizeof(path), "%s/pair%05d-%s.ppm", folder, pair, names[i]);
            if (FILE *file = fopen(path, "wb"))
            {
                fprintf(file, "P6\n%u %u\n255\n", s->extent.width, s->extent.height);
                const unsigned char *p = static_cast<const unsigned char *>(mapped);
                std::vector<unsigned char> row(static_cast<size_t>(s->extent.width) * 3);
                for (uint32_t y = 0; y < s->extent.height; ++y)
                {
                    for (uint32_t x = 0; x < s->extent.width; ++x, p += half ? 8 : 4)
                    {
                        if (half || ten_rgb || ten_bgr)
                        {
                            uint16_t h[4]; uint32_t t;
                            memcpy(h, p, half ? 8 : 4); memcpy(&t, p, 4);
                            for (int c = 0; c < 3; ++c)
                            {
                                const float v = half ? HalfOf(h[c]) : ((t >> (ten_bgr ? 20 - 10 * c : 10 * c)) & 1023) / 1023.0f;
                                const float seen = half ? std::pow(std::min(std::max(v, 0.0f), 1.0f), 1.0f / 2.2f) : v;
                                row[x * 3 + c] = static_cast<unsigned char>(seen * 255.0f + 0.5f);
                            }
                            continue;
                        }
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
        f.vkFreeCommandBuffers(d->device, s->maker.pool, 1, &cb);
        f.vkFreeMemory(d->device, memory, nullptr);
        f.vkDestroyBuffer(d->device, buffer, nullptr);
    }
    Log("[dump] pair %d written to %s", pair, folder);
}

// ---- the calls the layer stands in for
static PFN_vkVoidFunction Mine(const char *name);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char *name);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char *name);

// 1.1.6: the layer works last in the chain, next to the driver, wherever the loader put it. The loader hands each layer the list of those
// after it; at its first call this one puts itself behind them all, by standing in for what the last of them calls next. So what other
// layers draw - MangoHud, Steam's overlay, vkBasalt - goes on the game's own frames, on the game's queue, before the layer takes them;
// were they after it, they would be handed every frame shown, from the layer's thread, and draw it on the game's queue behind the
// game's next frame (the frames come out in twos again), or not at all (a queue that only computes). MFGSM_IN_PLACE=1: it stays where it is.
static thread_local PFN_vkGetInstanceProcAddr t_driver_gipa = nullptr;
static thread_local PFN_vkGetDeviceProcAddr t_driver_gdpa = nullptr;
static std::map<void *, PFN_vkGetInstanceProcAddr> g_first_instances;    // (its place as the loader sees it: what comes next there)
static std::map<void *, PFN_vkGetDeviceProcAddr> g_first_devices;
static bool InPlace() { static const bool stays = [] { const char *v = getenv("MFGSM_IN_PLACE"); return v && *v == '1'; }(); return stays; }

template <typename Link> static Link *LinkOf(const void *next, VkStructureType type)
{
    auto *chain = reinterpret_cast<Link *>(const_cast<void *>(next));
    while (chain && !(chain->sType == type && chain->function == VK_LAYER_LINK_INFO)) chain = reinterpret_cast<Link *>(const_cast<void *>(chain->pNext));
    return chain;
}

VKAPI_ATTR VkResult VKAPI_CALL FirstCreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc, VkInstance *instance)
{
    auto *chain = LinkOf<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
    VkLayerInstanceLink *mine = chain->u.pLayerInfo, *last = mine;
    while (last->pNext) last = last->pNext;
    const PFN_vkGetInstanceProcAddr driver = last->pfnNextGetInstanceProcAddr, outer = t_driver_gipa;
    last->pfnNextGetInstanceProcAddr = GetInstanceProcAddr;
    t_driver_gipa = driver;
    const PFN_vkGetInstanceProcAddr next = mine->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = mine->pNext;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(next(VK_NULL_HANDLE, "vkCreateInstance"));
    const VkResult r = create ? create(info, alloc, instance) : VK_ERROR_INITIALIZATION_FAILED;
    t_driver_gipa = outer;
    last->pfnNextGetInstanceProcAddr = driver;
    if (r != VK_SUCCESS) return r;
    std::lock_guard<std::mutex> hold(g_lock);
    g_first_instances[Key(*instance)] = next;
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc, VkInstance *instance)
{
    PFN_vkGetInstanceProcAddr gipa = t_driver_gipa;
    if (InPlace())
    {
        auto *chain = LinkOf<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
        if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
        gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
        chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    }
    if (!gipa) return VK_ERROR_INITIALIZATION_FAILED;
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
    data->surface_support = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>(gipa(*instance, "vkGetPhysicalDeviceSurfaceSupportKHR"));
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
    Log("[layer] %s: MFG SUPER MOTION layer loaded (1.1.6: SMAI 1.2, SMFG 1.5; Vulkan)", ProgramName().c_str());
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance instance, const VkAllocationCallbacks *alloc)
{
    void *const key = Key(instance);
    InstanceData *data = InstanceOf(key);
    if (!data) return;
    data->destroy(instance, alloc);
    std::lock_guard<std::mutex> hold(g_lock);
    g_instances.erase(key);
    g_first_instances.erase(key);
    for (auto it = g_physical.begin(); it != g_physical.end();) it = it->second == data ? g_physical.erase(it) : std::next(it);
    delete data;
}

static InstanceData *InstanceOfPhysical(VkPhysicalDevice physical)
{
    std::lock_guard<std::mutex> hold(g_lock);
    auto it = g_physical.find(physical);
    return it != g_physical.end() ? it->second : nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL FirstCreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *device)
{
    InstanceData *inst = InstanceOfPhysical(physical);
    auto *chain = LinkOf<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo || !inst) return VK_ERROR_INITIALIZATION_FAILED;
    VkLayerDeviceLink *mine = chain->u.pLayerInfo, *last = mine;
    while (last->pNext) last = last->pNext;
    const VkLayerDeviceLink driver = *last;
    const PFN_vkGetInstanceProcAddr outer_gipa = t_driver_gipa;
    const PFN_vkGetDeviceProcAddr outer_gdpa = t_driver_gdpa;
    last->pfnNextGetInstanceProcAddr = GetInstanceProcAddr;
    last->pfnNextGetDeviceProcAddr = GetDeviceProcAddr;
    t_driver_gipa = driver.pfnNextGetInstanceProcAddr;
    t_driver_gdpa = driver.pfnNextGetDeviceProcAddr;
    const PFN_vkGetInstanceProcAddr next_gipa = mine->pfnNextGetInstanceProcAddr;
    const PFN_vkGetDeviceProcAddr next_gdpa = mine->pfnNextGetDeviceProcAddr;
    chain->u.pLayerInfo = mine->pNext;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(next_gipa(inst->instance, "vkCreateDevice"));
    const VkResult r = create ? create(physical, info, alloc, device) : VK_ERROR_INITIALIZATION_FAILED;
    t_driver_gipa = outer_gipa;
    t_driver_gdpa = outer_gdpa;
    *last = driver;
    if (r != VK_SUCCESS) return r;
    std::lock_guard<std::mutex> hold(g_lock);
    g_first_devices[Key(*device)] = next_gdpa;
    return r;
}

static void RememberQueue(DeviceData *d, VkQueue queue, uint32_t family)
{
    std::lock_guard<std::mutex> hold(d->lock);
    d->queue_family[queue] = family;
}

// 1.1.6: the queues the game asks for, and the layer's own beside them.
//   - The showing goes on another queue of the family that draws, where there is one: NVIDIA has sixteen, each getting its turn while the
//     game's own is busy - and shows twice as many a second from there as from one that only computes (Linux/tests/vkgame.cpp, show=).
//   - AMD has one queue that draws and four that compute beside it: the showing goes on one of those.
//   - The making goes on one that computes beside the game's drawing, on both.
// A game that takes all of the computing ones (VKD3D-Proton does) shares its last ones. MFGSM_QUEUE=game: none of its own (everything on the
// game's queue, as on a card that has no other); make, show: only that (tests).
struct QueueAsks
{
    std::vector<VkDeviceQueueCreateInfo> all;
    std::vector<std::vector<float>> priorities;
    struct Pick { uint32_t family = UINT32_MAX, index = 0; };
    Pick make, draw, show, tell;
    bool any = false;
};
static void AskQueues(const std::vector<VkQueueFamilyProperties> &families, const VkDeviceCreateInfo *info, QueueAsks &asks)
{
    asks.all.assign(info->pQueueCreateInfos, info->pQueueCreateInfos + info->queueCreateInfoCount);
    const char *where = getenv("MFGSM_QUEUE");
    if (where && strcmp(where, "game") == 0) return;
    const size_t n = families.size();
    std::vector<uint32_t> game(n, 0), more(n, 0);
    for (const auto &a : asks.all) if (a.queueFamilyIndex < n) game[a.queueFamilyIndex] += a.queueCount;
    uint32_t draws = UINT32_MAX, computes = UINT32_MAX;
    for (uint32_t i = 0; i < n; ++i)
    {
        const VkQueueFlags does = families[i].queueFlags;
        if (!(does & VK_QUEUE_COMPUTE_BIT) || families[i].queueCount == 0) continue;
        uint32_t &best = (does & VK_QUEUE_GRAPHICS_BIT) ? draws : computes;
        if (best == UINT32_MAX || families[i].queueCount > families[best].queueCount) best = i;
    }
    // A queue of the family that is nobody's yet; shared: else the game's last ones.
    auto take = [&](QueueAsks::Pick &to, uint32_t family, bool shared) {
        if (to.family != UINT32_MAX || family == UINT32_MAX) return;
        const uint32_t there = families[family].queueCount;
        if (game[family] + more[family] < there) { to.family = family; to.index = game[family] + more[family]++; }
        else if (shared && game[family] >= there) { to.family = family; to.index = there - 1; }
    };
    take(asks.show, draws, false);
    take(asks.make, computes, true);
    take(asks.show, computes, false);
    if (asks.show.family == UINT32_MAX && computes != UINT32_MAX) asks.show = {computes, families[computes].queueCount > 1 ? families[computes].queueCount - 2 : 0};
    take(asks.make, draws, false);
    take(asks.draw, draws, false);
    take(asks.tell, asks.show.family, false);
    take(asks.tell, computes, false);
    if (where && strcmp(where, "make") == 0) asks.show = QueueAsks::Pick();
    if (where && strcmp(where, "show") == 0) asks.make = asks.draw = QueueAsks::Pick();
    asks.any = asks.make.family != UINT32_MAX || asks.show.family != UINT32_MAX;
    asks.priorities.reserve(n);
    for (uint32_t i = 0; i < n; ++i)
    {
        if (!more[i]) continue;
        size_t at = asks.all.size();
        for (size_t k = 0; k < asks.all.size(); ++k) if (asks.all[k].queueFamilyIndex == i && asks.all[k].flags == 0) at = k;
        std::vector<float> priorities;
        if (at < asks.all.size()) priorities.assign(asks.all[at].pQueuePriorities, asks.all[at].pQueuePriorities + asks.all[at].queueCount);
        else
        {
            asks.all.push_back({VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO});
            asks.all[at].queueFamilyIndex = i;
        }
        priorities.resize(priorities.size() + more[i], 1.0f);
        asks.priorities.push_back(std::move(priorities));
        asks.all[at].queueCount = static_cast<uint32_t>(asks.priorities.back().size());
        asks.all[at].pQueuePriorities = asks.priorities.back().data();
    }
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *device)
{
    InstanceData *inst = InstanceOfPhysical(physical);
    PFN_vkGetInstanceProcAddr gipa = t_driver_gipa;
    PFN_vkGetDeviceProcAddr gdpa = t_driver_gdpa;
    if (InPlace())
    {
        auto *chain = LinkOf<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
        if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
        gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
        gdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
        chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    }
    if (!inst || !gipa || !gdpa) return VK_ERROR_INITIALIZATION_FAILED;
    // The loader's own callback for objects a layer makes (command buffers, queues).
    PFN_vkSetDeviceLoaderData set_loader_data = nullptr;
    for (auto *c = reinterpret_cast<const VkLayerDeviceCreateInfo *>(info->pNext); c; c = reinterpret_cast<const VkLayerDeviceCreateInfo *>(c->pNext))
        if (c->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && c->function == VK_LOADER_DATA_CALLBACK) set_loader_data = c->u.pfnSetDeviceLoaderData;
    // Round 88 (a user's log: the layer in Steam's own window - CrBrowserMain, CrGpuMain, steamwebhelper - and in Proton's helpers -
    // explorer.exe, xalia.exe - when MFGSM=1 is set for all of Steam): those are no games; their frames go through as they are.
    const std::string program = ProgramName();
    static const char *const kNotGames[] = { "steamwebhelper", "CrBrowserMain", "CrGpuMain", "CrUtilityMain", "CrRendererMain", "steam",
                                             "explorer.exe", "xalia.exe", "services.exe", "winedevice.exe", "plugplay.exe", "rpcss.exe",
                                             "tabtip.exe", "vulkandriverque", "vulkaninfo", "fossilize_repl" };
    bool game = true, shows = false;
    for (const char *name : kNotGames) if (program == name) game = false;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) if (strcmp(info->ppEnabledExtensionNames[i], VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) shows = true;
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
    uint32_t count = 0;
    inst->families(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    inst->families(physical, &count, families.data());
    QueueAsks asks;
    if (game && shows && storage) AskQueues(families, info, asks);
    // What SMAI's network may use of the card (1.1.6), asked for with the game's own (smai_card.h). MFGSM_PLAIN=1: nothing of it (tests: 2: no matrix units).
    SmaiCard units;
    std::vector<const char *> names(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount);
    if (game && shows && storage)
    {
        const char *less = getenv("MFGSM_PLAIN");
        units.Look(gipa, inst->instance, physical, info->ppEnabledExtensionNames, info->enabledExtensionCount);
        if (less && atoi(less) == 1) units.half_floats = false;
        if (less && atoi(less) >= 1) units.matrix_units = false;
    }
    auto create = reinterpret_cast<PFN_vkCreateDevice>(gipa(inst->instance, "vkCreateDevice"));
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    if (asks.any || units.half_floats)
    {
        VkDeviceCreateInfo more = changed;
        if (asks.any) { more.queueCreateInfoCount = static_cast<uint32_t>(asks.all.size()); more.pQueueCreateInfos = asks.all.data(); }
        VkDeviceCreateInfo with = more;
        with.pNext = units.Chain(more.pNext);
        if (const char *name = units.Extension()) names.push_back(name);
        with.enabledExtensionCount = static_cast<uint32_t>(names.size()); with.ppEnabledExtensionNames = names.data();
        if (units.half_floats)
        {
            r = create(physical, &with, alloc, device);
            if (r != VK_SUCCESS) { Log("[layer] the card does not give what SMAI asks for beside the game's own (%d) - it calculates plainly", r); units.half_floats = units.matrix_units = false; }
        }
        if (r != VK_SUCCESS && asks.any)
        {
            r = create(physical, &more, alloc, device);
            if (r != VK_SUCCESS) { Log("[layer] no queue of the layer's own (%d) - everything goes on the game's", r); asks.any = false; }
        }
    }
    if (r != VK_SUCCESS) r = create(physical, &changed, alloc, device);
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
    data->wait_present = reinterpret_cast<PFN_vkWaitForPresentKHR>(gdpa(*device, "vkWaitForPresentKHR"));
    data->wait_present2 = reinterpret_cast<PFN_vkWaitForPresent2KHR>(gdpa(*device, "vkWaitForPresent2KHR"));
    data->acquire2 = reinterpret_cast<PFN_vkAcquireNextImage2KHR>(gdpa(*device, "vkAcquireNextImage2KHR"));
    data->release_images = reinterpret_cast<PFN_vkReleaseSwapchainImagesEXT>(gdpa(*device, "vkReleaseSwapchainImagesEXT"));
    if (!data->release_images) data->release_images = reinterpret_cast<PFN_vkReleaseSwapchainImagesEXT>(gdpa(*device, "vkReleaseSwapchainImagesKHR"));
    const bool whole = VkFnsLoad(data->fns, inst->instance, *device, gipa, gdpa);
    data->fns.physical = physical;
    data->ai_cores = units.ai_cores;
    data->fns.half_floats = units.half_floats; data->fns.matrix_units = units.matrix_units;
    data->usable = whole && storage && game;
    VkPhysicalDeviceProperties card = {};
    if (whole) data->fns.vkGetPhysicalDeviceProperties(physical, &card);
    data->one_lock = card.vendorID == 0x10DE;
    data->families = families;
    for (uint32_t i = 0; i < info->queueCreateInfoCount; ++i)
    {
        const uint32_t of = info->pQueueCreateInfos[i].queueFamilyIndex;
        if (of < families.size() && (families[of].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) &&
            std::find(data->families_used.begin(), data->families_used.end(), of) == data->families_used.end()) data->families_used.push_back(of);
    }
    if (data->usable && asks.any)
    {
        auto had = [&](const QueueAsks::Pick &pick) {
            QueueRef ref;
            if (pick.family == UINT32_MAX) return ref;
            data->fns.vkGetDeviceQueue(*device, pick.family, pick.index, &ref.queue);
            if (!ref.queue) return ref;
            ref.family = pick.family;
            data->LoaderData(ref.queue);
            RememberQueue(data, ref.queue, ref.family);
            if (std::find(data->families_used.begin(), data->families_used.end(), ref.family) == data->families_used.end()) data->families_used.push_back(ref.family);
            return ref;
        };
        data->make = had(asks.make); data->draw = had(asks.draw); data->show = had(asks.show); data->tell = had(asks.tell);
        Log("[layer] queues of the layer's own: the frames made on %d.%u, shown from %d.%u (family.queue)", static_cast<int>(data->make.family), asks.make.index,
            static_cast<int>(data->show.family), asks.show.index);
    }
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
    if (!device) return;
    void *const key = Key(device);
    DeviceData *data = DeviceOf(key);
    if (!data) return;
#ifdef MFGSM_AML
    // (What was learnt is kept, and the hand no longer listened to, before the game goes.)
    LearnClose();
#endif
    for (auto &msm : data->spare_msm) msm->Destroy();
    data->destroy(device, alloc);
    std::lock_guard<std::mutex> hold(g_lock);
    g_devices.erase(key);
    g_first_devices.erase(key);
    delete data;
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
    if (d->one_lock) locks.push_back(&d->all_queues);
    else
    {
        std::lock_guard<std::mutex> hold(d->lock);
        for (auto &kv : d->queue_lock) locks.push_back(kv.second.get());
    }
    for (auto *l : locks) l->lock();
    const VkResult r = d->fns.vkDeviceWaitIdle(device);
    for (auto *l : locks) l->unlock();
    return r;
}

static SwapchainData *SwapchainOf(DeviceData *d, VkSwapchainKHR swapchain)
{
    std::lock_guard<std::mutex> hold(d->lock);
    auto it = d->swapchains.find(swapchain);
    return it != d->swapchains.end() ? it->second : nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *info, const VkAllocationCallbacks *alloc, VkSwapchainKHR *swapchain)
{
    DeviceData *d = DeviceOf(Key(device));
    const VkFns &f = d->fns;
    // (The one it takes the place of shows nothing more: the driver is told of it below, and the layer's own thread must be done with it.)
    if (info->oldSwapchain) if (SwapchainData *old = SwapchainOf(d, info->oldSwapchain)) SwapchainStop(old);
    if (!d->usable) return f.vkCreateSwapchainKHR(device, info, alloc, swapchain);
    const Settings settings = ReadSettings();
    VkSurfaceCapabilitiesKHR caps = {};
    const bool got_caps = d->instance->surface_caps && d->instance->surface_caps(d->physical, info->surface, &caps) == VK_SUCCESS;
    VkFormatProperties props = {};
    f.vkGetPhysicalDeviceFormatProperties(d->physical, Twin(info->imageFormat), &props);
    const VkFormatFeatureFlags read = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    const bool can = got_caps && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) && (props.optimalTilingFeatures & read) == read && info->imageArrayLayers == 1 &&
                     !(info->flags & (VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR | VK_SWAPCHAIN_CREATE_SPLIT_INSTANCE_BIND_REGIONS_BIT_KHR)) &&
                     info->presentMode != VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR && info->presentMode != VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR;
    if (!can)
    {
        Log("[layer] swapchain %ux%u, format %d: not one frames are made for - it goes through as it is", info->imageExtent.width, info->imageExtent.height, info->imageFormat);
        return f.vkCreateSwapchainKHR(device, info, alloc, swapchain);
    }
    // (Round 88n: SMSR - the game asked for the half size it was told: the real swapchain is the window's own size.)
    const bool smsr = settings.smsr && SmsrFits(caps.currentExtent) && info->imageExtent.width == SmsrHalf(caps.currentExtent).width &&
                      info->imageExtent.height == SmsrHalf(caps.currentExtent).height;
    // The window's images: the layer's alone, copied into and shown by one queue. With "V-Sync" few - every one of them waiting is a beat of
    // the screen's between the hand and the eye; without, enough for the frames shown within one of its beats (a compositor keeps each that long).
    VkSwapchainCreateInfoKHR changed = *info;
    uint32_t want = std::max(info->minImageCount, InTurn(info->presentMode) ? 3u : 4u + (settings.mode == 1 ? 3u : static_cast<uint32_t>(std::clamp(settings.multiplier - 1, 1, 3))));
    if (caps.maxImageCount) want = std::max(info->minImageCount, std::min(want, caps.maxImageCount));
    changed.minImageCount = want;
    changed.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT | (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (smsr) changed.imageExtent = caps.currentExtent;
    VkBool32 shows = VK_FALSE;
    const bool own_show = d->show.queue && d->instance->surface_support && d->instance->surface_support(d->physical, d->show.family, info->surface, &shows) == VK_SUCCESS && shows;
    if (own_show) { changed.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE; changed.queueFamilyIndexCount = 0; changed.pQueueFamilyIndices = nullptr; }
    VkResult r = f.vkCreateSwapchainKHR(device, &changed, alloc, swapchain);
    if (r != VK_SUCCESS) return f.vkCreateSwapchainKHR(device, info, alloc, swapchain);
    auto *s = new SwapchainData();
    s->dev = d;
    s->swapchain = *swapchain;
    s->format = info->imageFormat;
    s->space = info->imageColorSpace;
    s->mode = info->presentMode;
    s->work = s->out_format = Twin(info->imageFormat);
    s->extent = smsr ? caps.currentExtent : info->imageExtent;
    s->game_extent = info->imageExtent;
    s->game_count = info->minImageCount;
    s->smsr = smsr;
    s->smsr_asked = settings.smsr != 0;
    s->own_show = own_show;
    s->settings = settings;
#ifdef MFGSM_AML
    smOpt.aml = settings.aml; smOpt.aml_flow = settings.aml_flow; smOpt.game = settings.game;
#endif
    s->config_path = ConfigPath();
    s->config_time = FileTime(s->config_path);
    s->program = ProgramName();
    uint32_t count = 0;
    f.vkGetSwapchainImagesKHR(device, *swapchain, &count, nullptr);
    s->window.resize(count);
    f.vkGetSwapchainImagesKHR(device, *swapchain, &count, s->window.data());
    s->done.resize(count);
    for (auto &sem : s->done) sem = NewSemaphore(d);
    s->window_free = NewFence(d);
    for (Turn &t : s->turns) t.fence = NewFence(d);
    for (Copy &c : s->copies) c.fence = NewFence(d);
    // The game's pictures: what it asked for, and three more - the frame before, the one after, the one still to be shown.
    const uint32_t pictures = std::clamp(std::max(info->minImageCount, 3u) + 3u, 6u, static_cast<uint32_t>(kMostImages));
    if (!GameImages(s, info, pictures))
    {
        Log("[layer] %s", smsr ? "SMSR's pictures for the game could not be made - the swapchain is refused" : "the game's pictures could not be made - its frames go through as they are");
        SwapchainFree(s);
        f.vkDestroySwapchainKHR(device, *swapchain, alloc);
        // (Without them an SMSR game would draw into a quarter of the window's.)
        if (smsr) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        VkSwapchainCreateInfoKHR plain = *info;
        plain.oldSwapchain = VK_NULL_HANDLE;
        return f.vkCreateSwapchainKHR(device, &plain, alloc, swapchain);
    }
    {
        std::lock_guard<std::mutex> hold(d->lock);
        d->swapchains[*swapchain] = s;
    }
    if (smsr) Log("[smsr] swapchain %ux%u for the window, the game draws %ux%u", s->extent.width, s->extent.height, s->game_extent.width, s->game_extent.height);
    Log("[layer] swapchain %ux%u, present mode %d: %u images for the window, %u pictures for the game (it asked for %u), x%d %s", info->imageExtent.width, info->imageExtent.height,
        info->presentMode, count, pictures, info->minImageCount, settings.multiplier, settings.enabled ? "on" : "off");
    s->watcher = std::thread(WatchLoop, s);
    s->making = std::thread(MakeLoop, s);
    s->showing = std::thread(ShowLoop, s);
    if (WantsFrames(settings) || smsr) PrepareOnce(s);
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

// (The images the game is given are the layer's pictures it draws into.)
VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t *count, VkImage *images)
{
    DeviceData *d = DeviceOf(Key(device));
    SwapchainData *s = SwapchainOf(d, swapchain);
    if (!s) return d->fns.vkGetSwapchainImagesKHR(device, swapchain, count, images);
    const uint32_t n = static_cast<uint32_t>(s->images.size());
    if (!images) { *count = n; return VK_SUCCESS; }
    const uint32_t k = std::min(*count, n);
    for (uint32_t i = 0; i < k; ++i) images[i] = s->images[i].pic.image;
    *count = k;
    return k < n ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t *index)
{
    DeviceData *d = DeviceOf(Key(device));
    if (SwapchainData *s = SwapchainOf(d, swapchain)) return GameAcquire(s, timeout, semaphore, fence, index);
    return d->fns.vkAcquireNextImageKHR(device, swapchain, timeout, semaphore, fence, index);
}

VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImage2KHR(VkDevice device, const VkAcquireNextImageInfoKHR *info, uint32_t *index)
{
    DeviceData *d = DeviceOf(Key(device));
    if (SwapchainData *s = SwapchainOf(d, info->swapchain)) return GameAcquire(s, info->timeout, info->semaphore, info->fence, index);
    return d->acquire2(device, info, index);
}

VKAPI_ATTR VkResult VKAPI_CALL WaitForPresentKHR(VkDevice device, VkSwapchainKHR swapchain, uint64_t id, uint64_t timeout)
{
    DeviceData *d = DeviceOf(Key(device));
    if (SwapchainData *s = SwapchainOf(d, swapchain))
        return GameWaits(s, id, timeout, [&](uint64_t of, uint64_t left) { return d->wait_present(device, swapchain, of, left); });
    return d->wait_present(device, swapchain, id, timeout);
}

VKAPI_ATTR VkResult VKAPI_CALL WaitForPresent2KHR(VkDevice device, VkSwapchainKHR swapchain, const VkPresentWait2InfoKHR *info)
{
    DeviceData *d = DeviceOf(Key(device));
    if (SwapchainData *s = SwapchainOf(d, swapchain))
        return GameWaits(s, info->presentId, info->timeout, [&](uint64_t of, uint64_t left) {
            VkPresentWait2InfoKHR rest = *info;
            rest.presentId = of; rest.timeout = left;
            return d->wait_present2(device, swapchain, &rest);
        });
    return d->wait_present2(device, swapchain, info);
}

VKAPI_ATTR VkResult VKAPI_CALL ReleaseSwapchainImages(VkDevice device, const VkReleaseSwapchainImagesInfoEXT *info)
{
    DeviceData *d = DeviceOf(Key(device));
    if (SwapchainData *s = SwapchainOf(d, info->swapchain)) { GameReleases(s, info->imageIndexCount, info->pImageIndices); return VK_SUCCESS; }
    return d->release_images(device, info);
}

VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *info)
{
    DeviceData *d = DeviceOf(Key(queue));
    std::vector<uint32_t> others;
    VkResult worst = VK_SUCCESS;
    bool waited = false;
    auto told = [&](uint32_t i, VkResult r) {
        if (info->pResults) info->pResults[i] = r;
        if (r < 0 ? (worst >= 0 || r < worst) : (worst == VK_SUCCESS)) worst = r;
    };
    for (uint32_t i = 0; i < info->swapchainCount; ++i)
    {
        SwapchainData *s = SwapchainOf(d, info->pSwapchains[i]);
        if (!s) { others.push_back(i); continue; }
        VkResult r = GamePresent(s, queue, info, i, !waited);
        waited = true;
        // (Round 88n: a swapchain made before SMSR was picked or left is told it is no longer the best one, once, so the game makes it
        // again at the size it is now told.)
        if (!s->smsr_told && r == VK_SUCCESS && SmsrAsked() != s->smsr_asked)
        {
            s->smsr_told = true;
            r = VK_SUBOPTIMAL_KHR;
            Log("[smsr] SMSR 1.1 %s - the game is asked to make its swapchain again", s->smsr_asked ? "left" : "picked");
        }
        told(i, r);
    }
    if (others.empty()) return worst;
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    if (!waited) return d->fns.vkQueuePresentKHR(queue, info);
    // (Some of its swapchains are the layer's, some are not - what the present waits for is over once the queue is.)
    d->fns.vkQueueWaitIdle(queue);
    for (uint32_t i : others)
    {
        VkPresentInfoKHR one = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        one.swapchainCount = 1; one.pSwapchains = &info->pSwapchains[i]; one.pImageIndices = &info->pImageIndices[i];
        told(i, d->fns.vkQueuePresentKHR(queue, &one));
    }
    return worst;
}

// (Round 88n: the size a window is - halved for the game while SMSR is picked: SmsrShrinkCaps.)
VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice physical, VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *caps)
{
    InstanceData *inst = InstanceOfPhysical(physical);
    if (!inst || !inst->surface_caps) return VK_ERROR_SURFACE_LOST_KHR;
    const VkResult r = inst->surface_caps(physical, surface, caps);
    if (r == VK_SUCCESS) SmsrShrinkCaps(physical, *caps);
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice physical, const VkPhysicalDeviceSurfaceInfo2KHR *info, VkSurfaceCapabilities2KHR *caps)
{
    InstanceData *inst = InstanceOfPhysical(physical);
    if (!inst || !inst->surface_caps2) return VK_ERROR_EXTENSION_NOT_PRESENT;
    const VkResult r = inst->surface_caps2(physical, info, caps);
    if (r == VK_SUCCESS) SmsrShrinkCaps(physical, caps->surfaceCapabilities);
    return r;
}

// (A call the driver does not have for this device - an extension the game did not turn on - is not there with the layer either.)
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char *name)
{
    DeviceData *d = DeviceOf(Key(device));
    const PFN_vkVoidFunction next = d ? d->gdpa(device, name) : nullptr;
    const PFN_vkVoidFunction mine = Mine(name);
    return next && mine ? mine : next;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (PFN_vkVoidFunction mine = Mine(name)) return mine;
    if (!instance) return nullptr;
    InstanceData *data = InstanceOf(Key(instance));
    return data ? data->gipa(instance, name) : nullptr;
}

// (The layer as the loader sees it: it only passes on what comes next there - see FirstCreateInstance.)
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL FirstGetDeviceProcAddr(VkDevice device, const char *name)
{
    if (strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(FirstGetDeviceProcAddr);
    PFN_vkGetDeviceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        auto it = g_first_devices.find(Key(device));
        if (it != g_first_devices.end()) next = it->second;
    }
    return next ? next(device, name) : GetDeviceProcAddr(device, name);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL FirstGetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (strcmp(name, "vkGetInstanceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(FirstGetInstanceProcAddr);
    if (strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(FirstGetDeviceProcAddr);
    if (strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(FirstCreateInstance);
    if (strcmp(name, "vkCreateDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(FirstCreateDevice);
    if (!instance) return nullptr;
    PFN_vkGetInstanceProcAddr next = nullptr;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        auto it = g_first_instances.find(Key(instance));
        if (it != g_first_instances.end()) next = it->second;
    }
    return next ? next(instance, name) : GetInstanceProcAddr(instance, name);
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
    MFGSM_MINE("vkAcquireNextImage2KHR", AcquireNextImage2KHR)
    MFGSM_MINE("vkGetSwapchainImagesKHR", GetSwapchainImagesKHR)
    MFGSM_MINE("vkWaitForPresentKHR", WaitForPresentKHR)
    MFGSM_MINE("vkWaitForPresent2KHR", WaitForPresent2KHR)
    MFGSM_MINE("vkReleaseSwapchainImagesEXT", ReleaseSwapchainImages)
    MFGSM_MINE("vkReleaseSwapchainImagesKHR", ReleaseSwapchainImages)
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
    version->pfnGetInstanceProcAddr = InPlace() ? GetInstanceProcAddr : FirstGetInstanceProcAddr;
    version->pfnGetDeviceProcAddr = InPlace() ? GetDeviceProcAddr : FirstGetDeviceProcAddr;
    version->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

MFGSM_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL mfgsm_vkGetInstanceProcAddr(VkInstance instance, const char *name) { return InPlace() ? GetInstanceProcAddr(instance, name) : FirstGetInstanceProcAddr(instance, name); }
MFGSM_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL mfgsm_vkGetDeviceProcAddr(VkDevice device, const char *name) { return InPlace() ? GetDeviceProcAddr(device, name) : FirstGetDeviceProcAddr(device, name); }
