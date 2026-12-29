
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
[[vk::image_format("unknown")]] RWTexture2D<float4> out0 : register(u0);
[[vk::image_format("r32ui")]] RWTexture2D<uint> out1 : register(u1);
SamplerState lin : register(s0);

static const float3 kLuma = float3(0.299f, 0.587f, 0.114f);

float Most(float3 v) { return max(v.r, max(v.g, v.b)); }

// A colour as the eye takes it: linear light (r.y: a scRGB game's half floats) bent as a screen's is. How far apart two
// colours are is asked of this - in linear light all that a dark place holds lies within a hundredth, and a lamp is a hundred.
float3 Seen(float3 c)
{
    if (r.y < 0.5f) return c;
    c = max(c, 0.0f);
    return pow(c / (1.0f + c), 1.0f / 2.2f);
}

// ---- 1. brightness

[numthreads(8, 8, 1)]
void LumaMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    // Nine samples a third of a texel of this size apart, each the mean of four of the picture's, the middle
    // ones counted more: all the picture has under this texel and a little around it. What is finer than this
    // size must be gone from it - left in, it shows as a pattern of its own that moves its own way.
    const float2 uv = (id.xy + 0.5f) * inv_out, q = inv_out / 3.0f;
    float3 sum = 0.0f;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            sum += t0.SampleLevel(lin, uv + float2(x, y) * q, 0).rgb * ((x == 0 ? 2.0f : 1.0f) * (y == 0 ? 2.0f : 1.0f));
    out0[id.xy] = dot(Seen(sum * 0.0625f), kLuma);     // (1.1.5: as the eye takes it in linear HDR too - the judge's clips at twice white: +0.08 dB)
}

[numthreads(8, 8, 1)]
void HalveMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    // Four by four texels, weighed 1 3 3 1 each way (four samples between texels), for the same reason.
    const float2 uv = (id.xy + 0.5f) * inv_out, q = 0.375f * inv_out;
    out0[id.xy] = 0.25f * (t0.SampleLevel(lin, uv + float2(-q.x, -q.y), 0).r + t0.SampleLevel(lin, uv + float2(q.x, -q.y), 0).r +
                           t0.SampleLevel(lin, uv + float2(-q.x, q.y), 0).r + t0.SampleLevel(lin, uv + float2(q.x, q.y), 0).r);
}

// ---- 2. search

// A block's neighbourhood: four by four texels around the corner its own four meet at.
struct Patch { float4 a, b, c, d; };

Patch Read(Texture2D<float4> from, float2 corner)
{
    Patch p;
    p.a = from.GatherRed(lin, (corner + float2(-1.0f, -1.0f)) * inv_a);
    p.b = from.GatherRed(lin, (corner + float2(1.0f, -1.0f)) * inv_a);
    p.c = from.GatherRed(lin, (corner + float2(-1.0f, 1.0f)) * inv_a);
    p.d = from.GatherRed(lin, (corner + float2(1.0f, 1.0f)) * inv_a);
    return p;
}

// Round 86 (an idea of LumeniteFX's motion, in our own code): how far apart two neighbourhoods are, each first
// moved by r.x of the difference of their means. 1: their shapes alone, so a frame lighter or darker as a whole (a
// flash, a light changing while things move) is not taken for motion - the drawn street 15% lighter every other
// frame: the sky's blocks 138 px off and 1% found, with it 10.5 px and 80%. But where the light stays, the plain
// match is the better one (the sky 5.0 px against 14.5 with it): so r.x is the pair's own - none while the two
// frames are as light, all of it once the whole picture changed (MsmPair, MsmAsk::light).
float Apart(Patch x, Patch y)
{
    const float shift = r.x * dot(x.a + x.b + x.c + x.d - y.a - y.b - y.c - y.d, 1.0f) * 0.0625f;
    return dot(abs(x.a - y.a - shift) + abs(x.b - y.b - shift) + abs(x.c - y.c - shift) + abs(x.d - y.d - shift), 1.0f);
}

// A neighbourhood's own contrast: how far its texels are from their mean.
float Contrast(Patch p)
{
    const float mean = dot(p.a + p.b + p.c + p.d, 1.0f) * 0.0625f;
    return dot(abs(p.a - mean) + abs(p.b - mean) + abs(p.c - mean) + abs(p.d - mean), 1.0f);
}

// How much a block's word counts, 0 .. 1: it shows something (k.z: so much contrast is enough) and was found
// (it differs from where it was put by less than its contrast and k.w). What is plain says nothing about how it
// moves: the blocks around say it.
float Sure(float contrast, float apart)
{
    return saturate(contrast * k.z) * saturate(1.0f - apart / (k.w + contrast));
}

// The smallest size: every place within four texels of "not at all" and of where the picture as a whole is
// expected to have gone (n.xy, texels of this size; none: 0). k.x: what a texel further from the nearer of
// the two costs (the nearer of two alike).
// 1.1.4: and further - every second texel out to n.z texels of "not at all", then one texel around the best of
// those (n.z 4 or less: not, as before) - for a block that shows something (n.w) and was not found within the
// four (it differs by more than it may - Sure's own measure); a block found near looks no further (a far
// look-alike of it is more often a mistake than its true place). Four texels of this size were all a block could go here (some 22% of the
// picture's width, with what the larger sizes add): a fast turn the engine could not tell beforehand went further,
// every block found the nearest look-alike, and the picture came out as pieces of itself in the wrong places (a tree
// in the sky; on the judge's frames nine tenths of SMFG's error over SMAI's was in movements of more than 200 px).
[numthreads(8, 8, 1)]
void SearchMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 corner = id.xy * 2.0f + 1.0f;
    const Patch here = Read(t0, corner);
    const float2 expected = round(n.xy);
    float least = 1e9f, apart = 0.0f;
    float2 found = 0.0f;
    for (int y = -4; y <= 4; ++y)
        for (int x = -4; x <= 4; ++x)
        {
            const float2 v = float2(x, y);
            const float d = Apart(here, Read(t1, corner + v)), e = d + k.x * min(length(v), length(v - expected));
            if (e < least) { least = e; found = v; apart = d; }
        }
    if (any(abs(expected) > 0.5f))
        for (int j = -4; j <= 4; ++j)
            for (int i = -4; i <= 4; ++i)
            {
                const float2 v = expected + float2(i, j);
                const float d = Apart(here, Read(t1, corner + v)), e = d + k.x * min(length(v), length(float2(i, j)));
                if (e < least) { least = e; found = v; apart = d; }
            }
    const int wide = int(n.z);
    const float contrast = Contrast(here);
    if (wide > 4 && contrast * k.z >= n.w && apart > k.w + contrast)
    {
        bool further = false;
        for (int y = -wide; y <= wide; y += 2)
            for (int x = -wide; x <= wide; x += 2)
            {
                if (abs(x) <= 4 && abs(y) <= 4) continue;
                const float2 v = float2(x, y);
                const float d = Apart(here, Read(t1, corner + v)), e = d + k.x * min(length(v), length(v - expected));
                if (e < least) { least = e; found = v; apart = d; further = true; }
            }
        if (further)
        {
            const float2 centre = found;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i)
                {
                    if (i == 0 && j == 0) continue;
                    const float2 v = centre + float2(i, j);
                    const float d = Apart(here, Read(t1, corner + v)), e = d + k.x * min(length(v), length(v - expected));
                    if (e < least) { least = e; found = v; apart = d; }
                }
        }
    }
    out0[id.xy] = float4(found, apart, Sure(contrast, apart));
}

// A larger size: from what the nine blocks around said at the size below, and "not at all"; then one texel
// further. k.x: what a texel away from the block's own word below costs. m.xy: the last block of the size below.
// 1.1.4: and where the picture as a whole is expected to have gone, when the engine knows (n.xy, texels of this size;
// n.z 1: known) - a block that lost a fast turn at a smaller size is offered it again at each larger one.
[numthreads(8, 8, 1)]
void RefineMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 corner = id.xy * 2.0f + 1.0f;
    const Patch here = Read(t0, corner);
    const int2 below = int2(id.xy >> 1);
    const float4 word = t2.Load(int3(below, 0));
    const float2 own = round(word.xy * 2.0f);
    // Leaving the word of the block below costs as much as that word counts - and the more the less the block
    // itself shows: a soft road, a hillside in haze match as well a long way off as where they are, and a block
    // of them that goes looking by itself comes back with anything (the picture then stood in blots there).
    // The block below sees four times as much, and what it found is the better word.
    const float far = k.x * word.w + k.y * (1.0f - saturate(Contrast(here) * k.z));
    float apart = Apart(here, Read(t1, corner + own));
    float least = apart;
    float2 found = own;
    {
        const float d = Apart(here, Read(t1, corner)), e = d + far * length(own);
        if (e < least) { least = e; found = 0.0f; apart = d; }
    }
    if (n.z > 0.5f)
    {
        const float2 v = round(n.xy);
        const float d = Apart(here, Read(t1, corner + v)), e = d + far * length(v - own);
        if (e < least) { least = e; found = v; apart = d; }
    }
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0) continue;
            const float2 v = round(t2.Load(int3(clamp(below + int2(x, y), int2(0, 0), int2(m.xy)), 0)).xy * 2.0f);
            const float d = Apart(here, Read(t1, corner + v)), e = d + far * length(v - own);
            if (e < least) { least = e; found = v; apart = d; }
        }
    const float2 centre = found;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i)
        {
            if (i == 0 && j == 0) continue;
            const float2 v = centre + float2(i, j);
            const float d = Apart(here, Read(t1, corner + v)), e = d + far * length(v - own);
            if (e < least) { least = e; found = v; apart = d; }
        }
    // What the block shows itself, or - plain - most of the word it took over.
    out0[id.xy] = float4(found, apart, max(Sure(Contrast(here), apart), all(found == own) ? 0.7f * word.w : 0.0f));
}

// A block takes a neighbour's movement where that explains it as well. k.x: what a texel away from the eight
// around costs - their mean distance, each counted by how much its word counts. m.zw: the last block of this size.
[numthreads(8, 8, 1)]
void RelaxMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 corner = id.xy * 2.0f + 1.0f;
    const Patch here = Read(t0, corner);
    float4 around[9];
    float counts = 0.0f;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const float4 word = t2.Load(int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(m.zw)), 0));
            around[(y + 1) * 3 + (x + 1)] = word;
            if (x != 0 || y != 0) counts += word.w;
        }
    float least = 1e9f, apart = 0.0f, backed = 0.0f;
    float2 found = around[4].xy;
    // The block's own word first: it wins a tie.
    static const int order[9] = { 4, 0, 1, 2, 3, 5, 6, 7, 8 };
    for (int i = 0; i < 9; ++i)
    {
        const float2 v = around[order[i]].xy;
        float away = 0.0f, with = 0.0f;
        for (int j = 0; j < 9; ++j)
        {
            if (j == 4) continue;
            const float gap = length(v - around[j].xy);
            away += around[j].w * gap;
            if (gap < 0.5f) with = max(with, around[j].w);
        }
        const float d = Apart(here, Read(t1, corner + v)), e = d + k.x * away / max(counts, 0.5f);
        if (e < least) { least = e; found = v; apart = d; backed = with; }
    }
    // Plain, and moving as a block around it that counts: most of that one's say goes on with it.
    out0[id.xy] = float4(found, apart, max(Sure(Contrast(here), apart), 0.7f * backed));
}


// A block that was not found - what lies where its word says is clearly something else - may be a thin thing
// going its own way, faster than what is behind it: a lamp post beside the road, seen from a car. Too thin to
// show at the smaller sizes, it never had a word of its own to start from, and one texel further at each size
// does not reach it. So, at the second largest size, such a block is looked for far and wide: every second
// texel within m.x texels of where its word says, then one texel around the best. Taken where that fits clearly
// better (to n.z of what it is off by now, less n.w). t2: the blocks as they stand. n.x, n.y: a block found
// differs by no more than n.x and n.y for each step of its own contrast; m.y: it shows something from this much
// contrast on.
[numthreads(8, 8, 1)]
void FarMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    float4 block = t2.Load(int3(id.xy, 0));
    const float2 corner = id.xy * 2.0f + 1.0f;
    const Patch here = Read(t0, corner);
    const float contrast = Contrast(here);
    if (block.z > n.x + n.y * contrast && contrast > m.y)
    {
        float least = block.z;
        float2 found = block.xy;
        const int reach = int(m.x);
        for (int y = -reach; y <= reach; y += 2)
            for (int x = -reach; x <= reach; x += 2)
            {
                const float2 v = block.xy + float2(x, y);
                const float d = Apart(here, Read(t1, corner + v));
                if (d < least) { least = d; found = v; }
            }
        const float2 centre = found;
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i)
            {
                const float2 v = centre + float2(i, j);
                const float d = Apart(here, Read(t1, corner + v));
                if (d < least) { least = d; found = v; }
            }
        // (And found there outright: a piece of a pattern that repeats - a tower block's windows - fits a little
        // better in many places, and is in none of them.)
        if (least < block.z * n.z - n.w && least <= n.x + n.y * contrast) block = float4(found, least, Sure(contrast, least));
    }
    out0[id.xy] = block;
}

