// msm_ai12.h (1.1.5) - SMAI 1.2 in the engine: what its network answers made into frames in between. Read inside msm_ai.h's namespace.
//
// The network (ai learning\smai-1.2, smai12.onnx; smai12-lite.onnx for cards without matrix units) is run once a pair, as SMAI
// 1.1's is, and answers for the MIDDLE of the pair: at 160 x 96 how each place there moves to the frame before and to the one after,
// and beside it 120 numbers that make it four times finer each way. From there on everything is the engine's own, in passes of its
// own making - nothing of it goes through DirectML:
//   FieldMain (here)   the answer made 640 x 384: the motion, half of what the two frames' own motions differ by, how far each frame
//                      is to be trusted and how that changes along the pair, and how far the place is a read-out to be held (finish()
//                      of smai12.py)
//   MidMain, SumsMain, NudgeMain   the motion put right to a part of a pixel, asked of the frames at their own size: the network
//                      sees them at 640 x 384, and a tenth of a pixel there is four tenths at 1440p. One step of Lucas and Kanade's
//                      (ai learning\smai-1.2\bench\nudge2.py, 1080p: x2 +0.3 dB, x4 +0.2, x8 +0.1, and 3 % more of the fine detail)
//   WordsMain, then SMFG's own marks (MarkLightMain) - read-outs known from pair to pair; HoldMain adds the tiles where the network
//                      itself says hold; FlagMain lists the tiles with either
//   Draw..Main         every frame in between of the pair by one pass, the tiles without anything to hold apart from those with. At a
//                      moment t each place looks back along the motion to where it was in the middle of the pair and reads its answer
//                      there (between() of smai12.py); each frame is read by the cubic it was taught with in two reads for sixteen.
//
// It leans on msm_fg.h's light form (its root signatures, the marks, the frames at half their size and how they bend, the lists of
// tiles): where that is not there, SMAI 1.2 is not either, and SMFG makes the frames.

    static constexpr UINT kMidW = 3 * kTwelveW, kMidH = 3 * kTwelveH;       // the middle pictures: three texels for each of the answer's places

    // The network's two buffers into three pictures (msm_ai.h's own root signature: B0 t2, B1 t3; u4, u5, u6).
    // a: the picture w, h; the coarse places across, down.
    static const char kTwelveFieldHlsl[] = R"(
cbuffer K : register(b0) { float4 a; float4 b; float4 c; float4 d; float4 m0; float4 m1; float4 m2; };
Buffer<float> Move : register(t2);
Buffer<float> Fine : register(t3);
RWTexture2D<float4> TrustOut : register(u4);     // the trusts (before their sigmoid): the frame before's, the frame after's; how each changes along the pair
RWTexture2D<float4> FieldOut : register(u5);     // xy: the motion, from the frame before to the one after; zw: half of what the two frames' own differ by - shares of the picture
RWTexture2D<float2> HoldOut : register(u6);      // x: hold (before its sigmoid)
// (Eight by eight of them see the same four by four coarse places: read once for all of them - a fifth of the loads.)
groupshared float4 motions[16];
groupshared float2 changes[16];
[numthreads(8, 8, 1)]
void FieldMain(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint index : SV_GroupIndex)
{
    const int cw = (int)a.z, ch = (int)a.w, pl = cw * ch;
    const int2 corner = int2(group.xy) * 2 - 1;
    if (index < 16)
    {
        const int p = clamp(corner.y + (int)(index >> 2), 0, ch - 1) * cw + clamp(corner.x + (int)(index & 3), 0, cw - 1);
        // (Nothing goes further than the picture is wide: a number that is none becomes one here too.)
        motions[index] = clamp(float4(Move[p] + Fine[p], Move[pl + p] + Fine[pl + p], Move[2 * pl + p] + Fine[2 * pl + p], Move[3 * pl + p] + Fine[3 * pl + p]), -40.0, 40.0);
        changes[index] = float2(Fine[116 * pl + p], Fine[117 * pl + p]);
    }
    GroupMemoryBarrierWithGroupSync();
    const int x = (int)id.x >> 2, y = (int)id.y >> 2, q = (int)id.x & 3, r = (int)id.y & 3, at = y * cw + x, sub = 4 * r + q;
    // The motion: a mix of the 2 x 2 nearest coarse places, its shares the network's own (a softmax of four).
    float4 w;
    [unroll] for (int k = 0; k < 4; ++k) w[k] = Fine[(4 + 4 * sub + k) * pl + at];
    w = exp(w - max(max(w.x, w.y), max(w.z, w.w)));
    w /= dot(w, 1.0);
    const int near = (y - corner.y + (r >> 1) - 1) * 4 + x - corner.x + (q >> 1) - 1;
    const float4 m = w.x * motions[near] + w.y * motions[near + 1] + w.z * motions[near + 4] + w.w * motions[near + 5];
    const float2 share = 4.0 / a.xy * 4.0;       // (in cells of 16 pixels of the network's picture)
    FieldOut[id.xy] = float4((m.zw - m.xy) * share, (m.zw + m.xy) * share);
    // The trusts' changes: plainly made finer.
    const float2 s = (float2(id.xy) + 0.5) * 0.25 - 0.5, f = s - floor(s);
    const int2 i = int2(floor(s)) - corner;
    const int c = i.y * 4 + i.x;
    const float2 change = lerp(lerp(changes[c], changes[c + 1], f.x), lerp(changes[c + 4], changes[c + 5], f.x), f.y);
    TrustOut[id.xy] = float4(Fine[(68 + sub) * pl + at], Fine[(84 + sub) * pl + at], change);
    HoldOut[id.xy] = float2(Fine[(100 + sub) * pl + at], 0.0);
}
)";

    // What follows is in the words of msm_fg.h's shader (kMsmHlsl goes before it: its numbers, pictures and helpers).
    static const char kTwelveHlsl[] = R"hlsl(
