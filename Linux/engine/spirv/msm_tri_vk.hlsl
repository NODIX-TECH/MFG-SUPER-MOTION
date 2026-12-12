
struct MsmNumbers { float2 inv_a_; float2 inv_out_; float4 k_; float4 m_; float4 n_; float4 o_; float4 q_; float4 r_; };
[[vk::push_constant]] MsmNumbers msm_pc;
static float2 inv_a;
static float2 inv_out;
static float4 k;
static float4 m;
static float4 n;
static float4 o;
static float4 q;
static float4 r;
void MsmNumbersIn() { inv_a = msm_pc.inv_a_; inv_out = msm_pc.inv_out_; k = msm_pc.k_; m = msm_pc.m_; n = msm_pc.n_; o = msm_pc.o_; q = msm_pc.q_; r = msm_pc.r_; }

Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
Texture2D<float4> t4 : register(t4);
Texture2D<float4> t5 : register(t5);
Texture2D<uint> landed_a : register(t6);
Texture2D<uint> landed_b : register(t7);
RWTexture2D<float4> out0 : register(u0);
[[vk::image_format("r32ui")]] RWTexture2D<uint> out1 : register(u1);
SamplerState lin : register(s0);

// ---- 1. motion
// t0: the brightness of the frame the corners are of, t1: of the other frame (one size of it; inv_a: its texel).
// t2: the corners' motion so far (xy, pixels of the picture). n.xy: a pixel of the picture as a share of it;
// n.z: pixels between corners. m.zw: the last corner. o.x 1: there is nothing so far (the first pair).

static const float2 kStep[8] = { float2(1, 0), float2(-1, 0), float2(0, 1), float2(0, -1), float2(2, 0), float2(-2, 0), float2(0, 2), float2(0, -2) };

float2 Had(int2 p)
{
    return o.x > 0.5f ? float2(0.0f, 0.0f) : t2.Load(int3(clamp(p, int2(0, 0), int2(m.zw)), 0)).xy;
}

// (q.x 1: t0 and t1 are the frames themselves, not their brightness - TriFineMain's last rounds, to a pixel.)
float Seen(Texture2D<float4> t, float2 uv)
{
    const float4 c = t.SampleLevel(lin, uv, 0);
    return q.x > 0.5f ? dot(c.rgb, float3(0.299f, 0.587f, 0.114f)) : c.r;
}

void Own(float2 uv, out float own[16])
{
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            own[y * 4 + x] = Seen(t0, uv + (float2(x, y) - 1.5f) * 2.0f * inv_a);
}

float Apart(float2 uv, float own[16], float2 v)
{
    const float2 there = uv + v * n.xy;
    float sum = 0.0f;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            sum += abs(own[y * 4 + x] - Seen(t1, there + (float2(x, y) - 1.5f) * 2.0f * inv_a));
    return sum * 0.0625f;
}

// k.x: whose turn (0, 1: the chessboard's two colours); k.y: which round; k.z: 1 the neighbours before, -1 the ones
// after; k.w: a step, pixels. m.xy: where the picture as a whole went (pixels; 0 0: not known).
[numthreads(8, 8, 1)]
void TriSearchMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int2 p = int2(id.xy);
    float2 best = Had(p);
    if (((id.x + id.y) & 1u) != uint(k.x)) { out0[id.xy] = float4(best, 0.0f, 0.0f); return; }
    const float2 uv = min(float2(p) * n.z * n.xy, 1.0f);
    float own[16];
    Own(uv, own);
    float cost = Apart(uv, own, best);
    const int d = k.z > 0.0f ? 1 : -1;
    const float2 across = Had(p - int2(d, 0)), down = Had(p - int2(0, d));
    const float ca = Apart(uv, own, across), cd = Apart(uv, own, down);
    const float2 tried = (ca <= cd ? across : down) + kStep[(id.x + 3u * id.y + uint(k.y) * 5u + uint(k.x)) & 7u] * k.w;
    // (A neighbour's answer costs nothing more; a step tried, and the picture at large's, a little: what is plain
    // matches as well a step off, and would wander.)
    if (ca < cost) { cost = ca; best = across; }
    if (cd < cost) { cost = cd; best = down; }
    float c = Apart(uv, own, tried) + 0.001f;
    if (c < cost) { cost = c; best = tried; }
    c = Apart(uv, own, float2(0.0f, 0.0f));
    if (c < cost) { cost = c; best = float2(0.0f, 0.0f); }
    if (any(m.xy != 0.0f))
    {
        c = Apart(uv, own, m.xy) + 0.0005f;
        if (c < cost) { cost = c; best = m.xy; }
    }
    out0[id.xy] = float4(best, cost, 0.0f);
}