// What a block says at the place it reaches: how sure (8 bits), and its movement from the frame before to the one
// after in eighths of a texel (12 bits each way, 2048 for none). (1.1.4: sixteenths until then - 128 texels at most,
// some 36% of the picture's width, and a fast turn's word was cut short there; now 256.)
uint Word(uint rank, float2 v)
{
    const int2 q = clamp(int2(round(v * 8.0f)) + 2048, 1, 4095);
    return (rank << 24) | (uint(q.x) << 12) | uint(q.y);
}

void Unword(uint word, out uint rank, out float2 v)
{
    rank = word >> 24;
    v = (float2((word >> 12) & 4095u, word & 4095u) - 2048.0f) * 0.125f;
}

// One way's blocks, each carried the whole of its way: at the block of the other frame it lands on it leaves its
// movement (as it is, this way's), ranked by how much its word counts. t0: the blocks. m.zw: the last block.
[numthreads(8, 8, 1)]
void CrossSplatMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float4 block = t0.Load(int3(id.xy, 0));
    const int2 to = int2(floor((id.xy * 2.0f + 1.0f + block.xy) * 0.5f));
    if (to.x < 0 || to.y < 0 || to.x > int(m.z) || to.y > int(m.w)) return;
    InterlockedMax(out1[to], Word(1u + uint(saturate(block.w) * 200.0f), block.xy));
}

// A block is offered the way back of the block that landed on it from the other frame, and takes it where it
// fits clearly better than its own (k.x: by this much, k.y: and to this share). t2: this way's blocks;
// landed_a: what the other way's left here.
[numthreads(8, 8, 1)]
void CrossMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    float4 block = t2.Load(int3(id.xy, 0));
    const uint word = landed_a.Load(int3(id.xy, 0));
    if (word != 0u)
    {
        uint rank;
        float2 theirs;
        Unword(word, rank, theirs);
        const float2 v = -round(theirs);
        if (any(v != block.xy))
        {
            const float2 corner = id.xy * 2.0f + 1.0f;
            const Patch here = Read(t0, corner);
            const float d = Apart(here, Read(t1, corner + v));
            if (d < block.z * k.y - k.x) block = float4(v, d, Sure(Contrast(here), d));
        }
    }
    out0[id.xy] = block;
}

// ---- 3. settle

// Parts of a texel, and whether the block was found. t2: this way's blocks, t3: the other way's.
// k.x: what a block may differ by whatever it shows; k.y: and for each step of its own contrast;
// k.z: how far the way back may miss home, texels; k.w: and for each texel of the way. Written beside it:
// whether the block shows anything at all - its contrast over m.y, in full from 1 / m.x more (a sky shows
// nothing, a road's grain does).
[numthreads(8, 8, 1)]
void SubpelMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 corner = id.xy * 2.0f + 1.0f;
    const Patch here = Read(t0, corner);
    const float2 v = t2.Load(int3(id.xy, 0)).xy;
    const float e0 = Apart(here, Read(t1, corner + v));
    const float ex0 = Apart(here, Read(t1, corner + v + float2(-1.0f, 0.0f))), ex1 = Apart(here, Read(t1, corner + v + float2(1.0f, 0.0f)));
    const float ey0 = Apart(here, Read(t1, corner + v + float2(0.0f, -1.0f))), ey1 = Apart(here, Read(t1, corner + v + float2(0.0f, 1.0f)));
    float2 part = 0.0f;
    const float bend_x = ex0 - 2.0f * e0 + ex1, bend_y = ey0 - 2.0f * e0 + ey1;
    if (bend_x > 1e-4f) part.x = clamp(0.5f * (ex0 - ex1) / bend_x, -0.5f, 0.5f);
    if (bend_y > 1e-4f) part.y = clamp(0.5f * (ey0 - ey1) / bend_y, -0.5f, 0.5f);
    const float contrast = Contrast(here);
    // The way back from where it lands.
    const int2 lands = clamp(int2(floor((corner + v) * 0.5f)), int2(0, 0), int2(m.zw));
    const float2 back = t3.Load(int3(lands, 0)).xy;
    const float misses = length(v + back);
    const bool found = e0 <= k.x + k.y * contrast && misses <= k.z + k.w * length(v);
    out0[id.xy] = float4(v + part, found ? 1.0f : 0.0f, saturate((contrast - m.y) * m.x));
}

// How the picture at large moves: for a tile of blocks, the movement most of the blocks in and around it have
// that were found and show something (a plain block's movement is its neighbours' word, not its own) - their
// mean, then twice the mean of those near it (a thing of its own in the tile is left out). Beside it: the share
// of the blocks that had a say. Where hardly any has - a sky with one post in it - there is no picture at large
// to speak of.
// t0: the settled blocks. m.x: blocks a tile; m.zw: the last block. k.x: how near counts as with it, texels;
// k.y: and for each texel of the movement.
[numthreads(8, 8, 1)]
void LargeMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int tile = int(m.x), hop = max(1, tile / 4);
    const int2 first = int2(id.xy) * tile - tile / 2;
    float4 blocks[64];
    float2 sum = 0.0f;
    float count = 0.0f;
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
        {
            float4 block = t0.Load(int3(clamp(first + int2(x, y) * hop, int2(0, 0), int2(m.zw)), 0));
            block.z *= block.w;
            blocks[y * 8 + x] = block;
            sum += block.xy * block.z;
            count += block.z;
        }
    float2 mean = count > 0.0f ? sum / count : 0.0f;
    for (int round = 0; round < 2; ++round)
    {
        const float near = k.x + k.y * length(mean);
        float2 with = 0.0f;
        float weight = 0.0f;
        for (int i = 0; i < 64; ++i)
        {
            const float gap = length(blocks[i].xy - mean) / near;
            const float w = blocks[i].z / ((1.0f + gap * gap) * (1.0f + gap * gap));
            with += blocks[i].xy * w;
            weight += w;
        }
        if (weight > 0.0f) mean = with / weight;
    }
    out0[id.xy] = float4(mean, count * 0.015625f, 0.0f);
}


// A block that shows little - a soft road, a wall in haze, a sky - was found wherever it was looked for: its
// word is as good as none (on the street of the tests the road's blocks were 33 pixels off on average, two in
// three of them more than three), and a picture drawn by such words stands in blots. Such a block goes by how
// the picture at large moves around it, the more the less it shows. t0: the settled blocks, t1: the picture at
// large (this way). k.x: there is a picture at large where this share of the blocks around has a say.
//
// Round 21, what repeats - a tower's face of fine upright lines, a row of balconies, a fence. A block of it is
// explained as well one line on as where it truly went, and each block picks for itself: neighbours one line
// apart, and the face drawn in broken, dotted lines between them. Such a block has nothing to say against the
// picture at large either - so where the two real frames agree under the picture's word about as well as under
// the block's own (k.y times as far apart and k.z more, at most), the block takes the picture's: the whole face
// one word, its lines whole. A thing that moves by itself does not agree under the picture's word at all, and
// keeps its own. t2: this way's own frame, t3: the other one (the block's word leads from the one to the other).
float Apart(float2 uv, float2 word)
{
    float sum = 0.0f;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const float2 at = uv + float2(x, y) * inv_a;
            sum += dot(abs(t2.SampleLevel(lin, at, 0).rgb - t3.SampleLevel(lin, at + word * inv_a, 0).rgb), float3(0.299f, 0.587f, 0.114f));
        }
    return sum;
}

// Round 87, kept from the pair before (o.x 1; the way forward only, and only when this pair follows that one): the
// frame before now was the frame after then, so at this very block the pair before's way back says how it came
// here - and a thing goes on much as it came. A block not found now that was found then takes that way on where it
// explains the two frames nearly as well as its own word (o.y times as far apart and o.z more, at most) - a search
// that lost a thing for one pair (a flash, a blur, something passing in front) does not throw away what was known.
// And a block found near it (within a texel) is drawn o.w of the way to it: its word steadier from pair to pair.
// t4: the pair before's way back, settled.
[numthreads(8, 8, 1)]
void FillMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    float4 block = t0.Load(int3(id.xy, 0));
    const float2 uv = (id.xy * 2.0f + 1.0f) * inv_a;
    if (o.x > 0.5f)
    {
        const float4 before = t4.Load(int3(id.xy, 0));
        const float2 kept = -before.xy;
        if (before.z > 0.5f)
        {
            if (block.z < 0.5f && Apart(uv, kept) <= Apart(uv, block.xy) * o.y + o.z) block.xyz = float3(kept, 1.0f);
            // (keep 2: any block takes it where it explains the two frames clearly better than its own - a third
            // candidate beside its own and the picture at large's, as a video encoder's motion from the frame before.)
            else if (o.x > 1.5f && Apart(uv, kept) * o.y + o.z < Apart(uv, block.xy)) block.xy = kept;
            else if (block.z > 0.5f && o.w > 0.0f && dot(kept - block.xy, kept - block.xy) < 1.0f) block.xy = lerp(block.xy, kept, o.w);
        }
    }
    // Round 88, SMFG AI as a helper (q.x 1 or 2; t5: SMFG Net's words for the blocks, xy the way forward, zw back - q.w
    // which): one more word for the block, from the network - taken by the same measure as SMFG's own, never as is. A
    // block not found takes it where it explains the two frames nearly as well (q.y times as far apart and q.z more,
    // at most); with q.x 2 any block takes it where it explains them clearly better. The network sees the whole picture
    // at once and knows how a body moves - a character turning in a fast camera turn - where the search lost it.
    if (q.x > 0.5f)
    {
        const float4 both = t5.Load(int3(id.xy, 0));
        const float2 net = q.w > 0.5f ? both.zw : both.xy;
        const float own = Apart(uv, block.xy), theirs = Apart(uv, net);
        if (block.z < 0.5f && theirs <= own * q.y + q.z) block.xyz = float3(net, 1.0f);
        else if (q.x > 1.5f && theirs * q.y + q.z < own) block.xy = net;
    }
    const float3 large = t1.SampleLevel(lin, uv, 0).xyz;
    if (large.z >= k.x)
    {
        const float2 off = large.xy - block.xy;
        if (k.y > 0.0f && dot(off, off) > 1.0f && Apart(uv, large.xy) <= Apart(uv, block.xy) * k.y + k.z) block.xy = large.xy;
        else block.xy = lerp(large.xy, block.xy, block.w);
    }
    out0[id.xy] = block;
}

// ---- 4. marks

// A mark on the screen - a read-out, the player's own car seen from behind - is a pixel that stays while its
// place moves. That the two real frames have a pixel alike says nothing by itself: in a soft picture (grass, a
// hillside, a road under motion blur) half the pixels are alike from one frame to the next while all of it
// moves, and held still they stand in the moving picture as blots. What does say it: drawn the way its place
// goes, the pixel would come out clearly another colour - and both real frames show it the same. So for every
// pixel alike in both frames, the ways it may be drawn by are tried on it - its place's own word, each way
// (found or not: it is what the pixel is drawn by), and how the picture at large moves there - at the end of
// the way and half way along it:
//   - where any of them would make it clearly different, the pixel stays while its place moves: counted up
//     by two;
//   - where none would, it goes with its place, or is a piece of something plain that looks the same wherever
//     it is taken from: counted down by one (a sky a lamp post crosses now and then never gets anywhere);
//   - where its place does not move, nothing is learnt this pair.
// A pixel counted up to k.x is a mark, and one for as long as the count holds; one that changed starts at
// nothing. (Tried and left out: a plain pixel taken for a mark's own when a mark stands close by along the way
// the picture moves - the inside of a filled read-out. It also took the plain wall a lamp post was crossing:
// posts 9% of their pixels off without it, 14% with.)
// Round 20, the read-outs learnt for the game (Adaptive Motion Learning, sm_learn.inl: what stays on the screen
// while the picture moves, kept from one evening to the next): a pixel in one of their cells carries a flag (the
// seventh bit, put there by MsmHudSeed and passed on here). It starts as a mark, and a change does not take its
// count away: a map that turns, a number that counts, a panel one sees through are marks from the first pair
// on and stay marks - shown as the real frame has them, not pulled about with the picture under them. What
// goes with its place inside such a cell is still counted down, and is drawn moving again.
// out1: the count (6 bits), the flag, and whether it is a mark (the eighth); landed_a: as the pair before left it
// (two maps, written in turn: a byte a pixel, and none read while it is written). t0: the frame before, t1: the
// frame after, t2, t3: the settled blocks, the way forward and the way back, t4: the picture at large (the way
// forward). k.yz: a texel of the size the motion is looked for at, in pixels; k.w: the count goes no higher
// than this. n.x: two pixels this near are the same; n.y: and this far apart, clearly not. m.x: a place moves
// from so many pixels on.

