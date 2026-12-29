// smai_draw.inl (1.1.6) - SMAI 1.2's frames in between on Vulkan: msm_ai12.h's TwelveFrames, pass for pass. Part of the class MsmVk (msm_vk.h),
// after SMFG's own: it draws with SMFG's light form - its marks, the frames at half their size and how they bend, its lists of tiles - from
// what the network (smai_vk.h) answers for the pair.
public:
    // SMAI's network, made ready by the caller (null: SMFG makes the frames). It stays the caller's, and the card must be done with the pairs
    // recorded before another is given.
    void AiSet(SmaiVk *net)
    {
        if (ai == net) return;
        ai = net;
        chained = false;
        words_kept = back_kept = false;
    }
    // Or one of this object's own. AiMake makes it ready, on any thread (one at a time; Init done; it takes a second, SMFG makes the frames
    // meanwhile); the one who records takes it up with AiTake, the card done with the pairs before; AiUse: it makes the frames, or SMFG does.
    bool AiMake(const std::string &folder, int model, std::string &why)
    {
        if (!light_made) { why = "it draws with SMFG's light form, and that is not on this card"; return false; }
        auto one = std::make_unique<SmaiVk>();
        if (!one->Make(f, folder, model, layout, wide_layout, shared_between, say)) { why = one->Why(); return false; }
        std::lock_guard<std::mutex> hold(ai_lock);
        if (ai_next) ai_next->Destroy();
        ai_next = std::move(one);
        return true;
    }
    void AiTake()
    {
        std::lock_guard<std::mutex> hold(ai_lock);
        if (!ai_next) return;
        AiSet(nullptr);
        if (ai_own) ai_own->Destroy();
        ai_own = std::move(ai_next);
    }
    void AiUse(bool on) { AiSet(on ? ai_own.get() : nullptr); }
    int AiModel() const { return ai_own ? ai_own->model : 0; }          // (the one taken up: 4, 5; 0: none)
    int AiWaits() { std::lock_guard<std::mutex> hold(ai_lock); return ai_next ? ai_next->model : 0; }       // (one made and not taken up yet)
    // Will the next pair's frames be SMAI's?
    bool AiDraws() const { return ai && Light(); }
    // The two pipeline layouts its drawing passes are made for (SmaiVk::Make); there once Init is done. Null: this card has not SMFG's light form,
    // and so no SMAI either.
    VkPipelineLayout AiLayout() const { return layout; }
    VkPipelineLayout AiWide() const { return light_made ? wide_layout : VK_NULL_HANDLE; }
