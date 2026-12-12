// aml_hand_linux.inl - round 74, MFG SUPER MOTION for Linux: Adaptive Motion Learning listening to the hand (Engine\
// sm_learn.inl's "Listening to the hand", which is Windows' raw input, XInput and HID). Included by sm_learn.inl in
// that part's place; it gives the same: LearnPush with the mouse's counts and a pad's right stick, and held[] under
// the same numbers (Windows' key numbers, 256..277 a pad's as an Xbox pad's) - so what is learnt is learnt alike.
//   - the mouse, its buttons and the keys: X11's XInput2 raw events, on the root window - what Wine reads them with,
//     so every Proton game and every X11 game has them (Wayland games of their own: not heard - a pad still is);
//     libX11 and libXi are opened at run time: on a PC without them nothing is heard, and the layer loads all the
//     same;
//   - pads: the kernel's own devices (/dev/input/event*), which the person sitting at the PC may read - a gamepad's
//     right stick, its buttons, triggers, d-pad and left stick. The kernel's drivers give every make the same
//     names (the right stick on RX/RY - an old driver's on Z/RZ, its triggers then on RX/RY).
// Only how far, and which are held - as on Windows, nothing of what is typed is kept.
#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
// (Xlib's words that are names of the engine's own: Status is the engine's line to the app.)
#undef Status
#undef None
#undef Bool
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <thread>

namespace aml_hand {

// The kernel's key numbers (X's less 8) as Windows' (raw input's VKey: Shift, Ctrl and Alt without a side).
static int KeyNumber(int code)
{
    static const unsigned char kKeys[112] = {
        0, 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xBD, 0xBB, 0x08, 0x09,          // 0..15
        'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0xDB, 0xDD, 0x0D, 0x11, 'A', 'S',          // 16..31
        'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xBA, 0xDE, 0xC0, 0x10, 0xDC, 'Z', 'X', 'C', 'V',          // 32..47
        'B', 'N', 'M', 0xBC, 0xBE, 0xBF, 0x10, 0x6A, 0x12, 0x20, 0x14, 0x70, 0x71, 0x72, 0x73, 0x74, // 48..63
        0x75, 0x76, 0x77, 0x78, 0x79, 0x90, 0x91, 0x67, 0x68, 0x69, 0x6D, 0x64, 0x65, 0x66, 0x6B, 0x61, // 64..79
        0x62, 0x63, 0x60, 0x6E, 0, 0, 0, 0x7A, 0x7B, 0, 0, 0, 0, 0, 0, 0,                             // 80..95
        0x0D, 0x11, 0x6F, 0, 0x12, 0, 0x24, 0x26, 0x21, 0x25, 0x27, 0x23, 0x28, 0x22, 0x2D, 0x2E };  // 96..111
    return code >= 0 && code < 112 ? kKeys[code] : 0;
}

// libX11 and libXi, opened at run time.
struct X
{
    void *x11 = nullptr, *xi = nullptr;
    Display *(*open)(const char *) = nullptr;
    int (*close)(Display *) = nullptr;
    Window (*root)(Display *) = nullptr;
    int (*query)(Display *, const char *, int *, int *, int *) = nullptr;
    int (*pending)(Display *) = nullptr;
    int (*next)(Display *, XEvent *) = nullptr;
    int (*data)(Display *, XGenericEventCookie *) = nullptr;
    void (*free_data)(Display *, XGenericEventCookie *) = nullptr;
    int (*fd)(Display *) = nullptr;
    int (*flush)(Display *) = nullptr;
    int (*version)(Display *, int *, int *) = nullptr;
    int (*select)(Display *, Window, XIEventMask *, int) = nullptr;
    bool Load()
    {
        x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
        xi = x11 ? dlopen("libXi.so.6", RTLD_NOW | RTLD_LOCAL) : nullptr;
        if (!xi) return false;
#define AML_X(field, lib, name) field = reinterpret_cast<decltype(field)>(dlsym(lib, name)); if (!field) return false;
        AML_X(open, x11, "XOpenDisplay") AML_X(close, x11, "XCloseDisplay") AML_X(root, x11, "XDefaultRootWindow")
        AML_X(query, x11, "XQueryExtension") AML_X(pending, x11, "XPending") AML_X(next, x11, "XNextEvent")
        AML_X(data, x11, "XGetEventData") AML_X(free_data, x11, "XFreeEventData") AML_X(fd, x11, "XConnectionNumber")
        AML_X(flush, x11, "XFlush") AML_X(version, xi, "XIQueryVersion") AML_X(select, xi, "XISelectEvents")
#undef AML_X
        return true;
    }
};

// One pad: its device, what its axes reach, and what is held on it.
struct Pad
{
    int fd = -1;
    std::string path;
    bool right_on_r = true;                 // the right stick on RX/RY (else on Z/RZ, the triggers then on RX/RY)
    input_absinfo info[ABS_CNT] = {};
    int value[ABS_CNT] = {};
    unsigned buttons = 0;                   // as an Xbox pad's (16 bits)
};

static bool IsPad(int fd, bool &right_on_r)
{
    unsigned long keys[KEY_CNT / (8 * sizeof(long)) + 1] = {}, abs_bits[ABS_CNT / (8 * sizeof(long)) + 1] = {};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0 || ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) < 0) return false;
    auto has = [](const unsigned long *bits, int i) { return (bits[i / (8 * sizeof(long))] >> (i % (8 * sizeof(long)))) & 1ul; };
    if (!(has(keys, BTN_SOUTH) || has(keys, BTN_JOYSTICK)) || !has(abs_bits, ABS_X)) return false;
    right_on_r = has(abs_bits, ABS_RX) && has(abs_bits, ABS_RY);
    return true;
}