// Drawn by this word (pixels, from the frame before to the frame after), would the pixel at uv - `seen` in
// both frames - come out clearly different?
bool Changed(float2 uv, float2 word, float3 seen)
{
    const float2 way = word * inv_out;
    return Most(abs(t1.SampleLevel(lin, uv + way, 0).rgb - seen)) >= n.y || Most(abs(t0.SampleLevel(lin, uv - way, 0).rgb - seen)) >= n.y ||
           Most(abs(t1.SampleLevel(lin, uv + 0.5f * way, 0).rgb - seen)) >= n.y || Most(abs(t0.SampleLevel(lin, uv - 0.5f * way, 0).rgb - seen)) >= n.y;
}

// Round 53: a read-out one sees through - GTA V's wanted stars, a thin crosshair, a panel - is not the same colour in
// both frames when the picture behind it moves: its pixel is part read-out, part picture. What is the same is its
// shape: the pixel against the four around it (its edge, its outline) stays where it is, in both frames, while the
// moving picture's own edges move. (Users' footage: the stars broke into pieces and dragged with the picture, the
// counter beside them left a trace.) A pixel whose edge is clear and is the same in both frames counts as staying,
// as one of the same colour does; it is drawn as both frames have it, where it is (WarpMain).
float Edge(Texture2D<float4> t, int2 p)
{
    // (The four beside it: the eight cost the pair a fifth of a millisecond more at 1440p, for the same answer.)
    const float around = dot(t.Load(int3(p + int2(-1, 0), 0)).rgb + t.Load(int3(p + int2(1, 0), 0)).rgb +
                             t.Load(int3(p + int2(0, -1), 0)).rgb + t.Load(int3(p + int2(0, 1), 0)).rgb, kLuma);
    return dot(t.Load(int3(p, 0)).rgb, kLuma) - around * 0.25f;
}
bool ShapeStays(int2 p)
{
    const float e0 = Edge(t0, p), e1 = Edge(t1, p);
    return abs(e0) > 0.1f && abs(e1) > 0.1f && abs(e0 - e1) < 0.15f * max(abs(e0), abs(e1));
}

[numthreads(8, 8, 1)]
void MarkMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float3 a = t0.Load(int3(id.xy, 0)).rgb, b = t1.Load(int3(id.xy, 0)).rgb;
    const uint was = landed_a.Load(int3(id.xy, 0));
    const uint learnt = was & 64u;
    uint count = learnt != 0u ? (was & 63u) : 0u;
    if (Most(abs(a - b)) < n.x || ShapeStays(int2(id.xy)))
    {
        count = was & 63u;
        const float2 uv = (id.xy + 0.5f) * inv_out;
        // (The way back's word says where the place came from: the other way round, it is a word forward.)
        // (Round 88d, q.x 1 - SMAI: t2 and t3 are SMFG Net's words for the blocks, the way back in t3's zw.)
        const float4 back_word = t3.SampleLevel(lin, uv, 0);
        const float2 forth = t2.SampleLevel(lin, uv, 0).xy * k.yz, back = -(q.x > 0.5f ? back_word.zw : back_word.xy) * k.yz;
        const float2 large = t4.SampleLevel(lin, uv, 0).xy * k.yz;
        const bool tries_forth = dot(forth, forth) >= m.x * m.x;
        const bool tries_back = dot(back, back) >= m.x * m.x && dot(back - forth, back - forth) > 1.0f;
        const bool tries_large = dot(large, large) >= m.x * m.x && dot(large - forth, large - forth) > 1.0f && dot(large - back, large - back) > 1.0f;
        if (tries_forth || tries_back || tries_large)
        {
            const bool stays = (tries_forth && Changed(uv, forth, a)) || (tries_back && Changed(uv, back, a)) || (tries_large && Changed(uv, large, a));
            // (Counted down only when its own place moves and it goes along: that the picture at large would not
            // change it either says little - the inside of a filled read-out is the same a long way round.)
            if (stays) count = min(count + 2u, uint(k.w));
            else if (tries_forth || tries_back) count = max(count, 1u) - 1u;
        }
    }
    out1[id.xy] = count | learnt | (count >= uint(k.x) ? 128u : 0u);
}

// ---- 5. carry

[numthreads(8, 8, 1)]
void ClearMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    out1[id.xy] = 0u;
}

// t0: this frame's blocks; t1: how the picture at large moves, this way (LargeMain).
// k.x: how much of its way a block is carried; k.y: 1 the frame before (its way is forward), -1 the frame after
// (its way is back: the movement it says is the other way round). m.zw: the last block.
[numthreads(8, 8, 1)]
void SplatMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float4 block = t0.Load(int3(id.xy, 0));
    const float2 corner = id.xy * 2.0f + 1.0f;
    const float2 large = t1.SampleLevel(lin, corner * inv_a, 0).xy;
    // Its rank: the place's own block before a neighbour's; found before not found; then the one that stands
    // out most from the picture at large (half texels).
    const uint stands_out = min(63u, uint(length(block.xy - large) * 2.0f));
    const uint found = block.z > 0.5f ? 1u : 0u;
    const float2 at = (corner + k.x * block.xy - 1.0f) * 0.5f;      // in blocks: block i has its middle at i
    const int2 first = int2(floor(at));
    const int2 nearest = first + int2(step(0.5f, at - first));
    const float2 says = block.xy * k.y;
    for (int y = 0; y <= 1; ++y)
        for (int x = 0; x <= 1; ++x)
        {
            const int2 to = first + int2(x, y);
            if (to.x < 0 || to.y < 0 || to.x > int(m.z) || to.y > int(m.w)) continue;
            const uint rank = ((all(to == nearest) ? 2u : 0u) + found) * 64u + stands_out;
            InterlockedMax(out1[to], Word(rank, says));
        }
}


// ---- 6. resolve

// A place nothing reached: the best word of the eight around, as a neighbour's (never as the place's own).
uint Around(Texture2D<uint> from, int2 at, int2 last, out int count)
{
    uint best = 0u;
    count = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const uint w = from.Load(int3(clamp(at + int2(x, y), int2(0, 0), last), 0));
            if (w != 0u) ++count;
            best = max(best, w);
        }
    return best & 0x7FFFFFFFu;
}

// k.x: the moment, 0 the frame before .. 1 the frame after. m.zw: the last block. t0, t1: the two frames
// themselves (inv_a: a texel of the size the motion is looked for at, as a share of the picture); t3: how the
// picture at large moves (the way forward). m.x, m.y: the picture at large's movement
// is taken for a place where the two frames are nearer under it than m.y of what they are under the place's
// own, less m.x (o.z: 1 it is asked at all; o.w: where the two words are further apart than this, texels,
// squared).
// Written: the movement (texels of the size the motion is looked for at), the frame after's share of the
// pixel.
[numthreads(8, 8, 1)]
void ResolveMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    if (k.y > 0.5f)
    {
        // Round 40, direct (as Lossless Scaling draws): the place's word is the movement found at the place itself
        // - the frame before's search forward (t4) and the frame after's back (t5), the mean of the two where they
        // agree, the one found where only one was - and both frames show it, mixed by the moment. Nothing is
        // carried and nothing is chosen between: a word that is wrong comes out as a soft trace where it is, never
        // as a piece of picture landed somewhere else - the "puzzle" of the frames carried and resolved.
        const float4 f = t4.Load(int3(id.xy, 0)), b = t5.Load(int3(id.xy, 0));
        const bool fa = f.z > 0.5f, fb = b.z > 0.5f;
        float2 v;
        if (fa && fb && length(f.xy + b.xy) <= 1.0f + 0.2f * length(f.xy)) v = 0.5f * (f.xy - b.xy);
        else if (fa && !fb) v = f.xy;
        else if (fb && !fa) v = -b.xy;
        else v = 0.5f * (f.xy - b.xy);
        out0[id.xy] = float4(v, k.x, 0.0f);
        return;
    }
    uint a = landed_a.Load(int3(id.xy, 0)), b = landed_b.Load(int3(id.xy, 0));
    // (Round 119: a crack in one way's splat - surrounded by six or more of the eight neighbours that were landed on -
    // takes its neighbours' word, as a place neither way reached does.)
    if (a == 0u)
    {
        int count_a = 0;
        const uint near_a = Around(landed_a, int2(id.xy), int2(m.zw), count_a);
        if (b == 0u || count_a >= 6) a = near_a;
    }
    if (b == 0u)
    {
        int count_b = 0;
        const uint near_b = Around(landed_b, int2(id.xy), int2(m.zw), count_b);
        if (a == 0u || count_b >= 6) b = near_b;
    }
    uint rank_a, rank_b;
    float2 va, vb;
    Unword(a, rank_a, va);
    Unword(b, rank_b, vb);
    float2 v = 0.0f;
    float share = k.x;
    if (a != 0u && b != 0u)
    {
        if (length(va - vb) <= 1.0f + 0.1f * max(length(va), length(vb)))
        {
            v = lerp(va, vb, k.x);
        }
        else
        {
            const bool first = rank_a >= rank_b;
            v = first ? va : vb;
            // The other frame shows something else here. If that is only a neighbour's word, or a block that was
            // not found, it does not show this piece at all.
            if (((first ? rank_b : rank_a) >> 6) < 3u) share = first ? 0.0f : 1.0f;
        }
    }
    else if (a != 0u) { v = va; share = 0.0f; }
    else if (b != 0u) { v = vb; share = 1.0f; }
    if (o.z > 0.5f)
    {
        // What a place says is one movement for all of it - and a place holds the thing and what is behind it
        // (a post and the wall beside it, a mark of the HUD and the street around it). The other word a place
        // may go by: how the picture at large moves there - where the two frames then show the same, and under
        // the place's own word clearly do not. Asked for the place as a whole - at the middles of its four
        // texels, in the two frames' own colours - so that the pixels of a place get one answer (asked of each
        // pixel by itself, one in a few gets the other, and stands alone among them). Colours, not brightness:
        // two things of different colour and the same brightness are what the search itself takes for each
        // other, and here is where that is put right.
        const float2 middle = id.xy * 2.0f + 1.0f;
        const float2 large = t3.SampleLevel(lin, middle * inv_a, 0).xy, off = large - v;
        if (dot(off, off) > o.w)
        {
            float own_apart = 0.0f, large_apart = 0.0f;
            for (int j = 0; j < 2; ++j)
                for (int i = 0; i < 2; ++i)
                {
                    const float2 at = middle + float2(i, j) - 0.5f;
                    own_apart += dot(abs(t0.SampleLevel(lin, (at - k.x * v) * inv_a, 0).rgb - t1.SampleLevel(lin, (at + (1.0f - k.x) * v) * inv_a, 0).rgb), kLuma);
                    large_apart += dot(abs(t0.SampleLevel(lin, (at - k.x * large) * inv_a, 0).rgb - t1.SampleLevel(lin, (at + (1.0f - k.x) * large) * inv_a, 0).rgb), kLuma);
                }
            if (large_apart * 0.25f < own_apart * 0.25f * m.y - m.x) { v = large; share = k.x; }
        }
    }
    out0[id.xy] = float4(v, share, 0.0f);
}

