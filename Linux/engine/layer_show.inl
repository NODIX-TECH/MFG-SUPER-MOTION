// layer_show.inl - 1.1.6 (GitHub 122): how the layer takes a game's frames, makes the ones in between and shows them all. Included by
// layer.cpp, inside its namespace.
//
// Before, everything went through the game's own queue and the window's own images. A frame in between was copied and presented behind
// whatever the game had already handed the card - its next frame -, so it came out together with the real one ("120 shown, feels like
// 30"); and the real frame was held back for its moment with the game's own number on it: DXVK and VKD3D-Proton wait for that number to
// be on the screen before they go on, so the game waited for our moment and fell from 144 frames a second to 60. Now:
//   - the game draws into pictures of the layer's own (GetSwapchainImagesKHR hands it those); the window's images are the layer's alone;
//   - its present is only a word of when the card is done with the frame (a fence): nothing holds the game for the pacing, and a game
//     that waits for its frame's number is answered as soon as that frame is done and taken up (GameWaits);
//   - the frames in between are made on a queue of the layer's own that computes beside the game, and the copies into the window's images
//     and the presents go on another (CreateDevice asks for them: AskQueues);
//   - three threads: one waits for the game's frames, so each has its true moment (WatchLoop), one makes (MakeLoop), one shows (ShowLoop).
// A card with no such queue: all of it on the game's own - then a frame's work is handed in at the game's present, before the game's
// next frame's (Inline).
// Frame generation off: the game's frame is copied into the window's next image on the card, at once, with no wait of the processor's.

// ---- small things
static constexpr int kMostBetween = 11;             // x12
static constexpr int kMostPool = 40;                // pictures for frames in between (made as they are wanted)
static constexpr int kMostImages = 12;              // the game's
static constexpr int kTurns = SmallVk::kSlots;      // pairs' work on its way at once
static constexpr int kCopies = 16;

static VkResult Submit(DeviceData *d, VkQueue queue, const VkSubmitInfo *si, VkFence fence)
{
    std::lock_guard<std::mutex> hold(*d->QueueLock(queue));
    return d->fns.vkQueueSubmit(queue, si ? 1 : 0, si, fence);
}

static VkSemaphore NewSemaphore(DeviceData *d)
{
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore sem = VK_NULL_HANDLE;
    d->fns.vkCreateSemaphore(d->device, &si, nullptr, &sem);
    return sem;
}

