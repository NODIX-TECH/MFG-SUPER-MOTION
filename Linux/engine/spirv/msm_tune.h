// msm_tune.h - made by Linux/tools/build_spirv.py from Engine/msm_fg.h (do not edit): SMFG's numbers.
#pragma once

struct MsmTune
{
    float search_far = 0.05f;       // SearchMain: what a texel further costs
    float search_wide = 12.0f;      // 1.1.4, SearchMain: every second texel out to so many of the smallest size looked at too (4 or less: not, as before) -
                                    // ai learning\smfg-flow\diag_smfg.py, 9 clips, Flow 35: told the engine's wide shift, score 31.32 = 31.32, movements
                                    // over 200 px -1.15 -> -0.91 dB from SMAI 1.1; not told, 31.28 -> 31.31 and -2.08 -> -1.16 ...
    float search_wide_shows = 0.25f; // ... by a block not found within four that shows this much (its contrast times sure_gain)
    float hint_all = 0.0f;          // 1.1.4, RefineMain: 1 the engine's word for where the picture as a whole went offered at every size (0: the smallest only, as
                                    // before - on the judge's frames it changed nothing with the wide look on: score 31.32 both, >200 px -0.91 / -0.94 dB from SMAI)
    float zero_mean = 1.0f;         // round 86, Apart: the most of the two neighbourhoods' mean difference taken away (0: never, as before) ...
    float zero_mean_from = 0.01f;   // ... none while the two frames' light differs by less than this share ...
    float zero_mean_full = 0.05f;   // ... all of zero_mean from this share on
    float refine_far = 0.01f;       // (round 55, tuned on five games' footage: 0.02) RefineMain: what a texel away from the block's own word below costs
    float refine_plain = 0.03f;     // (0.06) ... and what more it costs a block that shows nothing itself
    float relax_far = 0.1f;         // RelaxMain: what a texel away from the blocks around costs
    int relax_small = 4;            // RelaxMain: how often, the two smallest sizes
    int relax_mid = 2;              // ... the two between
    int relax_large = 2;            // ... the largest
    float sure_gain = 8.0f;         // (4) a block with this much contrast (1 / it) counts in full
    float sure_floor = 0.05f;       // ... and found: it differs by less than its contrast and this
    float found_floor = 0.18f;      // (round 61, tuned on six games' footage and the drawn scenes of tests\scenes.h: 0.12) SubpelMain: a block found differs by no more than this ...
    float found_contrast = 0.35f;   // ... and this for each step of its own contrast
    float back_floor = 1.5f;        // ... and its way back misses home by no more than this, texels
    float back_far = 0.2f;          // (0.1) ... and this for each texel of the way
    float far_reach = 14.0f;        // FarMain: a block not found is looked for within so many texels of the second largest size ...
    float far_share = 0.35f;        // ... and takes what fits to this share of what it is off by now ...
    float far_floor = 0.02f;        // ... less this
    float cross = 1.0f;             // CrossMain: 1 what one way found, the other is told
    float cross_floor = 0.02f;      // ... and takes where that fits better by this ...
    float cross_share = 0.7f;       // ... and to this share of how far its own is off
    float shows_floor = 0.01f;      // SubpelMain: a block shows something from this much contrast on ...
    float shows_gain = 12.0f;       // (6) ... in full from 1 / this more
    float fill_say = 0.05f;         // FillMain: a block that shows little goes by the picture at large where this share of the blocks around has a say
    float alias_ratio = 1.15f;      // ... and one that the picture's word explains nearly as well as its own takes the picture's: so many times as far apart
    float alias_floor = 0.03f;      // ... and this much more (nine places' brightness, summed), at most. alias_ratio 0: not asked
    float keep = 0.0f;              // round 87, FillMain: 1 a block not found takes on the way the pair before found it coming (0: not asked, as before) ...
    float keep_ratio = 1.1f;        // ... where that explains the two frames this many times as well as its own word ...
    float keep_floor = 0.02f;       // ... and this much more, at most
    float keep_steady = 0.0f;       // ... and a block found within a texel of it is drawn this share of the way to it
    float net = 2.0f;               // round 88, FillMain (SMFG AI on, msm_ai.h Words): SMFG Net's word offered to each block - 1 a block not
                                    // found takes it where it explains the two frames nearly as well as its own, 2 and any block where clearly
                                    // better (0: not asked)
    float net_ratio = 1.1f;         // ... nearly / clearly: this many times as far apart ...
    float net_floor = 0.02f;        // ... and this much more
    float large_near = 1.5f;        // LargeMain: a block moves with the picture at large within this, texels ...
    float large_far = 0.1f;         // ... and this for each texel of the movement