// How far a place's word is from the words of the eight places around it, texels - the largest - or 8 where one
// of them is shown by one frame only and the place by both. t0: what Resolve wrote; written: the same, with that
// beside it. m.zw: the last block.
// SMFG 1.1: a place whose word stands alone - seven or more of the eight around agree with each other (within
// k.x texels and k.y of their size) and it is further than that from them - takes theirs: one block that found
// the wrong place (a piece of tree in the sky) was drawn as a square of picture where it does not belong. A lamp
// post one place wide keeps its own: the places above and below it say the same as it does. k.x 0: not asked.
[numthreads(8, 8, 1)]
void EdgeMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    float4 own = t0.Load(int3(id.xy, 0));
    if (k.x > 0.0f)
    {
        float2 around[8];
        int count = 0;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
                if (x != 0 || y != 0)
                    around[count++] = t0.Load(int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(m.zw)), 0)).xy;
        // The middle of the eight, each way (the fourth and fifth of eight, sorted, averaged).
        float2 middle = 0.0f;
        for (int way = 0; way < 2; ++way)
        {
            float lo = 1e9f, hi = -1e9f;
            for (int i = 0; i < 8; ++i)
            {
                const float v = way == 0 ? around[i].x : around[i].y;
                int below = 0, same = 0;
                for (int j = 0; j < 8; ++j) { const float w = way == 0 ? around[j].x : around[j].y; below += w < v ? 1 : 0; same += w == v ? 1 : 0; }
                if (below <= 3 && below + same > 3) lo = min(lo, v);
                if (below <= 4 && below + same > 4) hi = max(hi, v);
            }
            const float mid = 0.5f * (lo + hi);
            if (way == 0) middle.x = mid; else middle.y = mid;
        }
        const float near = k.x + k.y * length(middle);
        int agree = 0;
        for (int i = 0; i < 8; ++i) agree += length(around[i] - middle) <= near ? 1 : 0;
        if (agree >= 7 && length(own.xy - middle) > near) own.xy = middle;
    }
    if (k.z > 0.0f)
    {
        // Round 39, fluid: every place's word the mean of the words of the twenty-five places around it, each
        // counted by how near its word is to the place's own (within k.z texels and k.w of its size: a car's word
        // beside the road's counts for next to nothing, so an edge stays one) and by whether both frames show it
        // (a word one frame alone shows counts less). Words that went their own way by a place or two - the
        // squares - come out as the field around them; the steps between places are gone.
        const float2 self = own.xy;
        const float spread = k.z + k.w * length(self);
        float2 sum = 0.0f;
        float weight = 0.0f;
        for (int y = -2; y <= 2; ++y)
            for (int x = -2; x <= 2; ++x)
            {
                const float4 other = t0.Load(int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(m.zw)), 0));
                const float2 d = other.xy - self;
                const float both = other.z > 0.001f && other.z < 0.999f ? 1.0f : 0.35f;
                const float w = exp(-dot(d, d) / (2.0f * spread * spread)) * both * ((abs(x) == 2 || abs(y) == 2) ? 0.5f : 1.0f);
                sum += w * other.xy;
                weight += w;
            }
        own.xy = sum / max(weight, 1e-6f);
    }
    float most = 0.0f;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const float4 other = t0.Load(int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(m.zw)), 0));
            most = max(most, max(length(other.xy - own.xy), abs(other.z - own.z) > 0.5f ? 8.0f : 0.0f));
        }
    if (q.x > 0.5f)
    {
        // Round 62: the pair's correction at the picture's own size (AlignMain), the mean of the nine places' that
        // have one - one place's alone would move the texture by a part of a pixel against its neighbours'.
        float3 sum = 0.0f;
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
                sum += t1.Load(int3(clamp(int2(id.xy) + int2(x, y), int2(0, 0), int2(m.zw)), 0)).xyz;
        if (q.y > 0.5f) { const float4 one = t1.Load(int3(id.xy, 0)); if (one.z > 0.5f) own.xy += one.xy; }
        else if (sum.z > 0.5f) own.xy += sum.xy / sum.z;
    }
    out0[id.xy] = float4(own.xyz, most);
}


// Round 62, the "waves". A place's word is found to a part of a texel of the size the motion is looked for at - at
// "Flow" 35 a texel is three pixels of the picture - and a word half a pixel off lays the frame before's piece beside
// the frame after's, not on it: mixed, a fine texture (leaves, gravel, a net) loses its finest detail there and keeps
// it a few places on, where the words are right: patches of soft and sharp that go over it from frame to frame, the
// user's "waves". Here, once a pair, each place's word is put right at the picture's own size: the two frames each
// moved half the word's way (the moment one half), and the word moved until they lie on each other best over the
// six by six pixels around the place's middle (Lucas-Kanade, k.x steps) - where those pixels show something both
// ways (k.z: the smaller of their two strengths, for a cell of four pixels); at most k.y texels. t0, t1: the two
// frames; t2: the words (EdgeMain's, the moment one half). m.xy: a texel of the size the motion is looked for at, in
// pixels; inv_a: a pixel, as a share of the picture. Written: the correction (texels), 1 there is one (0 none).
static const int kAlign = 6;     // the window: so many cells of four pixels each way
float Bright(Texture2D<float4> t, float2 at) { return dot(t.SampleLevel(lin, at * inv_a, 0).rgb, kLuma); }

[numthreads(8, 8, 1)]
void AlignMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float2 middle = (id.xy + 0.5f) * inv_out / inv_a;   // pixels
    const float2 way = t2.Load(int3(id.xy, 0)).xy * m.xy;      // pixels
    const float2 most = k.y * m.xy;
    float2 d = 0.0f;
    bool any = false;
    for (int step = 0; step < (int)k.x; ++step)
    {
        const float2 half_way = 0.5f * (way + d);
        float a_row[kAlign + 1], b_row[kAlign + 1];
        [unroll] for (int i = 0; i <= kAlign; ++i)
        {
            const float2 at = middle + float2(i - 0.5f * kAlign, -0.5f * kAlign);
            a_row[i] = Bright(t0, at - half_way);
            b_row[i] = Bright(t1, at + half_way);
        }
        float sxx = 0.0f, syy = 0.0f, sxy = 0.0f, ex = 0.0f, ey = 0.0f;
        [loop] for (int j = 1; j <= kAlign; ++j)
        {
            float a_next[kAlign + 1], b_next[kAlign + 1];
            [unroll] for (int i = 0; i <= kAlign; ++i)
            {
                const float2 at = middle + float2(i - 0.5f * kAlign, j - 0.5f * kAlign);
                a_next[i] = Bright(t0, at - half_way);
                b_next[i] = Bright(t1, at + half_way);
            }
            [unroll] for (int c = 0; c < kAlign; ++c)
            {
                // A cell of four pixels: the two frames' mean slope across it, and how far apart they are in it.
                const float gx = 0.25f * (a_row[c + 1] - a_row[c] + a_next[c + 1] - a_next[c] + b_row[c + 1] - b_row[c] + b_next[c + 1] - b_next[c]);
                const float gy = 0.25f * (a_next[c] - a_row[c] + a_next[c + 1] - a_row[c + 1] + b_next[c] - b_row[c] + b_next[c + 1] - b_row[c + 1]);
                const float e = 0.25f * (a_row[c] + a_row[c + 1] + a_next[c] + a_next[c + 1] - b_row[c] - b_row[c + 1] - b_next[c] - b_next[c + 1]);
                sxx += gx * gx; syy += gy * gy; sxy += gx * gy;
                ex += gx * e; ey += gy * e;
            }
            [unroll] for (int i2 = 0; i2 <= kAlign; ++i2) { a_row[i2] = a_next[i2]; b_row[i2] = b_next[i2]; }
        }
        const float det = sxx * syy - sxy * sxy, trace = sxx + syy;
        const float weakest = 0.5f * (trace - sqrt(max(trace * trace - 4.0f * det, 0.0f)));
        if (weakest < k.z * kAlign * kAlign || det <= 0.0f) break;
        any = true;
        // The frame before read further back by half of it, the frame after further on: apart by e - g.d.
        d = clamp(d + float2(syy * ex - sxy * ey, sxx * ey - sxy * ex) / det, -most, most);
    }
    out0[id.xy] = any ? float4(d / m.xy, 1.0f, 0.0f) : 0.0f;
}


// ---- 7. draw

// Round 56: a frame read between its pixels - by Catmull-Rom (nine reads of the card's own filtering) where inv_a
// is its texel, plainly between the four nearest where it is 0 (as before). Read plainly, a frame moved by half a
// pixel loses its finest detail: SMFG's frames kept 42 to 86% of a real frame's (the finest changes' energy, the
// user's footage), the real frames between them all of theirs - detail coming and going four times out of five at
// x6, "waves" over the world.
float3 Between(Texture2D<float4> t, float2 uv)
{
    if (inv_a.x <= 0.0f) return t.SampleLevel(lin, uv, 0).rgb;
    const float2 size = 1.0f / inv_a;
    const float2 at = uv * size;
    const float2 one = floor(at - 0.5f) + 0.5f;
    const float2 f = at - one;
    const float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
    const float2 w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
    const float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f));
    const float2 w3 = f * f * (-0.5f + 0.5f * f);
    // Round 97 (what a frame in between costs the game - FIX PACING.md 1l): this read is two thirds of all the pass
    // reads, twice a pixel where both frames are mixed, and the pass is three fifths of a pair's work on the card.
    //  - A pixel that does not move is read at a pixel's own place: the nine reads give that pixel back, one does.
    //  - The four corner reads weigh a hundredth and a half of the whole at most (w0 and w3 are under 0.075 each,
    //    a corner their product): left out and the five others made to add up to one - five reads for nine, the
    //    picture the same to a few thousandths (tests\msmtruth.exe on every scene, before and after).
    // MSM_NINE (tests): the nine, as before.
    const float2 off = min(f, 1.0f - f);
    if (max(off.x, off.y) < 0.002f) return t.SampleLevel(lin, uv, 0).rgb;
    const float2 w12 = w1 + w2;
    const float2 p0 = (one - 1.0f) * inv_a, p3 = (one + 2.0f) * inv_a, p12 = (one + w2 / w12) * inv_a;
    float3 c = 0.0f;
#ifdef MSM_NINE
    c += t.SampleLevel(lin, float2(p0.x, p0.y), 0).rgb * w0.x * w0.y;
    c += t.SampleLevel(lin, float2(p12.x, p0.y), 0).rgb * w12.x * w0.y;
    c += t.SampleLevel(lin, float2(p3.x, p0.y), 0).rgb * w3.x * w0.y;
    c += t.SampleLevel(lin, float2(p0.x, p12.y), 0).rgb * w0.x * w12.y;
    c += t.SampleLevel(lin, float2(p12.x, p12.y), 0).rgb * w12.x * w12.y;
    c += t.SampleLevel(lin, float2(p3.x, p12.y), 0).rgb * w3.x * w12.y;
    c += t.SampleLevel(lin, float2(p0.x, p3.y), 0).rgb * w0.x * w3.y;
    c += t.SampleLevel(lin, float2(p12.x, p3.y), 0).rgb * w12.x * w3.y;
    c += t.SampleLevel(lin, float2(p3.x, p3.y), 0).rgb * w3.x * w3.y;
#else
    c += t.SampleLevel(lin, float2(p12.x, p0.y), 0).rgb * (w12.x * w0.y);
    c += t.SampleLevel(lin, float2(p0.x, p12.y), 0).rgb * (w0.x * w12.y);
    c += t.SampleLevel(lin, float2(p12.x, p12.y), 0).rgb * (w12.x * w12.y);
    c += t.SampleLevel(lin, float2(p3.x, p12.y), 0).rgb * (w3.x * w12.y);
    c += t.SampleLevel(lin, float2(p12.x, p3.y), 0).rgb * (w12.x * w3.y);
    c /= w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
#endif
    // (Round 86: not over 1 in linear HDR - r.y, the frames in half floats: there 1 is only the SDR white, and
    // saturate cut every light and bright sky of a scRGB game in each frame in between - tests\msmtruth.exe hdr=2:
    // 30% of the pixels off against 0.8% in SDR. Below 0 never.)
    [branch] if (r.y > 0.5f) return max(c, min(t.SampleLevel(lin, uv, 0).rgb, 0.0f));
    return saturate(c);
}