// ---- SMAI 1.2 (msm_ai12.h)
// Everywhere here t2 is the field: xy how each place of the middle of the pair moves from the frame before to the one after, zw half
// of what the two frames' own motions differ by - both shares of the picture.

// The two frames' brightness (t0, t1), each read where the field says it is at the middle moment, at three texels for each place of it;
// and beside it each read at the place itself, as if nothing moved.
[numthreads(8, 8, 1)]
void MidMain(uint3 id : SV_DispatchThreadID)
{
    const float2 uv = (id.xy + 0.5f) * inv_out;
    const float4 f = t2.SampleLevel(lin, uv, 0);
    out0[id.xy] = float4(dot(Seen(t0.SampleLevel(lin, uv - 0.5f * (f.xy - f.zw), 0).rgb), kLuma),
                         dot(Seen(t1.SampleLevel(lin, uv + 0.5f * (f.xy + f.zw), 0).rgb), kLuma),
                         dot(Seen(t0.SampleLevel(lin, uv, 0).rgb), kLuma), dot(Seen(t1.SampleLevel(lin, uv, 0).rgb), kLuma));
}

// Of each place's nine texels of that (t3): what a step of least squares needs - how the picture slopes, how the two differ, and
// both together; a texel where they are far apart (something covered) has little say. k.x: how far. And how far apart the two are there
// as they are, moved and not moved; and how much shows there that both show alike, not moved (k.y: alike). outs[0], outs[1], outs[2].
[numthreads(8, 8, 1)]
void SumsMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(1.0f / inv_out + 0.5f))) return;
    const int2 last = int2(3.0f / inv_out + 0.5f) - 1, corner = int2(id.xy) * 3 - 1;
    float s[25], e[25], apart = 0.0f, still = 0.0f, lo = 1.0f, hi = 0.0f;
    [unroll] for (int i = 0; i < 25; ++i)
    {
        const float4 v = t3.Load(int3(clamp(corner + int2(i % 5, i / 5), int2(0, 0), last), 0));
        s[i] = 0.5f * (v.x + v.y); e[i] = v.y - v.x;
        // (Only by what stayed: a moving thing's edge just come into the corner shows much, and says nothing of standing still - the corners
        // of a plain triangle crossing a plain ground were cut off by it, tests\\smooth.)
        if (abs(v.w - v.z) < k.y) { lo = min(lo, v.z); hi = max(hi, v.z); }
        if (i / 5 > 0 && i / 5 < 4 && i % 5 > 0 && i % 5 < 4) { apart += abs(e[i]); still += abs(v.w - v.z); }
    }
    float4 sum = 0.0f; float2 more = 0.0f;
    [unroll] for (int y = 1; y < 4; ++y)
        [unroll] for (int x = 1; x < 4; ++x)
        {
            const int c = y * 5 + x;
            const float gx = 0.5f * (s[c + 1] - s[c - 1]), gy = 0.5f * (s[c + 5] - s[c - 5]), d = e[c], far = d / k.x, g = 1.0f / (1.0f + far * far);
            sum += g * float4(gx * gx, gy * gy, gx * gy, gx * d);
            more += g * float2(gy * d, 1.0f);
        }
    // (In half floats: squares of slopes are small numbers - carried 64 times as large.)
    outs[0][id.xy] = 64.0f * sum / 9.0f;
    outs[1][id.xy] = float4(64.0f * more.x, more.y, apart, still) / 9.0f;
    outs[2][id.xy] = max(hi - lo, 0.0f);
}