private:
    SmaiVk *ai = nullptr;
    std::unique_ptr<SmaiVk> ai_own, ai_next;
    std::mutex ai_lock;                             // (ai_next: given by one thread, taken by another)
    void AiFree()
    {
        ai = nullptr;
        for (auto *one : {&ai_own, &ai_next}) if (*one) { (*one)->Destroy(); one->reset(); }
    }
    VkImage ai_after = VK_NULL_HANDLE;              // the frame after of the last pair SMAI made
    int ai_slot = 0, ai_set = 0;                    // where its features are; which of the two sets of pictures (little, bends) is its

    // The pair's own work: the network, its motion put right to a part of a pixel, the marks, the tiles with something to hold.
    void AiPair(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmAsk &ask)
    {
        const bool known = chained && ai_after != VK_NULL_HANDLE && ai_after == before.image;
        if (!known) { ai_slot = 0; ai_set = 0; }
        ai_slot = 1 - ai_slot;
        ai->Net(cb, before.view, after.view, full_w, full_h, linear, ai_slot, known);
        // Each frame at half its size (the marks look along the way in it) and how it bends: the frame before's are the last pair's; the frame
        // after's bends come of the marks' pass on the way.
        const int set_before = ai_set, set_after = 1 - set_before;
        const uint32_t across = (full_w + 15) / 16, down = (full_h + 15) / 16;
        const float per_texel_x = static_cast<float>(full_w) / w, per_texel_y = static_cast<float>(full_h) / h;
        {
            auto add = [&](VkPipeline pipe, const MsmImage &frame, const MsmImage &to, uint32_t pw, uint32_t ph) {
                Pass p;
                p.pipe = pipe; p.read[0] = &frame; p.write = &to; p.w = pw; p.h = ph;
                Record(cb, p, false);
            };
            const uint32_t half_w = (full_w + 1) / 2, half_h = (full_h + 1) / 2;
            if (!known) { if (ask.marks) add(shrink, before, little[set_before], half_w, half_h); add(curve, before, bends[set_before], full_w, full_h); }
            if (ask.marks) add(shrink, after, little[set_after], half_w, half_h);
            else add(curve, after, bends[set_after], full_w, full_h);
        }
        ai_set = set_after;
        ai_after = after.image;
        chained = true;
        of_before = set_before;
        // The motion put right to a part of a pixel.
        {
            Pass p;
            p.pipe = ai->mid;
            p.read[0] = &before; p.read[1] = &after; p.read[2] = &ai->answer;
            p.write = &ai->middle;
            p.w = SmaiVk::kMidW; p.h = SmaiVk::kMidH;
            Record(cb, p);
            Pass q;
            q.pipe = ai->sums;
            q.read[3] = &ai->middle;
            q.w = SmaiVk::kW; q.h = SmaiVk::kH;
            q.k[0] = 0.1f; q.k[1] = 6.0f / 255.0f;
            const MsmImage *const outs[3] = {&ai->sum[0], &ai->sum[1], &ai->sum[2]};
            RecordWide(cb, q, nullptr, nullptr, outs, 3);
            Barrier(cb);
            Pass e;
            e.pipe = ai->nudge;
            e.read[2] = &ai->answer; e.read[3] = &ai->sum[0]; e.read[4] = &ai->sum[1]; e.read[5] = &ai->sum[2];
            e.write = &ai->fine;
            e.w = SmaiVk::kW; e.h = SmaiVk::kH;
            e.k[1] = 1.5f; e.k[2] = 3e-5f;
            e.n[0] = 3.0f / 255.0f; e.n[1] = 3.0f / 255.0f; e.n[2] = 24.0f / 255.0f;
            Record(cb, e);
        }
        // Words for SMFG's places, its marks by them, the tiles that have one or the network's hold.
        {
            Pass p;
            p.pipe = ai->words;
            p.read[2] = &ai->fine;
            p.write = &resolved;
            p.w = bw[0]; p.h = bh[0];
            p.k[1] = static_cast<float>(w); p.k[2] = static_cast<float>(h);
            Record(cb, p, false);
            Pass wipe;
            wipe.pipe = wipe_tiles; wipe.write = &tiles; wipe.w = across; wipe.h = down;
            Record(cb, wipe);
            tiles_wiped = false;
        }
        if (marks_hold == 0 || (!ask.marks && marks_hold != 1))
        {
            Pass wipe;
            wipe.pipe = clear; wipe.reach = &marks[marks_now]; wipe.w = full_w; wipe.h = full_h;
            Record(cb, wipe);
            marks_hold = 1;
            hud_pending = !hud_cells.empty();
        }
        if (ask.marks && hud_pending && HudSeed(cb)) marks_hold = 2;
        if (ask.marks)
        {
            // How the picture at large moves, from the network's words: at a read-out itself the network says "not at all" - rightly - and a place
            // that does not move teaches the marks nothing; what they are told by is the picture moving behind it.
            const uint32_t last = kLevels - 1;
            Pass l;
            l.pipe = at_large;
            l.read[0] = &resolved;
            l.write = &large[0];
            l.w = bw[last]; l.h = bh[last];
            l.k[0] = tune.large_near; l.k[1] = tune.large_far;
            l.m[0] = static_cast<float>(bw[0] / bw[last]);
            l.m[2] = static_cast<float>(bw[0] - 1); l.m[3] = static_cast<float>(bh[0] - 1);
            Record(cb, l);
            Pass p;
            p.pipe = mark_light;
            p.read[0] = &before; p.read[1] = &after; p.read[2] = &resolved; p.read[4] = &large[0];
            p.read[3] = &little[set_before]; p.read[5] = &little[set_after];
            p.reached[0] = &marks[marks_now];
            marks_now = 1 - marks_now;
            p.reach = &marks[marks_now];
            p.inv_a[0] = 1.0f / full_w; p.inv_a[1] = 1.0f / full_h;
            p.w = full_w; p.h = full_h;
            p.k[0] = tune.mark_pairs; p.k[1] = per_texel_x; p.k[2] = per_texel_y; p.k[3] = tune.mark_most;
            p.n[0] = tune.same; p.n[1] = tune.differs;
            p.m[0] = tune.mark_moves;
            p.write = &tiles;
            const MsmImage *bent = &bends[set_after];
            RecordWide(cb, p, &bends[set_before], nullptr, &bent, 1);
            Barrier(cb);
            marks_hold = 2;
        }
        {
            Pass p;
            p.pipe = ai->hold;
            p.read[4] = &ai->holds;
            p.write = &tiles;
            p.w = across; p.h = down;
            p.k[0] = 16.0f * SmaiVk::kW / full_w; p.k[1] = 16.0f * SmaiVk::kH / full_h; p.k[2] = -0.1f;
            p.m[0] = static_cast<float>(SmaiVk::kW); p.m[1] = static_cast<float>(SmaiVk::kH);
            Record(cb, p);
        }
    }

    // The pair's frames in between, moments[i] into into[i], five at a time: the tiles with something to hold (or drawn from where there is), and
    // those without.
    void AiFrames(VkCommandBuffer cb, const MsmImage &before, const MsmImage &after, const MsmImage *into, const float *moments, size_t count)
    {
        const uint32_t across = (full_w + 15) / 16, down = (full_h + 15) / 16, all = static_cast<uint32_t>(std::min<size_t>(count, 12));
        Pass p;
        p.read[2] = &resolved;
        p.k[0] = static_cast<float>(all); p.k[1] = static_cast<float>(full_w) / w; p.k[2] = static_cast<float>(full_h) / h; p.k[3] = tune.mark_holds;
        p.m[0] = static_cast<float>(bw[0]); p.m[1] = static_cast<float>(bh[0]);
        p.n[2] = static_cast<float>(across * down);
        float *const at[] = {&p.o[0], &p.o[1], &p.o[2], &p.o[3], &p.q[0], &p.q[1], &p.q[2], &p.q[3], &p.m[2], &p.m[3], &p.r[0], &p.r[1]};
        for (uint32_t i = 0; i < all; ++i) *at[i] = moments[i];
        const uint32_t none[8] = {0, 1, 1, 0, 0, 1, 1, 0};
        Wait(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        f.vkCmdUpdateBuffer(cb, tile_lists, 0, sizeof(none), none);
        Wait(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        Pass t = p;
        t.pipe = flag;
        t.read[3] = &tiles;
        t.w = across; t.h = down;
        RecordWide(cb, t, nullptr, nullptr, nullptr, 0);
        Wait(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
        p.read[0] = &before; p.read[1] = &after; p.read[2] = &ai->fine; p.read[3] = &ai->trust; p.read[4] = &ai->holds;
        p.reached[0] = &marks[marks_now];
        p.w = full_w; p.h = full_h;
        // (No two of these write the same place: nothing waits between them.)
        for (uint32_t first = 0, some = 0; first < all; first += some)
        {
            some = all - first > kAtOnce ? kAtOnce - 1 : all - first;
            const MsmImage *outs[kAtOnce] = {};
            for (uint32_t i = 0; i < some; ++i) { *at[i] = moments[first + i]; outs[i] = into + first + i; }
            p.k[0] = static_cast<float>(some);
            p.pipe = ai->plain[some - 1];
            RecordWide(cb, p, &bends[of_before], &bends[1 - of_before], outs, some, 0);
            p.pipe = ai->held[some - 1];
            RecordWide(cb, p, &bends[of_before], &bends[1 - of_before], outs, some, 1);
        }
        Barrier(cb);
    }