// Round 75, the halo: the frames read softened over so many pixels (WarpMain sets it for the pixel at hand; 0: read
// as they are). Four reads between pixels, half the reach each way: a little box.
static float g_soften = 0.0f;
// (1.1.4: how unsure the two frames must be before the halo softens them - WarpMain sets it from r.z, the tune's
// halo_unsure: 1 as round 75 set it.)
static float g_unsure = 1.0f;
float3 Softened(Texture2D<float4> t, float2 uv)
{
    const float2 d = 0.5f * g_soften * inv_out;
    return 0.25f * (t.SampleLevel(lin, uv + float2(-d.x, -d.y), 0).rgb + t.SampleLevel(lin, uv + float2(d.x, -d.y), 0).rgb +
                    t.SampleLevel(lin, uv + float2(-d.x, d.y), 0).rgb + t.SampleLevel(lin, uv + float2(d.x, d.y), 0).rgb);
}
// Round 76: and how sharply a pixel is read (Draw sets it from how far the pixel's word goes; 1: Between's sharp read,
// 0: plain). A game blurs what moves fast (GTA V's motion blur): there the true frame has no sharp edge, and the sharp
// read drew one - the jagged, "pixelated" look of a fast turn beside Lossless Scaling's.
static float g_sharp = 1.0f;
float3 Take(Texture2D<float4> t, float2 uv)
{
    if (g_soften > 0.5f) return Softened(t, uv);
    if (g_sharp >= 0.999f) return Between(t, uv);
    const float3 plain = t.SampleLevel(lin, uv, 0).rgb;
    return g_sharp <= 0.001f ? plain : lerp(plain, Between(t, uv), g_sharp);
}

// A pixel of the frame in between under one word r (the movement, the frame after's share): from the two frames,
// a mark never taken for the picture sought. The rest of WarpMain's own numbers as it has them.
float3 Draw(uint2 id, float2 uv, float4 r)
{
    const float2 pixels = r.xy * k.yz;                    // the movement, pixels of the picture
    const float2 uv_a = uv - k.x * pixels * inv_out, uv_b = uv + (1.0f - k.x) * pixels * inv_out;
    // (Round 76, fluid only - o.z, its sharp_fast: read plainly from so many pixels of movement a pair on, sharply up
    // to half of it.)
    if (n.y > 0.0f && o.z > 0.0f) g_sharp = 1.0f - smoothstep(0.5f * o.z, o.z, length(pixels));
    // Both frames show it: the nearer one's own pixels, unless the moment is half way. (Two real frames
    // laid over each other are never quite in register - and one frame read is half the work of two.)
    float share = o.y > o.x ? smoothstep(o.x, o.y, r.z) : r.z;
    bool rests = false;
    if (dot(pixels, pixels) > 0.5f)
    {
        // Taken from a mark: that is the read-out, not the piece of picture sought - the other frame gives it.
        const float2 size = 1.0f / inv_out;
        bool mark_a = false, mark_b = false;
        if (share < 1.0f) mark_a = (landed_a.Load(int3(int2(uv_a * size), 0)) & 128u) != 0u;
        if (share > 0.0f || mark_a) mark_b = (landed_a.Load(int3(int2(uv_b * size), 0)) & 128u) != 0u;
        if (mark_a && mark_b) rests = true;
        else if (mark_a) share = 1.0f;
        else if (mark_b) share = 0.0f;
    }
    // (Round 57, q.x: the nearer frame's own pixel there instead of the two mixed - mixed, a moving picture beside a
    // read-out came out as two of it laid over each other, a trail beside every piece of HUD (users' "laggy things
    // behind every UI thing"), the worse for Adaptive Motion Learning's read-outs, learnt in squares of six pixels.)
    if (rests) return q.x > 0.5f ? (k.x < 0.5f ? t0.Load(int3(id, 0)).rgb : t1.Load(int3(id, 0)).rgb)
                                 : lerp(t0.Load(int3(id, 0)).rgb, t1.Load(int3(id, 0)).rgb, k.x);
    // Round 53: is what each frame shows there going this way at all? A thing standing on the screen while the
    // picture behind it moves - the player's head in a turn - covers, in one of the frames, the piece of picture
    // that goes past it: the movement carried that frame's pixel of the head into the moving picture beside it
    // (users' "ghosting on heads", seen in their own GTA V footage: blots of the head's colour beside it). The
    // frame before's own word where the pixel is taken from (t4: its blocks, found) says where that pixel goes; if
    // it is found going clearly another way, it is not this piece of picture, and the frame after's is taken - and
    // the other way round (t5: the frame after's blocks, back).
    if (dot(pixels, pixels) > 0.5f && q.w > 0.0f)
    {
        const float2 blocks = m.xy;                     // the blocks across and down (the same grid as t4, t5)
        const float reach = max(1.5f, 0.3f * length(r.xy));
        // (What is wrong is a thing going clearly slower than the place - standing on the screen, as a head, a hand,
        // a weapon, the car from behind; in a turn too fast for the words they say anything, and switching frames
        // there only made the pieces sharper.)
        const float pace = length(r.xy);
        // (Round 75: away from where two movements meet - r.w, EdgeMain's - the four blocks around say what the one
        // does: asked of the one, as before, and the pass costs what it did.)
        if (q.w < 1.5f || r.w < 0.5f)
        {
            const float4 from_a = t4.Load(int3(clamp(int2(uv_a * blocks), int2(0, 0), int2(blocks) - 1), 0));
            const float4 from_b = t5.Load(int3(clamp(int2(uv_b * blocks), int2(0, 0), int2(blocks) - 1), 0));
            const bool wrong_a = from_a.z > 0.5f && length(from_a.xy - r.xy) > reach && length(from_a.xy) < 0.5f * pace;
            const bool wrong_b = from_b.z > 0.5f && length(from_b.xy + r.xy) > reach && length(from_b.xy) < 0.5f * pace;
            if (wrong_a && !wrong_b) share = 1.0f;
            else if (wrong_b && !wrong_a) share = 0.0f;
        }
        else
        {
            // Round 75 (q.w 2): the same asked of the four blocks around where each frame's pixel is taken from, each
            // by how near it is - the frame after's share goes over softly from one block to the next. Asked of the
            // one block the pixel falls in, it went over at the block's edge, and the pixels a wrong frame was taken
            // for came out as squares of it beside the player (the user's "pixelation" around the character, where
            // Lossless Scaling's frame shows a soft halo).
            const float2 ga = uv_a * blocks - 0.5f, gb = uv_b * blocks - 0.5f;
            const int2 fa = int2(floor(ga)), fb = int2(floor(gb));
            const float2 pa = ga - fa, pb = gb - fb;
            float wa = 0.0f, wb = 0.0f;
            [unroll] for (int c = 0; c < 4; ++c)
            {
                const int2 o2 = int2(c & 1, c >> 1);
                const float4 a = t4.Load(int3(clamp(fa + o2, int2(0, 0), int2(blocks) - 1), 0));
                const float4 b = t5.Load(int3(clamp(fb + o2, int2(0, 0), int2(blocks) - 1), 0));
                const float near_a = (o2.x ? pa.x : 1.0f - pa.x) * (o2.y ? pa.y : 1.0f - pa.y);
                const float near_b = (o2.x ? pb.x : 1.0f - pb.x) * (o2.y ? pb.y : 1.0f - pb.y);
                wa += (a.z > 0.5f && length(a.xy - r.xy) > reach && length(a.xy) < 0.5f * pace) ? near_a : 0.0f;
                wb += (b.z > 0.5f && length(b.xy + r.xy) > reach && length(b.xy) < 0.5f * pace) ? near_b : 0.0f;
            }
            share = saturate(share + (1.0f - share) * wa * (1.0f - wb) - share * wb * (1.0f - wa));
        }
    }
    // (Round 109: never a frame read off its picture when the other has it on screen - a clamped sample is its edge's column drawn out.)
    const bool in_a = all(uv_a >= 0.0f) && all(uv_a <= 1.0f);
    const bool in_b = all(uv_b >= 0.0f) && all(uv_b <= 1.0f);
    if (!in_a && in_b) share = 1.0f;
    else if (!in_b && in_a) share = 0.0f;
    // Round 75, the halo (n.x: pixels at most). Two frames that do not show the same there, mixed because nothing said
    // which one is right - beside the player in a turn, where the world was behind him in one of them - are read
    // softened, so far as they are mixed: a soft halo, as Lossless Scaling's frame has there, not a trace of his colour
    // with sharp edges (measured on the user's five games' footage, where two movements meet: false edges 10 to 21%
    // fewer, the error the same or less). Only where the field says two movements meet (r.w: how far the words of the
    // places around are from each other, texels - EdgeMain): elsewhere two frames a part of a pixel out of register
    // softened a texture that was right, and every pixel paid for asking.
    const float meets = n.x > 0.0f ? smoothstep(0.5f, 2.0f, r.w) : 0.0f;
    if (meets > 0.0f && share > 0.0f && share < 1.0f && dot(pixels, pixels) > 0.5f)
    {
        const float unsure = smoothstep(0.04f * g_unsure, 0.10f * g_unsure, dot(abs(t0.SampleLevel(lin, uv_a, 0).rgb - t1.SampleLevel(lin, uv_b, 0).rgb), kLuma));
        g_soften = max(g_soften, n.x * meets * unsure * (1.0f - abs(2.0f * share - 1.0f)));
    }
    if (share <= 0.0f) return Take(t0, uv_a);
    if (share >= 1.0f) return Take(t1, uv_b);
    const float3 from_a = Take(t0, uv_a), from_b = Take(t1, uv_b);
    // They do not show the same: nearer to the nearer one, not a double picture.
    share = lerp(share, step(0.5f, share), saturate((dot(abs(from_a - from_b), kLuma) - n.z) * n.w));
    return lerp(from_a, from_b, share);
}