static VkFence NewFence(DeviceData *d)
{
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    d->fns.vkCreateFence(d->device, &fi, nullptr, &fence);
    return fence;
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

// The command buffers of one thread, for queues of one family.
struct Recorder
{
    VkCommandPool pool = VK_NULL_HANDLE;
    uint32_t family = UINT32_MAX;
    std::vector<VkCommandBuffer> cb;

    void Free(DeviceData *d)
    {
        if (pool) d->fns.vkDestroyCommandPool(d->device, pool, nullptr);
        pool = VK_NULL_HANDLE; family = UINT32_MAX; cb.clear();
    }
    // `count` of them for the family (the card is done with the ones there are when it is another). False: none to be had.
    bool For(DeviceData *d, uint32_t of, int count)
    {
        if (pool && family == of) return true;
        Free(d);
        if (of == UINT32_MAX) return false;
        VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; ci.queueFamilyIndex = of;
        if (d->fns.vkCreateCommandPool(d->device, &ci, nullptr, &pool) != VK_SUCCESS) { pool = VK_NULL_HANDLE; return false; }
        cb.assign(static_cast<size_t>(count), VK_NULL_HANDLE);
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = static_cast<uint32_t>(count);
        if (d->fns.vkAllocateCommandBuffers(d->device, &ai, cb.data()) != VK_SUCCESS) { Free(d); return false; }
        for (VkCommandBuffer one : cb) d->LoaderData(one);
        family = of;
        return true;
    }
    VkCommandBuffer Begin(DeviceData *d, int i, VkCommandBufferUsageFlags how = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)
    {
        d->fns.vkResetCommandBuffer(cb[i], 0);
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = how;
        d->fns.vkBeginCommandBuffer(cb[i], &bi);
        return cb[i];
    }
};

// What the game's present carried beside its frame: its number (VK_KHR_present_id, id2) - DXVK and VKD3D-Proton wait for it
// (GitHub 78, 122) - and the present mode (swapchain maintenance). Its fence is answered where the present is taken.
struct Extras
{
    uint64_t id = 0, id2 = 0;
    bool has_id = false, has_id2 = false, has_mode = false;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    uint64_t Number() const { return has_id2 ? id2 : has_id ? id : 0; }
};

static Extras TakeExtras(const VkPresentInfoKHR *info, uint32_t which, VkFence &present_fence)
{
    Extras e;
    present_fence = VK_NULL_HANDLE;
    for (auto *c = reinterpret_cast<const VkBaseInStructure *>(info->pNext); c; c = c->pNext)
    {
        if (c->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR)
        {
            auto *p = reinterpret_cast<const VkPresentIdKHR *>(c);
            if (which < p->swapchainCount && p->pPresentIds && p->pPresentIds[which]) { e.id = p->pPresentIds[which]; e.has_id = true; }
        }
        else if (c->sType == VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR)
        {
            auto *p = reinterpret_cast<const VkPresentId2KHR *>(c);
            if (which < p->swapchainCount && p->pPresentIds && p->pPresentIds[which]) { e.id2 = p->pPresentIds[which]; e.has_id2 = true; }
        }
        else if (c->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT)
        {
            auto *p = reinterpret_cast<const VkSwapchainPresentFenceInfoEXT *>(c);
            if (which < p->swapchainCount && p->pFences) present_fence = p->pFences[which];
        }
        else if (c->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT)
        {
            auto *p = reinterpret_cast<const VkSwapchainPresentModeInfoEXT *>(c);
            if (which < p->swapchainCount && p->pPresentModes) { e.mode = p->pPresentModes[which]; e.has_mode = true; }
        }
    }
    return e;
}

// The screen takes the frames one after the other at its own beat (else each is on it at once, or the newest wins).
static bool InTurn(VkPresentModeKHR mode) { return mode == VK_PRESENT_MODE_FIFO_KHR || mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR; }

// ---- the clock: when each of the game's frames is shown
// The frames come when the card is done with them - unevenly. Each is given a place on an even line that follows the game's pace, and is
// shown one delay after it: long enough that the first frame in between of its pair is made by its own moment, whatever it took lately.
struct PaceClock
{
    double last = 0.0;                      // the last frame's arrival
    double even = 0.0, usual = 0.0;         // its place on the line; the usual gap
    double delay = 0.0;                     // from the line to the screen
    double shown = 0.0;                     // when the last real frame is on the screen (planned)
    double gaps[16] = {}, late[48] = {};
    int gap_n = 0, gap_at = 0, late_n = 0, late_at = 0;

    template <int N> static void Put(double (&of)[N], int &n, int &at, double v) { of[at] = v; at = (at + 1) % N; n = std::min(n + 1, N); }
    // The value `part` of them are not above.
    static double Share(const double *of, int n, double part)
    {
        if (n <= 0) return 0.0;
        double sorted[64];
        std::copy(of, of + n, sorted);
        const int k = std::clamp(static_cast<int>(std::ceil(part * n)) - 1, 0, n - 1);
        std::nth_element(sorted, sorted + k, sorted + n);
        return sorted[k];
    }
    double Late(const Settings &set) const { return std::max(0.0, Share(late, late_n, set.smooth ? 1.0 : set.low_latency ? 0.9 : 0.95)); }
    static double Floor(const Settings &set) { return set.smooth ? 0.003 : set.low_latency ? 0.0005 : 0.0015; }

    // A frame came at `at`; follows: soon after the one before.
    void Came(double at, bool follows, const Settings &set)
    {
        const double gap = at - last;
        last = at;
        if (!follows) { even = at; return; }
        Put(gaps, gap_n, gap_at, gap);
        // (Another pace for three frames in a row: the line takes it up at once.)
        if (gap_n >= 3 && usual > 0.0)
        {
            const double a = gaps[(gap_at + 15) % 16], b = gaps[(gap_at + 14) % 16], c = gaps[(gap_at + 13) % 16];
            if (std::max({a, b, c}) < 0.7 * usual || std::min({a, b, c}) > 1.4 * usual)
            {
                gaps[0] = c; gaps[1] = b; gaps[2] = a;
                gap_n = gap_at = 3;
            }
        }
        // The usual gap: the mean of the last sixteen, but for the hitches among them.
        const double middle = Share(gaps, gap_n, 0.5);
        double sum = 0.0;
        int n = 0;
        for (int i = 0; i < gap_n; ++i) if (gaps[i] <= 2.5 * middle) { sum += gaps[i]; ++n; }
        usual = n ? sum / n : middle;
        const double due = even + usual, off = at - due;
        const double follow = set.smooth ? 0.10 : set.fixed_beat ? 0.18 : 0.50;
        if (off > 0.6 * usual) even = at;                                           // a hitch: the line goes on from here
        else if (off < -0.6 * usual) even = std::max(at, even + 0.4 * usual);       // come early, after one
        else even = due + follow * off;
        Put(late, late_n, late_at, at - even);
    }

    // When it is shown. between: frames made for its pair (adaptive: as many as its beats - the first may come right after the frame before).
    // making: what making them takes.
    double Shown(bool follows, int between, bool adaptive, const Settings &set, double making)
    {
        const double part = adaptive ? 1.0 : static_cast<double>(between) / (between + 1);
        const double want = usual * part + std::min(making + Late(set), std::max(usual, 0.010)) + Floor(set);
        if (delay <= 0.0 || !follows) delay = want;
        else delay += std::clamp(want - delay, -0.04 * usual, 0.30 * usual);
        double at = even + delay;
        if (follows && shown > 0.0) at = std::max(at, shown + 0.3 * usual);
        return at;
    }
};

// How long the last pairs took to make, from their frame's arrival (a lock of its own: what makes the next pair may be waiting while the
// last one's time is put down).
struct Took
{
    std::mutex lock;
    double last[32] = {};
    int n = 0, at = 0;
    void Put(double v) { std::lock_guard<std::mutex> hold(lock); PaceClock::Put(last, n, at, v); }
    double Usual() { std::lock_guard<std::mutex> hold(lock); return n ? PaceClock::Share(last, n, 0.9) : 0.003; }
};

// ---- a swapchain the layer makes frames for
// One of the game's pictures: what GetSwapchainImagesKHR hands it.
struct GameImage
{
    enum At { Free, Game, Layer };
    MsmImage pic;                           // its view in the working format
    VkFence done = VK_NULL_HANDLE;          // the card is done with the game's frame in it
    bool done_used = false;
    VkSemaphore given = VK_NULL_HANDLE;     // the same, for the card itself (a frame shown as it is)
    bool given_waits = false;               // ... said and not yet waited for
    int holds = 0;                          // the layer's uses of it that are not over
    At at = Free;
    bool general = false;                   // left in GENERAL (turned back as it is handed out)
    uint64_t freed = 0;                     // the order they came free in
};

struct PoolPicture { MsmImage pic; int holds = 0; };

// A picture that is shown or read: one of the game's or one of the pool's.
struct Source
{
    int image = -1, picture = -1;
    explicit operator bool() const { return image >= 0 || picture >= 0; }
};

// One of the game's presents on its way through the layer.
struct Frame
{
    int image = -1;
    bool plain = false;                     // shown as it is, at once
    double called = 0.0, at = 0.0;          // the game's present; the card done with it
    bool here = false;                      // made by the game's own thread at its present (Inline)
    int turn = -1;                          // the turn it is made in
    Extras extras;
};

// A frame to be shown.
struct Item
{
    double when = 0.0;                      // Now()'s clock (0: at once)
    Source from;
    bool real = false, plain = false, on_beat = false;
    unsigned serial = 0;                    // the turn that makes it (0: none)
    double called = 0.0, at = 0.0, begun = 0.0;     // (tests: the game's present of its frame, the card done with it, its making begun)
    Extras extras;
};

// One pair's work on the card.
struct Turn
{
    VkFence fence = VK_NULL_HANDLE;
    bool used = false, pair = false, luma = false, luma_follows = false;
    unsigned serial = 0;
    double begun = 0.0, called = 0.0;
    Source frees[2];                        // what nothing needs any more once it is done
};

struct Copy
{
    VkFence fence = VK_NULL_HANDLE;
    bool used = false;
    Source frees;
    double shown = 0.0, copied = 0.0;       // (tests: MFGSM_TRACE)
    Item of;
};

// SMAI on a card that is short of time (SmaiTime): what was tried, and what came of it.
struct SmaiTry
{
    int picked = -1;                                // the app's choice it goes with
    int without = 0;                                // left out from then on: 1 the full network, 2 the light one
    int phase = 0, left_out = 0;                    // 0: as it is; 1: the lesser one makes the frames, `left_out` (1, 2) does not; 2: it does again
    double begun = 0.0, since = 0.0;                // the phase; 0: a pair takes much of the game's time since then - 1, 2: at work since then, counted since then
    bool counting = false;
    unsigned frames = 0;                            // the game's presents as the counting began
    double pace[3] = {};                            // its frames a second in each
    double rest = 0.0;                              // not tried again before then
    int rests = 0;
};

struct IdSeen { uint64_t id = 0; enum How { Waiting, Answered, Driver } how = Waiting; };

struct SwapchainData
{
    DeviceData *dev = nullptr;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED, work = VK_FORMAT_UNDEFINED, out_format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    bool mode_given = false;                        // the game says it with its presents (swapchain maintenance): every present then does
    VkExtent2D extent = {}, game_extent = {};       // the window's; the game's (half with SMSR)
    std::string program;

    // One lock for everything below that more than one thread touches, and a bell for each that waits.
    std::mutex lock;
    std::condition_variable game_wake, watch_wake, make_wake, show_wake, pool_wake, id_wake;
    bool stop = false;
    VkResult dead = VK_SUCCESS;                     // the window's swapchain is of no more use: what the game is told from then on
    std::atomic<VkResult> last_result{VK_SUCCESS};

    // The game's side.
    std::vector<GameImage> images;
    uint32_t game_count = 0;                        // as many as it asked for
    uint64_t freed = 0;
    int in_pipe = 0;                                // its frames the maker has not begun with (Inline: the card is not done with)
    bool made_now = false;                          // its last frame went through the maker (else as it is)
    int screen_holds = 0;                           // > 0: the screen takes the frames slower than they come (counted down when it does not)
    int to_make = 0;                                // its frames on their way to the maker's own thread, or going as they are
    VkQueue game_queue = VK_NULL_HANDLE;
    uint32_t game_family = UINT32_MAX;
    Recorder back;                                  // GENERAL back to PRESENT_SRC, one a picture
    double lag = 0.0;                               // Inline: from its present to the card done with it
    std::deque<IdSeen> ids;
    uint64_t answered = 0;

    std::deque<Frame> coming, came;                 // presented; done by the card
    std::deque<Item> items;                         // to be shown

    // Making.
    std::unique_ptr<MsmVk> msm;
    std::atomic<int> ready{0};                      // 0 not begun, 2 on its way, 1 there, -1 not on this card
    std::thread preparing;
    // SMAI (1.1.6): its network, made on a thread of its own - SMFG makes the frames until it is there.
    std::thread smai_thread;
    std::atomic<int> smai_state{0};                 // 0: none on its way, 1: being made, 2: there to be taken up, -1: it could not be made
    int smai_asked = 0, smai_refused = 0;           // which one (4, 5); the one this card or this installation has not
    SmaiTry smai_try;
    std::atomic<int> drawn_by{0};                   // the last pair's frames: 0 SMFG, 1 SMT's triangles, 4 and 5 SMAI
    std::mutex make_lock;                           // one frame is made at a time
    double maker_free = 0.0;                        // when the last one was over
    Recorder maker;
    Turn turns[kTurns];
    int turn_at = 0;
    unsigned serial = 0, made = 0;                  // turns handed in; done
    unsigned cuts[8] = {};                          // the turns that turned out to be across a cut
    PoolPicture pool[kMostPool];
    int pool_n = 0;
    Source before;                                  // the last real frame
    double before_at = 0.0;
    PaceClock clock;
    Took took;
    double next_beat = 0.0;                         // adaptive
    std::atomic<bool> forget{false};
    int pairs = 0;
    SmallVk small;
    bool small_tried = false;
    int luma_before = -1;                           // the turn that has the real frame before's brightness
    std::vector<unsigned char> luma_kept;
    bool cuts_told = false;
    double cut_said = 0.0;

    // Showing: the window's images, taken by the one thread that shows.
    std::vector<VkImage> window;
    std::vector<VkSemaphore> done;                  // one an image: its copy is through, it may be shown
    bool window_there = false;                      // one is taken and waits for a frame
    bool window_named = false;                      // ... is the next, but the screen may not have let go of it yet: window_free says so
    uint32_t window_index = 0;
    VkFence window_free = VK_NULL_HANDLE;
    Recorder shower;
    Copy copies[kCopies];
    int copy_at = 0, copy_oldest = 0;
    bool own_show = false;                          // on a queue of the layer's own
    std::thread watcher, making, showing;

    // SMSR (round 88n): the game draws at half the window's size, the layer makes its frames whole.
    bool smsr = false, smsr_told = false, smsr_asked = false, smsr_ok = false;
    SmsrVk smsr_vk;

    // Settings and status.
    std::mutex settings_lock;
    Settings settings;
    std::string config_path;
    long long config_time = -2;
    double config_looked = 0.0;
    std::atomic<int> game_frames{0}, shown_frames{0};
    std::atomic<unsigned> presented{0};             // the game's presents, all of them
    double status_at = 0.0;

    // The FPS counter (1.1.4, counter_vk.h): counted where the frames are shown - every present (shown), the game's own (base) - over the
    // last second in quarter-second steps, as the Windows engine counts; with "Advanced", the gaps between the presents (ms) for its line.
    CounterVk counter;
    bool counter_tried = false, counter_drawn = false;
    std::atomic<unsigned> counted_real{0};
    unsigned counted_shown = 0;
    unsigned quarter_shown[4] = {}, quarter_real[4] = {};
    double quarter_span[4] = {}, quarter_since = 0.0;
    unsigned quarter_at = 0, quarters = 0;
    int base_fps = -1, shown_fps = -1;
    CounterCard card;
    uint64_t card_key = 0;
    double card_at = 0.0, gaps_last = 0.0;
    std::deque<float> gaps;
};

static Settings SettingsOf(SwapchainData *s) { std::lock_guard<std::mutex> hold(s->settings_lock); return s->settings; }
static bool WantsFrames(const Settings &set) { return set.enabled && (set.mode == 1 || set.multiplier > 1); }
static const MsmImage &PicOf(const SwapchainData *s, const Source &of) { return of.image >= 0 ? s->images[of.image].pic : s->pool[of.picture].pic; }

// (Both with the swapchain's lock held.)
static void Hold(SwapchainData *s, const Source &of)
{
    if (of.image >= 0) ++s->images[of.image].holds;
    if (of.picture >= 0) ++s->pool[of.picture].holds;
}
static void Release(SwapchainData *s, const Source &of)
{
    if (of.image >= 0)
    {
        GameImage &g = s->images[of.image];
        if (--g.holds <= 0 && g.at == GameImage::Layer) { g.holds = 0; g.at = GameImage::Free; g.freed = ++s->freed; s->game_wake.notify_all(); }
    }
    if (of.picture >= 0 && --s->pool[of.picture].holds <= 0) { s->pool[of.picture].holds = 0; s->pool_wake.notify_all(); }
}
// The window's swapchain answered with an error: every later call of the game's is told so, and nothing waits any more.
static void Dies(SwapchainData *s, VkResult r)
{
    std::lock_guard<std::mutex> hold(s->lock);
    if (s->dead == VK_SUCCESS) s->dead = r;
    s->game_wake.notify_all(); s->make_wake.notify_all(); s->show_wake.notify_all(); s->pool_wake.notify_all(); s->id_wake.notify_all();
}

// The queues. The triangles draw, and a format the card cannot write (or SMSR's plain scaling) needs a blit: only a graphics queue does.
// (The layer's own where it has one that can do it.)
static QueueRef MakeQueue(const SwapchainData *s, const Settings &set)
{
    const bool draws = set.tri || s->dev->only_draws || (s->ready.load() == 1 && (s->out_format != s->work || (s->smsr && !s->smsr_ok)));
    const QueueRef &own = draws ? s->dev->draw : s->dev->make;
    return own.queue ? own : QueueRef{s->game_queue, s->game_family};
}
static bool OwnMake(const SwapchainData *s, const Settings &set) { return MakeQueue(s, set).queue != s->game_queue || !s->game_queue; }
static QueueRef ShowQueue(const SwapchainData *s)
{
    if (s->own_show && (s->ready.load() != 1 || s->out_format == s->work || s->dev->Draws(s->dev->show.family))) return s->dev->show;
    return {s->game_queue, s->game_family};
}

static void SleepUntil(double when)
{
#ifndef _WIN32
    // (The thread's timer slack is a microsecond - ThreadIs; the last bit is spent awake.)
    const double early = when - 0.00015;
    if (early > Now())
    {
        timespec t;
        t.tv_sec = static_cast<time_t>(early);
        t.tv_nsec = static_cast<long>((early - static_cast<double>(t.tv_sec)) * 1e9);
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
    }
    while (Now() < when) _mm_pause();
#else
    for (;;)
    {
        const double left = when - Now();
        if (left <= 0.0) return;
        if (left > 0.002) std::this_thread::sleep_for(std::chrono::microseconds(static_cast<long long>((left - 0.0015) * 1e6)));
        else std::this_thread::yield();
    }
#endif
}

static void ThreadIs(const char *name)
{
#ifndef _WIN32
    pthread_setname_np(pthread_self(), name);
    prctl(PR_SET_TIMERSLACK, 1000ul, 0ul, 0ul, 0ul);
#else
    (void)name;
    timeBeginPeriod(1);
#endif
}

// ---- status and settings
static void StatusWrite(SwapchainData *s)
{
    const double now = Now();
    if (now - s->status_at < 1.0) return;
    const double span = s->status_at > 0.0 ? now - s->status_at : 1.0;
    const int game = static_cast<int>(s->game_frames.exchange(0) / span + 0.5), shown = static_cast<int>(s->shown_frames.exchange(0) / span + 0.5);
    s->status_at = now;
    const Settings set = SettingsOf(s);
    const std::string path = StatusPath();
    MakeFolderOf(path);
    const std::string temporary = path + ".new";
    if (FILE *file = fopen(temporary.c_str(), "w"))
    {
        fprintf(file, "program=%s\ngame_fps=%d\nshown_fps=%d\nmultiplier=%d\nmode=%d\nworking=%d\nsize=%ux%u\ntime=%lld\n", s->program.c_str(), game, shown,
                set.enabled ? set.multiplier : 1, set.mode, s->ready.load() == 1 ? 1 : 0, s->extent.width, s->extent.height,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()));
        const int by = s->drawn_by.load();
        fprintf(file, "generator=%s\n", by == 4 ? "SMAI 1.2" : by == 5 ? "SMAI 1.2 lite" : by == 1 ? "SMT" : "SMFG");
#ifdef MFGSM_AML
        // Adaptive Motion Learning, as the Windows engine says it to the app: off | learning <percent> | learned <percent> <delay ms>.
        {
            std::lock_guard<std::mutex> hold(g_aml_said_lock);
            fprintf(file, "aml=%s\nflow=%d\n", g_aml_said.c_str(), s->ready.load() == 1 && s->msm->full_w ? static_cast<int>(100.0 * s->msm->w / s->msm->full_w + 0.5) : 0);
        }
#endif
        fclose(file);
        remove(path.c_str());
        rename(temporary.c_str(), path.c_str());
    }
}