// A texel to either side, then parts of a texel. o.zw: a texel of this size, pixels of the picture.
[numthreads(8, 8, 1)]
void TriFineMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int2 p = int2(id.xy);
    float2 v = Had(p);
    const float2 uv = min(float2(p) * n.z * n.xy, 1.0f);
    float own[16];
    Own(uv, own);
    const float c0 = Apart(uv, own, v);
    const float xm = Apart(uv, own, v - float2(o.z, 0.0f)), xp = Apart(uv, own, v + float2(o.z, 0.0f));
    const float ym = Apart(uv, own, v - float2(0.0f, o.w)), yp = Apart(uv, own, v + float2(0.0f, o.w));
    const float least = min(min(xm, xp), min(ym, yp));
    if (least + 0.0005f < c0)
    {
        // (A whole texel better: gone there; the next round looks between texels.)
        v += least == xm ? float2(-o.z, 0.0f) : least == xp ? float2(o.z, 0.0f) : least == ym ? float2(0.0f, -o.w) : float2(0.0f, o.w);
    }
    else
    {
        const float bx = xm - 2.0f * c0 + xp, by = ym - 2.0f * c0 + yp;
        if (bx > 1e-4f) v.x += clamp(0.5f * (xm - xp) / bx, -0.5f, 0.5f) * o.z;
        if (by > 1e-4f) v.y += clamp(0.5f * (ym - yp) / by, -0.5f, 0.5f) * o.w;
    }
    out0[id.xy] = float4(v, c0, 0.0f);
}

// Relax (round 100, as SMFG's RelaxMain): a corner takes what the corners around it say where that explains what it
// shows as well as its own answer does. What is plain - a wall, a road, the sky - matches as well a pixel off as where
// it is: its corners' answers are each a little wrong their own way, and a fine thing on it (the dots of the bare
// wall, tests\jelly: 0.2 of a pixel from their place, SMFG's 0.03) is drawn between them, off and soft. A thing of its
// own - a pole against the sky - is not explained by the sky's motion, and keeps its own. "What the corners around
// say": the mean of those of the eight that go the way most of them go (within k.y pixels of the one nearest to all).
// On the frames themselves (q.x 1). k.x: as well - this much worse still counts; k.z: and this share of its own worse
// (round 101: where the picture is busy - leaves, grass - no answer explains it to within k.x, a corner's own is one
// of several as good, and each corner kept its own: a tree's corners went each a little their own way).
[numthreads(8, 8, 1)]
void TriRelaxMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int2 p = int2(id.xy);
    const float2 v = Had(p);
    float2 around[8];
    int i = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            if (x != 0 || y != 0) around[i++] = Had(p + int2(x, y));
    float least = 1e30f;
    float2 most = v;
    for (i = 0; i < 8; ++i)
    {
        float sum = 0.0f;
        for (int j = 0; j < 8; ++j) sum += length(around[i] - around[j]);
        if (sum < least) { least = sum; most = around[i]; }
    }
    float2 mean = 0.0f;
    float count = 0.0f;
    for (i = 0; i < 8; ++i)
        if (length(around[i] - most) <= k.y) { mean += around[i]; count += 1.0f; }
    mean /= max(count, 1.0f);
    const float2 uv = min(float2(p) * n.z * n.xy, 1.0f);
    float own[16];
    Own(uv, own);
    const float mine = Apart(uv, own, v), theirs = Apart(uv, own, mean);
    out0[id.xy] = float4(theirs <= mine * (1.0f + k.z) + k.x ? mean : v, min(mine, theirs), 0.0f);
}