// t0: the frame before, t1: the frame after, t2: what Resolve wrote, and how far each place's word is from its
// neighbours' (EdgeMain); landed_a: the marks. k.x: the moment; k.yz: a texel of the size the motion is looked
// for at, in pixels. n.z, n.w: the two frames this far apart at a pixel (n.z) lean to the nearer one, wholly
// from n.z + 1 / n.w on. o.x, o.y: the frame after's share of a pixel both show is none up to o.x of the way
// and all from o.y on. m.xy: the places across and down; o.z: places whose words are further apart than this
// (texels) are not mixed; o.w: what a word shown by one frame only counts as, the two frames' difference under
// the others being what they count as; m.z: by how much the nearer place's word is taken first; m.w: the two
// frames within this of each other under the words mixed, and mixed they stay.
[numthreads(8, 8, 1)]
void WarpMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    g_unsure = max(r.z, 0.01f);
    const float2 uv = (id.xy + 0.5f) * inv_out;
    float3 colour;
    // Round 41: a mark - a read-out, learnt or seen - is held as the frame before has it only where the frame
    // after has it the same (k.w: how near, brightness). A read-out stands still from one frame to the next; a
    // piece of a wall or a tree taken for one (Adaptive Motion Learning's read-outs, learnt wrongly) does not, and
    // is drawn as the rest of the picture is - not a square standing while everything around it moves.
    bool held = (landed_a.Load(int3(id.xy, 0)) & 128u) != 0u;
    if (held && k.w > 0.0f) held = dot(abs(t0.Load(int3(id.xy, 0)).rgb - t1.Load(int3(id.xy, 0)).rgb), kLuma) <= k.w || ShapeStays(int2(id.xy));
    if (held)
    {
        // (Both frames where it is, by the moment: a read-out one sees through shows the picture behind it changing.)
        colour = lerp(t0.Load(int3(id.xy, 0)).rgb, t1.Load(int3(id.xy, 0)).rgb, k.x);
    }
    else
    {
        float4 r = t2.SampleLevel(lin, uv, 0);
        if (n.y > 0.0f)
        {
            // Round 39, fluid: no word picked whole at an edge, no frame taken alone where they differ - the field
            // (made smooth by EdgeMain) as it is, between places as well, and the two frames mixed by the moment
            // and by which shows the place (n.w is 0 then: no step to the nearer frame). What it cannot tell comes
            // out as a soft trace, as Lossless Scaling's does - never a square.
            // (One drawing in the loop below for all: four drawings written out made the pass's code - and the
            // registers it holds - so large that every pixel paid for them, and a fast turn, where most places are
            // an edge, cost the game frames - the user's "lag and drops in a fast turn" of round 69.)
            float4 words[4];
            float ws[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
            float shown_edge = 0.0f, shown_fit = -1.0f;       // (MSM_SHOW, tests only)
            words[0] = r; words[1] = r; words[2] = r; words[3] = r;
            if (q.y > 0.0f && r.w > q.y)
            {
                // Round 68: where the words of places side by side are far apart - the player in a fast turn, a few
                // dozen pixels a pair, beside the world going by four hundred - the field read between the places
                // says a movement neither has (a hundred, two hundred and fifty), and the pixels drawn by it are
                // taken from somewhere along the way: blots of the picture behind bitten into the player's back and
                // arm, pieces of the player in the world beside. There, each of the four places' own word draws
                // the pixel, weighed by how near the place is and how well the two frames agree under it (q.z: how
                // fast a word's weight falls off with how badly it fits) - mixed where they fit alike, soft, never
                // a square.
                const float2 at = uv * m.xy - 0.5f;
                const int2 first = int2(floor(at));
                const float2 part = at - first;
                float4 near_words[4];
                float slowest = 1e9f, fastest = 0.0f;
                [unroll] for (int c0 = 0; c0 < 4; ++c0)
                {
                    near_words[c0] = t2.Load(int3(clamp(first + int2(c0 & 1, c0 >> 1), int2(0, 0), int2(m.xy) - 1), 0));
                    slowest = min(slowest, length(near_words[c0].xy));
                    fastest = max(fastest, length(near_words[c0].xy));
                }
                // (Round 69: only where one of the four goes at half the pace of another or less - a thing slow on the
                // screen beside a world going by: the player's edge. (Asked of the sixteen around, the field's slope
                // beside it too: the player a little better, a fast turn's pair 2 ms dearer at x6 - not taken.)
                // In a fast turn's world itself the words all go far and differ by chance; asked there, nearly every
                // pixel was drawn four times and a pair cost twice as much - the user's "lag and drops in a fast turn".)
                if (slowest <= 0.5f * fastest)
                {
                    float fits[4], least = 1e9f;
                    [unroll] for (int c = 0; c < 4; ++c)
                    {
                        words[c] = near_words[c];
                        const float2 way = words[c].xy * k.yz * inv_out;
                        fits[c] = dot(abs(t0.SampleLevel(lin, uv - k.x * way, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * way, 0).rgb), kLuma);
                        least = min(least, fits[c]);
                    }
                    // Round 75, the halo (n.x: pixels at most). Beside the player in a turn the blocks that hold a piece
                    // of his outline took his word, and the world shows itself there in one of the two frames only:
                    // no word fits those pixels, and whichever is drawn, a torn piece of him or of the world comes out -
                    // the user's "pixelation" around the character, where Lossless Scaling's frame has a soft halo.
                    // Where even the best of the four fits badly, the two frames are read softened, over so many
                    // pixels as it fits badly: a soft halo, never a sharp piece. (The player himself fits his word:
                    // left sharp.)
                    if (n.x > 0.0f) g_soften = n.x * saturate((least - 0.03f * g_unsure) * 8.0f / g_unsure);
                    shown_edge = 1.0f; shown_fit = least;
                    [unroll] for (int c2 = 0; c2 < 4; ++c2)
                    {
                        const float near = ((c2 & 1) ? part.x : 1.0f - part.x) * ((c2 & 2) ? part.y : 1.0f - part.y);
                        ws[c2] = (near + 0.05f) * exp(-(fits[c2] - least) * q.z);
                    }
                }
            }
            float3 sum = 0.0f;
            float weight = 0.0f;
            [loop] for (int c4 = 0; c4 < 4; ++c4)
            {
                if (ws[c4] <= 0.0f) continue;
                sum += ws[c4] * Draw(id.xy, uv, words[c4]);
                weight += ws[c4];
            }
#ifdef MSM_SHOW
            // (Tests only - tests\msmdata.exe with SM_MSM_SHOW=1: what drew each pixel instead of it. Red: the four words of
            // fluid_edge; green: how badly the best word fits (x8); blue: how far the halo softened it.)
            if (shown_fit < 0.0f) { const float2 way = r.xy * k.yz * inv_out; shown_fit = dot(abs(t0.SampleLevel(lin, uv - k.x * way, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * way, 0).rgb), kLuma); }
            out0[id.xy] = float4(shown_edge, saturate(shown_fit * 8.0f), n.x > 0.0f ? g_soften / n.x : 0.0f, 1.0f);
            return;
#endif
            float3 drawn = sum / weight;
            // Round 84, the fallback (o.w; m.z, m.w): how badly the two frames agree along the best word here - the one
            // the edge mix found (shown_fit), else the place's own. Badly: the pixel goes over to the two frames mixed
            // at their own place, by the moment - a soft trace where the movement found is wrong, never a piece of
            // the picture pulled the wrong way.
            if (o.w > 0.0f)
            {
                float bad = shown_fit;
                if (bad < 0.0f)
                {
                    const float2 way = r.xy * k.yz * inv_out;
                    bad = dot(abs(t0.SampleLevel(lin, uv - k.x * way, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * way, 0).rgb), kLuma);
                }
                const float over = o.w * smoothstep(m.z, m.w, bad);
                if (over > 0.0f) drawn = lerp(drawn, lerp(t0.SampleLevel(lin, uv, 0).rgb, t1.SampleLevel(lin, uv, 0).rgb, k.x), over);
            }
            out0[id.xy] = float4(drawn, 1.0f);
            return;
        }
        if (r.w > o.z)
        {
            // The places around do not say the same. Where the two real frames show the same under their words
            // mixed, mixed they stay: a soft road, a hillside, where the words differ because nothing there
            // tells them apart - taken one by one such a place came out as a patchwork of little squares.
            // Where they do not - an edge - one of the four words, whole: the one under which the two frames
            // show the same here (the nearer place's where they fit alike).
            const float2 mixed = r.xy * k.yz * inv_out;
            const float fits_mixed = dot(abs(t0.SampleLevel(lin, uv - k.x * mixed, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * mixed, 0).rgb), kLuma);
            if (fits_mixed > m.w && n.x > 0.0f)
            {
                // SMFG 1.1. Not one of the four words whole - that drew the edge of a thing in steps of a place,
                // and where none of them fitted, a square of picture from somewhere else. Each word's own pixel,
                // weighed by how near the place is and how well the two frames agree under it: where one fits
                // clearly best it is that one's, where they fit alike they are mixed - soft, as an eye takes a
                // fast edge, and never a square. n.x: how fast a word's weight falls off with how badly it fits.
                const float2 at = uv * m.xy - 0.5f;
                const int2 first = int2(floor(at));
                const float2 part = at - first;
                float4 words[4];
                float fits[4], least = 1e9f;
                for (int j = 0; j < 2; ++j)
                    for (int i = 0; i < 2; ++i)
                    {
                        const int c = j * 2 + i;
                        words[c] = t2.Load(int3(clamp(first + int2(i, j), int2(0, 0), int2(m.xy) - 1), 0));
                        const float2 way = words[c].xy * k.yz * inv_out;
                        fits[c] = o.w;
                        if (words[c].z > 0.001f && words[c].z < 0.999f)
                            fits[c] = dot(abs(t0.SampleLevel(lin, uv - k.x * way, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * way, 0).rgb), kLuma);
                        least = min(least, fits[c]);
                    }
                float3 sum = 0.0f;
                float weight = 0.0f;
                for (int c2 = 0; c2 < 4; ++c2)
                {
                    const float near = ((c2 & 1) ? part.x : 1.0f - part.x) * ((c2 & 2) ? part.y : 1.0f - part.y);
                    const float w = (near + 0.05f) * exp(-(fits[c2] - least) * n.x);
                    sum += w * Draw(id.xy, uv, words[c2]);
                    weight += w;
                }
                out0[id.xy] = float4(sum / max(weight, 1e-6f), 1.0f);
                return;
            }
            if (fits_mixed > m.w)
            {
                const float2 at = uv * m.xy - 0.5f;
                const int2 first = int2(floor(at));
                const float2 part = at - first;
                float least = fits_mixed;
                for (int j = 0; j < 2; ++j)
                    for (int i = 0; i < 2; ++i)
                    {
                        const float4 word = t2.Load(int3(clamp(first + int2(i, j), int2(0, 0), int2(m.xy) - 1), 0));
                        const float2 way = word.xy * k.yz * inv_out;
                        float fits = o.w;
                        if (word.z > 0.001f && word.z < 0.999f)
                            fits = dot(abs(t0.SampleLevel(lin, uv - k.x * way, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * way, 0).rgb), kLuma);
                        fits -= m.z * (i ? part.x : 1.0f - part.x) * (j ? part.y : 1.0f - part.y);
                        if (fits < least) { least = fits; r = word; }
                    }
            }
        }
        colour = Draw(id.xy, uv, r);
        if (n.x > 0.0f && r.z > 0.001f && r.z < 0.999f)
        {
            // SMFG 1.1. A group of places can agree on a wrong word - leaves that found the wrong leaves, and
            // the square of tree they carry lands in the sky; the road's word over the player's own car. Where
            // the two frames do not show the same under the place's word, the picture at large's word there
            // (t3: what most around do) is asked too, and the two pixels are mixed by how well each fits.
            const float2 own = r.xy * k.yz * inv_out;
            const float fits_own = dot(abs(t0.SampleLevel(lin, uv - k.x * own, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * own, 0).rgb), kLuma);
            if (fits_own > m.w)
            {
                const float4 large = float4(t3.SampleLevel(lin, uv, 0).xy, r.z, 0.0f);
                const float2 way = large.xy * k.yz * inv_out;
                const float fits_large = dot(abs(t0.SampleLevel(lin, uv - k.x * way, 0).rgb - t1.SampleLevel(lin, uv + (1.0f - k.x) * way, 0).rgb), kLuma);
                if (fits_large < fits_own)
                {
                    const float w = exp(-(fits_own - fits_large) * n.x);       // 1: alike, 0: the picture's clearly
                    colour = lerp(Draw(id.xy, uv, large), colour, w);
                }
            }
        }
    }
    out0[id.xy] = float4(colour, 1.0f);
}


// ---- 8. the light form (1.1.5, after the study of 2026-12-23: ai learning\smfg-study\RESULTS.md)
//
// What the study found: the search finds the right words, but the CHOICE among them was poor (told by the true frame
// which of its own five words to take, SMFG gains 1.2 dB); two thirds (x4) to nine tenths (x12) of a pair's time went
// into WarpMain, whose choices at every pixel gave nothing over a plain mix but fewer false edges; and the curled
// outlines came of the field read between places that do not agree. So, in place of 5, 6 and 7:
//   - each place's word is chosen ONCE a pair, by the picture: the one under which the two frames show the same at the
//     moment half way (PickMain, asked of the frames at half their size), then settled with the words around it
//     (SettleMain) and freed of words that stand alone (MeetMain);
//   - every frame in between of the pair is drawn by ONE pass. Where the places agree both frames are read sharply, by
//     two reads each instead of five (CurveMain); where they do not, the nine words around each draw the pixel and the
//     nine pictures are mixed by a quadratic spline: no square, no curl;
//   - the marks are looked at only in the tiles of sixteen by sixteen pixels that have one or draw from one: FlagMain
//     makes two lists of tiles, the card draws each by its own count (Light..Main, Marked..Main).
// The marks themselves go by the chosen word (MarkLightMain).

Texture2D<float4> bends_a : register(t8);           // how the frame before bends (CurveMain), and the frame after
Texture2D<float4> bends_b : register(t9);
ByteAddressBuffer tiles_in : register(t10);         // FlagMain's two lists, read
RWByteAddressBuffer tiles_out : register(u2);       // ... and written
[[vk::image_format("unknown")]] RWTexture2D<float4> outs[5] : register(u3);        // the pair's frames in between

// A real frame at half its size: what the words are asked of (a quarter of the memory read).
[numthreads(8, 8, 1)]
void SmallMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    out0[id.xy] = float4(Seen(t0.SampleLevel(lin, (id.xy + 0.5f) * inv_out, 0).rgb), 1.0f);
}

// How a real frame's brightness bends at each pixel, across and down: half its second difference. Catmull-Rom's reading of a
// row at f between two pixels is the plain reading less f (1 - f) of this read the same way - so a frame is read as sharply as
// Between does it by two plain reads for five.
float2 Bend(Texture2D<float4> t, int2 p, float3 own)
{
    const int2 last = int2(1.0f / inv_out + 0.5f) - 1;
    const float c = dot(own, kLuma);
    const float left = dot(t.Load(int3(max(p.x - 1, 0), p.y, 0)).rgb, kLuma), right = dot(t.Load(int3(min(p.x + 1, last.x), p.y, 0)).rgb, kLuma);
    const float up = dot(t.Load(int3(p.x, max(p.y - 1, 0), 0)).rgb, kLuma), down = dot(t.Load(int3(p.x, min(p.y + 1, last.y), 0)).rgb, kLuma);
    return float2(0.5f * (left + right) - c, 0.5f * (up + down) - c);
}
[numthreads(8, 8, 1)]
void CurveMain(uint3 id : SV_DispatchThreadID) {
    MsmNumbersIn(); out0[id.xy] = float4(Bend(t0, int2(id.xy), t0.Load(int3(id.xy, 0)).rgb), 0.0f, 0.0f); }