// The sums (t3, t4) of a place and the eight around it, mixed, and the step they ask for: the motion put right by it, a texel and a
// half at most (k.y); k.z: how much slope a place must show to be moved. t2: the field; written: the field anew.
// And a place where the two frames show the very same thing (within n.x; something to be told by, over n.z: a plain sky before and after a
// lamp post says nothing), while under the network's motion they do not (by n.y more): it stands still - the ground of a read-out beside
// its line, say, that the network took along with the picture behind it. t5: how much each place shows.
[numthreads(8, 8, 1)]
void NudgeMain(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(1.0f / inv_out + 0.5f))) return;
    const int2 last = int2(1.0f / inv_out + 0.5f) - 1;
    float4 v = 0.0f, u = 0.0f;
    float shows = 0.0f;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const int3 at = int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), last), 0);
            const float w = (x == 0 ? 2.0f : 1.0f) * (y == 0 ? 2.0f : 1.0f);
            v += w * t3.Load(at); u += w * t4.Load(at); shows = max(shows, t5.Load(at).x);
        }
    const float scale = 1.0f / (64.0f * max(u.y, 1e-4f));
    const float xx = v.x * scale + k.z, yy = v.y * scale + k.z, xy = v.z * scale, bx = v.w * scale, by = u.x * scale, det = xx * yy - xy * xy;
    float2 step_ = float2(-(yy * bx - xy * by), -(xx * by - xy * bx)) / det;
    const float len = length(step_);
    if (len > k.y) step_ *= k.y / len;
    const float4 f = t2.Load(int3(id.xy, 0));
    const float apart = u.z / 16.0f, still = u.w / 16.0f, moves = still < n.x && shows > n.z ? 1.0f - saturate((apart - 2.0f * still) / n.y - 1.0f) : 1.0f;
    out0[id.xy] = float4(f.xy + step_ * inv_out / 3.0f, f.zw) * moves;
}

// The field as words for SMFG's places (texels of the size SMFG looks for motion at: k.yz of them in the picture), each found and
// showing something: what its marks, the picture at large (LargeMain) and its lists of tiles go by.
[numthreads(8, 8, 1)]
void WordsMain(uint3 id : SV_DispatchThreadID) { out0[id.xy] = float4(t2.SampleLevel(lin, (id.xy + 0.5f) * inv_out, 0).xy * k.yz, 1.0f, 1.0f); }

// The tiles (sixteen by sixteen pixels) where the network says hold (t4) join those that have a mark. k.xy: the field's texels in a tile;
// k.z: hold from here on counts (before its sigmoid).
[numthreads(8, 8, 1)]
void HoldMain(uint3 id : SV_DispatchThreadID)
{
    const int2 last = int2(m.xy) - 1, from = int2(floor(id.xy * k.xy - 0.5f)), to = int2(ceil((id.xy + 1.0f) * k.xy + 0.5f));
    float most = -1e9f;
    [loop] for (int y = from.y; y < to.y; ++y)
        [loop] for (int x = from.x; x < to.x; ++x) most = max(most, t4.Load(int3(clamp(int2(x, y), int2(0, 0), last), 0)).x);
    if (most > k.z) out0[id.xy] = 1.0f;
}

// A frame read at a place by the cubic SMAI was taught with (Keys, -0.75), in two plain reads: along one axis that cubic is a plain read
// at a place moved a little and 1.5 f (1 - f) of how the picture bends there (CurveMain's: half its second difference). In linear HDR a
// gentler one (-0.5: no move, and once that): beside a lamp a hundred times as bright what bends there is not seen, its rings are.
float3 Keen(Texture2D<float4> t, Texture2D<float4> bends, float2 uv)
{
    const float2 size = 1.0f / inv_out, q = clamp(uv * size - 0.5f, 0.0f, size - 1.0f), i = floor(q), f = q - i, g = f * (1.0f - f);
    const float keen = r.y < 0.5f ? 0.5f : 0.0f;
    return t.SampleLevel(lin, (i + 0.5f + f + keen * g * (1.0f - 2.0f * f)) * inv_out, 0).rgb - (1.0f + keen) * dot(g, bends.SampleLevel(lin, (q + 0.5f) * inv_out, 0).xy);
}
// ... and in full (the picture's own colours bent each for itself): its sixteen pixels in nine plain reads - along one axis the two in the
// middle are one read between them. For a pair with one frame in between, where it is worth its cost.
float3 Whole(Texture2D<float4> t, float2 uv)
{
    const float2 size = 1.0f / inv_out, q = clamp(uv * size - 0.5f, 0.0f, size - 1.0f), i = floor(q), f = q - i;
    const float A = r.y < 0.5f ? -0.75f : -0.5f;
    const float2 g = 1.0f - f, w0 = A * f * g * g, w3 = A * g * f * f, w2 = ((A + 2.0f) * g - (A + 3.0f)) * g * g + 1.0f, w = 1.0f - w0 - w3;
    const float2 a = (i - 0.5f) * inv_out, b = (i + 0.5f + w2 / w) * inv_out, c = (i + 2.5f) * inv_out;
    return w0.y * (w0.x * t.SampleLevel(lin, a, 0).rgb + w.x * t.SampleLevel(lin, float2(b.x, a.y), 0).rgb + w3.x * t.SampleLevel(lin, float2(c.x, a.y), 0).rgb) +
           w.y * (w0.x * t.SampleLevel(lin, float2(a.x, b.y), 0).rgb + w.x * t.SampleLevel(lin, b, 0).rgb + w3.x * t.SampleLevel(lin, float2(c.x, b.y), 0).rgb) +
           w3.y * (w0.x * t.SampleLevel(lin, float2(a.x, c.y), 0).rgb + w.x * t.SampleLevel(lin, float2(b.x, c.y), 0).rgb + w3.x * t.SampleLevel(lin, c, 0).rgb);
}