// To a part of a pixel, on the frames themselves (q.x 1): the step that brings the other frame's picture around the
// corner onto this frame's, from how the brightness slopes there (Lucas and Kanade's). inv_a: between its samples
// (five by five). A place that shows nothing - no slope to go by - stays as it is. Round 100: the search and
// TriFineMain left the dots of the bare wall (tests\jelly) 0.36 of a pixel from their place, SMFG 0.03 - and a
// texture a third of a pixel off is the same texture, softer and ghosted: most of what was worse than SMFG's.
[numthreads(8, 8, 1)]
void TriExactMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int2 p = int2(id.xy);
    float2 v = Had(p);
    const float2 uv = min(float2(p) * n.z * n.xy, 1.0f);
    const float2 px = float2(o.z * n.x, 0.0f), py = float2(0.0f, o.w * n.y);      // (o.zw: a texel of what is read, pixels of the picture)
    float xx = 0.0f, xy = 0.0f, yy = 0.0f, xt = 0.0f, yt = 0.0f;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
        {
            const float2 here = uv + float2(x, y) * inv_a, there = here + v * n.xy;
            // (The slope: the two frames' together - either one's alone leans the step its way.)
            const float gx = 0.25f * (Seen(t1, there + px) - Seen(t1, there - px) + Seen(t0, here + px) - Seen(t0, here - px));
            const float gy = 0.25f * (Seen(t1, there + py) - Seen(t1, there - py) + Seen(t0, here + py) - Seen(t0, here - py));
            const float dt = Seen(t1, there) - Seen(t0, here);
            xx += gx * gx; xy += gx * gy; yy += gy * gy; xt += gx * dt; yt += gy * dt;
        }
    // (k.x: what counts as a slope at all - under it the step fades to nothing.)
    xx += k.x; yy += k.x;
    const float det = xx * yy - xy * xy;
    if (det > 1e-12f) v -= clamp(float2(yy * xt - xy * yt, xx * yt - xy * xt) / det, -1.0f, 1.0f) * o.zw;
    // (z: how far apart the two frames still were at this corner's answer - TriRelaxMain's, passed on for TriMeshMain.)
    out0[id.xy] = float4(v, o.x > 0.5f ? 0.0f : t2.Load(int3(p, 0)).z, 0.0f);
}


// ---- 2. the mesh
// t0: the corners' motion; t1: the frame's brightness (inv_a unused: read by place). k.x: corners of a square moving
// further apart than this (pixels) cut it; k.y: so does this much difference of brightness in it; k.z: what a
// pixel of motion counts beside brightness in choosing the diagonal. Writes xy: the motion of the mesh at this corner
// (inside a square left whole: as its triangles have it), z: the diagonal of the 8-pixel square this corner is the
// top left of (1: top left to bottom right), w: the size of the square it lies in (4, 2, 1 corners; to show).

float2 Mv(int2 g) { return t0.Load(int3(clamp(g, int2(0, 0), int2(m.zw)), 0)).xy; }
float Lu(float2 g) { return t1.SampleLevel(lin, min(g * n.z * n.xy, 1.0f), 0).r; }

bool Whole(int2 c, int size)
{
    if (any(c < 0) || any(c + size > int2(m.zw))) return false;
    const float2 tl = Mv(c), tr = Mv(c + int2(size, 0)), bl = Mv(c + int2(0, size)), br = Mv(c + size);
    const float far_apart = max(max(max(length(tl - tr), length(tl - bl)), max(length(tl - br), length(tr - bl))), max(length(tr - br), length(bl - br)));
    if (far_apart > k.x) return false;
    float lo = 1e9f, hi = -1e9f;
    for (int y = 0; y <= 2; ++y)
        for (int x = 0; x <= 2; ++x)
        {
            const float l = Lu(float2(c) + float2(x, y) * 0.5f * size);
            lo = min(lo, l); hi = max(hi, l);
        }
    return hi - lo <= k.y;
}

bool Diagonal(int2 c, int size)
{
    const float2 tl = Mv(c), tr = Mv(c + int2(size, 0)), bl = Mv(c + int2(0, size)), br = Mv(c + size);
    const float one = abs(Lu(c) - Lu(c + size)) + k.z * length(tl - br);
    const float two = abs(Lu(c + int2(size, 0)) - Lu(c + int2(0, size))) + k.z * length(tr - bl);
    return one < two;
}