// How well a word fits a place: the two frames (t0, t1, at half their size), each moved half the word's way, compared at
// thirteen points over m.x pixels each way. n.x: from here on nothing fits - and what the places around say decides.
static const float2 kAsk[13] = {
    float2(0, 0), float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, 1), float2(-1, 0), float2(1, 0), float2(0, -1), float2(0, 1),
    float2(-0.5f, -0.5f), float2(0.5f, -0.5f), float2(-0.5f, 0.5f), float2(0.5f, 0.5f) };
float Fits(float2 middle, float2 word)
{
    const float2 way = 0.5f * word * k.yz, a = (middle - way) * inv_a, b = (middle + way) * inv_a, step_ = m.x * inv_a;
    float3 sum = 0.0f;
    [unroll] for (uint i = 0; i < 13; ++i) sum += abs(t0.SampleLevel(lin, a + kAsk[i] * step_, 0).rgb - t1.SampleLevel(lin, b + kAsk[i] * step_, 0).rgb);
    return min(dot(sum, 1.0f / 39.0f), n.x);
}
bool Near(float2 x, float2 y, float by) { const float2 d = abs(x - y); return max(d.x, d.y) <= by; }

// A place's word, of those it may have: the two ways' mean, the way forward, the way back, the picture at large's, none, and
// the pair before's (o.x 1) - the one it had here, and the one of the place this piece of picture was at then. t2, t3: the
// blocks each way, t4: the picture at large, t5: the pair before's words. inv_a: a pixel of the frames; k.yz: a texel of the
// search in pixels; k.w: words within this are one; m.y: what a texel away from the first word costs; m.z: the two ways within this
// of each other - nothing asked. Written: the word, and how well it fits (-1: not asked).
[numthreads(8, 8, 1)]
void PickMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int3 at = int3(id.xy, 0);
    const float2 uv = (id.xy + 0.5f) * inv_out, middle = uv / inv_a;
    const float4 f = t2.Load(at), b = t3.Load(at);
    const bool in_f = f.z > 0.5f, in_b = b.z > 0.5f;
    const bool both = in_f && in_b && length(f.xy + b.xy) <= 1.0f + 0.2f * length(f.xy);
    const float2 mean = 0.5f * (f.xy - b.xy);
    float2 words[7];
    words[0] = both ? mean : (in_f && !in_b) ? f.xy : (in_b && !in_f) ? -b.xy : mean;
    words[1] = f.xy; words[2] = -b.xy; words[3] = t4.SampleLevel(lin, uv, 0).xy; words[4] = 0.0f;
    words[5] = o.x > 0.5f ? t5.Load(at).xy : words[0];
    words[6] = o.x > 0.5f ? t5.SampleLevel(lin, uv - words[5] * 0.5f * inv_out, 0).xy : words[0];
    const float2 first = words[0];
    if (Near(words[1], first, m.z) && Near(words[2], first, m.z)) { out0[id.xy] = float4(first, -1.0f, 0.0f); return; }
    uint count = 1;
    [unroll] for (uint i = 1; i < 7; ++i)
    {
        bool seen = false;
        [unroll] for (uint j = 0; j < i; ++j) seen = seen || (j < count && Near(words[i], words[j], k.w));
        if (!seen) { words[count] = words[i]; ++count; }
    }
    float least = 1e9f, fit = -1.0f;
    float2 best = first;
    [loop] for (uint i2 = 0; i2 < count; ++i2)
    {
        const float e = Fits(middle, words[i2]), cost = e + m.y * min(length(words[i2] - first), 12.0f);
        if (cost < least) { least = cost; best = words[i2]; fit = e; }
    }
    out0[id.xy] = float4(best, fit, 0.0f);
}


// A place takes a word of those around it where the picture fits it as well and it stands nearer to them all. Asked: its own,
// the mean of those like it (within m.z), and of the others the two nearest to all nine. m.y: what a texel away from the nine
// costs (their mean). t2: the words as PickMain or the round before left them.
[numthreads(8, 8, 1)]
void SettleMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int2 last = int2(1.0f / inv_out + 0.5f) - 1;
    const float2 middle = (id.xy + 0.5f) * inv_out / inv_a;
    float2 words[9];
    const float4 own = t2.Load(int3(id.xy, 0));
    words[0] = own.xy;
    float2 mean = own.xy;
    float like = 1.0f;
    [unroll] for (int c = 0; c < 8; ++c)
    {
        const int g = c < 4 ? c : c + 1;
        words[c + 1] = t2.Load(int3(clamp(int2(id.xy) + int2(g % 3 - 1, g / 3 - 1), int2(0, 0), last), 0)).xy;
        if (Near(words[c + 1], own.xy, m.z)) { mean += words[c + 1]; like += 1.0f; }
    }
    mean /= like;
    float2 asked[4];
    float away[4] = { 0.0f, 1e9f, 1e9f, 1e9f };
    uint count = 1;
    asked[0] = own.xy; asked[1] = asked[2] = asked[3] = 0.0f;
    [unroll] for (uint j = 0; j < 9; ++j) away[0] += min(length(own.xy - words[j]), 12.0f);
    if (like < 8.5f)
    {
        float2 one = 0.0f, two = 0.0f;
        float d1 = 1e9f, d2 = 1e9f, all_[9];
        [unroll] for (uint i = 1; i < 9; ++i)
        {
            float d = 0.0f;
            [unroll] for (uint j2 = 0; j2 < 9; ++j2) d += min(length(words[i] - words[j2]), 12.0f);
            all_[i] = Near(words[i], own.xy, m.z) ? 1e9f : d;
            if (all_[i] < d1) { d1 = all_[i]; one = words[i]; }
        }
        [unroll] for (uint i3 = 1; i3 < 9; ++i3) if (all_[i3] < d2 && !Near(words[i3], one, m.z)) { d2 = all_[i3]; two = words[i3]; }
        if (d1 < 1e8f) { asked[count] = one; away[count] = d1; ++count; }
        if (d2 < 1e8f) { asked[count] = two; away[count] = d2; ++count; }
    }
    if (!Near(mean, own.xy, 0.05f))
    {
        float d = 0.0f;
        [unroll] for (uint j3 = 0; j3 < 9; ++j3) d += min(length(mean - words[j3]), 12.0f);
        asked[count] = mean; away[count] = d; ++count;
    }
    if (count == 1) { out0[id.xy] = own; return; }
    float least = 1e9f, fit = -1.0f;
    float2 best = own.xy;
    [loop] for (uint i2 = 0; i2 < count; ++i2)
    {
        const float e = (i2 == 0 && own.z >= 0.0f) ? own.z : Fits(middle, asked[i2]), cost = e + m.y * away[i2] / 9.0f;
        if (cost < least) { least = cost; best = asked[i2]; fit = e; }
    }
    out0[id.xy] = float4(best, fit, 0.0f);
}

// A word alone among words that agree takes theirs (the middle of the eight, each way; within k.x texels and k.y of its size is
// with them; five of the eight agree). Written beside each word: how far it is from the words around it - where two movements meet.
void Order(inout float2 x, inout float2 y) { const float2 l = min(x, y); y = max(x, y); x = l; }
[numthreads(8, 8, 1)]
void MeetMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const int2 last = int2(1.0f / inv_out + 0.5f) - 1;
    const float4 own = t2.Load(int3(id.xy, 0));
    float2 v[8], e[8];
    [unroll] for (int c = 0; c < 8; ++c)
    {
        const int g = c < 4 ? c : c + 1;
        e[c] = v[c] = t2.Load(int3(clamp(int2(id.xy) + int2(g % 3 - 1, g / 3 - 1), int2(0, 0), last), 0)).xy;
    }
    [unroll] for (int turn = 0; turn < 4; ++turn) { Order(e[0], e[1]); Order(e[2], e[3]); Order(e[4], e[5]); Order(e[6], e[7]); Order(e[1], e[2]); Order(e[3], e[4]); Order(e[5], e[6]); }
    const float2 middle = 0.5f * (e[3] + e[4]);
    const float within = k.x + k.y * length(middle);
    float agree = 0.0f;
    [unroll] for (int c2 = 0; c2 < 8; ++c2) agree += length(v[c2] - middle) <= within ? 1.0f : 0.0f;
    const float2 word = (agree >= 5.0f && length(own.xy - middle) > within) ? middle : own.xy;
    float far = 0.0f;
    [unroll] for (int c3 = 0; c3 < 8; ++c3) { const float2 d = v[c3] - word; far = max(far, dot(d, d)); }
    out0[id.xy] = float4(word, own.z, sqrt(far));
}

[numthreads(8, 8, 1)]
void WipeMain(uint3 id : SV_DispatchThreadID) {
    MsmNumbersIn(); out0[id.xy] = 0.0f; }

// MarkMain by the chosen word (t2) in place of one each way, the ways looked along in the frames at half their size (t3 before,
// t5 after) - and ShapeStays by how the frames bend: a pixel against the four around it is half of how it bends both ways. The
// frame after's bends are made here on the way (outs[0]; CurveMain's own pass is only for a frame that had no pair before it, or
// no marks): 0.31 -> 0.25 ms for the two. out0: the tiles of sixteen by sixteen pixels that have a mark (wiped before).
bool ChangedSmall(float2 uv, float2 word, float3 seen)
{
    const float2 way = word * inv_out;
    return Most(abs(t5.SampleLevel(lin, uv + way, 0).rgb - seen)) >= n.y || Most(abs(t3.SampleLevel(lin, uv - way, 0).rgb - seen)) >= n.y ||
           Most(abs(t5.SampleLevel(lin, uv + 0.5f * way, 0).rgb - seen)) >= n.y || Most(abs(t3.SampleLevel(lin, uv - 0.5f * way, 0).rgb - seen)) >= n.y;
}
bool ShapeSame(float2 a, float2 b)
{
    const float e0 = 0.5f * (a.x + a.y), e1 = 0.5f * (b.x + b.y);
    return abs(e0) > 0.1f && abs(e1) > 0.1f && abs(e0 - e1) < 0.15f * max(abs(e0), abs(e1));
}
bool ShapeKept(int2 p) { return ShapeSame(bends_a.Load(int3(p, 0)).xy, bends_b.Load(int3(p, 0)).xy); }
[numthreads(8, 8, 1)]
void MarkLightMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const float3 now = t1.Load(int3(id.xy, 0)).rgb, a = Seen(t0.Load(int3(id.xy, 0)).rgb), b = Seen(now);
    const float2 bend = Bend(t1, int2(id.xy), now);
    outs[0][id.xy] = float4(bend, 0.0f, 0.0f);
    const uint was = landed_a.Load(int3(id.xy, 0)), learnt = was & 64u;
    uint count = learnt != 0u ? (was & 63u) : 0u;
    if (Most(abs(a - b)) < n.x || ShapeSame(bends_a.Load(int3(id.xy, 0)).xy, bend))
    {
        count = was & 63u;
        const float2 uv = (id.xy + 0.5f) * inv_out;
        const float2 own = t2.SampleLevel(lin, uv, 0).xy * k.yz, large = t4.SampleLevel(lin, uv, 0).xy * k.yz;
        const bool tries_own = dot(own, own) >= m.x * m.x, tries_large = dot(large, large) >= m.x * m.x && dot(large - own, large - own) > 1.0f;
        if (tries_own || tries_large)
        {
            const bool stays = (tries_own && ChangedSmall(uv, own, a)) || (tries_large && ChangedSmall(uv, large, a));
            if (stays) count = min(count + 2u, uint(k.w));
            else if (tries_own) count = max(count, 1u) - 1u;
        }
    }
    const bool is_mark = count >= uint(k.x);
    out1[id.xy] = count | learnt | (is_mark ? 128u : 0u);
    if (is_mark) out0[id.xy >> 4] = 1.0f;
}


// The frames' moments (k.x of them, twelve at most): in the numbers these passes have no other use for.
float MomentOf(uint i)
{
    const float4 v = i < 4 ? o : i < 8 ? q : float4(m.zw, r.zw);
    const uint c = i & 3;
    return c < 2 ? (c == 0 ? v.x : v.y) : (c == 2 ? v.z : v.w);
}