// (By the game's thread, at its presents: the file is looked at once a second.)
static void SettingsLook(SwapchainData *s)
{
    const double now = Now();
    if (now - s->config_looked < 1.0 && s->config_time != -2) return;
    s->config_looked = now;
    const long long t = FileTime(s->config_path);
    if (t == s->config_time) return;
    s->config_time = t;
    const Settings before = SettingsOf(s), read = ReadSettings();
    {
        std::lock_guard<std::mutex> hold(s->settings_lock);
        s->settings = read;
    }
#ifdef MFGSM_AML
    smOpt.aml = read.aml; smOpt.aml_flow = read.aml_flow; smOpt.game = read.game;
    if (before.aml != read.aml) Log("[settings] Adaptive Motion Learning %s", read.aml ? "on" : "off");
#endif
    if (before.multiplier != read.multiplier || before.enabled != read.enabled || before.flow != read.flow || before.mode != read.mode || before.target != read.target)
    {
        if (read.mode == 1) Log("[settings] %s, adaptive to %d a second, flow %d%%", read.enabled ? "on" : "off", read.target, read.flow);
        else Log("[settings] %s, x%d, flow %d%%", read.enabled ? "on" : "off", read.multiplier, read.flow);
    }
    if (before.counter != read.counter)
        Log("[counter] the FPS counter is %s", read.counter == 0 ? "off" : read.counter == 2 ? "on, with the frame time line" : read.counter == 3 ? "on, the figures alone" : "on");
    if (before.ai != read.ai || before.ai_model != read.ai_model)
        Log("[settings] the frames in between by %s", !read.ai ? read.tri ? "SMT" : "SMFG" : read.ai_model == 4 ? "SMAI 1.2" : read.ai_model == 5 ? "SMAI 1.2 lite" : "SMAI (the one for this card)");
    if (before.scene_cuts != read.scene_cuts)
        Log("[option] scene cuts %s", read.scene_cuts ? "as in videos (from 0.24): no frames in between across a cut" : "off");
}

// The share of the picture SMFG looks for the motion at: Adaptive Flow Scale's pick for the game when it has one (and both switches are
// on), else the app's (sm_options.h: FlowShare) - 1.1.5: five sevenths of it for SMFG's light form, which finds as much there as the
// form before it did at all of it, unless the share was set by hand ("as set", 7) or the triangles make the frames (lf_dlssg.inl has the same).
static int FlowOf(const MsmVk &msm, const Settings &set)
{
#ifdef MFGSM_AML
    if (set.aml && set.aml_flow && g_learn_flow.load() > 0) return g_learn_flow.load();
#endif
    if (msm.Light() && !set.tri && set.game != 7) return 5 * ((set.flow + 3) / 7);
    return set.flow;
}

#ifdef MFGSM_AML
static std::mutex g_aml_lock;           // (what is learnt is one, whatever the swapchains)
// The game's own name for Adaptive Motion Learning's file: the program it was started as (/proc/self/cmdline - a Proton game's .exe
// with its whole Windows path, which the 15 letters of /proc/self/comm cut short).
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
#endif

// ---- making ready
static VkResult VKAPI_CALL NoWait(VkDevice) { return VK_SUCCESS; }