float2 OnTriangles(int2 c, int size, int2 p)
{
    const float2 tl = Mv(c), tr = Mv(c + int2(size, 0)), bl = Mv(c + int2(0, size)), br = Mv(c + size);
    const float u = float(p.x - c.x) / size, v = float(p.y - c.y) / size;
    if (Diagonal(c, size)) return u >= v ? tl + u * (tr - tl) + v * (br - tr) : tl + v * (bl - tl) + u * (br - bl);
    return u + v <= 1.0f ? tl + u * (tr - tl) + v * (bl - tl) : br + (1.0f - u) * (bl - br) + (1.0f - v) * (tr - br);
}

[numthreads(8, 8, 1)]
void TriMeshMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int2 p = int2(id.xy);
    float2 v = Mv(p);
    bool placed = false;
    // (A corner on the side of a square belongs to the squares on both sides of it: any of them left whole has it.)
    for (int size = 4; size >= 2 && !placed; size >>= 1)
        for (int e = 0; e < 4 && !placed; ++e)
        {
            const int2 c = ((p - int2(e & 1, e >> 1)) / size) * size;
            if (any(p - int2(e & 1, e >> 1) < 0)) continue;
            if (Whole(c, size)) { v = OnTriangles(c, size, p); placed = true; }
        }
    const int2 c4 = (p / 4) * 4, c2 = (p / 2) * 2;
    const bool cut = Whole(c4, 4) ? Diagonal(c4, 4) : Whole(c2, 2) ? Diagonal(c2, 2) : Diagonal(p, 1);
    // Does the way back from where this corner goes lead home? (t2: the other frame's corners, their own way.) Where it
    // does not - what this frame shows there the other does not: it is covered, or left the picture - the corner is
    // not to be believed (w: 0 it is .. 1 not at all), and what the other frame draws there is taken (TriVS).
    // Round 100, the read-outs. A corner that stands on marks (landed_a: MarkMain's, the pair before's; q.y 1: there are
    // any) goes the way the picture at large goes there (t3; q.zw: its texel in pixels, o.y: -1 this is the way back):
    // the read-out's own pixels are not the mesh's to draw (TriPS leaves them out, TriBlendMain shows them as the real
    // frame has them), and the picture beside and behind it is - left standing with the read-out, a corner there held
    // the moving picture back along the whole of its triangles (the picture beside the read-outs 4.96 against SMFG's 2.95).
    bool under = false;
    if (q.y > 0.5f)
    {
        const int2 last = int2(1.0f / n.xy) - 1, at = int2(float2(p) * n.z), reach = max(1, int(n.z) / 3);
        uint marks = 0u;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
                marks += (landed_a.Load(int3(clamp(at + int2(x, y) * reach, int2(0, 0), last), 0)) & 128u) != 0u ? 1u : 0u;
        if (marks >= 5u)
        {
            v = t3.SampleLevel(lin, min(float2(p) * n.z * n.xy, 1.0f), 0).xy * q.zw * o.y;
            under = true;
        }
    }
    const float2 there = (float2(p) + v / n.z + 0.5f) / (m.zw + 1.0f);
    const float2 home = v + t2.SampleLevel(lin, there, 0).xy;
    float lost = k.w > 0.0f && !under ? saturate((length(home) - k.w) / (2.0f * k.w)) : 0.0f;
    // (Round 100: nor one that was not found at all - the two frames do not show the same around it under its answer
    //  (t0's z, brightness; q.x: from so far apart on, wholly at twice that). What entered the picture at its edge in a
    //  fast turn: drawn by such corners it came out as swirls.)
    if (q.x > 0.0f && !under) lost = max(lost, saturate((t0.Load(int3(p, 0)).z - q.x) / q.x));
    out0[id.xy] = float4(v, cut ? 1.0f : 0.0f, lost);
}