// Once a pair: the picture's tiles (t3: 1 where a tile has a mark) into two lists - those that have a mark, or draw from a
// tile that has at any of the moments, and the others. The lists' beginning: how many each has, as the numbers of the dispatch
// that draws them; the tiles after it, n.z places for each list. t2: the words; k.yz: a texel in pixels, m.xy: the places
// across and down.
[numthreads(8, 8, 1)]
void FlagMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    if (any(id.xy >= uint2(1.0f / inv_out + 0.5f))) return;
    const float2 size = k.yz * m.xy * 2.0f;                    // the picture, pixels (a place is two texels)
    const uint count = uint(k.x);
    float marks = 0.0f;
    [unroll] for (int y = 0; y < 3; ++y) [unroll] for (int x = 0; x < 3; ++x)
    {
        const float2 uv = (id.xy * 16.0f + 1.0f + 7.0f * float2(x, y)) / size, way = t2.SampleLevel(lin, uv, 0).xy * k.yz / size;
        marks += t3.SampleLevel(lin, uv, 0).r;
        [loop] for (uint i = 0; i < count; ++i) { const float t = MomentOf(i); marks += t3.SampleLevel(lin, uv - t * way, 0).r + t3.SampleLevel(lin, uv + (1.0f - t) * way, 0).r; }
    }
    const uint which = marks > 0.0f ? 1u : 0u;
    uint at;
    tiles_out.InterlockedAdd(16u * which, 1u, at);
    tiles_out.Store(32u + 4u * (which * uint(n.z) + at), id.x | (id.y << 16));
}

// Once a pair: what goes another way hides a place's piece of picture in one of the two frames - the player, still on the screen,
// before a street that turns behind them; mixed in all the same it is a ghost beside them. The words tell it: where the piece is
// taken from in that frame the places say another movement, in the other frame they say this one, and both are sure of it. Asked
// for each moment, at each place; written (four moments to a texel, the next four m.x places further): what the frame after's
// share of the mix is more than the moment (0: nothing hidden). t2: the words; m.xy: the places across and down; n.x: sure - so
// well does the word there fit; n.y: another movement - from this share of the place's own on, two texels at the least.
[numthreads(8, 8, 1)]
void HideMain(uint3 id : SV_DispatchThreadID)
{
    MsmNumbersIn();
    const uint across = uint(m.x), first = id.x / across * 4u;
    const float2 own = t2.Load(int3(id.x % across, id.y, 0)).xy, uv = (float2(id.x % across, id.y) + 0.5f) / m.xy, way = 0.5f * own / m.xy;
    const float from = max(2.0f, n.y * length(own));
    float4 hidden = 0.0f;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        const float t = MomentOf(first + i);
        const float3 a = t2.SampleLevel(lin, uv - t * way, 0).xyz, b = t2.SampleLevel(lin, uv + (1.0f - t) * way, 0).xyz;
        const float2 other = smoothstep(from, 2.0f * from, float2(length(a.xy - own), length(b.xy - own)));
        const float2 sure = 1.0f - smoothstep(n.x, 2.0f * n.x, float2(a.z, b.z));
        const float2 shows = float2(1.0f - t, t) * (1.0f - other * (1.0f - other.yx) * sure.x * sure.y);
        hidden[i] = shows.y / max(shows.x + shows.y, 0.001f) - t;
    }
    out0[id.xy] = hidden;
}

// A pixel of a frame in between at the moment t under one word (way: its movement, as a share of the picture): both frames
// where it lies in them, mixed by the moment and by what is hidden (HideMain's) - one alone where the other's lies off the
// picture, or (marks) on a mark; where both lie on marks, what the place itself shows.
float3 Two(uint2 id, float2 uv, float2 way, bool sharp, bool marks, float t, float hidden)
{
    const float2 uv_a = uv - t * way, uv_b = uv + (1.0f - t) * way;
    const bool on_a = all(uv_a >= 0.0f) && all(uv_a <= 1.0f), on_b = all(uv_b >= 0.0f) && all(uv_b <= 1.0f);
    float share = on_a == on_b ? t + hidden : on_a ? 0.0f : 1.0f;
    const float2 size = 1.0f / inv_out, pixels = way * size;
    if (marks && dot(pixels, pixels) > 0.5f)
    {
        const bool mark_a = (landed_a.Load(int3(int2(uv_a * size), 0)) & 128u) != 0u, mark_b = (landed_a.Load(int3(int2(uv_b * size), 0)) & 128u) != 0u;
        if (mark_a && mark_b) return lerp(t0.Load(int3(id, 0)).rgb, t1.Load(int3(id, 0)).rgb, t);
        if (mark_a) share = 1.0f;
        else if (mark_b) share = 0.0f;
    }
    float3 a = t0.SampleLevel(lin, uv_a, 0).rgb, b = t1.SampleLevel(lin, uv_b, 0).rgb;
    const float3 least = r.y > 0.5f ? min(lerp(a, b, share), 0.0f) : 0.0f;
    if (sharp)
    {
        // (n.y: read plainly from so many pixels of movement on, sharply up to half of it - as sharp_fast.)
        const float keen = n.y > 0.0f ? 1.0f - smoothstep(0.5f * n.y, n.y, length(pixels)) : 1.0f;
        const float2 fa = frac(uv_a * size - 0.5f), fb = frac(uv_b * size - 0.5f);
        a -= keen * dot(fa * (1.0f - fa), bends_a.SampleLevel(lin, uv_a, 0).xy);
        b -= keen * dot(fb * (1.0f - fb), bends_b.SampleLevel(lin, uv_b, 0).xy);
        const float3 c = max(lerp(a, b, share), least);
        return r.y > 0.5f ? c : min(c, 1.0f);
    }
    return lerp(a, b, share);
}

// What a pixel goes by in every frame in between: a mark, held as the two frames have it (a, b); or its place's word - or, where
// the places around go apart by more than n.x texels (MeetMain's), the nine words around it by a quadratic spline's shares.
struct Pixel { float2 uv; float3 a, b; bool held, mixed; int2 place; float3 across, down; };
Pixel PixelAt(uint2 id, bool marks)
{
    Pixel p;
    p.uv = (id + 0.5f) * inv_out;
    p.held = false;
    p.a = p.b = 0.0f;
    if (marks && (landed_a.Load(int3(id, 0)) & 128u) != 0u)
    {
        p.a = t0.Load(int3(id, 0)).rgb; p.b = t1.Load(int3(id, 0)).rgb;
        p.held = k.w <= 0.0f || dot(abs(p.a - p.b), kLuma) <= k.w || ShapeKept(int2(id));
    }
    const float2 at = p.uv * m.xy;
    p.place = int2(at);
    p.mixed = t2.Load(int3(p.place, 0)).w > n.x;
    const float2 d = at - p.place - 0.5f;
    p.across = float3(0.5f * (0.5f - d.x) * (0.5f - d.x), 0.75f - d.x * d.x, 0.5f * (0.5f + d.x) * (0.5f + d.x));
    p.down = float3(0.5f * (0.5f - d.y) * (0.5f - d.y), 0.75f - d.y * d.y, 0.5f * (0.5f + d.y) * (0.5f + d.y));
    return p;
}
int2 PlaceAt(int2 place) { return clamp(place, int2(0, 0), int2(m.xy) - 1); }
float2 WayOf(int2 place) { return t2.Load(int3(place, 0)).xy * k.yz * inv_out; }
// HideMain's word (t3) on the i-th four of the frames drawn here (n.w: the pair's own four they begin with): a place's, and a
// pixel's between the places.
float4 HiddenOf(int2 place, uint i) { return t3.Load(int3(place.x + int(n.w + i) * int(m.x), place.y, 0)); }
float4 HiddenAt(float2 uv, uint i) { return t3.SampleLevel(lin, float2((clamp(uv.x * m.x, 0.5f, m.x - 0.5f) + (n.w + i) * m.x) / (3.0f * m.x), uv.y), 0); }

// One to five frames in between, written out - up to a quarter less of the card's time than the loop below (more of them: four at
// a go); and any count up to twelve.
void LightFew(uint2 id, bool marks, uint count)
{
    const Pixel p = PixelAt(id, marks);
    float3 shown[5] = { float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0) };
    uint i = 0;
    [branch] if (p.held) { [unroll] for (i = 0; i < count; ++i) shown[i] = lerp(p.a, p.b, MomentOf(i)); }
    else [branch] if (p.mixed)
    {
        [unroll] for (int c = 0; c < 9; ++c)
        {
            const int2 place = PlaceAt(p.place + int2(c % 3 - 1, c / 3 - 1));
            const float2 way = WayOf(place);
            const float4 hidden = HiddenOf(place, 0), then = count > 4 ? HiddenOf(place, 1) : 0.0f;
            [unroll] for (i = 0; i < count; ++i) shown[i] += (p.across[c % 3] * p.down[c / 3]) * Two(id, p.uv, way, false, marks, MomentOf(i), i < 4 ? hidden[i & 3] : then[i & 3]);
        }
    }
    else
    {
        const float2 way = t2.SampleLevel(lin, p.uv, 0).xy * k.yz * inv_out;
        const float4 hidden = HiddenAt(p.uv, 0), then = count > 4 ? HiddenAt(p.uv, 1) : 0.0f;
        [unroll] for (i = 0; i < count; ++i) shown[i] = Two(id, p.uv, way, true, marks, MomentOf(i), i < 4 ? hidden[i & 3] : then[i & 3]);
    }
    [unroll] for (i = 0; i < count; ++i) outs[i][id] = float4(shown[i], 1.0f);
}
void LightMany(uint2 id)
{
    const bool marks = true;
    const Pixel p = PixelAt(id, marks);
    const uint count = uint(k.x);
    uint i = 0;
    [branch] if (p.held) { [loop] for (i = 0; i < count; ++i) outs[i][id] = float4(lerp(p.a, p.b, MomentOf(i)), 1.0f); }
    else [branch] if (p.mixed)
    {
        float2 ways[9];
        int2 places[9];
        int c = 0;
        [unroll] for (c = 0; c < 9; ++c) { places[c] = PlaceAt(p.place + int2(c % 3 - 1, c / 3 - 1)); ways[c] = WayOf(places[c]); }
        [loop] for (i = 0; i < count; ++i)
        {
            float3 sum = 0.0f;
            [unroll] for (c = 0; c < 9; ++c) sum += (p.across[c % 3] * p.down[c / 3]) * Two(id, p.uv, ways[c], false, marks, MomentOf(i), HiddenOf(places[c], i >> 2)[i & 3]);
            outs[i][id] = float4(sum, 1.0f);
        }
    }
    else
    {
        const float2 way = t2.SampleLevel(lin, p.uv, 0).xy * k.yz * inv_out;
        [loop] for (i = 0; i < count; ++i) outs[i][id] = float4(Two(id, p.uv, way, true, marks, MomentOf(i), HiddenAt(p.uv, i >> 2)[i & 3]), 1.0f);
    }
}

// The two lists drawn, a group a tile - the tiles with nothing to do with marks, then those with (n.z: where their list begins) -
// and the picture whole (one too large for lists).
uint2 TileAt(uint place) { const uint tile = tiles_in.Load(32u + 4u * place); return uint2(tile & 0xffffu, tile >> 16) * 16u; }
[numthreads(16, 16, 1)] void Light1Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(group.x) + id.xy, false, 1); }
[numthreads(16, 16, 1)] void Light2Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(group.x) + id.xy, false, 2); }
[numthreads(16, 16, 1)] void Light3Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(group.x) + id.xy, false, 3); }
[numthreads(16, 16, 1)] void Light4Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(group.x) + id.xy, false, 4); }
[numthreads(16, 16, 1)] void Light5Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(group.x) + id.xy, false, 5); }
[numthreads(16, 16, 1)] void Marked1Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(uint(n.z) + group.x) + id.xy, true, 1); }
[numthreads(16, 16, 1)] void Marked2Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(uint(n.z) + group.x) + id.xy, true, 2); }
[numthreads(16, 16, 1)] void Marked3Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(uint(n.z) + group.x) + id.xy, true, 3); }
[numthreads(16, 16, 1)] void Marked4Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(uint(n.z) + group.x) + id.xy, true, 4); }
[numthreads(16, 16, 1)] void Marked5Main(uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID) {
    MsmNumbersIn(); LightFew(TileAt(uint(n.z) + group.x) + id.xy, true, 5); }
[numthreads(8, 8, 1)] void LightWholeMain(uint3 id : SV_DispatchThreadID) {
    MsmNumbersIn(); LightMany(id.xy); }