    // MarkMain: two pixels this near are the same. Round 112 (the owner: "the HUD suffers in SMFG, with or without the
    // triangles, as if its protection were off"): it was 1.5 - a read-out that changes by two levels from frame to frame
    // (a glow, the game's grain or dithering laid over it, an HDR picture turned to 8 bits) was never "the same", every
    // pair set its count back to nothing and no mark ever stood: the read-out was carried with the world. A made-up HUD
    // laid over the six recordings (tests\hudmake.py, msmdata hud= hudnoise=, hudsynth.py), x4, 12 pairs: its pixels
    // off by more than 24 - exact 0.10%, +-2 9.98%, +-4 12.03%; at 10: 0.10%, 0.11%, 0.09% (SMT +-4: 9.86% -> 0.02%).
    // Known scenes (tritruth.ps1) the same: poles 4.86, lamp posts 3.12, read-outs 0.36. (Marks after three pairs or two
    // were tried too: read-outs 0.20 / 0.11, but the world held wrongly - the dots on the wall 7.19 / 7.91 from 6.74.)
    float same = 10.0f / 255.0f;
    float differs = 24.0f / 255.0f; // ... and this far apart, clearly not
    float mark_pairs = 8.0f;        // ... a pixel is a mark from this count on: two for each pair it was seen to stay, less one for each it was seen to go
    float mark_most = 24.0f;        // ... and the count goes no higher than this
    float mark_moves = 0.5f;        // ... a place moves from so many pixels on