// How the picture at large moves around each place (round 100, for the read-outs): of twenty-five corners spread wide
// around it, the one whose motion is nearest to all the others' - what most of them say, never a mix of two things.
// A read-out's panel is larger than the corners' own neighbourhood: its corners find that it stands, rightly - and
// nothing then said that the picture around it moves. MarkMain asks this (a pixel that would be another colour had it
// gone the way the picture at large goes, and is the same, stays), and TriMeshMain moves the mesh under a read-out
// by it. t0: the corners' motion, the way forward. k.xy: a texel of the search, pixels (it is written in those, as
// SMFG's LargeMain writes it); k.z: corners between the ones asked. m.zw: the last corner.
[numthreads(8, 8, 1)]
void TriLargeMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 centre = (id.xy + 0.5f) * inv_out * m.zw;
    float2 v[25];
    for (int y = 0; y < 5; ++y)
        for (int x = 0; x < 5; ++x)
            v[y * 5 + x] = t0.Load(int3(clamp(int2(round(centre + (float2(x, y) - 2.0f) * k.z)), int2(0, 0), int2(m.zw)), 0)).xy;
    float least = 1e30f;
    float2 most = 0.0f;
    for (int i = 0; i < 25; ++i)
    {
        float sum = 0.0f;
        for (int j = 0; j < 25; ++j) sum += length(v[i] - v[j]);
        if (sum < least) { least = sum; most = v[i]; }
    }
    out0[id.xy] = float4(most / k.xy, 0.0f, 0.0f);
}

// The mesh's motion as SMFG's blocks' words (for its marks, MarkMain): t0 the way forward, t1 the way back (corners,
// pixels). k.xy: corners as a share of... a block's middle in corners is read; k.zw: a texel of the search in pixels.
// m.xy: the mesh's size, corners.
[numthreads(8, 8, 1)]
void TriWordsMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 uv = (id.xy + 0.5f) * inv_out;
    const float2 at = (uv * k.xy + 0.5f) / m.xy;        // k.xy: the picture in corners' steps (pixels / 8)
    out0[id.xy] = float4(t0.SampleLevel(lin, at, 0).xy / k.zw, t1.SampleLevel(lin, at, 0).xy / k.zw);
}

// Round 101, the triangles' reading of the motion for DLSS MFG and XeSS MFG (TriMotion): the way back - from the
// frame at hand to the frame before, what both ask for - as a motion picture of the size they are given theirs in.
// t0: the way back's corners (pixels of the picture). k.xy: the picture in corners' steps; k.zw: a pixel of the
// picture in texels of what is written; m.xy: the mesh's size, corners.
[numthreads(8, 8, 1)]
void TriMotionMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 uv = (id.xy + 0.5f) * inv_out;
    out0[id.xy] = float4(t0.SampleLevel(lin, (uv * k.xy + 0.5f) / m.xy, 0).xy * k.zw, 0.0f, 0.0f);
}


// ---- 3. drawing
// t0: the mesh (TriMeshMain's). t1: the frame. k.x: how much of its way a corner goes. m.xy: squares across and down;
// m.zw: the picture, pixels. n.z: pixels between corners.

struct Drawn
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
    nointerpolation float stretch : TEXCOORD1;
};

float2 Corner(int2 g) { return min(float2(g) * n.z, m.zw); }
float2 Moved(int2 g) { return Corner(g) + k.x * t0.Load(int3(g, 0)).xy; }

Drawn TriVS(uint vid : SV_VertexID)
{
    MsmNumbersIn();
    const uint cell = vid / 6u, which = vid % 6u, across = uint(m.x);
    const int2 c = int2(cell % across, cell / across);
    const bool cut = t0.Load(int3(c, 0)).z > 0.5f;
    // The square's two triangles, each clockwise on the screen: cut top left to bottom right, or the other way.
    static const int2 kOne[6] = { int2(0, 0), int2(1, 0), int2(1, 1), int2(0, 0), int2(1, 1), int2(0, 1) };
    static const int2 kTwo[6] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 0), int2(1, 1), int2(0, 1) };
    const uint first = which < 3u ? 0u : 3u;
    int2 g[3];
    for (uint i = 0u; i < 3u; ++i) g[i] = c + (cut ? kOne[first + i] : kTwo[first + i]);
    const float2 a = Moved(g[0]), b = Moved(g[1]), d = Moved(g[2]);
    const float2 a0 = Corner(g[0]), b0 = Corner(g[1]), d0 = Corner(g[2]);
    const float area = (b.x - a.x) * (d.y - a.y) - (d.x - a.x) * (b.y - a.y);
    const float area0 = (b0.x - a0.x) * (d0.y - a0.y) - (d0.x - a0.x) * (b0.y - a0.y);
    const int2 mine = g[which - first];
    const float2 at = Moved(mine);
    Drawn v;
    v.stretch = saturate(abs(area - area0) / max(area0, 1e-3f));
    v.stretch = max(v.stretch, max(t0.Load(int3(g[0], 0)).w, max(t0.Load(int3(g[1], 0)).w, t0.Load(int3(g[2], 0)).w)));
    v.pos = float4(at.x / m.z * 2.0f - 1.0f, 1.0f - at.y / m.w * 2.0f, 0.02f + 0.96f * v.stretch, 1.0f);
    v.uv = Corner(mine) / m.zw;
    return v;
}

