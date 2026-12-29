// video.cpp - Super Video for Linux (mfgsm-video <job file>): a video made smoother with SMFG, as the Windows engine's
// "--video" makes it (Engine\sm_video.inl), with the same job file and the same lines to the app.
//
// The job file is lines of key=value: video_input, video_output, video_multiplier (1 none, 2..6), video_height (0 the
// video's own, else the new one's height - the width follows), video_codec (0 H.264, 1 HEVC), upscaler (0 Lanczos,
// 1 sharpened, 2 integer, 3 nearest, 4 Anime4K - here Lanczos; 5 SMSR 1.0 - round 88k: our own network makes each frame
// twice as large on the card, smsr_vk.h, then Lanczos to the height asked), msm_search (0 in full, 1 the lighter one), video_share
// (the motion search's size, percent), msm_ai (1: SMAI makes the frames, below), ai_model (0 by the card, 4 SMAI 1.2, 5 its light one).
//
// SMAI (1.1.6; until then RIFE through ncnn): our own network, the one the games get - smai_vk.h, on any card -, its files in ai/ beside this
// program. A video is not in a hurry: the full one on every card, the light one only where the "card" is the processor. Not there: SMFG makes
// the frames, and the log says why.
//
// The pictures come and go through ffmpeg (which Linux has where Windows has Media Foundation): one ffmpeg reads the
// video out as RGBA pictures, another takes the new pictures - and the sound of the video - into the new file. SMFG
// (msm_vk.h) runs on the card through Vulkan, with no window: each pair's frames between drawn at their moments.
//
// Lines to the app: "@video <frames done> <frames in all>", "@video done", "@video stopped", "@error video <what>".
// "stop" on its stdin: the video ends where it is (the file is closed whole).
#include "vk_fns.h"
#include "msm_vk.h"
#include "smai_card.h"
#include "smsr_vk.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define popen _popen
#define pclose _pclose
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace {

std::atomic<bool> g_stop{false};

void Say(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

int Fail(const char *what, int code)
{
    Say("@error video %s", what);
    return code;
}

struct Job
{
    std::string input, output;
    int multiplier = 2, height = 0, codec = 0, upscaler = 0, search = 1, share = 50, smsr_strength = 100, ai_model = 0;
    bool ai = false;
};

bool ReadJob(const char *path, Job &job)
{
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    char line[4096];
    while (fgets(line, sizeof(line), file))
    {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *value = eq + 1;
        const std::string key = line;
        if (key == "video_input") job.input = value;
        else if (key == "video_output") job.output = value;
        else if (key == "video_multiplier") job.multiplier = std::clamp(atoi(value), 1, 6);
        else if (key == "video_height") job.height = std::clamp(atoi(value), 0, 4320);
        else if (key == "video_codec") job.codec = std::clamp(atoi(value), 0, 1);
        else if (key == "video_share") job.share = std::clamp(atoi(value), 25, 100);
        else if (key == "upscaler") job.upscaler = std::clamp(atoi(value), 0, 5);
        else if (key == "smsr_strength") job.smsr_strength = std::clamp(atoi(value), 0, 200);
        else if (key == "msm_search") job.search = atoi(value) != 0 ? 1 : 0;
        else if (key == "msm_ai") job.ai = atoi(value) != 0;
        else if (key == "ai_model") job.ai_model = std::clamp(atoi(value), 0, 5);
    }
    fclose(file);
    return !job.input.empty() && !job.output.empty();
}

// A path as one word of a command line.
std::string Quoted(const std::string &path)
{
#ifdef _WIN32
    return "\"" + path + "\"";
#else
    std::string out = "'";
    for (char c : path) { if (c == '\'') out += "'\\''"; else out += c; }
    return out + "'";
#endif
}

std::string Run(const std::string &command)
{
    std::string out;
    if (FILE *pipe = popen(command.c_str(), "r"))
    {
        char buffer[512];
        while (fgets(buffer, sizeof(buffer), pipe)) out += buffer;
        pclose(pipe);
    }
    return out;
}

std::string Value(const std::string &text, const char *key)
{
    const std::string k = std::string(key) + "=";
    size_t at = 0;
    while ((at = text.find(k, at)) != std::string::npos)
    {
        if (at == 0 || text[at - 1] == '\n')
        {
            const size_t end = text.find_first_of("\r\n", at);
            return text.substr(at + k.size(), end == std::string::npos ? std::string::npos : end - at - k.size());
        }
        at += k.size();
    }
    return "";
}

// ---- Vulkan with no window: the instance, one card, one queue that computes
struct Gpu
{
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkFns f;
    std::string name;
    bool cpu = false;           // the "card" is the processor drawing as one (llvmpipe)
};

bool GpuOpen(Gpu &g, std::string &why)
{
#ifdef _WIN32
    HMODULE library = LoadLibraryA("vulkan-1.dll");
    if (library) g.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(library, "vkGetInstanceProcAddr"));
#else
    void *library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (library) g.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
#endif
    if (!g.gipa) { why = "Vulkan is not on this PC (libvulkan.so.1)"; return false; }
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(g.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "MFG SUPER MOTION Super Video";
    app.apiVersion = VK_API_VERSION_1_3;            // (the card's matrix units are asked for by it; nothing here needs more than 1.1)
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.pApplicationInfo = &app;
    if (!create_instance || create_instance(&ii, nullptr, &g.instance) != VK_SUCCESS) { why = "Vulkan did not start"; return false; }
    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(g.gipa(g.instance, "vkEnumeratePhysicalDevices"));
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(g.gipa(g.instance, "vkGetPhysicalDeviceProperties"));
    auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(g.gipa(g.instance, "vkGetPhysicalDeviceFeatures"));
    auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(g.gipa(g.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    uint32_t count = 0;
    enumerate(g.instance, &count, nullptr);
    std::vector<VkPhysicalDevice> all(count);
    if (count) enumerate(g.instance, &count, all.data());
    // The card: one that can write pictures without naming their format - a card of its own first, then one in the
    // processor, then anything (llvmpipe: the processor itself).
    int best = -1;
    for (VkPhysicalDevice p : all)
    {
        VkPhysicalDeviceFeatures have = {};
        features(p, &have);
        if (!have.shaderStorageImageWriteWithoutFormat) continue;
        VkPhysicalDeviceProperties props = {};
        properties(p, &props);
        const int rank = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 :
                         props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 0 : 1;
        if (rank > best) { best = rank; g.physical = p; g.name = props.deviceName; g.cpu = rank == 0; }
    }
    if (!g.physical) { why = "no card here can run SMFG (it writes pictures without naming their format)"; return false; }
    families(g.physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> fam(count);
    families(g.physical, &count, fam.data());
    g.family = UINT32_MAX;
    for (uint32_t i = 0; i < count && g.family == UINT32_MAX; ++i) if (fam[i].queueFlags & VK_QUEUE_COMPUTE_BIT) g.family = i;
    if (g.family == UINT32_MAX) { why = "the card has no queue that computes"; return false; }
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = g.family; qi.queueCount = 1; qi.pQueuePriorities = &priority;
    VkPhysicalDeviceFeatures wanted = {};
    wanted.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi; di.pEnabledFeatures = &wanted;
    auto create_device = reinterpret_cast<PFN_vkCreateDevice>(g.gipa(g.instance, "vkCreateDevice"));
    // (What SMAI's network may use of the card: smai_card.h. Refused: without it.)
    SmaiCard units;
    units.Look(g.gipa, g.instance, g.physical, nullptr, 0);
    VkDeviceCreateInfo with = di;
    with.pNext = units.Chain(nullptr);
    const char *const extension = units.Extension();
    if (extension) { with.enabledExtensionCount = 1; with.ppEnabledExtensionNames = &extension; }
    if (create_device(g.physical, &with, nullptr, &g.device) != VK_SUCCESS)
    {
        units.half_floats = units.matrix_units = false;
        if (create_device(g.physical, &di, nullptr, &g.device) != VK_SUCCESS) { why = "the card did not start"; return false; }
    }
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(g.gipa(g.instance, "vkGetDeviceProcAddr"));
    // (Swapchain and surface calls are not had without a window: not needed here.)
    VkFnsLoad(g.f, g.instance, g.device, g.gipa, gdpa);
    g.f.physical = g.physical;
    g.f.half_floats = units.half_floats; g.f.matrix_units = units.matrix_units;
    if (!g.f.vkCreateImage || !g.f.vkCmdDispatch || !g.f.vkCmdCopyBufferToImage || !g.f.vkQueueSubmit) { why = "a Vulkan call is missing"; return false; }
    g.f.vkGetDeviceQueue(g.device, g.family, 0, &g.queue);
    return true;
}

// A buffer the processor reads and writes.
struct HostBuffer
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *data = nullptr;
};

bool MakeBuffer(Gpu &g, VkDeviceSize bytes, VkBufferUsageFlags usage, HostBuffer &out)
{
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (g.f.vkCreateBuffer(g.device, &bi, nullptr, &out.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req = {};
    g.f.vkGetBufferMemoryRequirements(g.device, out.buffer, &req);
    VkPhysicalDeviceMemoryProperties mp = {};
    g.f.vkGetPhysicalDeviceMemoryProperties(g.physical, &mp);
    const VkMemoryPropertyFlags need = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = UINT32_MAX;
    // (Cached memory first: the new pictures are read back by the processor.)
    for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
        if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & (need | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) == (need | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) type = t;
    for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
        if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & need) == need) type = t;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size; ai.memoryTypeIndex = type;
    if (type == UINT32_MAX || g.f.vkAllocateMemory(g.device, &ai, nullptr, &out.memory) != VK_SUCCESS) return false;
    g.f.vkBindBufferMemory(g.device, out.buffer, out.memory, 0);
    void *mapped = nullptr;
    if (g.f.vkMapMemory(g.device, out.memory, 0, bytes, 0, &mapped) != VK_SUCCESS) return false;
    out.data = static_cast<unsigned char *>(mapped);
    return true;
}

bool ReadAll(FILE *from, unsigned char *into, size_t bytes)
{
    size_t got = 0;
    while (got < bytes)
    {
        const size_t n = fread(into + got, 1, bytes - got, from);
        if (n == 0) return false;
        got += n;
    }
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "mfgsm-video <job file>\n"); return 1; }
#ifndef _WIN32
    // (The layer is not for this program: it has no window.)
    setenv("DISABLE_MFGSM", "1", 1);
#else
    _putenv("DISABLE_MFGSM=1");
#endif
    Job job;
    if (!ReadJob(argv[1], job)) return Fail("the job file could not be read", 2);
    // What the video is.
    const std::string probe = Run("ffprobe -v error -select_streams v:0 -show_entries stream=width,height,r_frame_rate,nb_frames:format=duration -of default=nw=1 " +
                                  Quoted(job.input) + " 2>&1");
    const int w = atoi(Value(probe, "width").c_str()), h = atoi(Value(probe, "height").c_str());
    if (w <= 0 || h <= 0)
    {
        if (Run("ffprobe -version 2>&1").find("ffprobe version") == std::string::npos) return Fail("ffmpeg is not installed (sudo apt install ffmpeg)", 3);
        return Fail("the video could not be opened", 4);
    }
    int rate_num = 30, rate_den = 1;
    {
        const std::string rate = Value(probe, "r_frame_rate");
        if (sscanf(rate.c_str(), "%d/%d", &rate_num, &rate_den) != 2 || rate_num <= 0 || rate_den <= 0) { rate_num = 30; rate_den = 1; }
    }
    long long total = atoll(Value(probe, "nb_frames").c_str());
    if (total <= 0) total = static_cast<long long>(atof(Value(probe, "duration").c_str()) * rate_num / rate_den + 0.5);
    const bool sound = !Run("ffprobe -v error -select_streams a:0 -show_entries stream=codec_name -of csv=p=0 " + Quoted(job.input) + " 2>&1").empty();
    // The card.
    Gpu g;
    std::string why;
    if (!GpuOpen(g, why)) return Fail(why.c_str(), 5);
    MsmVk msm;
    if (!msm.Init(g.f, [](const char *line) { fprintf(stderr, "%s\n", line); })) return Fail("SMFG did not start on the card", 6);
    if (!msm.Ready(static_cast<uint32_t>(w), static_cast<uint32_t>(h), job.share)) return Fail("SMFG could not take pictures of this size", 6);
    if (job.ai && job.multiplier > 1)
    {
        std::string ai_why, dir = ".";
#ifdef _WIN32
        if (const char *named = getenv("MFGSM_AI")) dir = named;
#else
        char self[4096] = {};
        const ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
        if (n > 0) dir = std::string(self, static_cast<size_t>(n));
        dir = dir.substr(0, dir.find_last_of('/')) + "/ai";
#endif
        const int model = job.ai_model == 4 || job.ai_model == 5 ? job.ai_model : g.cpu ? 5 : 4;
        if (msm.AiMake(dir, model, ai_why)) { msm.AiTake(); msm.AiUse(true); }
        else fprintf(stderr, "[video] SMAI is not here (%s) - SMFG makes the frames\n", ai_why.c_str());
    }
    fprintf(stderr, "[video] %dx%d at %d/%d, %lld frames, x%d, on %s\n", w, h, rate_num, rate_den, total, job.multiplier, g.name.c_str());
    const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    const int between = job.multiplier - 1;
    MsmImage real[2], out[5];
    for (auto &image : real)
        if (!msm.MakeImage(w, h, format, image, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
            return Fail("the card has no room for the pictures", 7);
    for (int i = 0; i < between; ++i)
        if (!msm.MakeImage(w, h, format, out[i])) return Fail("the card has no room for the pictures", 7);
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(w) * h * 4;
    // Round 88k, SMSR 1.0: a video made taller than it is - every frame, made or real, twice as large by our network
    // on the card (smsr_vk.h), and ffmpeg's Lanczos takes that to the height asked.
    SmsrVk smsr;
    bool use_smsr = false;
    if (job.upscaler == 5 && job.height > h)
    {
        std::string smsr_why;
        use_smsr = smsr.Init(g.f, msm, static_cast<uint32_t>(w), static_cast<uint32_t>(h), smsr_why);
        smsr.strength = job.smsr_strength;
        if (use_smsr) fprintf(stderr, "[video] SMSR 1.1: %dx%d made %dx%d on the card, then Lanczos to %d high\n", w, h, 2 * w, 2 * h, job.height);
        else fprintf(stderr, "[video] SMSR 1.1 is not here (%s) - Lanczos\n", smsr_why.c_str());
    }
    const int ow = use_smsr ? 2 * w : w, oh = use_smsr ? 2 * h : h;
    const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(ow) * oh * 4;
    HostBuffer upload, readback[5], real_back;
    if (!MakeBuffer(g, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, upload)) return Fail("no memory for the pictures", 7);
    for (int i = 0; i < between; ++i) if (!MakeBuffer(g, out_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, readback[i])) return Fail("no memory for the pictures", 7);
    if (use_smsr && !MakeBuffer(g, out_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, real_back)) return Fail("no memory for the pictures", 7);
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pci.queueFamilyIndex = g.family;
    VkCommandPool pool = VK_NULL_HANDLE;
    g.f.vkCreateCommandPool(g.device, &pci, nullptr, &pool);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    g.f.vkAllocateCommandBuffers(g.device, &cai, &cb);
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    g.f.vkCreateFence(g.device, &fci, nullptr, &fence);
    // The two ffmpegs.
    const std::string reader_command = "ffmpeg -v error -nostdin -i " + Quoted(job.input) + " -map 0:v:0 -f rawvideo -pix_fmt rgba -";
    std::string writer_command = "ffmpeg -v error -y -f rawvideo -pix_fmt rgba -s " + std::to_string(ow) + "x" + std::to_string(oh) +
                                 " -framerate " + std::to_string(rate_num * job.multiplier) + "/" + std::to_string(rate_den) + " -i - ";
    if (sound) writer_command += "-i " + Quoted(job.input) + " -map 0:v:0 -map 1:a:0 -c:a aac -b:a 192k -shortest ";
    if (job.height > 0 && job.height != oh)
    {
        const char *kind = job.upscaler == 2 || job.upscaler == 3 ? "neighbor" : "lanczos";
        writer_command += std::string("-vf scale=-2:") + std::to_string(job.height) + ":flags=" + kind + (job.upscaler == 1 ? ",unsharp=5:5:0.6" : "") + " ";
    }
    writer_command += job.codec == 1 ? "-c:v libx265 -crf 20 -preset medium -tag:v hvc1 " : "-c:v libx264 -crf 18 -preset medium ";
    writer_command += "-pix_fmt yuv420p -movflags +faststart " + Quoted(job.output);
#ifdef _WIN32
    FILE *reader = popen(reader_command.c_str(), "rb");
    FILE *writer = popen(writer_command.c_str(), "wb");
#else
    FILE *reader = popen(reader_command.c_str(), "r");
    FILE *writer = popen(writer_command.c_str(), "w");
#endif
    if (!reader || !writer) return Fail("ffmpeg did not start", 8);
    // "stop" from the app.
    std::thread listen([] {
        std::string line;
        while (std::getline(std::cin, line)) if (line.rfind("stop", 0) == 0) { g_stop = true; break; }
    });
    listen.detach();
    std::vector<unsigned char> frame(bytes);
    long long done = 0;
    int cur = 0;
    bool have_before = false, broken = false;
    const VkImageSubresourceLayers layers = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    while (!g_stop && ReadAll(reader, frame.data(), bytes))
    {
        const int after = have_before ? 1 - cur : cur;
        memcpy(upload.data, frame.data(), bytes);
        g.f.vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        g.f.vkBeginCommandBuffer(cb, &begin);
        msm.Settle(cb);
        smsr.Begin();
        VkBufferImageCopy region = {};
        region.imageSubresource = layers;
        region.imageExtent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
        VkMemoryBarrier before_copy = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        before_copy.srcAccessMask = VK_ACCESS_SHADER_READ_BIT; before_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        g.f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before_copy, 0, nullptr, 0, nullptr);
        g.f.vkCmdCopyBufferToImage(cb, upload.buffer, real[after].image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        VkMemoryBarrier copied = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; copied.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        g.f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
        const bool pair = have_before && between > 0;
        if (pair)
        {
            MsmAsk ask;
            ask.fast = job.search != 0;
            msm.Pair(cb, real[cur], real[after], ask);
            std::vector<float> moments(between);
            for (int i = 0; i < between; ++i) moments[i] = static_cast<float>(i + 1) / static_cast<float>(between + 1);
            msm.Frames(cb, real[cur], real[after], &out[0], moments.data(), moments.size());
            VkMemoryBarrier drawn = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            drawn.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; drawn.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            g.f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &drawn, 0, nullptr, 0, nullptr);
            if (use_smsr)
            {
                // (Each made twice as large and read back before the next one is: one result picture.)
                VkBufferImageCopy big = region;
                big.imageExtent = {static_cast<uint32_t>(ow), static_cast<uint32_t>(oh), 1};
                for (int i = 0; i < between; ++i)
                {
                    smsr.Run(cb, out[i]);
                    g.f.vkCmdCopyImageToBuffer(cb, smsr.out.image, VK_IMAGE_LAYOUT_GENERAL, readback[i].buffer, 1, &big);
                }
            }
            else
                for (int i = 0; i < between; ++i) g.f.vkCmdCopyImageToBuffer(cb, out[i].image, VK_IMAGE_LAYOUT_GENERAL, readback[i].buffer, 1, &region);
        }
        if (use_smsr)
        {
            VkBufferImageCopy big = region;
            big.imageExtent = {static_cast<uint32_t>(ow), static_cast<uint32_t>(oh), 1};
            smsr.Run(cb, real[after]);
            g.f.vkCmdCopyImageToBuffer(cb, smsr.out.image, VK_IMAGE_LAYOUT_GENERAL, real_back.buffer, 1, &big);
        }
        g.f.vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1; si.pCommandBuffers = &cb;
        if (g.f.vkQueueSubmit(g.queue, 1, &si, fence) != VK_SUCCESS || g.f.vkWaitForFences(g.device, 1, &fence, VK_TRUE, 60000000000ull) != VK_SUCCESS)
        {
            Say("@error video the card stopped working on the frames");
            broken = true;
            break;
        }
        g.f.vkResetFences(g.device, 1, &fence);
        // The frames between, then the real one.
        bool written = true;
        if (pair)
            for (int i = 0; i < between && written; ++i) written = fwrite(readback[i].data, 1, out_bytes, writer) == out_bytes;
        if (written) written = use_smsr ? fwrite(real_back.data, 1, out_bytes, writer) == out_bytes : fwrite(frame.data(), 1, bytes, writer) == bytes;
        // MFGSM_SMSR_DUMP=<path> (tests): the tenth frame as it came and as SMSR made it, raw RGBA.
        if (use_smsr && done == 9)
            if (const char *dump = getenv("MFGSM_SMSR_DUMP"))
            {
                if (FILE *in = fopen((std::string(dump) + ".in.rgba").c_str(), "wb")) { fwrite(frame.data(), 1, bytes, in); fclose(in); }
                if (FILE *up = fopen((std::string(dump) + ".out.rgba").c_str(), "wb")) { fwrite(real_back.data, 1, out_bytes, up); fclose(up); }
            }
        if (!written) { Say("@error video ffmpeg stopped taking the frames"); broken = true; break; }
        cur = after;
        have_before = true;
        ++done;
        if (done % 10 == 0 || done == total) Say("@video %lld %lld", done, std::max(total, done));
    }
    const bool stopped = g_stop.load();
    pclose(reader);
    const int written = pclose(writer);
    g.f.vkDeviceWaitIdle(g.device);
    if (broken) return 9;
    if (written != 0 && !stopped) return Fail("ffmpeg could not write the new video", 10);
    Say(stopped ? "@video stopped" : "@video done");
    // (Vulkan is left to the process's end: the card's memory goes with it.)
    _Exit(0);
}