// Everything the frames are made with - on a thread of its own: the card's driver takes its time over the shaders, and the game's
// frames go through as they are until then.
static void Prepare(SwapchainData *s)
{
    ThreadIs("mfgsm-prepare");
    DeviceData *d = s->dev;
    {
        std::lock_guard<std::mutex> hold(d->lock);
        if (!d->spare_msm.empty()) { s->msm = std::move(d->spare_msm.back()); d->spare_msm.pop_back(); }
    }
    if (!s->msm) s->msm = std::make_unique<MsmVk>();
    // (The generator waits for the whole device when its pictures change their size; here the frames on their way are waited for
    // before it is asked to - QuietTurns -, and the game's own queues are left alone.)
    VkFns fns = d->fns;
    fns.vkDeviceWaitIdle = NoWait;
    const Settings set = SettingsOf(s);
    MsmVk &msm = *s->msm;
    bool there = msm.Init(fns, [](const char *line) { Log("%s", line); });
    if (there) msm.tune = MsmTune();
    msm.shared_between = d->families_used;
    VkFormatProperties props = {};
    d->fns.vkGetPhysicalDeviceFormatProperties(d->physical, s->work, &props);
    const bool writes = (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
    s->out_format = writes ? s->work : VK_FORMAT_R8G8B8A8_UNORM;
    if (there && s->smsr)
    {
        std::string why = "this format is not one it works with";
        const bool eight = s->work == VK_FORMAT_B8G8R8A8_UNORM || s->work == VK_FORMAT_R8G8B8A8_UNORM || s->work == VK_FORMAT_A8B8G8R8_UNORM_PACK32;
        s->smsr_ok = eight && writes && s->smsr_vk.Init(d->fns, msm, s->game_extent.width, s->game_extent.height, why, s->work, kTurns);
        if (s->smsr_ok) Log("[smsr] SMSR 1.1 in play: each frame the game draws (%ux%u) made %ux%u, before SMFG", s->game_extent.width, s->game_extent.height,
                            s->extent.width, s->extent.height);
        else Log("[smsr] SMSR 1.1 is not here (%s) - the game's frames are scaled up plainly", why.c_str());
    }
    there = there && msm.Ready(s->extent.width, s->extent.height, FlowOf(msm, set), s->work);
    if (there)
        Log("[layer] frames made for %s: %ux%u, swapchain format %d (worked in %d, written as %d); made on %s, shown on %s", s->program.c_str(), s->extent.width, s->extent.height,
            s->format, s->work, s->out_format, (writes && !set.tri ? d->make : d->draw).queue ? "a queue of the layer's own" : "the game's queue",
            s->own_show && (writes || d->Draws(d->show.family)) ? "another" : "the game's");
    if (there)
    {
        s->small.Init(d->fns, s->extent.width, s->extent.height, s->work);
#ifdef MFGSM_AML
        if (s->small.ok())
        {
            std::lock_guard<std::mutex> hold(g_aml_lock);
            LearnGame(AmlProgram().c_str(), s->extent.width, s->extent.height);
        }
        else Log("[aml] the card cannot read this format between its pixels - no Adaptive Motion Learning, no wide look");
#endif
    }
    s->ready = there ? 1 : -1;
    std::lock_guard<std::mutex> hold(s->lock);
    s->make_wake.notify_all();
}

static void QuietTurns(SwapchainData *s);

// Which of SMAI's networks the settings ask for on this card: 0 none, 4 SMAI 1.2, 5 its light one (Auto: the full one on a card with AI cores, as
// on Windows - NVIDIA's run it; AMD's and Intel's are not used here, but such a card is quick enough without).
static int NetworkOf(const DeviceData *d, const Settings &set)
{
    if (!set.ai) return 0;
    return set.ai_model == 4 || set.ai_model == 5 ? set.ai_model : d->fns.matrix_units || d->ai_cores ? 4 : 5;
}

// A small card has the game and the network to do at once, and the game gives up its own frames for ours. How long a pair is on its way does not say
// how many: the card shares itself, and each of the two looks slow. So it is tried. Where a pair takes 8 ms or more, and half of what the game gives it,
// for three seconds, the lesser one - the light network for the full one, SMFG for the light one - makes the frames for a moment, then the
// better one again; the lesser one stays, until something else is picked in the app, only if the game was clearly quicker with it than before and
// after: by a seventh where the app leaves the choice to the card (Auto), by half where the network was picked. If it was not, the better one
// goes on and is let be for some minutes. Returns the network for the next pair.
static int SmaiTime(SwapchainData *s, const Settings &set, int asked)
{
    SmaiTry &y = s->smai_try;
    const int picked = set.ai ? 1 + set.ai_model : 0;
    if (picked != y.picked)
    {
        const bool first = y.picked < 0;
        y = SmaiTry();
        y.picked = picked;
        std::lock_guard<std::mutex> hold(s->dev->lock);
        if (first && s->dev->smai_picked == picked) y.without = s->dev->smai_without;       // (found out in the window before this one)
        else { s->dev->smai_picked = picked; s->dev->smai_without = 0; }
    }
    const double now = Now(), counted = now - y.since;
    const unsigned frames = s->presented.load();
    const int by = s->drawn_by.load();
    auto begin = [&](int phase) { y.phase = phase; y.begun = now; y.since = 0.0; y.counting = false; };
    const char *const lesser = y.left_out == 1 ? "the light network" : "SMFG";
    if (y.phase == 0)
    {
        const double making = s->took.Usual(), gap = s->clock.usual;
        if (by < 4 || !asked || now < y.rest || making < 0.008 || gap <= 0.0 || (making < 0.5 * gap && making < 0.09)) y.since = 0.0;     // (it is counted to a tenth of a second only)
        else if (y.since <= 0.0) { y.since = now; y.frames = frames; }
        else if (counted > 3.0)
        {
            y.pace[0] = (frames - y.frames) / counted;
            y.left_out = by == 4 ? 1 : 2;
            begin(1);
        }
    }
    else
    {
        const bool there = y.phase == 1 ? (y.left_out == 1 ? by == 5 : by < 4) : by == (y.left_out == 1 ? 4 : 5);
        bool over = false, quicker = false;
        if (!there) { y.since = 0.0; y.counting = false; over = now - y.begun > 15.0; }
        else if (y.since <= 0.0) y.since = now;
        else if (!y.counting) { if (counted > 0.6) { y.counting = true; y.since = now; y.frames = frames; } }
        else if (counted > 1.5 && (frames - y.frames >= 20 || counted > 4.0))
        {
            y.pace[y.phase] = (frames - y.frames) / counted;
            quicker = y.pace[1] >= (set.ai_model == 0 ? 1.15 : 1.5) * std::max(y.pace[0], y.phase == 2 ? y.pace[2] : 0.0);
            if (y.phase == 1 && quicker) begin(2);
            else over = true;
        }
        if (over)
        {
            if (quicker)
            {
                y.without |= y.left_out;
                std::lock_guard<std::mutex> hold(s->dev->lock);
                s->dev->smai_without = y.without;
            }
            else y.rest = now + 120.0 * (1 << std::min(y.rests++, 3));
            if (y.pace[1] > 0.0) Log("[smai] a pair takes much of this card's time: the game gave %.0f frames a second with SMAI, %.0f with %s - %s", std::max(y.pace[0], quicker ? y.pace[2] : 0.0), y.pace[1], lesser,
                                     !quicker ? "SMAI goes on" : y.left_out == 1 ? "the light network makes the frames from here on" : "SMFG makes the frames from here on");
            y.pace[1] = y.pace[2] = 0.0;
            begin(0);
        }
    }
    const int out = y.without | (y.phase == 1 ? y.left_out : 0);
    if (asked == 4 && (out & 1)) asked = 5;
    if (asked == 5 && (out & 2)) asked = 0;
    return asked;
}

// By the one who makes the frames, before a pair: the network that is asked for is made on a thread of its own, taken up once it is there, and
// makes the frames from then on (until then the one before it does, or SMFG).
static void SmaiLook(SwapchainData *s, const Settings &set)
{
    MsmVk &msm = *s->msm;
    const int asked = SmaiTime(s, set, NetworkOf(s->dev, set));
    const int state = s->smai_state.load();
    if (state == 2 || state == -1)
    {
        if (s->smai_thread.joinable()) s->smai_thread.join();
        if (state == 2) { QuietTurns(s); msm.AiTake(); }
        else s->smai_refused = s->smai_asked;
        s->smai_state = 0;
    }
    if (!asked) s->smai_refused = 0;                // (turned off and on again: tried anew)
    // (Made for the swapchain before, which was given up before it was taken: a game's first ones often are.)
    if (asked && msm.AiModel() != asked && s->smai_state.load() == 0 && msm.AiWaits() == asked) { QuietTurns(s); msm.AiTake(); }
    if (asked && msm.AiModel() != asked && s->smai_refused != asked && s->smai_state.load() == 0)
    {
        s->smai_asked = asked;
        s->smai_state = 1;
        s->smai_thread = std::thread([s, asked] {
            ThreadIs("mfgsm-smai");
            const double begun = Now();
            std::string why;
            const bool there = s->msm->AiMake(SmaiFolder(), asked, why);
            if (there) Log("[smai] made in %.2f s, on its own thread", Now() - begun);
            else Log("[smai] SMAI cannot make the frames here (%s) - SMFG makes them", why.c_str());
            s->smai_state = there ? 2 : -1;
        });
    }
    msm.AiUse(asked != 0 && msm.AiModel() != 0);
}

static void PrepareOnce(SwapchainData *s)
{
    int none = 0;
    if (s->ready.compare_exchange_strong(none, 2)) s->preparing = std::thread(Prepare, s);
}

// ---- the game's side
// A picture for the game to draw its next frame into, or -1: none yet. (With the lock held.)
static int FreeImage(const SwapchainData *s)
{
    int first = -1;
    for (size_t i = 0; i < s->images.size(); ++i)
        if (s->images[i].at == GameImage::Free && (first < 0 || s->images[i].freed < s->images[first].freed)) first = static_cast<int>(i);
    return first;
}

// Whether the game may go on drawing: as with a swapchain of its own - never more than two of its frames waiting for the card (three where
// it asked for more pictures and low latency is off; one while the screen holds everything up: a frame begun then would only wait), and, its
// frames going through as they are, not before the window has an image for the next one.
static bool GameRoom(const SwapchainData *s, bool low_latency)
{
    if (s->made_now) return s->in_pipe < (s->screen_holds > 0 ? 1 : low_latency ? 2 : std::clamp(static_cast<int>(s->game_count) - 1, 2, 3));
    int held = 0;
    for (const GameImage &g : s->images) held += g.at == GameImage::Layer;
    return s->window_there && held < std::max(2, static_cast<int>(s->game_count) - 1);
}

// (Before the game's first present, on a card with no queue for the layer: any queue it took, one that draws if there is.)
static VkQueue AnyQueue(DeviceData *d)
{
    std::lock_guard<std::mutex> hold(d->lock);
    for (const auto &q : d->queue_family) if (d->families[q.second].queueFlags & VK_QUEUE_GRAPHICS_BIT) return q.first;
    return d->queue_family.empty() ? VK_NULL_HANDLE : d->queue_family.begin()->first;
}

static VkResult GameAcquire(SwapchainData *s, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t *index)
{
    DeviceData *d = s->dev;
    QueueRef tell;
    const double until = timeout == UINT64_MAX ? 1e300 : Now() + static_cast<double>(timeout) / 1e9;
    const bool low_latency = SettingsOf(s).low_latency != 0;
    int got = -1;
    bool general = false;
    {
        std::unique_lock<std::mutex> hold(s->lock);
        for (;;)
        {
            if (s->dead != VK_SUCCESS) return s->dead;
            if (GameRoom(s, low_latency)) got = FreeImage(s);
            if (got >= 0) break;
            if (timeout == 0) return VK_NOT_READY;
            const double left = until - Now();
            if (left <= 0.0) return VK_TIMEOUT;
            s->game_wake.wait_for(hold, std::chrono::duration<double>(std::min(left, 0.1)));
        }
        s->images[got].at = GameImage::Game;
        general = s->images[got].general;
        s->images[got].general = false;
        // Its semaphore and fence: said at once - the picture is free. On the small queue, or behind the game's own work (where its next
        // frame's comes anyway) - never behind the layer's.
        tell = d->tell.queue ? d->tell : s->game_queue ? QueueRef{s->game_queue, s->game_family} : d->show;
    }
    if (!tell.queue) tell.queue = AnyQueue(d);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.signalSemaphoreCount = semaphore ? 1 : 0; si.pSignalSemaphores = &semaphore;
    if (general)
    {
        // (The game may take it from the layout it left it in.)
        if (s->back.family != tell.family)
        {
            if (s->back.pool) { std::lock_guard<std::mutex> quiet(*d->QueueLock(tell.queue)); d->fns.vkQueueWaitIdle(tell.queue); }
            if (s->back.For(d, tell.family, static_cast<int>(s->images.size())))
                for (size_t i = 0; i < s->images.size(); ++i)
                {
                    VkCommandBuffer cb = s->back.Begin(d, static_cast<int>(i), VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
                    ImageBarrier(d->fns, cb, s->images[i].pic.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
                    d->fns.vkEndCommandBuffer(cb);
                }
        }
        if (s->back.family == tell.family) { si.commandBufferCount = 1; si.pCommandBuffers = &s->back.cb[got]; }
    }
    if (semaphore || fence || si.commandBufferCount)
    {
        const VkResult r = tell.queue ? Submit(d, tell.queue, &si, fence) : VK_ERROR_DEVICE_LOST;
        if (r != VK_SUCCESS) { Dies(s, r); return r; }
    }
    *index = static_cast<uint32_t>(got);
    return VK_SUCCESS;
}

// The game gives pictures back it did not draw into (swapchain maintenance).
static void GameReleases(SwapchainData *s, uint32_t count, const uint32_t *which)
{
    std::lock_guard<std::mutex> hold(s->lock);
    for (uint32_t i = 0; i < count; ++i)
        if (which[i] < s->images.size() && s->images[which[i]].at == GameImage::Game)
        {
            s->images[which[i]].at = GameImage::Free;
            s->images[which[i]].freed = ++s->freed;
        }
    s->game_wake.notify_all();
}

// The game waits for one of its frames, by its number, to be on the screen (VK_KHR_present_wait: how DXVK and VKD3D-Proton keep a game from
// running ahead). A frame shown as it is: the driver's own answer. One that frames are made with: answered when the card is done with it
// and it is taken up (Answer) - its own moment on the screen is the layer's delay, which is nothing the game should wait for.
template <typename Driver> static VkResult GameWaits(SwapchainData *s, uint64_t id, uint64_t timeout, Driver driver)
{
    const double until = timeout > 1000000000000ull ? 1e300 : Now() + static_cast<double>(timeout) / 1e9;
    std::unique_lock<std::mutex> hold(s->lock);
    for (;;)
    {
        if (id <= s->answered) return VK_SUCCESS;
        if (s->dead != VK_SUCCESS) return s->dead;
        if (s->stop) return VK_ERROR_OUT_OF_DATE_KHR;
        const double left = until - Now();
        for (const IdSeen &seen : s->ids)
            if (seen.id >= id)
            {
                if (seen.how != IdSeen::Driver) break;
                hold.unlock();
                return driver(id, timeout == UINT64_MAX ? timeout : static_cast<uint64_t>(std::max(left, 0.0) * 1e9));
            }
        if (left <= 0.0) return VK_TIMEOUT;
        s->id_wake.wait_for(hold, std::chrono::duration<double>(std::min(left, 0.1)));
    }
}

// (With the lock held.)
static void Answer(SwapchainData *s, const Extras &extras)
{
    const uint64_t id = extras.Number();
    if (!id) return;
    for (IdSeen &seen : s->ids) if (seen.id == id && seen.how == IdSeen::Waiting) seen.how = IdSeen::Answered;
    s->answered = std::max(s->answered, id);
    s->id_wake.notify_all();
}

static void MakeFrame(SwapchainData *s, Frame &frame);

// The game's present of one of its pictures: a word of when the card is done with it, and the frame handed on. waits: this is the call
// that waits for the present's semaphores (the first of its swapchains).
static VkResult GamePresent(SwapchainData *s, VkQueue queue, const VkPresentInfoKHR *info, uint32_t which, bool waits)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    const double now = Now();
    const uint32_t i = info->pImageIndices[which];
    if (i >= s->images.size()) return VK_ERROR_OUT_OF_DATE_KHR;
    SettingsLook(s);
    const Settings set = SettingsOf(s);
    if (s->game_queue != queue)
    {
        uint32_t family = 0;
        {
            std::lock_guard<std::mutex> hold(d->lock);
            auto it = d->queue_family.find(queue);
            if (it != d->queue_family.end()) family = it->second;
        }
        std::lock_guard<std::mutex> hold(s->lock);
        s->game_family = family;
        s->game_queue = queue;
    }
    bool over;
    {
        std::lock_guard<std::mutex> hold(s->lock);
        over = s->stop;             // (another swapchain has taken its place)
    }
    if (!over && (WantsFrames(set) || s->smsr)) PrepareOnce(s);
    const bool plain = !s->smsr && (!WantsFrames(set) || s->ready.load() != 1);
    const bool here = !plain && s->ready.load() != 2 && !OwnMake(s, set);
    Frame frame;
    frame.image = static_cast<int>(i);
    frame.plain = plain;
    frame.here = here;
    frame.called = now;
    VkFence present_fence = VK_NULL_HANDLE;
    frame.extras = TakeExtras(info, which, present_fence);
    GameImage &g = s->images[i];
    if (g.done_used) { f.vkWaitForFences(d->device, 1, &g.done, VK_TRUE, 1000000000ull); f.vkResetFences(d->device, 1, &g.done); }
    if (g.given_waits)
    {
        // (A frame that was never shown: its word is taken back.)
        f.vkDestroySemaphore(d->device, g.given, nullptr);
        g.given = NewSemaphore(d);
        g.given_waits = false;
    }
    std::vector<VkPipelineStageFlags> stages(waits ? info->waitSemaphoreCount : 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = waits ? info->waitSemaphoreCount : 0; si.pWaitSemaphores = info->pWaitSemaphores; si.pWaitDstStageMask = stages.data();
    si.signalSemaphoreCount = plain ? 1 : 0; si.pSignalSemaphores = &g.given;
    const VkResult r = Submit(d, queue, &si, g.done);
    if (r != VK_SUCCESS) { Log("[layer] the game's present was refused (%d)", r); Dies(s, r); return r; }
    g.done_used = true;
    g.given_waits = plain;
    if (present_fence) Submit(d, queue, nullptr, present_fence);
    if (over) return VK_ERROR_OUT_OF_DATE_KHR;
    ++s->game_frames;
    ++s->presented;
    s->counted_real.fetch_add(1, std::memory_order_relaxed);
    {
        std::unique_lock<std::mutex> hold(s->lock);
        g.at = GameImage::Layer;
        g.holds = 1;
        s->made_now = !plain;
        if (frame.extras.has_mode) { s->mode = frame.extras.mode; s->mode_given = true; }
        if (const uint64_t id = frame.extras.Number())
        {
            s->ids.push_back({id, plain ? IdSeen::Driver : IdSeen::Waiting});
            while (s->ids.size() > 64) s->ids.pop_front();
        }
        if (!plain) ++s->in_pipe;
        if (here)
            // (The frames before it first, where they were handed to the maker's own thread or go as they are.)
            while (!s->stop && s->dead == VK_SUCCESS && s->to_make > 0)
                if (s->game_wake.wait_for(hold, std::chrono::milliseconds(250)) == std::cv_status::timeout) break;
    }
    if (here)
    {
        frame.at = now + s->lag;
        MakeFrame(s, frame);
    }
    {
        std::lock_guard<std::mutex> hold(s->lock);
        if (!frame.here) ++s->to_make;
        s->coming.push_back(frame);
        s->watch_wake.notify_all();
        if (s->dead != VK_SUCCESS) return s->dead;
    }
    return s->last_result.exchange(VK_SUCCESS);
}

// Waits for the game's frames, one after the other: each has the moment the card was done with it.
static void WatchLoop(SwapchainData *s)
{
    ThreadIs("mfgsm-watch");
    DeviceData *d = s->dev;
    for (;;)
    {
        Frame frame;
        {
            std::unique_lock<std::mutex> hold(s->lock);
            s->watch_wake.wait(hold, [&] { return s->stop || !s->coming.empty(); });
            if (s->stop) return;
            frame = s->coming.front();
        }
        if (!frame.plain)
        {
            VkResult r;
            while ((r = d->fns.vkWaitForFences(d->device, 1, &s->images[frame.image].done, VK_TRUE, 50000000ull)) == VK_TIMEOUT)
            {
                std::lock_guard<std::mutex> hold(s->lock);
                if (s->stop) return;
            }
            if (r != VK_SUCCESS) Dies(s, r);
            const double at = Now();
            if (!frame.here) frame.at = at;
            else { const double lag = at - frame.called; s->lag = s->lag > 0.0 ? s->lag + 0.1 * (lag - s->lag) : lag; frame.at = at; }
        }
        std::lock_guard<std::mutex> hold(s->lock);
        s->coming.pop_front();
        // (The maker is free: the game may go on at once. Else when it takes the frame up.)
        if (!frame.plain && s->came.empty() && s->in_pipe <= 1) Answer(s, frame.extras);
        s->came.push_back(frame);
        s->make_wake.notify_all();
        s->game_wake.notify_all();
    }
}

// ---- making
// Every turn handed in is done (before its pictures are given up or change their size).
static void QuietTurns(SwapchainData *s)
{
    for (Turn &t : s->turns) if (t.used) s->dev->fns.vkWaitForFences(s->dev->device, 1, &t.fence, VK_TRUE, 2000000000ull);
}

// A picture of the pool nothing uses, held for the caller; made when there is none and fewer than `most`. -1: none.
static int TakePicture(SwapchainData *s, int most)
{
    std::unique_lock<std::mutex> hold(s->lock);
    const double give_up = Now() + 0.03;
    for (;;)
    {
        for (int i = 0; i < s->pool_n; ++i) if (s->pool[i].holds == 0) { s->pool[i].holds = 1; return i; }
        if (s->pool_n < std::min(most, kMostPool))
        {
            hold.unlock();
            MsmImage pic;
            const bool made = s->msm->MakeImage(s->extent.width, s->extent.height, s->out_format, pic, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, true);
            hold.lock();
            if (!made) return -1;
            s->pool[s->pool_n].pic = pic;
            s->pool[s->pool_n].holds = 1;
            return s->pool_n++;
        }
        if (s->stop || s->dead != VK_SUCCESS || Now() >= give_up) return -1;
        s->pool_wake.wait_for(hold, std::chrono::milliseconds(5));
    }
}

static void Dump(SwapchainData *s, const MsmImage *const *images, const char *const *names, int count, int pair, QueueRef on);

// A real frame taken up: its moment, the frames in between of its pair, all of it handed to the card and to the one that shows. By the
// maker's thread once the frame is there - or by the game's own at its present, where the layer has no queue of its own.
static void MakeFrame(SwapchainData *s, Frame &frame)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    const Settings set = SettingsOf(s);
    std::lock_guard<std::mutex> one(s->make_lock);
    MsmVk &msm = *s->msm;
    PaceClock &c = s->clock;
    const bool adaptive = set.mode == 1, able = s->ready.load() == 1;
    const bool on = able && WantsFrames(set);
    // A frame that lay waiting for the pair before it to be made comes, for the clock, when it is taken up: where the making is what holds the
    // game back (SMAI on a card at its limit), its frames in between were planned for moments already gone, and every one was left out. (A
    // screen that takes the frames in turn leaves none out, and holds the game itself.)
    if (!frame.here && !InTurn(s->mode)) frame.at = std::max(frame.at, s->maker_free);
    // A long pause (a menu, loading): the frame before is too old to make frames from.
    const bool follows = s->before_at > 0.0 && frame.at > s->before_at && frame.at - s->before_at < 0.25;
    c.Came(frame.at, follows, set);
    const double making = s->took.Usual();
    int between = !on ? 0 : adaptive ? kMostBetween : std::min(set.multiplier - 1, kMostBetween);
    if (on && !adaptive && set.screen_limit && c.usual > 0.0 && set.target >= 30)
        between = std::min(between, std::max(0, static_cast<int>(std::floor(set.target * c.usual * 1.05)) - 1));
    // Not before there is room: only as many frames wait to be shown as cover the time the next ones take to make, beside the one in hand. (A
    // screen that takes them slower than they come - "V-Sync" - so holds the game, and nothing piles up on the way.)
    if (between > 0 && c.usual > 0.0)
    {
        const double step = adaptive ? 1.0 / set.target : c.usual / (between + 1);
        const size_t most = static_cast<size_t>((making + c.Late(set) + PaceClock::Floor(set)) / step) + (set.low_latency ? 0 : 1);
        std::unique_lock<std::mutex> hold(s->lock);
        const double begun = Now(), give_up = begun + 0.25;
        while (s->items.size() > most && !s->stop && s->dead == VK_SUCCESS && Now() < give_up) s->make_wake.wait_for(hold, std::chrono::milliseconds(20));
        if (InTurn(s->mode) && Now() - begun > 0.0005) s->screen_holds = 12; else if (s->screen_holds > 0) --s->screen_holds;
    }
    if (!frame.here)
    {
        std::lock_guard<std::mutex> hold(s->lock);
        --s->in_pipe;
        Answer(s, frame.extras);
        s->game_wake.notify_all();
    }
    const QueueRef queue = MakeQueue(s, set);
    if (s->maker.family != queue.family)
    {
        QuietTurns(s);
        if (s->maker.pool && able) { msm.Close(); s->next_beat = 0.0; }
        s->maker.For(d, queue.family, kTurns);
    }
    const double begun = Now();
    // The share of the picture the motion is looked for at may have changed: the generator's pictures are made anew.
    bool generator = on;
    if (on)
    {
        uint32_t w = 0, h = 0;
        MsmVk::Size(s->extent.width, s->extent.height, FlowOf(msm, set), w, h);
        if (msm.full_w != s->extent.width || msm.full_h != s->extent.height || msm.w != w || msm.h != h)
        {
            QuietTurns(s);
            generator = msm.Ready(s->extent.width, s->extent.height, FlowOf(msm, set), s->work);
            if (!generator) { s->ready = -1; between = 0; Log("[layer] the generator's pictures could not be made - the game's frames go through as they are"); }
        }
    }

    // When it is shown, and the frames in between: at even steps after the real frame before it (fixed), or on an even beat of `target` a
    // second whatever the game's pace (adaptive: each drawn at its own moment of the pair - the last one too, where the beat falls before
    // the real frame's moment).
    const bool pair = follows && between > 0 && s->before && s->before_at > 0.0;
    const double ready_at = frame.at + making;
    double when[kMostBetween + 1] = {};
    float moments[kMostBetween + 1] = {};
    int count = 0;
    bool real_shown = true, on_beat = false;
    double real_when = 0.0;
    if (between > 0)
    {
        real_when = pair ? c.Shown(true, between, adaptive, set, making) : frame.at;
        if (!pair) c.delay = 0.0;
        const double from = c.shown, to = real_when;
        if (pair && adaptive)
        {
            const double beat = 1.0 / static_cast<double>(set.target);
            on_beat = true;
            if (s->next_beat <= from || s->next_beat > from + beat + 1e-6) s->next_beat = from + beat;
            std::vector<double> beats;
            for (; s->next_beat <= to + 0.0002; s->next_beat += beat) beats.push_back(s->next_beat);
            // (Those that cannot be made by their moment are left out: the frame before stays that much longer.)
            while (beats.size() > 1 && beats.front() < ready_at - 0.5 * beat) beats.erase(beats.begin());
            if (beats.size() > static_cast<size_t>(kMostBetween)) beats.erase(beats.begin(), beats.end() - kMostBetween);
            real_shown = false;
            for (double b : beats)
            {
                const float m = static_cast<float>(std::clamp((b - from) / (to - from), 0.0, 1.0));
                if (m > 0.97f) { real_shown = true; real_when = b; }
                else { when[count] = b; moments[count++] = m; }
            }
        }
        else if (pair)
        {
            // After a hitch the first of them can only come when they are made: from there on at even steps, each where the picture is by then.
            const double step = (to - from) / (between + 1), first = from + step;
            const double start = first < ready_at - 0.25 * step ? std::min(ready_at, to - 0.0005) : first;
            for (int i = 0; i < between; ++i)
            {
                when[i] = start + (to - start) * i / between;
                moments[i] = static_cast<float>((when[i] - from) / (to - from));
            }
            count = between;
        }
        c.shown = pair ? to : std::max(frame.at, Now());
    }
    else c.shown = frame.at;

    // The pictures they are drawn into. (Fewer to be had - no memory, or the screen far behind: as many as there are, at even steps.)
    int pictures[kMostBetween + 1];
    int have = 0;
    const int most = between + between / 2 + 4 + (s->smsr ? 4 : 0);
    while (have < count) { const int p = TakePicture(s, adaptive ? kMostPool : most); if (p < 0) break; pictures[have++] = p; }
    if (have < count)
    {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) Log("[layer] %d of %d pictures for the frames in between", have, count);
        const double from = when[0], to = real_shown ? real_when : when[count - 1];
        const float m0 = moments[0], m1 = real_shown ? 1.0f : moments[count - 1];
        for (int i = 0; i < have; ++i)
        {
            const double part = static_cast<double>(i) / std::max(have, 1);
            when[i] = from + (to - from) * part; moments[i] = static_cast<float>(m0 + (m1 - m0) * part);
        }
        count = have;
    }

    // This turn's command buffer, once the turn before in its place is over.
    const int r = s->turn_at;
    Turn &t = s->turns[r];
    s->turn_at = (r + 1) % kTurns;
    if (t.used)
    {
        std::unique_lock<std::mutex> hold(s->lock);
        s->show_wake.wait_for(hold, std::chrono::seconds(1), [&] { return s->stop || s->made >= t.serial; });
        hold.unlock();
        f.vkWaitForFences(d->device, 1, &t.fence, VK_TRUE, 1000000000ull);
        f.vkResetFences(d->device, 1, &t.fence);
        t.used = false;
    }
    if (!s->maker.pool) { s->ready = -1; Dies(s, VK_ERROR_DEVICE_LOST); return; }
    VkCommandBuffer cb = s->maker.Begin(d, r);
    msm.Settle(cb);
    GameImage &g = s->images[frame.image];
    ImageBarrier(f, cb, g.pic.image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
    g.general = true;
    Source real;
    real.image = frame.image;
    t.frees[0] = s->before; t.frees[1] = Source();
    if (s->smsr)
    {
        // (Round 88n: the game's frame made whole - by SMSR where it can be, else scaled plainly. The game's picture is then free again.)
        const int whole = TakePicture(s, most);
        if (whole >= 0)
        {
            const MsmImage &to = s->pool[whole].pic;
            if (s->smsr_ok)
            {
                s->smsr_vk.strength = set.smsr_strength;
                s->smsr_vk.Begin(r);
                s->smsr_vk.Run(cb, g.pic);
                VkImageCopy region = {};
                region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.extent = {std::min(s->smsr_vk.out.w, s->extent.width), std::min(s->smsr_vk.out.h, s->extent.height), 1};
                f.vkCmdCopyImage(cb, s->smsr_vk.out.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            }
            else
            {
                VkImageBlit blit = {};
                blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                blit.srcOffsets[1] = {static_cast<int32_t>(g.pic.w), static_cast<int32_t>(g.pic.h), 1};
                blit.dstOffsets[1] = {static_cast<int32_t>(s->extent.width), static_cast<int32_t>(s->extent.height), 1};
                f.vkCmdBlitImage(cb, g.pic.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
            }
            VkMemoryBarrier copied = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; copied.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
            real = Source();
            real.picture = whole;
            t.frees[1].image = frame.image;
        }
    }
    // The frame made small, for what the processor makes of it.
    bool looks = set.scene_cuts != 0;
#ifdef MFGSM_AML
    looks = true;
#endif
    t.luma = on && looks && s->small.ok() && !(s->smsr && real.picture < 0);
    if (t.luma) s->small.Record(cb, PicOf(s, real), r);
    if (s->forget.exchange(false)) msm.Forget();
    if (count > 0 && generator)
    {
        MsmAsk ask;
        ask.fast = set.search != 0;
#ifdef MFGSM_AML
        // Where the picture as a whole goes (Adaptive Motion Learning's word, else the wide look's: a fast turn), and the read-outs learnt
        // for the game whenever there is a new map of them - as the Windows engine tells SMFG.
        if (s->small.ok())
        {
            std::lock_guard<std::mutex> hold(g_aml_lock);
            LearnTell();
            AmlExpect(msm.full_w, ask.expected_x, ask.expected_y);
            static std::vector<unsigned char> cells;
            int cells_w = 0, cells_h = 0;
            if (LearnHudTake(cells, cells_w, cells_h)) msm.Hud(cells, cells_w, cells_h);
        }
#endif
        SmaiLook(s, set);
        s->drawn_by = msm.AiDraws() ? msm.AiModel() : set.tri ? 1 : 0;
        msm.TriSet(set.tri != 0);       // (round 101: "Triangle Mesh", also turned on and off while it runs)
        msm.TriTune(set.tri_pitch, set.tri_rounds, set.tri_fine, set.tri_full, set.tri_home, set.tri_top, set.tri_exact, set.tri_relax);
        const MsmImage &before = PicOf(s, s->before), &after = PicOf(s, real);
        MsmImage into[kMostBetween + 1];
        for (int i = 0; i < count; ++i) into[i] = s->pool[pictures[i]].pic;
        msm.Pair(cb, before, after, ask);
        msm.Frames(cb, before, after, into, moments, static_cast<size_t>(count));
    }
    else if (able) msm.Forget();
    VkMemoryBarrier seen = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    seen.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT; seen.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 1, &seen, 0, nullptr, 0, nullptr);
    f.vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    const VkResult handed = Submit(d, queue.queue, &si, t.fence);
    if (handed != VK_SUCCESS) { Log("[layer] the frames' work was refused (%d)", handed); Dies(s, handed); return; }
    t.used = true;
    t.pair = count > 0;
    t.serial = ++s->serial;
    t.begun = begun; t.called = frame.called;
    t.luma_follows = follows;
    frame.turn = r;
    if (count > 0 && ++s->pairs % 300 == 60 && getenv("MFGSM_DUMP"))
    {
        f.vkWaitForFences(d->device, 1, &t.fence, VK_TRUE, 5000000000ull);
        const MsmImage *three[3] = {&PicOf(s, s->before), &s->pool[pictures[0]].pic, &PicOf(s, real)};
        const char *names[3] = {"0-before", "1-made", "2-after"};
        Dump(s, three, names, 3, s->pairs, queue);
    }

    // Each to the one that shows, with its moment.
    {
        std::lock_guard<std::mutex> hold(s->lock);
        for (int i = 0; i < count; ++i)
        {
            Item item;
            item.when = when[i]; item.from.picture = pictures[i]; item.serial = t.serial; item.on_beat = on_beat;
            item.called = frame.called; item.at = frame.at; item.begun = begun;
            if (!real_shown && i == count - 1) { item.real = true; item.extras = frame.extras; }
            s->items.push_back(item);
        }
        if (real_shown)
        {
            Item item;
            item.when = between > 0 ? real_when : 0.0; item.from = real; item.serial = t.serial; item.real = true; item.on_beat = on_beat;
            item.called = frame.called; item.at = frame.at; item.begun = begun; item.extras = frame.extras;
            Hold(s, real);
            s->items.push_back(item);
        }
        s->show_wake.notify_all();
    }
    s->before = real;
    s->before_at = frame.at;
}

// A turn is over: what it took, what it lets go, what the processor makes of the frame.
static void Finish(SwapchainData *s, int r, double arrived)
{
    DeviceData *d = s->dev;
    Turn &t = s->turns[r];
    if (!t.used) return;
    VkResult w;
    const double begun = Now();
    while ((w = d->fns.vkWaitForFences(d->device, 1, &t.fence, VK_TRUE, 100000000ull)) == VK_TIMEOUT && Now() - begun < 5.0) {}
    if (w != VK_SUCCESS && w != VK_TIMEOUT) Dies(s, w);
    const double now = Now();
    const Settings set = SettingsOf(s);
    bool cut = false;
    if (t.luma && w == VK_SUCCESS)
    {
        const unsigned char *seen = s->small.Seen(r);
        const size_t n = static_cast<size_t>(s->small.w) * s->small.h;
        // 1.1.4, "Scene cuts" (GitHub 130: a video's cuts warped one scene into the next) - the Windows engine's SceneCutNow with the app's
        // switch on: a pair whose frames differ by more than 0.24 of full scale (the mean difference of their small lumas, as
        // lf_own_motion.inl measures it) is across a cut, and has no frames in between.
        if (set.scene_cuts && t.pair && s->luma_kept.size() == n)
        {
            uint64_t sum = 0;
            for (size_t i = 0; i < n; ++i) sum += static_cast<uint64_t>(std::abs(static_cast<int>(seen[i]) - static_cast<int>(s->luma_kept[i])));
            const double change = static_cast<double>(sum) / (255.0 * static_cast<double>(n));
            static const bool traced = getenv("MFGSM_CUT_TRACE") != nullptr;     // (tests: each pair's look in the log)
            if (traced) Log("[cut-trace] pair %u: change %.3f", t.serial, change);
            if (change > 0.24)
            {
                cut = true;
                s->forget = true;
                if (now - s->cut_said >= 1.0) { s->cut_said = now; Log("[history] scene cut (%.2f of full scale) - no frames in between across it, the generator starts fresh", change); }
            }
        }
        if (set.scene_cuts) s->luma_kept.assign(seen, seen + n); else s->luma_kept.clear();
#ifdef MFGSM_AML
        std::lock_guard<std::mutex> hold(g_aml_lock);
        AmlFrame(seen, static_cast<int>(s->small.w), static_cast<int>(s->small.h), t.called, t.luma_follows);
#endif
    }
    if (set.scene_cuts && !s->small.ok() && !s->cuts_told && s->ready.load() == 1)
    {
        s->cuts_told = true;
        Log("[history] scene cuts asked for, but this card cannot make the frames small - frames in between go on across cuts");
    }
    const bool pair = t.pair;
    s->maker_free = now;
    const double from = std::max(t.begun, arrived), late = std::clamp(t.begun - arrived, 0.0, 0.0005);
    {
        std::lock_guard<std::mutex> hold(s->lock);
        for (Source &of : t.frees) { if (of) Release(s, of); of = Source(); }
        if (cut) s->cuts[t.serial % 8] = t.serial;
        s->made = t.serial;
        s->show_wake.notify_all();
    }
    // What it took - from the frame's arrival, or from its beginning where that waited for room or for the frame before.
    if (pair) s->took.Put(std::clamp(now - from, 0.0, 0.1) + late);
}

static void MakeLoop(SwapchainData *s)
{
    ThreadIs("mfgsm-make");
    for (;;)
    {
        Frame frame;
        {
            std::unique_lock<std::mutex> hold(s->lock);
            // (Frames that must be made - SMSR's - wait until that can be done.)
            s->make_wake.wait(hold, [&] { return s->stop || (!s->came.empty() && (s->came.front().plain || s->ready.load() == 1 || s->ready.load() == -1)); });
            if (s->stop) return;
            frame = s->came.front();
            s->came.pop_front();
        }
        if (frame.plain)
        {
            // As it is, at once - behind what is still to be shown. The next pair begins anew.
            std::lock_guard<std::mutex> one(s->make_lock);
            std::lock_guard<std::mutex> hold(s->lock);
            if (s->before) { Release(s, s->before); s->before = Source(); }
            s->before_at = 0.0;
            s->clock.shown = 0.0;
            Item item;
            item.from.image = frame.image; item.plain = item.real = true; item.called = frame.called; item.extras = frame.extras;
            s->items.push_back(item);
            --s->to_make;
            s->show_wake.notify_all();
            s->game_wake.notify_all();
        }
        else
        {
            const double arrived = frame.at;
            if (!frame.here) MakeFrame(s, frame);
            {
                std::lock_guard<std::mutex> hold(s->lock);
                if (!frame.here) --s->to_make;
                else { --s->in_pipe; Answer(s, frame.extras); }
                s->game_wake.notify_all();
            }
            if (frame.turn >= 0) Finish(s, frame.turn, arrived);
            std::lock_guard<std::mutex> hold(s->lock);
            s->game_wake.notify_all();
        }
        StatusWrite(s);
    }
}

// ---- showing
// The FPS counter: made when first wanted, its figures rolled each quarter second and its card drawn again when what it says changes
// (with "Advanced" twenty times a second at most, as on Windows). False: no counter on this frame.
static bool CounterReady(SwapchainData *s, const Settings &set)
{
    if (set.counter == 0) return false;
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
        s->quarter_shown[q] = s->counted_shown;
        s->counted_shown = 0;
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
    c.both = WantsFrames(set);
    c.advanced = set.counter == 2;
    c.plain = set.counter == 3;        // (GitHub 148: the figures alone)
    c.screen_h = static_cast<int>(s->extent.height);
    c.size = set.counter_size;
    c.multiplier = set.multiplier;
    c.adaptive = set.mode == 1 ? set.target : 0;
    c.smsr = s->smsr;
    c.maker = s->drawn_by.load();
    uint64_t key = 14695981039346656037ull;
    for (int v : {c.base, c.shown, int(c.both), int(c.advanced), int(c.plain), c.screen_h, c.size, c.multiplier, c.adaptive, int(c.smsr), c.maker})
        key = (key ^ static_cast<uint32_t>(v)) * 1099511628211ull;
    if (!s->counter_drawn || key != s->card_key || (c.advanced && now - s->card_at >= 0.05))
    {
        if (c.advanced) c.gaps.assign(s->gaps.begin(), s->gaps.end());
        s->card.Draw(c);
        s->counter.Publish(s->card);
        s->counter_drawn = true;
        s->card_key = key;
        s->card_at = now;
    }
    return true;
}

static void CounterProof(SwapchainData *s, QueueRef on);

// MFGSM_TRACE=<file> (tests): each present - when it was made, when it was meant for, real or between, when the card was done with its
// picture (as the layer saw it), when the game had presented its frame, when the card was done with that, when the making began.
static FILE *TraceFile() { static FILE *file = [] { const char *path = getenv("MFGSM_TRACE"); return path && *path ? fopen(path, "w") : nullptr; }(); return file; }
static void TraceCopy(Copy &c)
{
    if (!TraceFile() || c.shown <= 0.0 || c.copied <= 0.0) return;
    fprintf(TraceFile(), "%.6f %.6f %c %.6f %.6f %.6f %.6f\n", c.shown, c.of.when, c.of.real ? 'R' : 'm', c.copied, c.of.called, c.of.at, c.of.begun);
    fflush(TraceFile());
    c.shown = c.copied = 0.0;
}

// The copies the card is done with let their pictures go; the oldest is waited for until `until` at most.
static void Reap(SwapchainData *s, double until)
{
    DeviceData *d = s->dev;
    while (s->copies[s->copy_oldest].used)
    {
        Copy &c = s->copies[s->copy_oldest];
        const double left = until - Now();
        const VkResult r = d->fns.vkWaitForFences(d->device, 1, &c.fence, VK_TRUE, left > 0.0 ? static_cast<uint64_t>(left * 1e9) : 0);
        if (r == VK_TIMEOUT) return;
        d->fns.vkResetFences(d->device, 1, &c.fence);
        c.used = false;
        c.copied = Now();
        TraceCopy(c);
        s->copy_oldest = (s->copy_oldest + 1) % kCopies;
        std::lock_guard<std::mutex> hold(s->lock);
        Release(s, c.frees);
        c.frees = Source();
        if (r != VK_SUCCESS) { if (s->dead == VK_SUCCESS) s->dead = r; return; }
    }
}

// The window's next image, taken as soon as it can be had (it is what the game's own acquire waits for when its frames go through as they
// are). False: not yet. A driver may name an image long before the screen has let go of it; that is waited for here, not on the card: a
// copy that waits holds up all that comes after it on its queue - the game itself, where that is the only one, or the very present the
// screen would let the image go for.
static bool TakeWindow(SwapchainData *s, double wait)
{
    DeviceData *d = s->dev;
    if (!s->window_named)
    {
        const VkResult r = d->fns.vkAcquireNextImageKHR(d->device, s->swapchain, static_cast<uint64_t>(wait * 1e9), VK_NULL_HANDLE, s->window_free, &s->window_index);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        {
            if (r != VK_TIMEOUT && r != VK_NOT_READY) { s->last_result = r; Dies(s, r); }
            return false;
        }
        if (r == VK_SUBOPTIMAL_KHR) s->last_result = r;
        s->window_named = true;
    }
    const VkResult r = d->fns.vkWaitForFences(d->device, 1, &s->window_free, VK_TRUE, static_cast<uint64_t>(wait * 1e9));
    if (r == VK_TIMEOUT) return false;
    if (r != VK_SUCCESS) { Dies(s, r); return false; }
    d->fns.vkResetFences(d->device, 1, &s->window_free);
    s->window_named = false;
    std::lock_guard<std::mutex> hold(s->lock);
    s->window_there = true;
    s->game_wake.notify_all();
    return true;
}

static void CopyInto(SwapchainData *s, VkCommandBuffer cb, const MsmImage &from, VkImageLayout layout, VkImage to)
{
    const VkFns &f = s->dev->fns;
    if (from.format == s->work)
    {
        VkImageCopy region = {};
        region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {s->extent.width, s->extent.height, 1};
        f.vkCmdCopyImage(cb, from.image, layout, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    else
    {
        VkImageBlit blit = {};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = blit.dstOffsets[1] = {static_cast<int32_t>(s->extent.width), static_cast<int32_t>(s->extent.height), 1};
        f.vkCmdBlitImage(cb, from.image, layout, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
    }
}

// The frame into the window's image that is there. False: refused.
static bool CopyOut(SwapchainData *s, const Item &item, const QueueRef &on, int &which)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    const Settings set = SettingsOf(s);
    if (!s->shower.For(d, on.family, kCopies)) return false;
    const int k = s->copy_at;
    if (s->copies[k].used) Reap(s, Now() + 1.0);
    if (s->copies[k].used) return false;
    s->copy_at = (k + 1) % kCopies;
    const bool counter = CounterReady(s, set);
    const VkImage window = s->window[s->window_index];
    const MsmImage &pic = PicOf(s, item.from);
    VkCommandBuffer cb = s->shower.Begin(d, k);
    VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
    if (item.plain)
    {
        // (From the stage the game's word is waited for at: the change of layout comes after it.)
        layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ImageBarrier(f, cb, pic.image, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, layout, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    else
    {
        VkMemoryBarrier drawn = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        drawn.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; drawn.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        f.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &drawn, 0, nullptr, 0, nullptr);
    }
    ImageBarrier(f, cb, window, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_TRANSFER_BIT);
    CopyInto(s, cb, pic, layout, window);
    if (counter) s->counter.Stamp(cb, window, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s->extent.width, s->extent.height, set.counter_pos, 0);
    ImageBarrier(f, cb, window, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    if (item.plain)
        ImageBarrier(f, cb, pic.image, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    f.vkEndCommandBuffer(cb);
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    if (item.plain) { si.waitSemaphoreCount = 1; si.pWaitSemaphores = &s->images[item.from.image].given; si.pWaitDstStageMask = &stage; }
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s->done[s->window_index];
    const VkResult r = Submit(d, on.queue, &si, s->copies[k].fence);
    if (r != VK_SUCCESS) { Log("[layer] a frame's copy was refused (%d)", r); Dies(s, r); return false; }
    if (item.plain) s->images[item.from.image].given_waits = false;
    s->copies[k].used = true;
    s->copies[k].frees = item.from;
    s->copies[k].shown = s->copies[k].copied = 0.0;
    which = k;
    if (counter) CounterProof(s, on);
    return true;
}

// MFGSM_SEEN=<file> (tests; the game must have VK_KHR_present_wait on - vkgame's wait=): every present numbered by the layer, and the moment
// each is on the screen, as the driver says it.
struct Seen { uint64_t id; double shown, when; char kind; };
static std::mutex g_seen_lock;
static std::condition_variable g_seen_wake;
static std::deque<Seen> g_seen;
static FILE *SeenFile() { static FILE *file = [] { const char *path = getenv("MFGSM_SEEN"); return path && *path ? fopen(path, "w") : nullptr; }(); return file; }
static void SeenLoop(DeviceData *d, VkSwapchainKHR swapchain)
{
    for (;;)
    {
        Seen one;
        {
            std::unique_lock<std::mutex> hold(g_seen_lock);
            g_seen_wake.wait(hold, [] { return !g_seen.empty(); });
            one = g_seen.front();
            g_seen.pop_front();
        }
        const VkResult r = d->wait_present(d->device, swapchain, one.id, 200000000ull);
        fprintf(SeenFile(), "%.6f %.6f %c %.6f %d\n", one.shown, one.when, one.kind, Now(), r);
        fflush(SeenFile());
    }
}

// Where one lock is for all queues (NVIDIA: DeviceData::QueueLock) a present that waits for the screen inside the driver would hold the game's own
// work up with it: after thirty such in a row the frames are made on another drawing queue instead of a computing one - which costs the game
// some of its rate, but then each queue may have its own lock again.
static void LongPresents(DeviceData *d, double took)
{
    if (!d->one_lock.load() || !d->draw.queue) return;
    d->long_presents = took > 0.002 ? d->long_presents + 1 : 0;
    if (d->long_presents < 30) return;
    Log("[layer] the driver waits for the screen inside its presents (%.1f ms) - the frames are made on a queue of the drawing kind from here on", took * 1000.0);
    d->only_draws = true;
    std::lock_guard<std::mutex> hold(d->all_queues);
    d->one_lock = false;
}

static void PresentNow(SwapchainData *s, const Item &item, const QueueRef &on, uint32_t index)
{
    DeviceData *d = s->dev;
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &s->done[index];
    pi.swapchainCount = 1; pi.pSwapchains = &s->swapchain; pi.pImageIndices = &index;
    VkPresentModeKHR now_mode;
    bool has_mode;
    {
        std::lock_guard<std::mutex> hold(s->lock);
        now_mode = s->mode;
        has_mode = s->mode_given;
    }
    VkPresentIdKHR id = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR, nullptr, 1, &item.extras.id};
    VkPresentId2KHR id2 = {VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, nullptr, 1, &item.extras.id2};
    VkSwapchainPresentModeInfoEXT mode = {VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT, nullptr, 1, &now_mode};
    const void *chain = nullptr;
    static uint64_t number = 0;
    VkPresentIdKHR numbered = {VK_STRUCTURE_TYPE_PRESENT_ID_KHR, nullptr, 1, &number};
    if (SeenFile() && d->wait_present)
    {
        if (++number == 1) std::thread(SeenLoop, d, s->swapchain).detach();
        chain = &numbered;
        std::lock_guard<std::mutex> hold(g_seen_lock);
        g_seen.push_back({number, Now(), item.when, item.real ? 'R' : 'm'});
        g_seen_wake.notify_one();
    }
    else if (item.extras.has_id) { id.pNext = chain; chain = &id; }
    if (item.extras.has_id2) { id2.pNext = chain; chain = &id2; }
    if (has_mode) { mode.pNext = chain; chain = &mode; }
    pi.pNext = chain;
    VkResult r;
    double took;
    {
        std::lock_guard<std::mutex> hold(*d->QueueLock(on.queue));
        const double begun = Now();
        r = d->fns.vkQueuePresentKHR(on.queue, &pi);
        static const char *const slow = getenv("MFGSM_SLOW_PRESENT");      // (tests: a driver that waits there, ms)
        if (slow) std::this_thread::sleep_for(std::chrono::microseconds(static_cast<int>(atof(slow) * 1000.0)));
        took = Now() - begun;
    }
    LongPresents(d, took);
    if (r != VK_SUCCESS) s->last_result = r;
    if (r < 0) Dies(s, r);
    ++s->shown_frames;
    ++s->counted_shown;
    if (s->counter_tried)
    {
        const double now = Now();
        if (s->gaps_last > 0.0 && now - s->gaps_last < 0.5)
        {
            s->gaps.push_back(static_cast<float>((now - s->gaps_last) * 1000.0));
            while (s->gaps.size() > static_cast<size_t>(CounterCard::kGaps)) s->gaps.pop_front();
        }
        s->gaps_last = now;
    }
}

static void ShowLoop(SwapchainData *s)
{
    ThreadIs("mfgsm-show");
    for (;;)
    {
        Item item;
        bool there = false, dead = false, skip = false;
        {
            std::lock_guard<std::mutex> hold(s->lock);
            if (s->stop) return;
            dead = s->dead != VK_SUCCESS;
            there = !s->items.empty();
        }
        Reap(s, 0.0);
        if (!dead && !s->window_there && !TakeWindow(s, 0.005)) continue;
        {
            std::unique_lock<std::mutex> hold(s->lock);
            if (!there && s->items.empty())
            {
                // Nothing to show yet: the copies on their way are waited for (their pictures are wanted), then the next frame.
                if (s->copies[s->copy_oldest].used)
                {
                    hold.unlock();
                    Reap(s, Now() + 0.001);
                    continue;
                }
                s->show_wake.wait_for(hold, std::chrono::milliseconds(100), [&] { return s->stop || !s->items.empty(); });
                if (s->stop) return;
                if (s->items.empty()) continue;
            }
            item = s->items.front();
            s->items.pop_front();
            s->make_wake.notify_all();
            // Its pair's work is waited for (and whether it is across a cut).
            if (item.serial) s->show_wake.wait(hold, [&] { return s->stop || s->dead != VK_SUCCESS || s->made >= item.serial; });
            if (s->stop) { Release(s, item.from); return; }
            dead = s->dead != VK_SUCCESS;
            const bool cut = item.serial && s->cuts[item.serial % 8] == item.serial && !item.real;
            // Far behind its moment, with the next one due as well: left out - unless the screen takes them in turn and the steps are the
            // game's own (then every one is shown, each at the screen's next beat, and the game waits: MakeFrame).
            const double now = Now();
            const bool due = !s->items.empty() && s->items.front().when > 0.0 && s->items.front().when <= now;
            const bool behind = item.when > 0.0 && due && (item.on_beat ? now > item.when + 0.5 * (s->items.front().when - item.when) : !InTurn(s->mode) && !item.real);
            skip = dead || cut || behind;
            if (skip) Release(s, item.from);
        }
        if (skip) continue;
        const QueueRef on = ShowQueue(s);
        int copy = 0;
        const uint32_t index = s->window_index;
        if (!on.queue || !CopyOut(s, item, on, copy))
        {
            std::lock_guard<std::mutex> hold(s->lock);
            Release(s, item.from);
            continue;
        }
        {
            std::lock_guard<std::mutex> hold(s->lock);
            s->window_there = false;
        }
        if (item.when > 0.0)
        {
            // (Its picture is let go as soon as it is copied.)
            Reap(s, item.when - 0.0003);
            SleepUntil(item.when);
        }
        if (TraceFile())
        {
            Copy &c = s->copies[copy];
            c.shown = Now(); c.of = item;
            TraceCopy(c);
        }
        PresentNow(s, item, on, index);
    }
}

// ---- beginning and end
static void SwapchainStop(SwapchainData *s)
{
    {
        std::lock_guard<std::mutex> hold(s->lock);
        s->stop = true;
        if (s->dead == VK_SUCCESS) s->dead = VK_ERROR_OUT_OF_DATE_KHR;
        s->game_wake.notify_all(); s->watch_wake.notify_all(); s->make_wake.notify_all(); s->show_wake.notify_all(); s->pool_wake.notify_all(); s->id_wake.notify_all();
    }
    if (s->watcher.joinable()) s->watcher.join();
    if (s->making.joinable()) s->making.join();
    if (s->showing.joinable()) s->showing.join();
    if (s->preparing.joinable()) s->preparing.join();
    if (s->smai_thread.joinable()) s->smai_thread.join();
}

static void SwapchainFree(SwapchainData *s)
{
    SwapchainStop(s);
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    // What is still on its way first: the pairs, the copies, the game's own frames, the words to the game.
    QuietTurns(s);
    for (Copy &c : s->copies) if (c.used) f.vkWaitForFences(d->device, 1, &c.fence, VK_TRUE, 2000000000ull);
    for (GameImage &g : s->images) if (g.done_used) f.vkWaitForFences(d->device, 1, &g.done, VK_TRUE, 2000000000ull);
    for (VkQueue queue : {d->tell.queue, d->show.queue, s->own_show && d->tell.queue ? VK_NULL_HANDLE : s->game_queue})
        if (queue) { std::lock_guard<std::mutex> hold(*d->QueueLock(queue)); f.vkQueueWaitIdle(queue); }
    if (s->msm)
    {
        for (int i = 0; i < s->pool_n; ++i) s->msm->Free(s->pool[i].pic);
        s->smsr_vk.Destroy(*s->msm);
        // (The generator's passes are kept for the game's next swapchain: a window of another size, a change of its settings.)
        s->msm->Close();
        if (s->msm->Failed()) s->msm->Destroy();
        else { std::lock_guard<std::mutex> hold(d->lock); d->spare_msm.push_back(std::move(s->msm)); }
    }
#ifdef MFGSM_AML
    if (s->small.ok()) { std::lock_guard<std::mutex> hold(g_aml_lock); LearnSave(); }
#endif
    s->small.Destroy();
    s->counter.Destroy();
    for (GameImage &g : s->images)
    {
        if (g.pic.view) f.vkDestroyImageView(d->device, g.pic.view, nullptr);
        if (g.pic.image) f.vkDestroyImage(d->device, g.pic.image, nullptr);
        if (g.pic.memory) f.vkFreeMemory(d->device, g.pic.memory, nullptr);
        if (g.done) f.vkDestroyFence(d->device, g.done, nullptr);
        if (g.given) f.vkDestroySemaphore(d->device, g.given, nullptr);
    }
    for (Turn &t : s->turns) if (t.fence) f.vkDestroyFence(d->device, t.fence, nullptr);
    for (Copy &c : s->copies) if (c.fence) f.vkDestroyFence(d->device, c.fence, nullptr);
    s->maker.Free(d); s->shower.Free(d); s->back.Free(d);
    for (VkSemaphore sem : s->done) if (sem) f.vkDestroySemaphore(d->device, sem, nullptr);
    // (An image named but not yet let go: its fence is waited for a little; the driver may still say it later, so then it is left to the device.)
    if (s->window_free && (!s->window_named || f.vkWaitForFences(d->device, 1, &s->window_free, VK_TRUE, 200000000ull) == VK_SUCCESS)) f.vkDestroyFence(d->device, s->window_free, nullptr);
    delete s;
}

// The pictures the game draws into: its format, usage and size, read by the layer in the working format - by whichever queue.
static bool GameImages(SwapchainData *s, const VkSwapchainCreateInfoKHR *info, uint32_t count)
{
    DeviceData *d = s->dev;
    const VkFns &f = d->fns;
    VkPhysicalDeviceMemoryProperties mp = {};
    f.vkGetPhysicalDeviceMemoryProperties(d->physical, &mp);
    std::vector<VkFormat> formats;
    const bool mutable_format = s->work != info->imageFormat || (info->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR);
    for (auto *c = reinterpret_cast<const VkBaseInStructure *>(info->pNext); c; c = c->pNext)
        if (c->sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO)
        {
            auto *l = reinterpret_cast<const VkImageFormatListCreateInfo *>(c);
            formats.assign(l->pViewFormats, l->pViewFormats + l->viewFormatCount);
        }
    for (VkFormat one : {info->imageFormat, s->work}) if (std::find(formats.begin(), formats.end(), one) == formats.end()) formats.push_back(one);
    VkImageFormatListCreateInfo list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    list.viewFormatCount = static_cast<uint32_t>(formats.size()); list.pViewFormats = formats.data();
    std::vector<uint32_t> families = d->families_used;
    if (info->imageSharingMode == VK_SHARING_MODE_CONCURRENT)
        for (uint32_t i = 0; i < info->queueFamilyIndexCount; ++i)
            if (std::find(families.begin(), families.end(), info->pQueueFamilyIndices[i]) == families.end()) families.push_back(info->pQueueFamilyIndices[i]);
    s->images.resize(count);
    for (GameImage &g : s->images)
    {
        VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.pNext = mutable_format ? &list : nullptr;
        ii.flags = mutable_format ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
        ii.imageType = VK_IMAGE_TYPE_2D; ii.format = info->imageFormat;
        ii.extent = {s->game_extent.width, s->game_extent.height, 1}; ii.mipLevels = 1; ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL;
        ii.usage = info->imageUsage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (families.size() > 1) { ii.sharingMode = VK_SHARING_MODE_CONCURRENT; ii.queueFamilyIndexCount = static_cast<uint32_t>(families.size()); ii.pQueueFamilyIndices = families.data(); }
        ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (f.vkCreateImage(d->device, &ii, nullptr, &g.pic.image) != VK_SUCCESS) return false;
        VkMemoryRequirements req = {};
        f.vkGetImageMemoryRequirements(d->device, g.pic.image, &req);
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = t;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type == UINT32_MAX; ++t) if (req.memoryTypeBits & (1u << t)) type = t;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size; ai.memoryTypeIndex = type;
        if (type == UINT32_MAX || f.vkAllocateMemory(d->device, &ai, nullptr, &g.pic.memory) != VK_SUCCESS ||
            f.vkBindImageMemory(d->device, g.pic.image, g.pic.memory, 0) != VK_SUCCESS) return false;
        VkImageViewUsageCreateInfo only = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
        only.usage = VK_IMAGE_USAGE_SAMPLED_BIT;            // (the working format need not do all the game's does)
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.pNext = &only;
        vi.image = g.pic.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = s->work;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (f.vkCreateImageView(d->device, &vi, nullptr, &g.pic.view) != VK_SUCCESS) return false;
        g.pic.format = s->work; g.pic.w = s->game_extent.width; g.pic.h = s->game_extent.height;
        g.done = NewFence(d);
        g.given = NewSemaphore(d);
        if (!g.done || !g.given) return false;
    }
    return true;
}