// The frame at a place between its pixels, sharply (Catmull and Rom's curve through the four pixels around, each way;
// five reads, each between pixels - the corners of the nine left out). Round 101: read the plain way - each pixel a mix
// of the four around the place - a picture moved half a pixel loses most of what changes from pixel to pixel: leaves,
// grass, gravel came out of every drawn frame softer than the real frames beside them.
float3 Sharp(float2 uv)
{
    const float2 size = m.zw, at = uv * size, mid = floor(at - 0.5f) + 0.5f, f = at - mid;
    const float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f)), w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
    const float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f)), w3 = f * f * (-0.5f + 0.5f * f);
    const float2 w12 = w1 + w2, o12 = w2 / w12;
    const float2 p0 = (mid - 1.0f) / size, p3 = (mid + 2.0f) / size, p12 = (mid + o12) / size;
    float4 sum = float4(t1.SampleLevel(lin, float2(p12.x, p0.y), 0).rgb, 1.0f) * (w12.x * w0.y);
    sum += float4(t1.SampleLevel(lin, float2(p0.x, p12.y), 0).rgb, 1.0f) * (w0.x * w12.y);
    sum += float4(t1.SampleLevel(lin, float2(p12.x, p12.y), 0).rgb, 1.0f) * (w12.x * w12.y);
    sum += float4(t1.SampleLevel(lin, float2(p3.x, p12.y), 0).rgb, 1.0f) * (w3.x * w12.y);
    sum += float4(t1.SampleLevel(lin, float2(p12.x, p3.y), 0).rgb, 1.0f) * (w12.x * w3.y);
    return max(sum.rgb / sum.a, 0.0f);
}

float4 TriPS(Drawn v) : SV_Target
{
    MsmNumbersIn();
    // (Round 100: a mark - a read-out's pixel - is not carried anywhere; k.y 1: there are marks, landed_a.)
    if (k.y > 0.5f && (landed_a.Load(int3(int2(v.uv * m.zw), 0)) & 128u) != 0u) discard;
    // (Alpha: 0 nothing was drawn here; 1 a triangle of its own size .. 0.5 one that doubled or all but vanished.)
    // (k.z 1: read sharply. Round 112, k.w over 0: only where the triangle kept its shape - stretched less than k.w; the
    //  ones stretched beside a figure that moves are read the plain way.)
    const bool sharp = k.z > 0.5f && (k.w <= 0.0f || v.stretch < k.w);
    return float4(sharp ? Sharp(v.uv) : t1.SampleLevel(lin, v.uv, 0).rgb, 1.0f - 0.5f * v.stretch);
}

// ---- 4. together
// t0: the frame before, t1: the frame after, t2: the frame before drawn at the moment, t3: the frame after drawn at
// it; landed_a: the marks. k.x: the moment; k.y: 1 marks are kept; k.z: 1 what is fine comes from one drawn frame.

// A drawn frame around a pixel, soft: itself and four places a pixel and a half out, each between four pixels - what
// is larger than a leaf. (A place nothing was drawn at, or beside one, is left out.)
float3 Soft(Texture2D<float4> drawn, float2 uv, float4 own)
{
    float4 sum = float4(own.rgb, 1.0f);
    static const float2 kOut[4] = { float2(1.5f, 0.5f), float2(-0.5f, 1.5f), float2(-1.5f, -0.5f), float2(0.5f, -1.5f) };
    for (int i = 0; i < 4; ++i)
    {
        const float4 c = drawn.SampleLevel(lin, uv + kOut[i] * inv_out, 0);
        if (c.a >= 0.5f) sum += float4(c.rgb, 1.0f);
    }
    return sum.rgb / sum.a;
}