// -1..1 from the device's range, its slack at rest left out (as the Windows side's: a quarter of the throw).
static float Thrown(const Pad &p, int axis)
{
    const input_absinfo &a = p.info[axis];
    if (a.maximum <= a.minimum) return 0.0f;
    const float mid = 0.5f * (a.maximum + a.minimum), half = 0.5f * (a.maximum - a.minimum);
    const float v = std::clamp((p.value[axis] - mid) / half, -1.0f, 1.0f), rest = 0.24f;
    return std::fabs(v) < rest ? 0.0f : (v > 0.0f ? 1.0f : -1.0f) * (std::fabs(v) - rest) / (1.0f - rest);
}
static float Pressed(const Pad &p, int axis)    // a trigger, 0..1
{
    const input_absinfo &a = p.info[axis];
    return a.maximum > a.minimum ? std::clamp(float(p.value[axis] - a.minimum) / float(a.maximum - a.minimum), 0.0f, 1.0f) : 0.0f;
}

static void Thread()
{
    LearnState &g = g_learn;
    X x;
    Display *display = nullptr;
    int opcode = 0;
    if (x.Load() && (display = x.open(nullptr)) != nullptr)
    {
        int event = 0, error = 0, major = 2, minor = 0;
        if (x.query(display, "XInputExtension", &opcode, &event, &error) && x.version(display, &major, &minor) == Success)
        {
            unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {};
            XISetMask(bits, XI_RawMotion); XISetMask(bits, XI_RawKeyPress); XISetMask(bits, XI_RawKeyRelease);
            XISetMask(bits, XI_RawButtonPress); XISetMask(bits, XI_RawButtonRelease);
            XIEventMask mask = { XIAllMasterDevices, sizeof(bits), bits };
            x.select(display, x.root(display), &mask, 1);
            x.flush(display);
        }
        else { x.close(display); display = nullptr; }
    }
    std::vector<Pad> pads;
    ULONGLONG looked = 0;
    Trace("[aml] listening: the mouse and the keys %s, pads from the kernel's devices (which are held, and how far the mouse and the sticks go - nothing else)",
          display ? "yes (X11 XInput2)" : "no (no X11 with XInput2 here)");
    for (auto &held : g.held) held = 0;
    double last = LearnNow();
    while (!g.quit.load())
    {
        // Which pads are there: looked for every two seconds.
        const ULONGLONG tick = GetTickCount64();
        if (tick - looked >= 2000)
        {
            looked = tick;
            if (DIR *folder = opendir("/dev/input"))
            {
                while (dirent *entry = readdir(folder))
                {
                    if (strncmp(entry->d_name, "event", 5) != 0) continue;
                    const std::string path = std::string("/dev/input/") + entry->d_name;
                    bool known = false;
                    for (const Pad &p : pads) if (p.path == path) known = true;
                    if (known) continue;
                    const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                    if (fd < 0) continue;
                    Pad pad;
                    if (!IsPad(fd, pad.right_on_r)) { close(fd); continue; }
                    pad.fd = fd; pad.path = path;
                    for (int axis = 0; axis < ABS_CNT; ++axis)
                        if (ioctl(fd, EVIOCGABS(axis), &pad.info[axis]) >= 0) pad.value[axis] = pad.info[axis].value;
                    char name[128] = "a pad";
                    ioctl(fd, EVIOCGNAME(sizeof(name)), name);
                    Trace("[aml] a pad: %s (%s)", name, path.c_str());
                    pads.push_back(pad);
                }
                closedir(folder);
            }
        }
        std::vector<pollfd> wait;
        if (display) wait.push_back({ x.fd(display), POLLIN, 0 });
        for (const Pad &p : pads) wait.push_back({ p.fd, POLLIN, 0 });
        if (!wait.empty()) poll(wait.data(), wait.size(), 4);
        else std::this_thread::sleep_for(std::chrono::milliseconds(4));
        // The mouse and the keys.
        while (display && x.pending(display) > 0)
        {
            XEvent e;
            x.next(display, &e);
            XGenericEventCookie *cookie = &e.xcookie;
            if (cookie->type != GenericEvent || cookie->extension != opcode || !x.data(display, cookie)) continue;
            const XIRawEvent *raw = static_cast<const XIRawEvent *>(cookie->data);
            if (cookie->evtype == XI_RawMotion)
            {
                double move[2] = {};
                const double *v = raw->raw_values;
                for (int axis = 0; axis < raw->valuators.mask_len * 8 && axis < 2; ++axis)
                    if (XIMaskIsSet(raw->valuators.mask, axis)) move[axis] = *v++;
                if (move[0] != 0.0 || move[1] != 0.0) LearnPush(LearnNow(), static_cast<float>(move[0]), static_cast<float>(move[1]), 0.0f, 0.0f);
            }
            else if (cookie->evtype == XI_RawKeyPress || cookie->evtype == XI_RawKeyRelease)
            {
                const int key = KeyNumber(raw->detail - 8);
                if (key > 6 && key < 255) g.held[key] = cookie->evtype == XI_RawKeyPress ? 1 : 0;
            }
            else if (cookie->evtype == XI_RawButtonPress || cookie->evtype == XI_RawButtonRelease)
            {
                // X's buttons: 1 left, 2 middle, 3 right, 4..7 the wheel, 8 and 9 the side ones - under Windows' numbers.
                const int key = raw->detail == 1 ? VK_LBUTTON : raw->detail == 2 ? VK_MBUTTON : raw->detail == 3 ? VK_RBUTTON :
                                raw->detail == 8 ? VK_XBUTTON1 : raw->detail == 9 ? VK_XBUTTON2 : 0;
                if (key) g.held[key] = cookie->evtype == XI_RawButtonPress ? 1 : 0;
            }
            x.free_data(display, cookie);
        }
        // The pads: what came from each.
        for (size_t i = 0; i < pads.size();)
        {
            Pad &p = pads[i];
            input_event events[64];
            ssize_t got;
            bool gone = false;
            while ((got = read(p.fd, events, sizeof(events))) > 0)
                for (ssize_t k = 0; k < got / static_cast<ssize_t>(sizeof(input_event)); ++k)
                {
                    const input_event &ev = events[k];
                    if (ev.type == EV_ABS && ev.code < ABS_CNT) p.value[ev.code] = ev.value;
                    else if (ev.type == EV_KEY)
                    {
                        static const struct { int code; unsigned bit; } kButtons[] = {
                            { BTN_SOUTH, 0x1000 }, { BTN_EAST, 0x2000 }, { BTN_WEST, 0x4000 }, { BTN_NORTH, 0x8000 }, { BTN_TL, 0x0100 }, { BTN_TR, 0x0200 },
                            { BTN_SELECT, 0x0020 }, { BTN_START, 0x0010 }, { BTN_MODE, 0x0400 }, { BTN_THUMBL, 0x0040 }, { BTN_THUMBR, 0x0080 },
                            { BTN_DPAD_UP, 0x0001 }, { BTN_DPAD_DOWN, 0x0002 }, { BTN_DPAD_LEFT, 0x0004 }, { BTN_DPAD_RIGHT, 0x0008 } };
                        for (const auto &b : kButtons)
                            if (ev.code == b.code) p.buttons = ev.value ? (p.buttons | b.bit) : (p.buttons & ~b.bit);
                    }
                }
            if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK) gone = true;
            if (gone) { close(p.fd); pads.erase(pads.begin() + static_cast<std::ptrdiff_t>(i)); continue; }
            ++i;
        }
        const double now = LearnNow(), span = std::clamp(now - last, 0.0, 0.05);
        last = now;
        float across = 0.0f, down = 0.0f, most = 0.0f;
        unsigned pressed = 0;       // the pads' buttons (16), triggers (2), left stick right, left, up, down
        for (const Pad &p : pads)
        {
            unsigned b = p.buttons;
            if (p.value[ABS_HAT0Y] < 0) b |= 0x0001;
            if (p.value[ABS_HAT0Y] > 0) b |= 0x0002;
            if (p.value[ABS_HAT0X] < 0) b |= 0x0004;
            if (p.value[ABS_HAT0X] > 0) b |= 0x0008;
            const int lt = p.right_on_r ? ABS_Z : ABS_RX, rt = p.right_on_r ? ABS_RZ : ABS_RY;
            if (Pressed(p, lt) > 0.24f) b |= 1u << 16;
            if (Pressed(p, rt) > 0.24f) b |= 1u << 17;
            const float lx = Thrown(p, ABS_X), ly = Thrown(p, ABS_Y);
            if (lx > 0.4f) b |= 1u << 18;
            if (lx < -0.4f) b |= 1u << 19;
            if (ly < -0.4f) b |= 1u << 20;      // (up: less on the kernel's axis, as a picture's)
            if (ly > 0.4f) b |= 1u << 21;
            pressed |= b;
            // The right stick: the pad turning the camera most just now (Steam shows a pad twice - itself and its own
            // pad of Xbox's kind: the two are one hand).
            const float rx = Thrown(p, p.right_on_r ? ABS_RX : ABS_Z), ry = Thrown(p, p.right_on_r ? ABS_RY : ABS_RZ);
            if (std::fabs(rx) + std::fabs(ry) > most) { most = std::fabs(rx) + std::fabs(ry); across = rx; down = ry; }
        }
        if (across != 0.0f || down != 0.0f) LearnPush(now, 0.0f, 0.0f, across * static_cast<float>(span), down * static_cast<float>(span));
        for (int bit = 0; bit < 22; ++bit) g.held[256 + bit] = (pressed >> bit) & 1u;
    }
    for (Pad &p : pads) close(p.fd);
    if (display) x.close(display);
}

// (The thread is let go of, not waited for at the end: a game that ends with it listening must not be held - or
// ended by a thread object still joinable. Stopping it waits until it says it has.)
static std::atomic<bool> g_running{false};
static void Run() { Thread(); g_running = false; }

} // namespace aml_hand

static void LearnListen(bool on)
{
    LearnState &g = g_learn;
    if (on == (g.thread != nullptr)) return;
    if (on)
    {
        if (aml_hand::g_running.load()) return;         // (the one before is still on its way out)
        g.quit = false;
        aml_hand::g_running = true;
        std::thread(aml_hand::Run).detach();
        g.thread = reinterpret_cast<HANDLE>(&aml_hand::g_running);
        return;
    }
    g.quit = true;
    for (int i = 0; i < 200 && aml_hand::g_running.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    g.thread = nullptr;
}