    float apart = 0.08f;            // WarpMain: the two frames this far apart at a pixel lean to the nearer one
    float apart_steep = 6.0f;
    float large_floor = 0.003f;     // ResolveMain: the picture at large's movement for a place: the two frames nearer by this ...
    float large_share = 0.85f;      // ... and to this share of what the place's own leaves (0: never asked)
    // (Both frames show a pixel: the frame before's alone up to nearer_from of the way, the frame after's alone
    // from nearer_to on - round 17's rule, for a frame as sharp as a real one. Off since round 19, both 0: at x6
    // it left what moved by itself standing where it was for two frames and coming on from where it will be for
    // two, and the frames were no nearer the true ones for it - mean error 1.54 against 1.31 on the moved
    // photograph.)
    float nearer_from = 0.0f;
    float nearer_to = 0.0f;
    float edge = 0.5f;              // ... places whose words are further apart than this, texels, are not mixed
    float one_sided = 0.08f;        // ... there, a word one frame only shows counts as the two frames this far apart
    float nearer_word = 0.03f;      // ... and the nearer place's word is taken first by this much
    float mixed_fits = 0.03f;       // ... and no word is picked at all where the two frames are within this of each other under the words mixed
    float soft = 0.0f;              // ... round 38: the four words mixed by how well each fits, a word's weight falling off this fast (0: one of them whole, as 1.0) - off since round 39
    float fluid = 1.0f;             // round 39: 1 the field made smooth and the two frames mixed softly (EdgeMain, WarpMain) - as Lossless Scaling's look; 0: as 1.0
    float direct = 1.0f;            // round 40: 1 each place's word is what was found at it, both ways (ResolveMain), nothing carried; 0: carried and resolved, as 1.0
    float mark_holds = 0.06f;       // round 41, WarpMain: a mark is held still only where the two frames are within this of each other there (0: always, as before)
    float fluid_near = 0.75f;       // (round 61: 2) ... words within this, texels ...
    float fluid_share = 0.25f;      // ... and this share of their size count as the same movement when the field is made smooth
    float alone_near = 1.5f;        // EdgeMain, SMFG 1.1: a word alone among seven that agree (within this, texels ...
    float alone_share = 0.15f;      // ... and this share of their movement) takes theirs (alone_near 0: not asked, as 1.0)
    float fluid_apart = 0.2f;       // round 56, fluid: the two frames this far apart at a pixel under its word lean to the nearer one ...
    float fluid_steep = 0.0f;       // ... wholly from fluid_apart + 1 / this on (0: never - two pictures laid over each other, as round 39 to 55)
    float rest_nearer = 0.0f;       // round 57, Draw: 1 a pixel both of whose frames' pieces are read-outs is the nearer frame's, 0 the two mixed
    float fluid_edge = 4.0f;        // round 68, fluid: where the words of places side by side are further apart than this, texels (of "Flow" 35), each place's own word draws the pixel (0: not asked, as before; tuned on the user's "fast motion 3rd person" footage, six clips and the drawn scenes: 4 best of 4/8/12; with fluid_edge_fall 4: the fast clip -3.2%, the other clips -1..-2.4%, scenes -4.9%; round 69, only beside a slow word: the fast clip -1.7%, the others -0.7..-1.7%, scenes -4.5%, none worse) ...
    float fluid_edge_fall = 4.0f;   // ... its weight falling off this fast with how badly the two frames fit under it (20: sharper, a little better by the numbers, squares in a fast turn's background; 8 between)
    float sharp_read = 1.0f;        // round 56, Draw: 1 the frames read between their pixels by Catmull-Rom (Between), 0 plainly (detail kept 57 -> 70%, 42 -> 57%, 62 -> 75% on the user's footage; error the same; 0.01 ms a pair)
    float align = 0.0f;             // (round 83, on the 1.0.3 base: off - 0.54 ms a pair at x6 for a small gain; was 1) round 62, AlignMain: 1 each place's word put right at the picture's own size once a pair (the "waves" on fine textures: on
                                    // the user's first-person GTA V clip detail kept 72.8 -> 76.6%, its worst tenth 49.9 -> 54.4%; six clips all better,
                                    // the drawn scenes -3 to -4%); 0 not done, as before
    float align_steps = 1.0f;       // ... so many steps (three over nine by nine pixels: 76.9% and 54.8%, but 1.8 ms a pair on an RTX 3060 at
                                    // 2560x1440 - the game 56 -> 51; one over six by six: 76.6% and 54.4%)
    float align_most = 1.0f;        // ... by no more than this, texels
    float align_floor = 0.0002f;    // ... where the pixels around show something both ways from this on
    float align_own = 1.0f;         // ... 1 each place its own correction (its window is already wider than the place), 0 the mean of the nine around
    float occlude = 2.0f;           // round 75, Draw: what each frame shows going another way (round 53): 2 asked of the four blocks around where two
                                    // movements meet, the share going over softly (squares beside the player gone); 1 asked of the one block, the frame
                                    // switched whole (as before); 0 not asked
    float halo = 2.5f;              // round 75: where two movements meet and the two frames, mixed, do not show the same, they are read softened over up to
                                    // so many pixels - a soft halo beside the player, not torn pieces (2: the error less on all five clips; 3: softer,
                                    // the error a little more on two; 0: not asked, as before)
    float halo_unsure = 2.5f;       // 1.1.4: the halo only where the two frames are this many times as unsure as round 75 asked (its 0.04 .. 0.10 apart; the edge's
                                    // 0.03; 1: as round 75). On the judge's frames (ai learning\smfg-flow\smfg_judge.py, 9 clips, 960x540 - a halo of 2.5 px
                                    // is twice as wide there as at 1920) the halo cost 0.10 dB (x2 0.21) for 12% fewer false edges; 2: +0.07 dB, false
                                    // edges +3%; 3: +0.10 dB, +5%; the frames' detail 75.1 -> 76% either way
    float sharp_fast = 12.0f;       // round 76, fluid: the frames read plainly (not sharply, as sharp_read) from so many pixels of movement a pair on,
    // Round 84, fluid: where the two frames do not show the same along the pixel's own movement - the movement found
    // is wrong there (a building melting, a pole bent, the background in pieces: the owner's GTA V) - the pixel goes
    // over to the two frames simply mixed at their own place: what is not known comes out as a soft, see-through
    // trace - the eye takes it for motion blur - not a wrong piece pulled along (Lossless Scaling's way with it).
    float fallback = 0.0f;          // ... how far it goes over (0: never - round 84b: off, the owner felt it as time going back in fast turns, the frame before showing through)
    float fallback_from = 0.10f;    // ... from the frames this far apart (brightness, the best word's; 0.06 softened calm detail: GTA driving clip 1.37 -> 1.52, 0.10 1.45 - fast turn 11.4 -> 9.7) ...
    float fallback_to = 0.24f;      // ... wholly from this on
    float light = 1.0f;             // 1.1.5: 1 the light form (PickMain .. LightWholeMain: each place's word chosen once a pair by the picture, every frame in
                                    // between drawn by one pass); 0 as before it (ResolveMain, EdgeMain, WarpMain) ...
    float light_past = 1.0f;        // ... 1: the pair before's words are asked too (+0.04 .. +0.10 dB) ...
    float light_same = 0.15f;       // ... words within this of each other, texels, are one; the two ways that near: nothing asked ...
    float light_reach = 4.0f;       // ... the two frames compared over so many pixels each way ...
    float light_far = 0.012f;       // ... what a texel away from the place's first word costs ...
    float light_most = 0.12f;       // ... from this far apart (0 .. 1, the three colours' mean) nothing fits, and the words around decide ...
    int light_settles = 2;          // ... so many rounds of SettleMain ...
    float light_around = 0.016f;    // ... what a texel away from the nine words around costs there ...
    float light_like = 0.5f;        // ... words within this are like the place's own ...
    float light_mix = 2.0f;         // ... words further apart than this, texels: the pixel drawn by each of the nine around, the nine mixed ...
    float light_sharp = 24.0f;      // ... the frames read sharply up to half so many pixels of movement a pair, plainly from it on (a picture 1920 across)
    float light_hides = 1.0f;       // ... 1: a place whose piece of picture something hides in one of the two frames is drawn from the other alone (HideMain; 0: from both -
                                    // the player in a fast turn has a ghost beside them) ...
    float light_hides_from = 0.5f;  // ... hidden by what goes another way by this share of the place's own movement (all of it from twice that on) ...
    float light_hides_fit = 0.06f;  // ... told only by words that fit so well (no more from twice that on) ...
    float light_lists = 1.0f;       // ... 1: the tiles with a mark and the others drawn by two passes, each by the card's own count (0: the picture whole, by one)
    float tri = 0.0f;               // round 99, the owner's "triangles" (msm_tri.h): 1 - the frames in between are made by a mesh of triangles
                                    // whose corners' motion is found by 3DRS and that the card's rasteriser draws, in place of SMFG's own search and drawing
                                    // sharply up to half of it - a game's own motion blur leaves no sharp edge to draw (pixels of a picture 1920 across;
                                    // on the user's five clips the error less on all and false edges 6 to 15% fewer; 0: sharply at any speed, as before)
};