[numthreads(8, 8, 1)]
void TriBlendMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int3 p = int3(id.xy, 0);
    const float t = k.x;
    if (k.y > 0.5f && (landed_a.Load(p) & 128u) != 0u)
    {
        out0[id.xy] = float4((t < 0.5f ? t0.Load(p) : t1.Load(p)).rgb, 1.0f);
        return;
    }
    const float4 a = t2.Load(p), b = t3.Load(p);
    const float ga = saturate(a.a * 2.0f - 1.0f), gb = saturate(b.a * 2.0f - 1.0f);
    float wa = a.a > 0.0f ? (1.0f - t) * (ga * ga + 0.02f) : 0.0f;
    float wb = b.a > 0.0f ? t * (gb * gb + 0.02f) : 0.0f;
    float3 colour;
    if (wa + wb <= 0.0f) colour = (t < 0.5f ? t0.Load(p) : t1.Load(p)).rgb;
    else if (k.z > 0.5f && wa > 0.0f && wb > 0.0f)
    {
        // Round 101, "the trees" (the owner: Lossless Scaling keeps trees and the like steadier). The two drawn frames
        // never lie on each other to the pixel - a corner's motion is a part of a pixel off - and leaves, grass,
        // gravel mixed from two pictures a little apart come out soft and doubled: a made frame kept three quarters of
        // what a real one shows there from pixel to pixel (tri_detail.py), so every real frame was sharp and the
        // frames between soft - leaves that boil. Now only what is larger than a leaf is mixed from the two; what is
        // fine is the one drawn frame's that counts for more here - one picture, not two.
        const float2 uv = (id.xy + 0.5f) * inv_out;
        const float3 la = Soft(t2, uv, a), lb = Soft(t3, uv, b);
        // (k.w: how much of what is fine is put back - 1 as it was drawn; a little over makes up what the drawing lost.)
        const float3 fine = wa >= wb ? a.rgb - la : b.rgb - lb;
        colour = saturate((la * wa + lb * wb) / (wa + wb) + fine * k.w);
    }
    else colour = (a.rgb * wa + b.rgb * wb) / (wa + wb);
    // (Tried, round 100, and left out: where both frames' triangles were stretched or not believed, the two real frames
    //  as they are instead - 59 real pairs 5.61 -> 6.40, the thin poles 2.1 -> 9.1: a stretched triangle is still nearer
    //  the truth than two frames laid over each other.)
    // Round 100: beside a mark. A read-out's pixel MarkMain did not count - a row of squares alike, where the square
    // a step along is the same colour: carried along it would not change, so nothing tells it from the picture - is
    // drawn over by the picture moving past. Here it is told by its company: the two real frames have the pixel alike,
    // what was drawn is clearly another colour, and marks stand within a few pixels. (Without the marks the same test
    // took the sky a lamp post crosses for a still thing - and, tried on every pixel, made the frames worse: round 99.)
    if (k.y > 0.5f)
    {
        const float3 fa = t0.Load(p).rgb, fb = t1.Load(p).rgb;
        const float3 same = abs(fa - fb), off = abs(colour - fa);
        if (max(same.r, max(same.g, same.b)) < 0.03f && max(off.r, max(off.g, off.b)) > 0.08f)
        {
            static const int2 kNear[8] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(-1, 1), int2(1, -1), int2(-1, -1) };
            const int2 last = int2(m.xy) - 1;
            uint beside = 0u;
            for (int i = 0; i < 8; ++i)
                beside |= landed_a.Load(int3(clamp(p.xy + kNear[i] * 4, int2(0, 0), last), 0)) | landed_a.Load(int3(clamp(p.xy + kNear[i] * 9, int2(0, 0), last), 0));
            if ((beside & 128u) != 0u) colour = lerp(fa, fb, t);
        }
    }
    out0[id.xy] = float4(colour, 1.0f);
}

[numthreads(8, 8, 1)]
void TriZeroMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    out0[id.xy] = 0.0f;
}