// How far a place of the screen is held, by the network: what it says is laid over the game (t4), and how alike the two frames show it.
float HeldAs(float2 uv, float3 a, float3 b)
{
    const float h = 1.0f / (1.0f + exp(3.0f - 4.0f * t4.SampleLevel(lin, uv, 0).x)), d = Most(abs(Seen(a) - Seen(b))) / 0.08f;
    return h * exp(-d * d);
}
float HeldAt(float2 uv)
{
    if (t4.SampleLevel(lin, uv, 0).x < -0.4f) return 0.0f;          // (less than a hundredth)
    const int3 at = int3(int2(saturate(uv) / inv_out - 0.001f), 0);
    return HeldAs(uv, t0.Load(at).rgb, t1.Load(at).rgb);
}
// (Any of the four pixels a read there takes from: a read-out's soft edge, just beside the mark, was drawn into the picture as thin dashes.)
bool MarkAt(float2 uv)
{
    const int3 at = int3(int2(floor(uv / inv_out - 0.5f)), 0);
    return ((landed_a.Load(at) | landed_a.Load(at + int3(1, 0, 0)) | landed_a.Load(at + int3(0, 1, 0)) | landed_a.Load(at + int3(1, 1, 0))) & 128u) != 0u;
}

// A pixel of `count` frames in between. t3: the trusts; k.w: SMFG's mark_holds. held: the tile has something to hold, or draws from one that has.
void DrawTwelve(uint2 id, bool held, uint count, bool whole)
{
    const float2 uv = (id + 0.5f) * inv_out, size = 1.0f / inv_out;
    float3 s0 = 0.0f, s1 = 0.0f;
    float own = 0.0f;
    [branch] if (held)
    {
        s0 = t0.Load(int3(id, 0)).rgb; s1 = t1.Load(int3(id, 0)).rgb;
        const bool mark = (landed_a.Load(int3(id, 0)) & 128u) != 0u;
        own = mark && (k.w <= 0.0f || dot(abs(s0 - s1), kLuma) <= k.w || ShapeKept(int2(id))) ? 1.0f : HeldAs(uv, s0, s1);
    }
    const float2 way = t2.SampleLevel(lin, uv, 0).xy;
    [unroll] for (uint i = 0; i < count; ++i)
    {
        const float t = MomentOf(i);
        const float2 at = uv + (0.5f - t) * way;                // (where this piece of the picture was in the middle of the pair)
        const float4 f = t2.SampleLevel(lin, at, 0), trust = t3.SampleLevel(lin, at, 0);
        const float2 from_a = -t * (f.xy - f.zw), from_b = (1.0f - t) * (f.xy + f.zw), uv_a = uv + from_a, uv_b = uv + from_b;
        float2 w = float2(1.0f - t, t) / (1.0f + exp(-(trust.xy + trust.zw * (2.0f * t - 1.0f))));
        bool both = false;
        [branch] if (held)
        {
            // (What is laid over the game is not carried along with it.)
            const float2 pa = from_a * size, pb = from_b * size;
            const bool ma = dot(pa, pa) > 0.5f && MarkAt(uv_a), mb = dot(pb, pb) > 0.5f && MarkAt(uv_b);
            both = ma && mb;
            w *= float2(ma ? 0.0f : 1.0f - 0.98f * HeldAt(uv_a), mb ? 0.0f : 1.0f - 0.98f * HeldAt(uv_b));
        }
        w += 1e-5f;
        const float3 a = whole ? Whole(t0, uv_a) : Keen(t0, bends_a, uv_a), b = whole ? Whole(t1, uv_b) : Keen(t1, bends_b, uv_b);
        float3 c = max((w.x * a + w.y * b) / (w.x + w.y), 0.0f);
        if (r.y < 0.5f) c = min(c, 1.0f);
        if (held)
        {
            float stays = both ? 1.0f : own;
            // Something passing in front of what is held (a cursor over a menu, an arrow over a panel, a thing crossing a black bar): both frames
            // show it alike, and at the place where the one has it the other shows the very ground there is here. What is held is behind it then.
            // (Behind a read-out the world passes too, alike in both - but where that was no read-out's colour is left. And only what is clearly
            // another colour than the ground here is such a thing: a read-out moved by a part of a pixel is not.)
            [branch] if (!both && own > 0.01f)
            {
                const float3 left = t1.SampleLevel(lin, uv_a, 0).rgb, comes = t0.SampleLevel(lin, uv_b, 0).rgb;
                const float one = Most(abs(Seen(a) - Seen(b))) / 0.08f, ground = max(Most(abs(Seen(left) - Seen(s1))), Most(abs(Seen(comes) - Seen(s0)))) / 0.08f,
                            thing = min(Most(abs(Seen(a) - Seen(s0))), Most(abs(Seen(b) - Seen(s1)))) / 0.08f;
                stays *= 1.0f - exp(-(one * one + ground * ground)) * saturate(thing - 1.0f);
            }
            c = lerp(c, lerp(s0, s1, t), stays);
        }
        outs[i][id] = float4(c, 1.0f);
    }
}
[numthreads(16, 16, 1)] void Plain1Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(group.x) + id.xy, false, 1, true); }
[numthreads(16, 16, 1)] void Plain2Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(group.x) + id.xy, false, 2, false); }
[numthreads(16, 16, 1)] void Plain3Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(group.x) + id.xy, false, 3, false); }
[numthreads(16, 16, 1)] void Plain4Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(group.x) + id.xy, false, 4, false); }
[numthreads(16, 16, 1)] void Plain5Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(group.x) + id.xy, false, 5, false); }
[numthreads(16, 16, 1)] void Held1Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(uint(n.z) + group.x) + id.xy, true, 1, true); }
[numthreads(16, 16, 1)] void Held2Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(uint(n.z) + group.x) + id.xy, true, 2, false); }
[numthreads(16, 16, 1)] void Held3Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(uint(n.z) + group.x) + id.xy, true, 3, false); }
[numthreads(16, 16, 1)] void Held4Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(uint(n.z) + group.x) + id.xy, true, 4, false); }
[numthreads(16, 16, 1)] void Held5Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) { DrawTwelve(TileAt(uint(n.z) + group.x) + id.xy, true, 5, false); }
)hlsl";

    // The passes in the words of msm_fg.h's shader: what each is compiled for, and whether it asks for the wide root signature.
    struct TwelveEntry { const char *entry, *target; };
    static const TwelveEntry kTwelveEntries[] = {
        {"MidMain", "cs_5_0"}, {"NudgeMain", "cs_5_0"}, {"WordsMain", "cs_5_0"}, {"HoldMain", "cs_5_0"}, {"SumsMain", "cs_5_1"},
        {"Plain1Main", "cs_5_1"}, {"Plain2Main", "cs_5_1"}, {"Plain3Main", "cs_5_1"}, {"Plain4Main", "cs_5_1"}, {"Plain5Main", "cs_5_1"},
        {"Held1Main", "cs_5_1"}, {"Held2Main", "cs_5_1"}, {"Held3Main", "cs_5_1"}, {"Held4Main", "cs_5_1"}, {"Held5Main", "cs_5_1"} };
    static const std::string &TwelveSource() { static const std::string whole = std::string(kMsmHlsl) + kTwelveHlsl; return whole; }

    static struct Twelve
    {
        winrt::com_ptr<ID3D12PipelineState> field, mid, nudge, words, hold, sums, plain[5], held[5];
        winrt::com_ptr<ID3D12Resource> answer, trust, holds;            // the network's answer at 640 x 384: the field, the trusts, hold
        winrt::com_ptr<ID3D12Resource> middle, sum[3], fine;            // the middle pictures, the sums, the field put right
        int set = 0;                // which of SMFG's two sets of a frame's pictures holds the last pair's frame after
        bool made = false;
        // (For tests: SM_AI12=nudge:0,hold:0,marks:0 - without the step to a part of a pixel, the network's hold, SMFG's marks.)
        bool nudges = true, keeps = true, marks = true;
    } g12;

    static bool TwelveMake()
    {
        if (g12.made) return true;
        MsmState &s = g_msm;
        if (!s.root || !s.wide || !s.light_made) return Fail("SMAI 1.2 draws with SMFG's light form, and that is not there");
        char ask[64] = {};
        if (GetEnvironmentVariableA("SM_AI12", ask, sizeof(ask)) > 0)
        {
            g12.nudges = !strstr(ask, "nudge:0"); g12.keeps = !strstr(ask, "hold:0"); g12.marks = !strstr(ask, "marks:0");
            Trace("[ai] SMAI 1.2 (SM_AI12): the step to a part of a pixel %s, its own hold %s, SMFG's marks %s", g12.nudges ? "on" : "off", g12.keeps ? "on" : "off", g12.marks ? "on" : "off");
        }
        auto pass = [&](const char *source, size_t size, const char *name, const char *entry, const char *target, ID3D12RootSignature *root, winrt::com_ptr<ID3D12PipelineState> &into) {
            winrt::com_ptr<ID3DBlob> code, errors;
            if (FAILED(CachedCompile(source, size, name, nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(), errors.put())))
                return Fail(errors ? static_cast<const char *>(errors->GetBufferPointer()) : "a pass of SMAI 1.2's did not compile");
            D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
            pso.pRootSignature = root;
            pso.CS = {code->GetBufferPointer(), code->GetBufferSize()};
            return SUCCEEDED(lfCore.device->CreateComputePipelineState(&pso, IID_PPV_ARGS(into.put()))) || Fail("a pipeline of SMAI 1.2's");
        };
        if (!pass(kTwelveFieldHlsl, sizeof(kTwelveFieldHlsl) - 1, "smai12-field.hlsl", "FieldMain", "cs_5_0", g.root.get(), g12.field)) return false;
        winrt::com_ptr<ID3D12PipelineState> *const states[] = { &g12.mid, &g12.nudge, &g12.words, &g12.hold, &g12.sums, &g12.plain[0], &g12.plain[1], &g12.plain[2], &g12.plain[3],
                                                                &g12.plain[4], &g12.held[0], &g12.held[1], &g12.held[2], &g12.held[3], &g12.held[4] };
        static_assert(std::size(states) == std::size(kTwelveEntries), "a pass for each entry");
        const std::string &source = TwelveSource();
        for (size_t i = 0; i < std::size(states); ++i)
            if (!pass(source.data(), source.size(), "msm-ai12.hlsl", kTwelveEntries[i].entry, kTwelveEntries[i].target, i < 4 ? s.root.get() : s.wide.get(), *states[i])) return false;
        auto picture = [&](UINT w, UINT h, DXGI_FORMAT format, winrt::com_ptr<ID3D12Resource> &into) {
            D3D12_HEAP_PROPERTIES heap = {};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC d = {};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Width = w; d.Height = h; d.DepthOrArraySize = d.MipLevels = 1; d.Format = format; d.SampleDesc.Count = 1;
            d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            return SUCCEEDED(lfCore.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(into.put())));
        };
        if (!picture(kTwelveW, kTwelveH, DXGI_FORMAT_R16G16B16A16_FLOAT, g12.answer) || !picture(kTwelveW, kTwelveH, DXGI_FORMAT_R16G16B16A16_FLOAT, g12.trust) ||
            !picture(kTwelveW, kTwelveH, DXGI_FORMAT_R16G16_FLOAT, g12.holds) || !picture(kTwelveW, kTwelveH, DXGI_FORMAT_R16G16B16A16_FLOAT, g12.fine) ||
            !picture(kTwelveW, kTwelveH, DXGI_FORMAT_R16G16B16A16_FLOAT, g12.sum[0]) || !picture(kTwelveW, kTwelveH, DXGI_FORMAT_R16G16B16A16_FLOAT, g12.sum[1]) ||
            !picture(kTwelveW, kTwelveH, DXGI_FORMAT_R8_UNORM, g12.sum[2]) ||
            !picture(kMidW, kMidH, DXGI_FORMAT_R8G8B8A8_UNORM, g12.middle))
            return Fail("a picture on the card");
        g12.made = true;
        return true;
    }

    // The network's answer, just run on the queue, into the three pictures.
    static void TwelveField(ID3D12GraphicsCommandList *list, const Buffer &move, const Buffer &fine)
    {
        Readable(list, { &move, &fine }, true);
        ID3D12Resource *const written[] = { g12.answer.get(), g12.trust.get(), g12.holds.get() };
        D3D12_RESOURCE_BARRIER turn[3];
        for (int i = 0; i < 3; ++i) turn[i] = Barrier(written[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(3, turn);
        Pass f;
        f.read[0] = &move; f.read[1] = &fine;
        f.field_out = g12.answer.get(); f.into = g12.trust.get(); f.trust_out = g12.holds.get();
        const float k[4] = { float(kTwelveW), float(kTwelveH), float(kCoarseW), float(kCoarseH) };
        memcpy(f.k, k, sizeof(k));
        f.w = kTwelveW; f.h = kTwelveH;
        Record(list, g12.field.get(), f);
        for (auto &t : turn) std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
        list->ResourceBarrier(3, turn);
        Readable(list, { &move, &fine }, false);
    }

    // The pair's frames in between, from the answer: into[k] at moments[k], k under count. before, after: the two real frames, readable
    // by a compute shader; known: the frame before is the last pair's frame after, and its pictures are there. marks: read-outs are kept
    // still ("Keep still pixels"). False: SMFG's light form is not there for pictures of this size - nothing was made.
    static bool TwelveFrames(ID3D12GraphicsCommandList *list, ID3D12Resource *before, ID3D12Resource *after, bool known, bool marks,
                             ID3D12Resource *const *into, D3D12_RESOURCE_STATES into_rest, const float *moments, UINT count)
    {
        MsmState &s = g_msm;
        const UINT across = (s.full_w + 15) / 16, down = (s.full_h + 15) / 16;
        if (!MsmLight() || !s.little[0] || !s.bends[0] || across * down > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION || count == 0) return false;
        constexpr D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                        counts = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        marks = marks && g12.marks && s.marks[0] && s.marks[1];
        // (SMAI runs no MsmPair: the pair's own descriptor tables are taken here.)
        s.pair = (s.pair + 1) % MsmState::kPairs;
        s.pass = 0;
        MsmBegin(list);
        const float per_texel_x = static_cast<float>(s.full_w) / s.w, per_texel_y = static_cast<float>(s.full_h) / s.h;
        // Each frame at half its size (the marks look along the way in it) and how it bends: the frame before's are the last pair's; the
        // frame after's bends come of the marks' pass on the way.
        const int set_before = known ? g12.set : 0, set_after = 1 - set_before;
        {
            MsmPass some[4];
            UINT n = 0;
            auto add = [&](ID3D12PipelineState *state, ID3D12Resource *frame, ID3D12Resource *to, UINT w, UINT h) {
                MsmPass &p = some[n++];
                p.state = state; p.read[0] = frame; p.write = to; p.w = w; p.h = h;
            };
            const UINT half_w = (s.full_w + 1) / 2, half_h = (s.full_h + 1) / 2;
            if (!known) { if (marks) add(s.shrink.get(), before, s.little[set_before].get(), half_w, half_h); add(s.curve.get(), before, s.bends[set_before].get(), s.full_w, s.full_h); }
            if (marks) add(s.shrink.get(), after, s.little[set_after].get(), half_w, half_h);
            else add(s.curve.get(), after, s.bends[set_after].get(), s.full_w, s.full_h);
            if (n) MsmRecordMany(list, some, n);
        }
        g12.set = set_after;
        // The motion put right to a part of a pixel.
        ID3D12Resource *field = g12.answer.get();
        if (g12.nudges)
        {
            MsmPass p;
            p.state = g12.mid.get();
            p.read[0] = before; p.read[1] = after; p.read[2] = g12.answer.get();
            p.write = g12.middle.get();
            p.w = kMidW; p.h = kMidH;
            MsmRecord(list, p);
            MsmPass q;
            q.state = g12.sums.get();
            q.wide = true; q.own = false;
            q.read[3] = g12.middle.get();
            ID3D12Resource *const sums[3] = { g12.sum[0].get(), g12.sum[1].get(), g12.sum[2].get() };
            q.outs = sums; q.outs_n = 3;
            q.w = kTwelveW; q.h = kTwelveH;
            q.k[0] = 0.1f; q.k[1] = 6.0f / 255.0f;
            D3D12_RESOURCE_BARRIER turn[3] = { Barrier(sums[0], read, write), Barrier(sums[1], read, write), Barrier(sums[2], read, write) };
            list->ResourceBarrier(3, turn);
            MsmRecord(list, q);
            for (auto &t : turn) std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
            list->ResourceBarrier(3, turn);
            MsmPass e;
            e.state = g12.nudge.get();
            e.read[2] = g12.answer.get(); e.read[3] = sums[0]; e.read[4] = sums[1];
            e.write = g12.fine.get();
            e.w = kTwelveW; e.h = kTwelveH;
            e.k[1] = 1.5f; e.k[2] = 3e-5f;
            e.read[5] = sums[2];
            e.n[0] = 3.0f / 255.0f; e.n[1] = 3.0f / 255.0f; e.n[2] = 24.0f / 255.0f;
            MsmRecord(list, e);
            field = g12.fine.get();
        }
        if (g_msm_mark) g_msm_mark(list, "ai nudge");
        // Words for SMFG's places, its marks by them, the tiles that have one or the network's hold.
        {
            MsmPass w;
            w.state = g12.words.get();
            w.read[2] = field;
            w.write = s.resolved.get();
            w.w = s.bw[0]; w.h = s.bh[0];
            w.k[1] = static_cast<float>(s.w); w.k[2] = static_cast<float>(s.h);
            MsmPass wipe;
            wipe.state = s.wipe.get();
            wipe.write = s.tiles.get();
            wipe.w = across; wipe.h = down;
            MsmPass both[2] = { w, wipe };
            MsmRecordMany(list, both, 2);
            s.tiles_wiped = false;
        }
        if (s.marks_hold == 0 || (!marks && s.marks_hold != 1))
        {
            MsmPass wipe;
            wipe.state = s.clear.get();
            wipe.reach = s.marks[s.marks_now].get();
            wipe.w = s.full_w; wipe.h = s.full_h;
            MsmRecord(list, wipe);
            s.marks_hold = 1;
            s.hud_pending = !s.hud_cells.empty();
        }
        if (marks && s.hud_pending && MsmHudSeed(list)) s.marks_hold = 2;
        if (marks)
        {
            // How the picture at large moves, from the network's words: at a read-out itself the network says "not at all" - rightly - and a
            // place that does not move teaches the marks nothing; what they are told by is the picture moving behind it.
            const UINT last = MsmState::kLevels - 1;
            MsmPass l;
            l.state = s.at_large.get();
            l.read[0] = s.resolved.get();
            l.write = s.large[0].get();
            l.w = s.bw[last]; l.h = s.bh[last];
            l.k[0] = s.tune.large_near; l.k[1] = s.tune.large_far;
            l.m[0] = static_cast<float>(s.bw[0] / s.bw[last]);
            l.m[2] = static_cast<float>(s.bw[0] - 1); l.m[3] = static_cast<float>(s.bh[0] - 1);
            MsmRecord(list, l);
            // (As MsmPairFinish has it for the light form.)
            MsmPass p;
            p.state = s.mark_light.get();
            p.wide = true; p.own = false;
            p.read[0] = before; p.read[1] = after; p.read[2] = s.resolved.get(); p.read[4] = s.large[0].get();
            p.read[3] = s.little[set_before].get(); p.read[5] = s.little[set_after].get();
            p.reached[0] = s.marks[s.marks_now].get();
            s.marks_now = 1 - s.marks_now;
            p.reach = s.marks[s.marks_now].get();
            p.inv_a[0] = 1.0f / s.full_w; p.inv_a[1] = 1.0f / s.full_h;
            p.w = s.full_w; p.h = s.full_h;
            p.k[0] = s.tune.mark_pairs; p.k[1] = per_texel_x; p.k[2] = per_texel_y; p.k[3] = s.tune.mark_most;
            p.n[0] = s.tune.same; p.n[1] = s.tune.differs;
            p.m[0] = s.tune.mark_moves;
            p.bends[0] = s.bends[set_before].get();
            p.write = s.tiles.get();
            ID3D12Resource *const bent = s.bends[set_after].get();
            p.outs = &bent; p.outs_n = 1;
            D3D12_RESOURCE_BARRIER turn[3] = { Barrier(p.reach, read, write), Barrier(p.write, read, write), Barrier(bent, read, write) };
            list->ResourceBarrier(3, turn);
            MsmRecord(list, p);
            for (auto &t : turn) std::swap(t.Transition.StateBefore, t.Transition.StateAfter);
            list->ResourceBarrier(3, turn);
            s.marks_hold = 2;
        }
        if (g12.keeps)
        {
            MsmPass h;
            h.state = g12.hold.get();
            h.read[4] = g12.holds.get();
            h.write = s.tiles.get();
            h.w = across; h.h = down;
            h.k[0] = 16.0f * kTwelveW / s.full_w; h.k[1] = 16.0f * kTwelveH / s.full_h; h.k[2] = -0.1f;
            h.m[0] = static_cast<float>(kTwelveW); h.m[1] = static_cast<float>(kTwelveH);
            MsmRecord(list, h);
        }
        if (g_msm_mark) g_msm_mark(list, "ai marks");
        // The two lists of tiles - with something to hold (or drawn from where there is), and without - and the frames, as many at a time as are
        // written out (as MsmFramesLight).
        MsmPass p;
        p.wide = true; p.own = false;
        p.read[2] = s.resolved.get();
        p.k[0] = static_cast<float>(count); p.k[1] = per_texel_x; p.k[2] = per_texel_y; p.k[3] = s.tune.mark_holds;
        p.m[0] = static_cast<float>(s.bw[0]); p.m[1] = static_cast<float>(s.bh[0]);
        p.n[2] = static_cast<float>(across * down);
        float *const at[] = { &p.o[0], &p.o[1], &p.o[2], &p.o[3], &p.q[0], &p.q[1], &p.q[2], &p.q[3], &p.m[2], &p.m[3], &p.r[0], &p.r[1] };
        static_assert(std::size(at) >= kMost, "a moment for each frame");
        for (UINT i = 0; i < count; ++i) *at[i] = moments[i];
        D3D12_RESOURCE_BARRIER turn[1 + kMost];
        turn[0] = Barrier(s.tile_lists.get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        list->ResourceBarrier(1, turn);
        list->CopyBufferRegion(s.tile_lists.get(), 0, s.tile_none.get(), 0, 32);
        turn[0] = Barrier(s.tile_lists.get(), D3D12_RESOURCE_STATE_COPY_DEST, write);
        list->ResourceBarrier(1, turn);
        {
            MsmPass f = p;
            f.state = s.flag.get();
            f.read[3] = s.tiles.get();
            f.lists = true;
            f.w = across; f.h = down;
            MsmRecord(list, f);
        }
        turn[0] = Barrier(s.tile_lists.get(), write, counts);
        for (UINT i = 0; i < count; ++i) turn[1 + i] = Barrier(into[i], into_rest, write);
        list->ResourceBarrier(1 + count, turn);
        if (g_msm_mark) g_msm_mark(list, "ai tiles");
        p.read[0] = before; p.read[1] = after; p.read[2] = field; p.read[3] = g12.trust.get(); p.read[4] = g12.keeps ? g12.holds.get() : nullptr;
        p.reached[0] = s.marks[s.marks_now].get();
        p.bends[0] = s.bends[set_before].get(); p.bends[1] = s.bends[set_after].get();
        p.w = s.full_w; p.h = s.full_h;
        for (UINT first = 0, some = 0; first < count; first += some)
        {
            // (The frames of a pair do not wait for one another: no two of these write the same place.)
            some = count - first > 5 ? 4 : count - first;
            for (UINT i = 0; i < some; ++i) *at[i] = moments[first + i];
            p.k[0] = static_cast<float>(some);
            p.outs = into + first; p.outs_n = some;
            p.state = g12.plain[some - 1].get(); p.counted = 0;
            MsmRecord(list, p);
            p.state = g12.held[some - 1].get(); p.counted = 1;
            MsmRecord(list, p);
        }
        turn[0] = Barrier(s.tile_lists.get(), counts, D3D12_RESOURCE_STATE_COMMON);
        for (UINT i = 0; i < count; ++i) turn[1 + i] = Barrier(into[i], write, into_rest);
        list->ResourceBarrier(1 + count, turn);
        static bool told = false;
        if (!told) { told = true; Trace("[ai] %s: its first frames in between drawn (%u of the pair; read-outs held by the network%s)", g.net_name, count, marks ? " and SMFG's marks" : ""); }
        return true;
    }
