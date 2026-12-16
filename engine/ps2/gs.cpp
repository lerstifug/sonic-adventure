/* the PS2's raster: SA1's adapter's draws (engine/psp/draw.h) and the scene's
 * batches (engine/psp/direct.cpp), drawn by the GS through gsKit. the PSP's
 * raster (engine/psp/raster.cpp) gives the terms this one keeps: a picture
 * is the game's 640 by 480, a view's point shows at center + focal * (x, y)
 * / z, the near plane lies at z = 1, and the depth buffer holds 1/z, the
 * nearer the greater, as the PowerVR's does.
 *
 * the GS transforms nothing and clips nothing but to its scissor, so the EE
 * does both: each triangle goes to view space, is cut to the near plane and
 * to REACH half-frames to each side, within the 4096 pixels the GS's
 * coordinates span, and goes to the GS as RGBAQ, STQ and XYZF2, which give a
 * texture its perspective and a corner its fog. the vector units can take
 * this work later.
 *
 * what the PowerVR does that the PSP's raster leaves out, this one draws:
 *
 * - the offset color, the highlight a lit point adds to its texel. an
 *   opaque or cut texture takes it by the GS's HIGHLIGHT2, the texel times
 *   the corner's color plus the corner's alpha, which holds the offset's
 *   brightest of three. a blend takes it by a second pass that adds the
 *   offset over what the first drew, at the same depth.
 * - fog. each picture reads the PowerVR's fog color, density and table from
 *   its registers, as Ninja wrote them, and a corner takes the table's fog
 *   for its 1/z, as the PowerVR's pixel does (engine/pc/shaders/draw.frag),
 *   or the alpha of its offset under fog by its points.
 * - the blend list's order. the PowerVR sorts what blends by the pixel.
 *   here each triangle of the picture that blends, the walk's and the
 *   scene's alike, waits for the picture's opaque draws, and they all go
 *   the farthest first, by each triangle's middle. what the scene draws
 *   on the screen's own pixels goes after, in the game's order.
 * - a texture mirrored past 1 in u or v, by a copy of it mirrored, made at
 *   its first such use.
 *
 * the screen is 640 by 480 at 16 bits, with a 16-bit depth buffer: two
 * screens and the depth take 1.8 MB of the GS's 4 MB, and its texture
 * manager keeps the textures the picture uses in the rest, sent from the
 * EE's memory as a picture binds them. a texture lies in the EE's memory at
 * power-of-two sides, at 32 bits where its alpha has steps between clear
 * and solid, else at 16. the GS's 1.0 is 0x80, so a modulating corner's
 * color and every alpha go in halved */
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

extern "C" {
#include <dmaKit.h>
#include <gsKit.h>
#include <gsInline.h>
#include <kernel.h>

#include "psp.h"
}

#include "draw.h"
#include "pspkernel.h"
#include "pvr.h"
#include "raster.h"
#include "texels.h"
#include "tim2.h"

/* VU1's program for a strip (engine/ps2/strip.vsm) */
extern "C" uint32_t VU1Strip_CodeStart __attribute__((section(".vudata")));
extern "C" uint32_t VU1Strip_CodeEnd __attribute__((section(".vudata")));
/* and for a model's batch (engine/ps2/model.vsm) */
extern "C" uint32_t VU1Model_CodeStart __attribute__((section(".vudata")));
extern "C" uint32_t VU1Model_CodeEnd __attribute__((section(".vudata")));

/* the walk's figures (engine/psp/sa1/walk.h) */
extern "C" uint32_t ps2_walk_load_us, ps2_walk_light_us;
/* the log kept on a console's card as it goes (engine/ps2/report.c) */
extern "C" void ps2_log_commit(void);
/* the model path's figures (engine/ps2/sa1/models.h) */
extern "C" uint32_t ps2_models_drawn, ps2_models_points, ps2_models_boxes, ps2_models_corners, ps2_models_ee,
    ps2_models_built, ps2_models_cached_corners, ps2_models_volatile, ps2_models_new_uv, ps2_models_settled;
extern "C" uint32_t ps2_models_short, ps2_models_emptied, ps2_models_room, ps2_models_kept;
extern "C" void ps2_models_heap_look(void);
/* the heap's room (engine/ps2/heap.cpp) */
extern "C" uint32_t ps2_heap_room(void);
extern "C" uint32_t ps2_models_blend_why[4];

/* the screen's mode, as the settings give it (engine/ps2/main.c): 0 for
 * 480p, the default, 1 for 480i, and in 480i whether the merge circuit
 * filters the flicker, each line shown with half of the line below */
extern "C" int ps2_interlaced, ps2_deflicker;
/* 480i drawn a field's 224 lines at a time (engine/ps2/main.c's fields,
 * RENDERER.md's stage 5) */
extern "C" int ps2_fields;
/* whether the GS dithers the 16-bit screen (engine/ps2/main.c's dither) */
extern "C" int ps2_dither;
/* whether the run times the raster's strips and binds one by one, as the
 * settings' profile 1 asks: the clock takes its own time at each */
extern "C" int ps2_profile;
/* whether opaque strips go to VU1 (engine/ps2/main.c's vu) */
extern "C" int ps2_vu;
/* whether a picture's opaque draws wait to go sorted by palette and texture
 * (engine/ps2/main.c's sort, RENDERER.md's stage 2) */
extern "C" int ps2_sort;

static inline uint32_t stamp()
{
    return ps2_profile ? sceKernelGetSystemTimeLow() : 0;
}

namespace pc {

/* direct.cpp's figure of the pictures' waits for the display */
uint32_t psp_wait_us;
/* textures.cpp's: a lender's texture is gone, and no stream reads its
 * texels */
void ps2_texture_returned(void *lender);

namespace {

/* the game's own 640 by 480, shown progressive at 480p, or interlaced at
 * 480i, with a filter of its flicker to turn on or off */
constexpr int SCREEN_W = 640;
/* the picture's height on the screen: the game's 480 lines at 480p, and
 * at 480i gsKit's 448, the picture cropped by CROP_480I lines at its top and
 * as many at its bottom, so it stays centered */
constexpr int SCREEN_H = 480;
constexpr int SCREEN_H_480I = 448;
constexpr float CROP_480I = (SCREEN_H - SCREEN_H_480I) / 2;

int screen_height()
{
    return ps2_interlaced ? (ps2_fields ? SCREEN_H_480I / 2 : SCREEN_H_480I) : SCREEN_H;
}

/* the lines the picture moves up on the screen */
float crop()
{
    return ps2_interlaced ? CROP_480I : 0.0F;
}

/* the screen's lines to the game's, past the crop: half where 480i draws a
 * field's 224 lines, which both fields show */
float y_scale()
{
    return ps2_interlaced && ps2_fields ? 0.5F : 1.0F;
}
constexpr float NEAR_Z = 1.0F;
/* how far past the frame a corner may go, in half-frames: 5 keeps every
 * corner within the GS's coordinates, from -2048 to 2047 past the frame's
 * middle */
constexpr float REACH = 5.0F;
constexpr float DEPTH_MOST = 16777215.0F; /* the 24-bit depth buffer's most */
/* the qwords of each of VIF1's two streams, a picture's commands: a
 * picture that fills one sends it and goes on in the other. the deferred
 * draws' bytes lie in the stagings, which the stream refers to, so a
 * stream need only hold the largest single write, a packet of 3072
 * corners'. the EE's heap is short: the game's loads take the most of it */
constexpr uint32_t STREAM_QWORDS = 1U << 13;
/* the qwords of each of the two stagings of the deferred draws: a picture
 * that fills one sends its deferred draws and draws the rest at once */
constexpr uint32_t STAGING_QWORDS = 3U << 13;
/* the palettes a picture keeps for its deferred draws, at most, and a
 * draw's of none */
constexpr uint32_t PALETTES_MOST = 16;
constexpr uint32_t NO_PALETTE = UINT32_MAX;
/* the words a stream keeps spare past any write, for its last tags */
constexpr uint32_t STREAM_SPARE = 64;
/* the most qwords of a DMA tag's, of a DIRECT's and of a GIF tag's loops */
constexpr uint32_t TAG_MOST = 65535, DIRECT_MOST = 65535, IMAGE_MOST = 32767;
/* VIF1's codes */
constexpr uint32_t VIF_STCYCL = 0x01, VIF_OFFSET = 0x02, VIF_BASE = 0x03, VIF_FLUSHE = 0x10, VIF_FLUSH = 0x11,
                   VIF_MSCAL = 0x14, VIF_DIRECT = 0x50, VIF_MPG = 0x4a;
constexpr uint32_t UNPACK_V4_32 = 0x6c, UNPACK_V3_32 = 0x68, UNPACK_V2_16 = 0x65, UNPACK_V4_8 = 0x6e,
                   UNPACK_V4_16 = 0x6d;
constexpr uint32_t UNPACK_USN = 0x4000, UNPACK_TOPS = 0x8000;
/* DMA tags' ids */
constexpr uint32_t TAG_CNT = 1, TAG_REF = 3, TAG_END = 7;
/* the GS's memory in blocks of 256 bytes, the unit a texture's place is in */
constexpr uint32_t VRAM_BLOCKS = 4U * 1024 * 1024 / 256;
/* VU1's memory: the fog table's 64 qwords, the palette's 256 a model's
 * batch lights by (model.vsm), then two batches' 352 each */
constexpr uint32_t VU_FOG = 64, VU_PALETTE = 64, VU_PALETTE_ENTRIES = 256, VU_BASE = 320, VU_OFFSET = 352;
/* the corners a batch of VU1's takes at most: its 12 qwords of head, 4 of
 * each corner and 3 of each corner sent fit in 352 */
constexpr uint32_t VU_CORNERS = 48;
static_assert(12 + VU_CORNERS * 7 + 1 <= VU_OFFSET, "a strip batch passes VU1's buffer");
/* where VU1's model program lies in its code memory, in instructions, past
 * the strip program's; and a model batch's head, in qwords, its GIF tag
 * the last: its corners, three qwords each, which become what each sends
 * in place, fit in 352 with it */
constexpr uint32_t VU_MODEL_AT = 512, VU_MODEL_HEAD = 18, VU_MODEL_TAG = VU_MODEL_HEAD - 1,
                   VU_MODEL_FAN = VU_MODEL_HEAD - 2;
static_assert(VU_MODEL_HEAD + PS2_VU_CORNERS * 3 <= VU_OFFSET, "a model batch passes VU1's buffer");
static_assert(PS2_VU_CORNERS * 3 <= 255, "a model batch's corners pass an UNPACK's count");
/* the corners of the strips kept for the picture's end */
constexpr uint32_t KEPT_CORNERS = 1U << 14;
/* the triangles that blend a picture holds for its sort. past them a
 * triangle draws as it comes. the sort's room starts at BLENDS_FIRST, and
 * grows to the most only where the heap has room (blend_room) */
constexpr uint32_t BLENDS_MOST = 1U << 12, BLENDS_FIRST = BLENDS_MOST / 4;
/* the heap's room, past what the sort's room takes, that it leaves */
constexpr uint32_t BLENDS_HEAP_KEEP = 512U << 10;
/* a texture's longest side the EE keeps: 1024 texels, the GS's most */
constexpr uint32_t SIDE_MOST = 1024;
/* the longest side a texture mirrored past 1 has a mirrored copy made of */
constexpr uint32_t MIRROR_MOST = 128;
/* the heap's room, past a copy's, under which a texture repeats rather than
 * take a mirrored copy: the model cache's (models.h's MODELS_HEAP_KEEP), so
 * a copy never takes the cache under MODELS_HEAP_SHORT. a mirror is how the
 * picture looks, the cache only how fast it comes: at 1 MB, Sky Deck's 400
 * KB of room left its stair rollers' texture repeated, the stripes of its
 * far half where the near half's grey mirrors */
constexpr uint32_t MIRROR_HEAP_KEEP = 320U << 10;
/* the PowerVR's registers a picture's fog reads, by their places among the
 * PVR's (engine/sa1/records.c) */
constexpr uint32_t FOG_COLOR = 0xb0;
constexpr uint32_t FOG_DENSITY = 0xb8;
constexpr uint32_t FOG_TABLE = 0x200;
/* the GS's texture functions */
constexpr int TFX_MODULATE = 0, TFX_DECAL = 1, TFX_HIGHLIGHT2 = 3;
/* the GS's XYZF2, a corner's place with its fog */
constexpr uint64_t GS_XYZF2_REG = 0x04;
/* the GS's MIPTBP1 and MIPTBP2 of context 1, the mip levels' places */
constexpr uint64_t GS_MIPTBP1_REG = 0x34, GS_MIPTBP2_REG = 0x36;
constexpr uint64_t GS_FOGCOL_REG = 0x3d;

struct Texture {
    GSTEXTURE gs{};
    uint32_t width = 0, height = 0; /* the image's own */
    float su = 1.0F, sv = 1.0F; /* the image's share of the stored sides */
    uint8_t tw = 0, th = 0; /* the stored sides' log2 */
    bool cuts = false;
    /* a movie's picture: its texels the IPU's 16 by 16 blocks (texels_blocks),
     * each sent to its place by a transfer of its own, and the decoder's
     * memory, which the texture never frees */
    bool ipu_blocks = false;
    /* whether every texel is clear or solid, at every level and in its
     * CLUT: no alpha between, as a 16-bit texture's (alphas_whole) */
    bool whole = false;
    /* the copies mirrored in u, in v, and in both, made at their first use */
    Texture *mirrored[3] = {nullptr, nullptr, nullptr};
    /* its place in the GS's memory, in blocks, -1 where it lies there no
     * more, the blocks it takes, its texels' alone, and the picture that
     * last bound it */
    int32_t block = -1;
    uint32_t blocks = 0, texel_blocks = 0;
    uint32_t used = 0;
    /* its mip levels, the first the texels themselves: each one's texels,
     * sides, TBW, and blocks past the texture's place, where it lies */
    struct Level {
        const void *mem;
        uint32_t w, h, tbw, at;
    };
    uint32_t levels = 1;
    Level level[ps2::LEVELS_MOST] = {};
    /* a 4-bit or 8-bit texture's CLUT: 16 or 256 colors at 32 bits, as the
     * GS's CSM1 takes them */
    const void *clut = nullptr;
    uint32_t clut_colors = 0;
    /* where its texels and CLUT lie in another's memory, the lender's handle
     * the texture's drop gives back (textures.cpp), else null: it owns its
     * texels */
    void *lender = nullptr;
    /* a place of its own in the GS's memory, above the VRAM manager's,
     * taken at its first bind and never given up: the texture stays past
     * the game's release */
    bool fixed = false;
};

/* what a draw is drawn under: a strip's psp_state, or a batch's State */
struct Draw {
    const Texture *texture = nullptr;
    bool decal = false, alpha = true; /* the texture's alpha counts */
    bool clamp_u = false, clamp_v = false, linear = true, cut = false;
    bool blend = false;
    uint8_t src = SA_BLEND_ONE, dst = SA_BLEND_ZERO;
    uint8_t depth = SA_DEPTH_GEQUAL;
    bool depth_write = true;
    uint8_t cull = 0; /* 1 drops what turns clockwise, 2 what turns the other way */
    bool offset = false; /* the offset adds to the texel */
    uint8_t fog = SA_FOG_NONE;
    /* the texture's mip levels drawn, and TEX1's K, the level at a depth of
     * 1, in 16ths: by its texels' density on the model (draw_of) */
    bool mip = false;
    int16_t k = 0;
    /* a blend whose solid pixels write the depth, and the rest the color
     * alone (solid_once) */
    bool solid = false;

    bool same(const Draw &o) const
    {
        return texture == o.texture && decal == o.decal && alpha == o.alpha && clamp_u == o.clamp_u &&
               clamp_v == o.clamp_v && linear == o.linear && cut == o.cut && blend == o.blend && src == o.src &&
               dst == o.dst && depth == o.depth && depth_write == o.depth_write && offset == o.offset &&
               fog == o.fog && mip == o.mip && k == o.k && solid == o.solid;
    }

    /* the same, but for K, TEX1's alone */
    bool same_but_k(const Draw &o) const
    {
        return texture == o.texture && decal == o.decal && alpha == o.alpha && clamp_u == o.clamp_u &&
               clamp_v == o.clamp_v && linear == o.linear && cut == o.cut && blend == o.blend && src == o.src &&
               dst == o.dst && depth == o.depth && depth_write == o.depth_write && offset == o.offset &&
               fog == o.fog && mip == o.mip && solid == o.solid;
    }
};

/* a corner in view space, with its texture's place over the stored sides,
 * its color in the GS's terms, its offset's three, and the fog its points
 * give it, of 1 */
struct Corner {
    float x, y, z;
    float u, v;
    float r, g, b, a;
    float or_, og, ob, fog;
};

/* a corner made for the GS: its corner, its pixel, depth, 1/z and fog */
struct Sent {
    Corner v;
    float x, y, z, q;
    uint8_t f;
};

/* a triangle that waits for the picture's sort: its draw, its key of depth,
 * and its corners, the three from first in the picture's blend corners */
/* what waits for the picture's sort of the blends: its draw and its key
 * of depth. a triangle's corners are the three from first in the picture's
 * blend corners. a strip VU1 draws whole is count corners from first in the
 * kept strips', under the picture's place of that index */
struct Blend {
    Draw d;
    uint32_t key;
    uint32_t first;
    uint32_t place = 0, count = 0; /* count 0 for a triangle */
    /* a cached batch of a model's (ps2_vu_batch_later): its corners, its
     * shade, and its palette in the picture's room, which VU1's model
     * program draws under its place */
    const float *corners = nullptr;
    ps2_vu_shade shade{};
    uint32_t palette = UINT32_MAX;
    /* a kept strip whose offset adds over it, by a second pass */
    bool lit = false;
};

struct Placed {
    float matrix[16];
    float screen[4];
};

struct Later {
    float depth;
    uint32_t place;
    psp_state state;
    uint32_t first, count;
    bool triangles; /* else a strip */
    bool within = false; /* the caller found it within every side, at depth */
};

/* the picture's fog, as the PowerVR's registers hold it */
struct Fog {
    float density = 0.0F;
    uint8_t table[128][2]{}; /* each entry's high and low */
    uint32_t color = 0;
    /* the GS's fog for 1/z times the density, held to 1 to 256: by the
     * value's exponent, 0 to 7, then its mantissa's top 7 bits, each the
     * table's fog at the step's middle, made as the picture opens */
    uint8_t gs[8 << 7]{};
};

struct Held {
    GSGLOBAL *gs = nullptr;
    bool opened = false;
    bool picture = false; /* a picture's commands lie open */
    std::vector<Texture *> textures; /* by index, less 1 */
    /* the walk's place and screen of the moment, and its state */
    Placed place{};
    bool place_kept = false;
    /* changes with the place, the screen or a blend's place: model_make's
     * words of the place are made again only then */
    uint32_t place_serial = 1;
    psp_state state{};
    std::vector<Placed> places;
    std::vector<Later> later;
    std::vector<psp_corner> room; /* a strip's corners, drawn at once */
    psp_corner *kept = nullptr; /* the kept strips' */
    uint32_t kept_used = 0;
    /* the triangles that blend, waiting for the picture's sort */
    std::vector<Blend> blends;
    Fog fog;
    /* the picture's own color, which the next picture opens on: the game
     * gives it at the picture's end, after its draws */
    uint32_t clear = 0xff000000U;
    /* the last registers sent, so a draw sends only what it changes */
    uint64_t tex0 = 0, tex1 = 0, clamp = 0, alpha = 0, test = 0, zbuf = 0, dthe = 0;
    bool sent = false;
    std::vector<Corner> cut_in, cut_out;
    std::vector<Sent> sent_corners;
    std::vector<uint8_t> made_texels; /* an image's texels, as made */
    /* a cut strip's triangles, kept from call to call: each new vector a
     * call made would take the C library's lock, a system call each */
    std::vector<psp_corner> cut_strip;
    /* pictures opened over one still open, whose commands went unsent */
    uint32_t taken_back = 0;
    /* the mirrored copies left for the heap's room, since the report */
    uint32_t mirrors_short = 0;
    /* a draw's corners' sides, the indices of its triangles kept, a list's
     * own order, and a strip's triangles */
    std::vector<uint32_t> masks, kept_index, order, strip_index;
    /* the waiting blends' corners, three to a blend, and their order */
    std::vector<Sent> blend_corners;
    std::vector<uint32_t> blend_order;
    /* the texture last bound this picture: another bind of it sends
     * nothing, so it binds once until another binds */
    const Texture *bound = nullptr;
    /* VIF1's two streams, as DMA chains: the one the EE writes, its words
     * written, its open CNT tag's word and its open DIRECT's, -1 where
     * none. a DIRECT after VU1's work waits for it by a FLUSH */
    uint32_t *stream[2] = {nullptr, nullptr};
    uint32_t writing = 0, at = 0;
    int32_t tag = -1, direct = -1;
    bool vu_since = false;
    /* where the EE writes now, its room in words, and whether it's the
     * stream, a DMA chain, or the staging of the deferred draws, VIF1's
     * codes alone, which the stream's REF tags send (RENDERER.md). the one
     * the EE doesn't write lies parked, as its words, at, room, tag, DIRECT
     * and VU1's work: swap_out trades the two */
    uint32_t *out_words = nullptr;
    uint32_t out_cap = 0;
    bool chain = true;
    struct Parked {
        uint32_t *words = nullptr;
        uint32_t at = 0, cap = 0;
        int32_t tag = -1, direct = -1;
        bool vu_since = true, chain = false;
    } parked;
    /* the deferred draws: two stagings, a picture's each in turn, so one
     * the last picture's stream still sends stays whole; whether the open
     * picture defers its opaque draws; and their records, in the order
     * they came */
    uint32_t *staging[2] = {nullptr, nullptr};
    bool defer = false, recording = false;
    struct Deferred {
        Draw d;
        uint32_t palette; /* the picture's palette it lights by, or NO_PALETTE */
        uint32_t first, end; /* its words in the staging */
        bool vu_end; /* its last work is VU1's */
        uint32_t order;
        uint32_t key; /* state_key's of d */
        /* the texture it sorts by, and 1 for a draw's offset pass, which
         * sorts by its first pass's keys, right after it */
        const Texture *by;
        uint32_t second;
        /* its cached batches' corners, exts' ext_count from ext_first,
         * which go by REFs of their own from the caller's memory, each
         * after the staging's words to its at */
        uint32_t ext_first = 0, ext_count = 0;
    };
    std::vector<Deferred> deferred;
    struct Ext {
        const void *corners;
        uint32_t at, qwords;
    };
    std::vector<Ext> exts;
    std::vector<uint32_t> deferred_order;
    /* the picture's palettes, by their keys, as VU1 takes them, two
     * pictures' rooms in turn; the one the open draw lights by */
    float *palette_room[2] = {nullptr, nullptr};
    std::vector<uint32_t> palette_keys;
    uint32_t palette_now = UINT32_MAX;
    /* textures dropped while a deferred draw holds them: they go once the
     * draws are sent */
    std::vector<Texture *> doomed;
    /* the textures psp_texture_free_later frees at the picture's end */
    std::vector<uint32_t> freed_later;
    /* the texture room's ring: where the next texture goes */
    uint32_t ring_at = 0, ring_wraps = 0;
    uint32_t deferred_most = 0, flushed_early = 0;
    /* textures bound in a picture, once each, and the sends before its blends */
    uint32_t distinct = 0, opaque_sends = 0, staging_most = 0;
    /* the strips the walk's cut sent VU1, the triangles it cut on the EE,
     * and the triangles the blends' sort took */
    /* apply's calls, and those the last draw's state served */
    uint32_t applies = 0, applies_kept = 0, draws_joined = 0;
    /* the waits for VU1 a picture's stream asked of VIF1: before a DIRECT
     * of registers, and before a texture's texels. each leaves VU1 idle
     * while VIF1 brings the next batch: 310 a picture in the Mystic Ruins
     * event on the console. a FLUSHE there, which waits for VU1's program
     * alone and not PATH1's transfer, drew the same and was no faster */
    uint32_t flushes = 0, flushes_texels = 0;
    uint32_t cut_vu = 0, cut_ee = 0, blend_triangles = 0, blend_strips = 0, batches_cached = 0, blend_batches = 0;
    /* the triangles the EE's own path took, by where they came from: the
     * walk's cut, its kept strips, the scene's batches in the world, and
     * those on the screen */
    enum { FROM_CUT, FROM_KEPT, FROM_SCENE, FROM_SCREEN, FROMS };
    uint32_t from = FROM_SCENE;
    uint32_t ee_from[FROMS] = {};
    /* the kept strips' triangles the EE took, by why: kept as triangles, fog
     * by points or no blend, a lit offset, across a side, and the rest */
    uint32_t kept_why[5] = {};
    uint32_t blend_lit = 0;
    /* MIPTBP1 and MIPTBP2 as last sent */
    uint64_t miptbp1 = 0, miptbp2 = 0;
    /* the draw apply last sent the registers of, while applied_ok: a draw
     * of its state again sends nothing, and one apart in its K alone sends
     * TEX1 alone. what else sends those registers clears applied_ok */
    Draw applied;
    bool applied_ok = false;
    /* the last draw begun waits in the list, for its offset pass to follow */
    bool base_deferred = false;
    /* whether the picture sent VU1 its fog table */
    bool vu_fog = false;
    /* the open model batch's head's first word and its corners' UNPACK's,
     * and its GIF tag's PRIM: ps2_vu_open */
    uint32_t model_head = 0, model_unpack = 0;
    uint64_t model_prim = 0;
    bool model_open = false;
    /* a meshset's batches open (ps2_vu_set_open), under model_terms */
    bool set_open = false;
    /* the palette in VU1's memory, by ps2_vu_palette's key, none at a
     * picture's open; and the picture's sends of one */
    uint32_t vu_palette = UINT32_MAX;
    uint32_t palettes_sent = 0;
    /* the textures whose texels the unsent stream sends: a picture taken
     * back takes them back, and they lie in the GS's memory no more */
    std::vector<Texture *> uploads;
    /* texels freed while a stream may send them, freed once it's sent */
    std::vector<void *> dying, dying_sent;
    /* the textures in the GS's memory, by place, and its first block past
     * the screens and the depth */
    std::vector<Texture *> resident;
    uint32_t vram_first = 0;
    /* the fixed textures' room, from fixed_low to the top, and its blocks
     * in use */
    uint32_t fixed_low = VRAM_BLOCKS, fixed_blocks = 0;
    /* lenders whose texels a stream unsent or sending may still read: their
     * return waits for it, as texels' freeing does */
    std::vector<void *> returns, returns_sent;
    /* figures for psp_draw_report */
    uint32_t pictures = 0, lost = 0, most_textures = 0, texture_bytes = 0;
    uint32_t most_queue = 0, most_blends = 0, blends_past = 0, mirrors = 0;
    /* since the last report: pictures, triangles sent, and the
     * microseconds the EE took making them and waited on the GS */
    uint32_t timed = 0, triangles = 0;
    uint64_t make_us = 0, gs_us = 0, strip_us = 0, bind_us = 0;
    /* the screen buffer the open picture draws into, 0 or 1: the other
     * shows, or shows from the next blank (flip_at_blank) */
    uint32_t draw_buffer = 0;
    uint32_t sends = 0; /* the textures a bind sent */
    uint64_t sent_bytes = 0; /* and their texels' and CLUTs' bytes */
    uint32_t vu_batches = 0, vu_triangles = 0; /* VU1's batches and their triangles */
    uint32_t strips_past = 0; /* strips wholly past a side, dropped */
    uint32_t reported = 0; /* the clock at the last report */
    /* the figures as the picture opened, for a slow one's own */
    uint32_t picture_triangles = 0, picture_sends = 0, picture_load_us = 0;
    uint64_t picture_strip_us = 0, picture_bind_us = 0;
    uint32_t made_since = 0; /* the clock when the picture opened */
};
Held held;

uint32_t bits(float f)
{
    uint32_t b;

    memcpy(&b, &f, sizeof b);
    return b;
}

/* a depth's key for the blends' sort. a positive float's bits order as its
 * value does, so its top bits past 1.0's are keys in its order, fine near
 * the eye and coarser far from it: 2^-9 of a depth's own size apart. a
 * depth past the last key's takes the last */
constexpr uint32_t DEPTH_KEYS = 1U << 13;

uint32_t depth_key(float depth)
{
    uint32_t b = bits(depth < 1.0F ? 1.0F : depth);
    uint32_t key = (b - 0x3f800000U) >> 14;

    return key < DEPTH_KEYS ? key : DEPTH_KEYS - 1;
}

uint32_t side_log2(uint32_t n)
{
    uint32_t l = 0;

    while ((1U << l) < n) {
        l++;
    }
    return l;
}

/* the commands go to the GS by one stream of VIF1's, in their order: the
 * EE's own packets of the GIF's by DIRECT, VU1's batches, which VU1 sends
 * the GIF by XGKICK, and the texels of a texture by DIRECT from where the
 * EE keeps them, by a REF tag of the stream's DMA chain. the GIF takes
 * VU1's path first where both wait, so a DIRECT after VU1's work waits for
 * it to end. a stream goes at the picture's end, while the EE writes the
 * other, or sooner where it fills */
volatile uint32_t *const D1_CHCR = reinterpret_cast<volatile uint32_t *>(0x10009000);
volatile uint32_t *const D1_MADR = reinterpret_cast<volatile uint32_t *>(0x10009010);
volatile uint32_t *const D1_QWC = reinterpret_cast<volatile uint32_t *>(0x10009020);
volatile uint32_t *const D1_TADR = reinterpret_cast<volatile uint32_t *>(0x10009030);
constexpr uint32_t CHCR_STR = 0x100;

/* the buffer the display shows from the next blank after the GS draws it,
 * or -1: flip_at_blank */
volatile int32_t flip_pending = -1;
/* a picture's end's waits, for the log's report: the EE's for the last
 * picture's flip and for VIF1's DMA after it, in us, and the time from a
 * picture's last stream to the blank that showed it, in the EE's cycles,
 * which the blank's handler reads as the clock's own count, the clock's
 * sums being the game thread's */
uint32_t flip_wait_us, vif_wait_us;
volatile uint32_t last_sent_cycles, sent_to_flip_cycles, flips_timed;

inline uint32_t cycles()
{
    uint32_t count;

    __asm__ volatile("mfc0 %0, $9" : "=r"(count));
    return count;
}

uint32_t vif_code(uint32_t command, uint32_t num, uint32_t immediate)
{
    return immediate | num << 16 | command << 24;
}

/* room in the picture's sort for a blend and its corners, 3 for a
 * triangle's and 0 for a strip's. the room, a blend's and its triangle's
 * corners', doubles where the heap's room at the model cache's last look
 * holds twice the new room, which a move of the old takes, and
 * BLENDS_HEAP_KEEP. else the blend draws as it comes. Emerald Coast's
 * pictures sort 850 at most and others' 2,600, and the most's room is
 * 1.3 MB of the heap's 13.3 */
bool blend_room(Held &r, uint32_t corners)
{
    size_t blends = r.blends.capacity(), sents = r.blend_corners.capacity();

    if (r.blends.size() >= BLENDS_MOST) {
        return false;
    }
    if (r.blends.size() < blends && r.blend_corners.size() + corners <= sents) {
        return true;
    }
    size_t more = std::min<size_t>(BLENDS_MOST, std::max<size_t>(BLENDS_FIRST, blends * 2));
    size_t bytes = more * sizeof(Blend) + 3 * more * sizeof(Sent);

    if (more <= blends || ps2_models_room < 2 * bytes + BLENDS_HEAP_KEEP) {
        return false;
    }
    r.blends.reserve(more);
    r.blend_corners.reserve(3 * more);
    /* till the next look, the room this took is gone */
    ps2_models_room -= static_cast<uint32_t>(bytes);
    return true;
}

uint32_t *words(Held &r)
{
    return r.out_words;
}

/* the EE writes the parked output, and parks the one it wrote */
void swap_out(Held &r)
{
    Held::Parked &p = r.parked;

    std::swap(r.out_words, p.words);
    std::swap(r.at, p.at);
    std::swap(r.out_cap, p.cap);
    std::swap(r.tag, p.tag);
    std::swap(r.direct, p.direct);
    std::swap(r.vu_since, p.vu_since);
    std::swap(r.chain, p.chain);
}

void put(Held &r, uint32_t word)
{
    words(r)[r.at++] = word;
}

uint32_t physical(const void *p)
{
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)) & 0x0fffffffU;
}

/* a wait for the GS that passes 2 s says where VIF1 and the GIF stood,
 * once a wait, and goes on waiting */
constexpr uint32_t WAIT_SAY_US = 2000000;

void stuck(const char *what)
{
    static int said;

    if (said++ < 8) {
        fprintf(stderr,
                "sa1: %s waited 2 s: GS_CSR %08x, D1_CHCR %08x, D1_TADR %08x, D1_MADR %08x, D1_QWC %x, "
                "VIF1_STAT %08x, GIF_STAT %08x\n",
                what, static_cast<unsigned>(*GS_CSR), static_cast<unsigned>(*D1_CHCR),
                static_cast<unsigned>(*D1_TADR), static_cast<unsigned>(*D1_MADR), static_cast<unsigned>(*D1_QWC),
                static_cast<unsigned>(*reinterpret_cast<volatile uint32_t *>(0x10003c00)),
                static_cast<unsigned>(*reinterpret_cast<volatile uint32_t *>(0x10003020)));
        /* VIF1's last code, its count left, its cycle, and the chain's last
         * words: a code VIF1 took from data, as a batch's freed and taken
         * again were, shows here */
        fprintf(stderr, "sa1: VIF1_CODE %08x, VIF1_NUM %08x, VIF1_CYCLE %08x, VIF1_TOPS %08x\n",
                static_cast<unsigned>(*reinterpret_cast<volatile uint32_t *>(0x10003c80)),
                static_cast<unsigned>(*reinterpret_cast<volatile uint32_t *>(0x10003c60)),
                static_cast<unsigned>(*reinterpret_cast<volatile uint32_t *>(0x10003c40)),
                static_cast<unsigned>(*reinterpret_cast<volatile uint32_t *>(0x10003cc0)));
        const uint32_t *end = reinterpret_cast<const uint32_t *>(*D1_TADR & 0x01fffff0U);

        for (int q = -16; q <= 0; q++) {
            fprintf(stderr, "sa1:   %p: %08x %08x %08x %08x\n", static_cast<const void *>(end + 4 * q),
                    static_cast<unsigned>(end[4 * q]), static_cast<unsigned>(end[4 * q + 1]),
                    static_cast<unsigned>(end[4 * q + 2]), static_cast<unsigned>(end[4 * q + 3]));
        }
        /* a console's card keeps the words now, where the wait goes on
         * for good (report.c) */
        ps2_log_commit();
    }
}

void vif_wait()
{
    uint32_t began = sceKernelGetSystemTimeLow();
    bool said = false;

    while ((*D1_CHCR & CHCR_STR) != 0) {
        if (!said && sceKernelGetSystemTimeLow() - began > WAIT_SAY_US) {
            stuck("VIF1's DMA");
            said = true;
        }
    }
}

/* the open DIRECT's count, its qwords since */
void close_direct(Held &r)
{
    if (r.direct >= 0) {
        words(r)[r.direct] = vif_code(VIF_DIRECT, 0, (r.at - static_cast<uint32_t>(r.direct) - 1) / 4);
        r.direct = -1;
    }
}

/* a CNT tag opens where none is open, at a qword's start */
void open_tag(Held &r)
{
    if (r.tag < 0) {
        r.tag = static_cast<int32_t>(r.at);
        r.at += 4;
    }
}

/* the open CNT tag takes its qwords since: the words to a qword's end are
 * VIF1's NOPs */
void close_tag(Held &r)
{
    close_direct(r);
    if (r.tag < 0) {
        return;
    }
    while (r.at % 4 != 0) {
        put(r, 0);
    }
    uint32_t *t = words(r) + r.tag;
    uint32_t qwords = (r.at - static_cast<uint32_t>(r.tag)) / 4 - 1;

    if (qwords == 0) {
        r.at = static_cast<uint32_t>(r.tag);
    } else {
        t[0] = qwords | TAG_CNT << 28;
        t[1] = t[2] = t[3] = 0;
    }
    r.tag = -1;
}

void send_stream(Held &r, bool last);

/* room for count words in the open CNT tag: a stream that would fill goes
 * at once, and a tag that would pass its most closes */
void room_made(Held &r, uint32_t count)
{
    if (r.at + count + STREAM_SPARE > STREAM_QWORDS * 4) {
        send_stream(r, false);
    }
    open_tag(r);
    if ((r.at - static_cast<uint32_t>(r.tag) + count) / 4 + 2 > TAG_MOST) {
        close_tag(r);
        open_tag(r);
    }
}

/* the staging has no tags, and each draw saw its room at its start
 * (begin_draw). most calls find the tag open and room in it and in the
 * stream, and return here, where room_made's call made a frame each time */
inline void room(Held &r, uint32_t count)
{
    if (!r.chain) {
        return;
    }
    if (r.tag >= 0 && r.at + count + STREAM_SPARE <= STREAM_QWORDS * 4 &&
        (r.at - static_cast<uint32_t>(r.tag) + count) / 4 + 2 <= TAG_MOST) {
        return;
    }
    room_made(r, count);
}

/* one of VIF1's own codes */
void vif(Held &r, uint32_t code)
{
    room(r, 4);
    close_direct(r);
    put(r, code);
}

/* room for qwords of the GIF's in the open DIRECT, or a new one's */
u64 *gif(Held &r, uint32_t qwords)
{
    room(r, qwords * 4 + 8);
    if (r.direct >= 0 && (r.at - static_cast<uint32_t>(r.direct) - 1) / 4 + qwords > DIRECT_MOST) {
        close_direct(r);
    }
    if (r.direct < 0) {
        if (r.vu_since) {
            put(r, vif_code(VIF_FLUSH, 0, 0));
            r.vu_since = false;
            r.flushes++;
        }
        /* a DIRECT's qwords start at a qword's start */
        while (r.at % 4 != 3) {
            put(r, 0);
        }
        r.direct = static_cast<int32_t>(r.at);
        put(r, 0);
    }
    u64 *p = reinterpret_cast<u64 *>(words(r) + r.at);

    r.at += qwords * 4;
    return p;
}

/* the GS's texels from the EE's memory, qwords of them, after their
 * transfer's registers: each part of a GIF tag's most by its own DIRECT,
 * its texels by a REF tag. texels the stream sends lie as they are until
 * it's sent */
void send_texels(Held &r, const void *texels, uint32_t qwords)
{
    const uint8_t *from = static_cast<const uint8_t *>(texels);

    for (uint32_t done = 0; done < qwords;) {
        uint32_t n = std::min(qwords - done, IMAGE_MOST);

        room(r, 16);
        close_direct(r);
        if (r.vu_since) {
            put(r, vif_code(VIF_FLUSH, 0, 0));
            r.vu_since = false;
            r.flushes_texels++;
        }
        while (r.at % 4 != 3) {
            put(r, 0);
        }
        put(r, vif_code(VIF_DIRECT, 0, n + 1));
        u64 *p = reinterpret_cast<u64 *>(words(r) + r.at);

        p[0] = GIF_TAG(n, 1, 0, 0, GSKIT_GIF_FLG_IMAGE, 0);
        p[1] = 0;
        r.at += 4;
        close_tag(r);
        uint32_t *t = words(r) + r.at;

        t[0] = n | TAG_REF << 28;
        t[1] = physical(from + done * 16);
        t[2] = t[3] = 0;
        r.at += 4;
        done += n;
    }
}

/* the stream so far to VIF1, once the one before is sent, and the EE
 * writes the other. a stream draws into the picture's buffer, so it waits
 * for the last picture's flip, the buffer showing till then. the last of
 * a picture's ends in the GS's FINISH, which the flip waits for */
void send_stream(Held &r, bool last)
{
    close_tag(r);
    uint32_t *t = words(r) + r.at;

    t[0] = TAG_END << 28;
    t[1] = t[2] = t[3] = 0;
    r.at += 4;
    r.most_queue = std::max(r.most_queue, r.at * 4);
    /* the last picture shows from the buffer this stream would draw
     * into, till the blank after the GS has drawn it */
    {
        uint32_t began = sceKernelGetSystemTimeLow();
        bool said = false;

        while (flip_pending >= 0) {
            if (!said && sceKernelGetSystemTimeLow() - began > WAIT_SAY_US) {
                stuck("the flip");
                said = true;
            }
        }
        uint32_t flipped = sceKernelGetSystemTimeLow();

        flip_wait_us += flipped - began;
        vif_wait();
        vif_wait_us += sceKernelGetSystemTimeLow() - flipped;
    }
    /* what was let go goes a picture on, at a picture's last stream: a
     * stream the ring's fill sends early comes before the picture's
     * deferred draws and sorted blends, which may still read a batch let go
     * before it. freed at that early stream, a model cache's batch was
     * taken again while the picture's last stream read it, and its VIF
     * codes, packed with it (ps2_vu_pack), were another's bytes: VIF1 took
     * a normal for a DIRECT and waited for its data, in Sky Deck */
    if (last) {
        for (void *p : r.dying_sent) {
            free(p);
        }
        r.dying_sent.swap(r.dying);
        r.dying.clear();
        for (void *lender : r.returns_sent) {
            ps2_texture_returned(lender);
        }
        r.returns_sent.swap(r.returns);
        r.returns.clear();
    }
    r.uploads.clear();
    if (last) {
        *GS_CSR = 2;
    }
    FlushCache(0);
    *D1_QWC = 0;
    *D1_TADR = physical(words(r));
    *D1_CHCR = 0x105; /* from memory, a chain, no tags to VIF1 */
    if (last) {
        last_sent_cycles = cycles();
    }
    r.writing ^= 1;
    r.out_words = r.stream[r.writing];
    r.at = 0;
    r.tag = -1;
    r.direct = -1;
}

/* registers by address and data, as an A+D packet. count is at most 8 */
void send_registers(Held &r, const uint64_t *values, const uint64_t *names, int count)
{
    if (count == 0) {
        return;
    }
    u64 *p = gif(r, static_cast<uint32_t>(count) + 1);

    *p++ = GIF_TAG_AD(count);
    *p++ = GIF_AD;
    for (int i = 0; i < count; i++) {
        *p++ = values[i];
        *p++ = names[i];
    }
}

/* the primitive the next REGLIST packet draws: its GIF tag's own PRIM is
 * read in PACKED mode alone, so the register goes ahead of it */
void set_prim(Held &r, uint64_t prim)
{
    uint64_t name = GS_PRIM;

    send_registers(r, &prim, &name, 1);
}

/* the GS's depth test for State's compares, on 1/z. the GS has no test
 * that passes the farther, so those pass always */
uint64_t depth_test(uint8_t depth)
{
    switch (depth & 7) {
    case SA_DEPTH_NEVER:
        return 0;
    case SA_DEPTH_GREATER:
        return 3;
    case SA_DEPTH_GEQUAL:
    case SA_DEPTH_EQUAL:
        return 2;
    default:
        return 1;
    }
}

/* the GS's blend for the PowerVR's two factors: (A - B) * C + D, of the
 * source's color, the screen's and zero, by the source's alpha or a fixed
 * one. a pair it can't give takes the usual alpha blend */
uint64_t blend_of(uint8_t src, uint8_t dst)
{
    enum { CS = 0, CD = 1, ZERO = 2, AS = 0, FIX = 2 };

    if (src == SA_BLEND_SRC_ALPHA && dst == SA_BLEND_ONE) {
        return GS_SETREG_ALPHA(CS, ZERO, AS, CD, 0);
    }
    if (src == SA_BLEND_ONE && dst == SA_BLEND_ONE) {
        return GS_SETREG_ALPHA(CS, ZERO, FIX, CD, 0x80);
    }
    if (src == SA_BLEND_ONE && dst == SA_BLEND_ZERO) {
        return GS_SETREG_ALPHA(CS, ZERO, FIX, ZERO, 0x80);
    }
    if (src == SA_BLEND_SRC_ALPHA && dst == SA_BLEND_ZERO) {
        return GS_SETREG_ALPHA(CS, ZERO, AS, ZERO, 0);
    }
    if (src == SA_BLEND_ZERO && dst == SA_BLEND_INV_SRC_ALPHA) {
        return GS_SETREG_ALPHA(ZERO, CD, AS, CD, 0);
    }
    if (src == SA_BLEND_ZERO && dst == SA_BLEND_ONE) {
        return GS_SETREG_ALPHA(CS, CS, FIX, CD, 0);
    }
    if (src == SA_BLEND_INV_SRC_ALPHA && dst == SA_BLEND_SRC_ALPHA) {
        return GS_SETREG_ALPHA(CD, CS, AS, CS, 0);
    }
    if (src == SA_BLEND_ONE && dst == SA_BLEND_INV_SRC_ALPHA) {
        /* Cs + Cd * (1 - As): the GS adds Cs whole where (0 - Cd) * As + Cd
         * would need a fourth term, so this takes the alpha blend's */
        return GS_SETREG_ALPHA(CS, CD, AS, CD, 0);
    }
    return GS_SETREG_ALPHA(CS, CD, AS, CD, 0);
}

/* whether a draw takes its offset in the same pass, by HIGHLIGHT2 */
bool highlights(const Draw &d)
{
    return d.offset && d.texture != nullptr && !d.decal && !d.blend;
}

/* the GS's 4-bit and 8-bit formats, whose texels index a CLUT */
constexpr uint32_t PSM_T8 = 0x13, PSM_T4 = 0x14;

/* a format's bits a texel */
uint32_t texel_bits(uint32_t psm)
{
    return psm == GS_PSM_CT32 ? 32 : psm == PSM_T8 ? 8 : psm == PSM_T4 ? 4 : 16;
}

/* the TBW of a texture w texels wide: 64 a unit, and for 4 and 8 bits,
 * whose pages are 128 wide, an even count */
uint32_t tbw_of(uint32_t w, uint32_t psm)
{
    uint32_t units = (w + 63) / 64;

    return psm == PSM_T8 || psm == PSM_T4 ? std::max<uint32_t>(2, (units + 1) & ~1U) : std::max<uint32_t>(1, units);
}

/* the blocks a texture of w by h takes in the GS's memory. its pages lie in
 * rows of TBW: 64 by 32 texels at 32 bits, 64 by 64 at 16, 128 by 64 at 8
 * and 128 by 128 at 4. within a page its blocks lie out of order, 32 and 8
 * bits' by one table and 16 and 4 bits' by another: a texture within one
 * page takes the blocks to the last it reaches */
uint32_t blocks_of(uint32_t w, uint32_t h, uint32_t psm)
{
    static const uint8_t blocks32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21},
                                           {2, 3, 6, 7, 18, 19, 22, 23},
                                           {8, 9, 12, 13, 24, 25, 28, 29},
                                           {10, 11, 14, 15, 26, 27, 30, 31}};
    static const uint8_t blocks16[8][4] = {{0, 2, 8, 10},    {1, 3, 9, 11},    {4, 6, 12, 14},   {5, 7, 13, 15},
                                           {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
    bool table32 = psm == GS_PSM_CT32 || psm == PSM_T8;
    uint32_t page_w = psm == PSM_T8 || psm == PSM_T4 ? 128 : 64;
    uint32_t page_h = psm == GS_PSM_CT32 ? 32 : psm == PSM_T4 ? 128 : 64;
    uint32_t block_w = page_w / (table32 ? 8 : 4), block_h = page_h / (table32 ? 4 : 8);
    uint32_t most = 0;

    if (w >= page_w || h >= page_h) {
        return (w + page_w - 1) / page_w * ((h + page_h - 1) / page_h) * 32;
    }
    for (uint32_t by = 0; by < (h + block_h - 1) / block_h; by++) {
        for (uint32_t bx = 0; bx < (w + block_w - 1) / block_w; bx++) {
            most = std::max<uint32_t>(most, (table32 ? blocks32[by][bx] : blocks16[by][bx]) + 1U);
        }
    }
    return most;
}

/* a texture's blocks: its texels', then its CLUT's where it has one, 16
 * colors as 8 by 2 and 256 as 16 by 16 at 32 bits */
void size_texture(Texture *t)
{
    uint32_t at = 0;

    if (t->levels < 1 || t->level[0].mem == nullptr) {
        t->levels = 1;
        t->level[0] = {t->gs.Mem, t->gs.Width, t->gs.Height, t->gs.TBW, 0};
    }
    /* a level of a page or more starts a page, which the levels before it
     * end at, as each takes whole pages */
    for (uint32_t l = 0; l < t->levels; l++) {
        t->level[l].at = at;
        at += blocks_of(t->level[l].w, t->level[l].h, t->gs.PSM);
    }
    t->texel_blocks = at;
    t->blocks = t->texel_blocks +
                (t->clut_colors == 0 ? 0 : t->clut_colors == 16 ? blocks_of(8, 2, GS_PSM_CT32) : blocks_of(16, 16, GS_PSM_CT32));
}

/* t out of the GS's memory: the room it took serves another. a fixed
 * texture lies in no list, and erasing the end, where t isn't there, was
 * undefined */
void unplace(Held &r, Texture *t)
{
    if (t->block >= 0) {
        auto it = std::find(r.resident.begin(), r.resident.end(), t);

        if (it != r.resident.end()) {
            r.resident.erase(it);
        }
        t->block = -1;
    }
}

/* a movie's picture to the GS's memory at block: the IPU's 16 by 16
 * blocks of 32 bits, a block's rows one after another and the blocks in
 * rows of the picture's, each block a transfer to its own place, so the
 * EE copies none of them */
void transfer_blocks(Held &r, uint32_t block, uint32_t tbw, uint32_t w, uint32_t h, const void *bytes)
{
    uint64_t values[2] = {GS_SETREG_BITBLTBUF(0, 0, 0, block, tbw, GS_PSM_CT32), GS_SETREG_TRXREG(16, 16)};
    uint64_t names[2] = {GS_BITBLTBUF, GS_TRXREG};
    const uint8_t *from = static_cast<const uint8_t *>(bytes);

    send_registers(r, values, names, 2);
    for (uint32_t by = 0; by < h; by += 16) {
        for (uint32_t bx = 0; bx < w; bx += 16) {
            uint64_t place[2] = {GS_SETREG_TRXPOS(0, 0, bx, by, 0), 0};
            uint64_t place_names[2] = {GS_TRXPOS, GS_TRXDIR};

            send_registers(r, place, place_names, 2);
            send_texels(r, from, 16 * 16 * 4 / 16);
            from += 16 * 16 * 4;
        }
    }
}

/* t in the GS's memory, its texels sent where it lies there no more: in
 * the first room for it, made by putting out the textures bound longest
 * ago. one bound earlier in the picture may go: the GS draws what used it
 * before the texels over it come. false where it can't fit */
/* a picture's transfer to the GS's memory at block: its registers, then its
 * bytes from the EE's memory */
void transfer(Held &r, uint32_t block, uint32_t tbw, uint32_t psm, uint32_t w, uint32_t h, const void *bytes)
{
    uint64_t values[4] = {GS_SETREG_BITBLTBUF(0, 0, 0, block, tbw, psm), GS_SETREG_TRXPOS(0, 0, 0, 0, 0),
                          GS_SETREG_TRXREG(w, h), 0};
    uint64_t names[4] = {GS_BITBLTBUF, GS_TRXPOS, GS_TRXREG, GS_TRXDIR};

    send_registers(r, values, names, 4);
    send_texels(r, bytes, (w * h * texel_bits(psm) / 8 + 15) / 16);
}

/* a fixed texture's place: the room above the VRAM manager's, taken once,
 * downward from the top. what lies there of the manager's goes out */
int32_t place_fixed(Held &r, Texture *t)
{
    uint32_t align = t->blocks >= 32 ? 32 : 1;
    uint32_t at = (r.fixed_low - t->blocks) & ~(align - 1);

    if (r.fixed_low < t->blocks || at < r.vram_first + 1024) {
        return -1;
    }
    for (size_t i = r.resident.size(); i-- > 0;) {
        Texture *o = r.resident[i];

        if (static_cast<uint32_t>(o->block) + o->blocks > at) {
            unplace(r, o);
        }
    }
    r.fixed_low = at;
    r.fixed_blocks += t->blocks;
    return static_cast<int32_t>(at);
}

bool place(Held &r, Texture *t)
{
    if (t->used != r.pictures) {
        r.distinct++;
    }
    t->used = r.pictures;
    if (t->block >= 0) {
        return true;
    }
    uint32_t align = t->blocks >= 32 ? 32 : 1;
    int32_t at;

    if (t->fixed) {
        at = place_fixed(r, t);
        if (at < 0) {
            t->fixed = false;
        }
    }
    /* the ring (RENDERER.md stage 2): the next room after the texture placed
     * last, back at the bottom where the fixed textures' room comes. what
     * lay there goes out: the GS drew with it before these texels come, and
     * a sorted picture's draws of one texture run together, so what goes
     * out is what was used longest ago */
    if (!t->fixed) {
        uint32_t first = (r.vram_first + align - 1) & ~(align - 1);

        at = static_cast<int32_t>((r.ring_at + align - 1) & ~(align - 1));
        if (static_cast<uint32_t>(at) + t->blocks > r.fixed_low) {
            if (first + t->blocks > r.fixed_low) {
                return false;
            }
            at = static_cast<int32_t>(first);
            r.ring_wraps++;
        }
        uint32_t end = static_cast<uint32_t>(at) + t->blocks;

        /* the resident lie by their blocks, none over another, so their ends
         * run in order too: those over the room are one run of them, found
         * by a search where each bind once looked at all */
        auto first_over = std::partition_point(r.resident.begin(), r.resident.end(), [at](const Texture *o) {
            return static_cast<uint32_t>(o->block) + o->blocks <= static_cast<uint32_t>(at);
        });
        auto past_over = first_over;

        while (past_over != r.resident.end() && static_cast<uint32_t>((*past_over)->block) < end) {
            (*past_over)->block = -1;
            ++past_over;
        }
        r.resident.erase(first_over, past_over);
        r.ring_at = end;
    }
    t->block = at;
    if (!t->fixed) {
        r.resident.insert(std::upper_bound(r.resident.begin(), r.resident.end(), t,
                                           [](const Texture *a, const Texture *b) { return a->block < b->block; }),
                          t);
    }
    /* the texels, each level's, then the CLUT after them */
    if (t->ipu_blocks) {
        transfer_blocks(r, static_cast<uint32_t>(at), t->gs.TBW, t->gs.Width, t->gs.Height, t->gs.Mem);
    }
    for (uint32_t l = 0; !t->ipu_blocks && l < t->levels; l++) {
        const Texture::Level &v = t->level[l];

        transfer(r, static_cast<uint32_t>(at) + v.at, v.tbw, t->gs.PSM, v.w, v.h, v.mem);
        if (l > 0) {
            r.sent_bytes += v.w * v.h * texel_bits(t->gs.PSM) / 8;
        }
    }
    if (t->clut_colors != 0) {
        bool sixteen = t->clut_colors == 16;

        transfer(r, static_cast<uint32_t>(at) + t->texel_blocks, 1, GS_PSM_CT32, sixteen ? 8 : 16, sixteen ? 2 : 16,
                 t->clut);
    }
    r.uploads.push_back(t);
    r.sends++;
    r.sent_bytes += t->gs.Width * t->gs.Height * texel_bits(t->gs.PSM) / 8 + t->clut_colors * 4;
    /* the GS reads the new texels after a TEXFLUSH, which the next TEX0
     * sends */
    r.tex0 = 0;
    return true;
}

/* send what d changes of the registers. a texture binds first, which may
 * send its texels ahead of the draw. tfx overrides the draw's texture
 * function where it isn't -1 */
void apply_state(Held &r, const Draw &d)
{
    uint64_t values[12], names[12];
    int count = 0;
    uint64_t tex0 = r.tex0, tex1, clamp, alpha, test, zbuf, dthe;
    uint64_t miptbp1 = r.miptbp1, miptbp2 = r.miptbp2;
    bool mip = false;

    r.applies++;
    /* the sort puts draws of one state together: the last draw's state
     * holds, its texture still bound, or differs in K alone */
    if (r.applied_ok && r.sent && d.texture == r.bound && d.same_but_k(r.applied)) {
        r.applies_kept++;
        if (d.k == r.applied.k) {
            return;
        }
        tex1 = d.mip ? GS_SETREG_TEX1(0, d.texture->levels - 1, d.linear ? 1 : 0, d.linear ? 4 : 2, 0, 0,
                                      static_cast<uint64_t>(static_cast<uint16_t>(d.k) & 0xfffU))
                     : GS_SETREG_TEX1(0, 0, d.linear ? 1 : 0, d.linear ? 1 : 0, 0, 0, 0);
        if (tex1 != r.tex1) {
            uint64_t name = GS_TEX1_1;

            send_registers(r, &tex1, &name, 1);
            r.tex1 = tex1;
        }
        r.applied = d;
        return;
    }
    if (d.texture != nullptr) {
        Texture *t = const_cast<Texture *>(d.texture);
        /* a texture moves only at a bind, so the texture last bound stays
         * where it lies until another binds */
        if (t != r.bound) {
            uint32_t began = stamp();

            if (!place(r, t)) {
                fprintf(stderr, "sa1: a %ux%u texture is past the GS's memory\n", static_cast<unsigned>(t->gs.Width),
                        static_cast<unsigned>(t->gs.Height));
            }
            r.bind_us += stamp() - began;
            r.bound = t;
        }
        unsigned int block = t->block >= 0 ? static_cast<unsigned>(t->block) : r.vram_first;
        int tfx = d.decal ? TFX_DECAL : highlights(d) ? TFX_HIGHLIGHT2 : TFX_MODULATE;
        /* a CLUT's texture loads its CLUT, at 32 bits after its texels, as
         * its TEX0 is set */
        bool clut = t->clut_colors != 0;

        tex0 = GS_SETREG_TEX0(block, t->gs.TBW, t->gs.PSM, t->tw, t->th, d.alpha ? 1 : 0, tfx,
                              clut ? block + t->texel_blocks : 0, 0, 0, 0, clut ? 1 : 0);
        /* the levels past the first, three to each of MIPTBP1 and 2 */
        mip = d.mip && t->levels > 1;
        if (mip) {
            uint64_t words[2] = {0, 0};

            for (uint32_t l = 1; l < t->levels; l++) {
                const Texture::Level &v = t->level[l];
                uint64_t place = static_cast<uint64_t>(block + v.at) | static_cast<uint64_t>(v.tbw) << 14;

                words[(l - 1) / 3] |= place << (20 * ((l - 1) % 3));
            }
            miptbp1 = words[0];
            miptbp2 = words[1];
        }
    }
    /* mipmapped, the GS's level is log2 of the depth, plus K: the nearest
     * level, filtered as the draw's are */
    tex1 = mip ? GS_SETREG_TEX1(0, d.texture->levels - 1, d.linear ? 1 : 0, d.linear ? 4 : 2, 0, 0,
                                static_cast<uint64_t>(static_cast<uint16_t>(d.k) & 0xfffU))
               : GS_SETREG_TEX1(0, 0, d.linear ? 1 : 0, d.linear ? 1 : 0, 0, 0, 0);
    clamp = GS_SETREG_CLAMP(d.clamp_u ? 1 : 0, d.clamp_v ? 1 : 0, 0, 0, 0, 0);
    alpha = blend_of(d.src, d.dst);
    /* a blend by the source's alpha over what lies behind rewrites every
     * pixel the triangle covers, on a 16-bit screen at a cost: the GS's
     * blend rounds down, so a texel of the faintest alpha still darkens a
     * pixel by one of the screen's steps, and the effect's clear texels
     * show as a dark square. a texel too faint to brighten one step (of 128,
     * under FAINT) isn't written: alpha 0's never were seen */
    constexpr uint32_t FAINT = 4;
    bool faint = d.blend && !d.cut && d.src == SA_BLEND_SRC_ALPHA &&
                 (d.dst == SA_BLEND_ONE || d.dst == SA_BLEND_INV_SRC_ALPHA);

    /* a solid batch's solid pixel writes its depth (solid_once). its alpha
     * is a solid texel's 0x80 times the material's whole alpha, which VU1's
     * model program makes 0x7f: 255 times 128/255 truncates to 127. GREATER
     * than 0x80 passed no pixel, each failed to the color alone, and a
     * model's blends hid nothing of their own: Sonic's cheek, whose texture
     * is blue past its tan circle, sorted before the muzzle that lies over
     * its edge, and the blue showed through as a line */
    test = d.solid   ? GS_SETREG_TEST(1, 5, 0x7f, 1, 0, 0, 1, depth_test(d.depth))
           : d.cut   ? GS_SETREG_TEST(1, 6, 0x40, 0, 0, 0, 1, depth_test(d.depth))
           : faint ? GS_SETREG_TEST(1, 5, FAINT, 0, 0, 0, 1, depth_test(d.depth))
                   : GS_SETREG_TEST(0, 6, 0x40, 0, 0, 0, 1, depth_test(d.depth));
    /* the dither stays off: the GS dithers only for a 16-bit screen, and
     * the screen is 32-bit (show_buffer) */
    dthe = 0;
    zbuf = GS_SETREG_ZBUF(r.gs->ZBuffer / 8192, r.gs->PSMZ, d.depth_write && (!d.blend || d.solid) ? 0 : 1);
    if (mip && (!r.sent || miptbp1 != r.miptbp1 || miptbp2 != r.miptbp2)) {
        values[count] = miptbp1;
        names[count++] = GS_MIPTBP1_REG;
        values[count] = miptbp2;
        names[count++] = GS_MIPTBP2_REG;
        r.miptbp1 = miptbp1;
        r.miptbp2 = miptbp2;
    }
    if (d.texture != nullptr && (!r.sent || tex0 != r.tex0)) {
        values[count] = 0;
        names[count++] = GS_TEXFLUSH;
        values[count] = tex0;
        names[count++] = GS_TEX0_1;
    }
    if (!r.sent || tex1 != r.tex1) {
        values[count] = tex1;
        names[count++] = GS_TEX1_1;
    }
    if (!r.sent || clamp != r.clamp) {
        values[count] = clamp;
        names[count++] = GS_CLAMP_1;
    }
    if (d.blend && (!r.sent || alpha != r.alpha)) {
        values[count] = alpha;
        names[count++] = GS_ALPHA_1;
        r.alpha = alpha;
    }
    if (!r.sent || test != r.test) {
        values[count] = test;
        names[count++] = GS_TEST_1;
    }
    if (!r.sent || zbuf != r.zbuf) {
        values[count] = zbuf;
        names[count++] = GS_ZBUF_1;
    }
    if (!r.sent || dthe != r.dthe) {
        values[count] = dthe;
        names[count++] = GS_DTHE;
        r.dthe = dthe;
    }
    /* an A+D packet takes 8 at most */
    send_registers(r, values, names, std::min(count, 8));
    if (count > 8) {
        send_registers(r, values + 8, names + 8, count - 8);
    }
    r.tex0 = tex0;
    r.tex1 = tex1;
    r.clamp = clamp;
    r.test = test;
    r.zbuf = zbuf;
    r.sent = true;
    r.applied = d;
    r.applied_ok = true;
}

/* d's state, where it isn't the last draw's: the sort puts draws of one
 * state together, and a draw of the last's state, K and all, returns here
 * before apply_state's frame is made */
inline void apply(Held &r, const Draw &d)
{
    if (r.applied_ok && r.sent && d.texture == r.bound && d.k == r.applied.k && d.same_but_k(r.applied)) {
        r.applies++;
        r.applies_kept++;
        return;
    }
    apply_state(r, d);
}

/* the deferred draws (RENDERER.md's stage 2). while a picture is open, an
 * opaque draw sends neither its state nor its texture: its bytes, as VIF1
 * takes them, go to the picture's staging, and a record keeps its state,
 * the palette it lights by and where its bytes lie. at the picture's
 * blends, flush_deferred sends the records sorted by palette, then
 * texture, then the rest of their state: each one's state, its texture's
 * texels among it where they need sending, then its bytes by a REF tag,
 * as they lie. so a texture goes to the GS once for all its draws, just
 * before them, and its room in the GS's memory serves the next texture
 * after them. blends, and the screen's own pixels after them, draw at
 * once, as before */
void drop_now(Held &r, Texture *t);

/* the textures dropped while a draw held them, now none does */
void drop_doomed(Held &r)
{
    for (Texture *t : r.doomed) {
        drop_now(r, t);
    }
    r.doomed.clear();
}
void send_palette(Held &r, uint32_t index);
void flush_deferred(Held &r);

/* a palette's entry as model.vsm reads it, from its color and offset, ARGB:
 * a channel a word, the color's red, green, blue and alpha, each a whole
 * number, plus the offset's red, green and blue and the most of its three
 * (a highlight's) over 256, which a float holds exactly. VU1 parts them
 * with two conversions and a subtraction, all four at once */
void palette_entry(float *f, uint32_t color, uint32_t offset)
{
    uint32_t most = std::max(offset >> 16 & 0xff, std::max(offset >> 8 & 0xff, offset & 0xff));

    f[0] = static_cast<float>(color >> 16 & 0xff) + static_cast<float>(offset >> 16 & 0xff) / 256.0F;
    f[1] = static_cast<float>(color >> 8 & 0xff) + static_cast<float>(offset >> 8 & 0xff) / 256.0F;
    f[2] = static_cast<float>(color & 0xff) + static_cast<float>(offset & 0xff) / 256.0F;
    f[3] = static_cast<float>(color >> 24) + static_cast<float>(most) / 256.0F;
}

/* a draw's state apart from its texture, for the sort */
uint32_t state_key(const Draw &d)
{
    return static_cast<uint32_t>(d.decal) | d.alpha << 1 | d.clamp_u << 2 | d.clamp_v << 3 | d.linear << 4 |
           d.cut << 5 | static_cast<uint32_t>(d.depth) << 6 | d.depth_write << 9 | d.offset << 10 |
           static_cast<uint32_t>(d.fog) << 11;
}

/* a draw of at most words words of VIF1's begins: deferred, the EE writing
 * the staging, where the picture defers its opaque draws and the staging
 * has room; else at once, its state sent. palette says whether it lights
 * by the picture's palette (ps2_vu_palette) */
void begin_draw(Held &r, const Draw &d, uint32_t words_most, bool palette, bool second = false)
{
    /* a draw's offset pass is a blend, which draws at once unless its first
     * pass waits in the list: then it waits right behind it */
    bool follows = second && r.base_deferred && !r.deferred.empty();

    if (!r.defer || !r.picture || (d.blend && !follows) || r.recording) {
        r.base_deferred = false;
        apply(r, d);
        return;
    }
    if (r.parked.at + words_most + 64 > STAGING_QWORDS * 4) {
        /* the staging is full: what it holds goes now, and the rest of
         * the picture draws at once */
        flush_deferred(r);
        r.flushed_early++;
        r.base_deferred = false;
        apply(r, d);
        return;
    }
    uint32_t lit_by = palette ? r.palette_now : NO_PALETTE;

    /* a draw of the last record's state and palette, whose words would
     * follow its words in the staging, joins it: one record, one place in
     * the sort and one REF where there were two */
    if (!follows && !r.deferred.empty()) {
        Held::Deferred &last = r.deferred.back();

        if (last.second == 0 && last.end == r.parked.at && last.end != last.first && last.palette == lit_by &&
            last.d.k == d.k && last.d.same_but_k(d)) {
            swap_out(r);
            r.recording = true;
            r.base_deferred = true;
            r.draws_joined++;
            return;
        }
    }
    Held::Deferred rec = {d, lit_by, 0, 0, false, static_cast<uint32_t>(r.deferred.size()), state_key(d), d.texture,
                          0};

    if (follows) {
        const Held::Deferred &base = r.deferred.back();

        rec.palette = base.palette;
        rec.order = base.order;
        rec.key = base.key;
        rec.by = base.by;
        rec.second = 1;
    }
    swap_out(r);
    /* the draw's first DIRECT waits for VU1's work before it, which the
     * sort may make any */
    r.vu_since = true;
    r.recording = true;
    r.base_deferred = !follows;
    rec.first = rec.end = r.at;
    r.deferred.push_back(rec);
}

void end_draw(Held &r)
{
    if (!r.recording) {
        return;
    }
    close_direct(r);
    while (r.at % 4 != 0) {
        put(r, 0);
    }
    Held::Deferred &last = r.deferred.back();

    last.end = r.at;
    last.vu_end = r.vu_since;
    if (last.end == last.first) {
        r.deferred.pop_back();
        r.base_deferred = false;
    }
    r.recording = false;
    swap_out(r);
}

/* words of VIF1's from the EE's memory, by REF tags of the stream */
void send_chunk(Held &r, const uint32_t *from, uint32_t count)
{
    for (uint32_t done = 0; done < count;) {
        uint32_t n = std::min(count - done, TAG_MOST * 4);

        /* past a REF no tag is open: room's tag would close empty, as
         * nothing, where the stream has room */
        if (!r.chain || r.tag >= 0 || r.direct >= 0 || r.at % 4 != 0 ||
            r.at + 8 + STREAM_SPARE > STREAM_QWORDS * 4) {
            room(r, 8);
            close_tag(r);
        }
        uint32_t *t = words(r) + r.at;

        t[0] = n / 4 | TAG_REF << 28;
        t[1] = physical(from + done);
        t[2] = t[3] = 0;
        r.at += 4;
        done += n;
    }
}

/* the deferred draws to the stream, sorted, and the picture's draws at once
 * after them */
void flush_deferred(Held &r)
{
    r.staging_most = std::max(r.staging_most, r.parked.at * 4);
    r.defer = false;
    /* a picture of no deferred draws drops the doomed too, where no blend
     * holds one: the logo's, the movies' and the title's pictures had none,
     * so a stage's textures, and the TIM2 files they drew from, stayed to
     * the next stage's first scene, past its loads. a soak of the title's
     * demos ran the heap out in the third's, Speed Highway's 2.6 MB held */
    if (r.deferred.empty()) {
        if (r.blends.empty()) {
            drop_doomed(r);
        }
        return;
    }
    std::vector<Held::Deferred> &list = r.deferred;

    std::vector<uint32_t> &order = r.deferred_order;

    r.deferred_most = std::max(r.deferred_most, static_cast<uint32_t>(list.size()));
    /* the records' indices sorted, not the records, each a draw's state:
     * by its palette, its texture, its state's key and its place, which
     * sorts a draw's offset pass right after its first (order and second
     * go as the index does). each record's five as one 64-bit key, where
     * they fit, which the sort compares as one number */
    order.resize(list.size());
    static std::vector<uint64_t> packed;
    bool fits = list.size() < (1U << 18);

    packed.resize(list.size());
    for (uint32_t i = 0; fits && i < list.size(); i++) {
        const Held::Deferred &a = list[i];
        uint32_t palette = a.palette == NO_PALETTE ? 31U : a.palette;
        uintptr_t by = reinterpret_cast<uintptr_t>(a.by);

        fits = palette < 31U || a.palette == NO_PALETTE;
        fits = fits && by < (static_cast<uintptr_t>(1) << 27) && a.key < (1U << 14);
        packed[i] = static_cast<uint64_t>(palette) << 59 | static_cast<uint64_t>(by) << 32 |
                    static_cast<uint64_t>(a.key) << 18 | i;
    }
    if (fits) {
        std::sort(packed.begin(), packed.end());
        for (uint32_t i = 0; i < list.size(); i++) {
            order[i] = static_cast<uint32_t>(packed[i] & ((1U << 18) - 1));
        }
    } else {
        for (uint32_t i = 0; i < order.size(); i++) {
            order[i] = i;
        }
        std::sort(order.begin(), order.end(), [&list](uint32_t ia, uint32_t ib) {
            const Held::Deferred &a = list[ia], &b = list[ib];

            if (a.palette != b.palette) {
                return a.palette < b.palette;
            }
            if (a.by != b.by) {
                return reinterpret_cast<uintptr_t>(a.by) < reinterpret_cast<uintptr_t>(b.by);
            }
            if (a.key != b.key) {
                return a.key < b.key;
            }
            return a.order != b.order ? a.order < b.order : a.second < b.second;
        });
    }
    const uint32_t *staged = r.parked.words;
    uint32_t sent_palette = NO_PALETTE;

    for (uint32_t index : order) {
        const Held::Deferred &rec = list[index];

        if (rec.palette != NO_PALETTE && rec.palette != sent_palette) {
            send_palette(r, rec.palette);
            sent_palette = rec.palette;
        }
        apply(r, rec.d);
        uint32_t from = rec.first;

        for (uint32_t e = rec.ext_first; e < rec.ext_first + rec.ext_count; e++) {
            const Held::Ext &x = r.exts[e];

            send_chunk(r, staged + from, x.at - from);
            send_chunk(r, static_cast<const uint32_t *>(x.corners), x.qwords * 4);
            from = x.at;
        }
        send_chunk(r, staged + from, rec.end - from);
        r.vu_since = rec.vu_end;
    }
    list.clear();
    r.exts.clear();
    /* the picture's blends, drawn after these, may hold a doomed texture
     * yet: draw_blends drops them once it has drawn */
    if (r.blends.empty()) {
        drop_doomed(r);
    }
}

/* the picture's palette of index to VU1's memory, once VU1's batches before
 * are done: its table by a REF tag, from the picture's room of them */
void send_palette(Held &r, uint32_t index)
{
    room(r, 16);
    close_direct(r);
    put(r, vif_code(VIF_FLUSHE, 0, 0));
    while (r.at % 4 != 3) {
        put(r, 0);
    }
    put(r, vif_code(UNPACK_V4_32, VU_PALETTE_ENTRIES & 0xff, VU_PALETTE));
    send_chunk(r,
               reinterpret_cast<const uint32_t *>(r.palette_room[r.pictures & 1] + index * VU_PALETTE_ENTRIES * 4),
               VU_PALETTE_ENTRIES * 4);
    r.vu_palette = r.palette_keys[index];
    r.palettes_sent++;
}

/* a corner's color in the GS's terms: halved where a texture modulates it,
 * alpha always halved. its offset's three stay whole, of 255, and its
 * offset's alpha is the fog its points give it */
void color_of(uint32_t rgba, uint32_t offset, const Draw &d, Corner &c)
{
    bool halve = d.texture != nullptr && !d.decal;
    float scale = halve ? 128.0F / 255.0F : 1.0F;

    c.r = static_cast<float>(rgba & 0xff) * scale;
    c.g = static_cast<float>(rgba >> 8 & 0xff) * scale;
    c.b = static_cast<float>(rgba >> 16 & 0xff) * scale;
    c.a = static_cast<float>(rgba >> 24 & 0xff) * (128.0F / 255.0F);
    c.or_ = static_cast<float>(offset & 0xff);
    c.og = static_cast<float>(offset >> 8 & 0xff);
    c.ob = static_cast<float>(offset >> 16 & 0xff);
    c.fog = static_cast<float>(offset >> 24 & 0xff) * (1.0F / 255.0F);
}

/* a screen's terms: focal x and y, center x and y */
struct Screen {
    float fx, fy, cx, cy;
};

/* how far inside each of the five sides a view point lies */
void inside(const Screen &s, const Corner &c, float out[5])
{
    float x = s.fx * c.x + (s.cx - WIDTH / 2) * c.z;
    float y = s.fy * c.y + (s.cy - HEIGHT / 2) * c.z;
    float wide = REACH * (WIDTH / 2) * c.z, high = REACH * (HEIGHT / 2) * c.z;

    out[0] = c.z - NEAR_Z;
    out[1] = wide - x;
    out[2] = wide + x;
    out[3] = high - y;
    out[4] = high + y;
}

/* how far inside each side a corner in the picture's pixels lies: the near
 * plane's always, and REACH half-frames to each side of the picture's
 * middle, as a view point's. the scene's lines reach their pixels by a
 * view point's projection, so an end just past the near plane lies far
 * out, where the GS's coordinates wrap */
void inside_pixels(const Corner &c, float out[5])
{
    float x = c.x - WIDTH / 2, y = c.y - HEIGHT / 2;
    float wide = REACH * (WIDTH / 2), high = REACH * (HEIGHT / 2);

    out[0] = 1.0F;
    out[1] = wide - x;
    out[2] = wide + x;
    out[3] = high - y;
    out[4] = high + y;
}

Corner between(const Corner &a, const Corner &b, float t)
{
    Corner m;

    m.x = a.x + (b.x - a.x) * t;
    m.y = a.y + (b.y - a.y) * t;
    m.z = a.z + (b.z - a.z) * t;
    m.u = a.u + (b.u - a.u) * t;
    m.v = a.v + (b.v - a.v) * t;
    m.r = a.r + (b.r - a.r) * t;
    m.g = a.g + (b.g - a.g) * t;
    m.b = a.b + (b.b - a.b) * t;
    m.a = a.a + (b.a - a.a) * t;
    m.or_ = a.or_ + (b.or_ - a.or_) * t;
    m.og = a.og + (b.og - a.og) * t;
    m.ob = a.ob + (b.ob - a.ob) * t;
    m.fog = a.fog + (b.fog - a.fog) * t;
    return m;
}

/* the fog table's fog for a corner at 1/z, of 1: 1/z times the density,
 * held to 1 to 256, picks an entry by its exponent and the mantissa's top
 * four bits, and the rest of the mantissa moves from the entry's high byte
 * to its low, as the PowerVR's pixel finds it */
float fog_alpha(const Fog &f, float q)
{
    float z = q * f.density;

    z = z < 1.0F ? 1.0F : z > 255.9999F ? 255.9999F : z;
    /* the float's own bits give the exponent and the mantissa's top four
     * bits, and the rest as the part between entries: the EE's library
     * takes far longer for a logarithm */
    uint32_t b = bits(z);
    int e = static_cast<int>(b >> 23 & 0xff) - 127;
    int index = e * 16 + static_cast<int>(b >> 19 & 15);
    float part = static_cast<float>(b & 0x7ffff) * (1.0F / 524288.0F);

    index = index < 0 ? 0 : index > 127 ? 127 : index;
    return (f.table[index][0] + (f.table[index][1] - f.table[index][0]) * part) * (1.0F / 255.0F);
}

/* the GS's fog for a corner, 255 for none: the table's by its 1/z, or the
 * corner's own under fog by its points */
uint8_t fog_of(const Held &r, const Draw &d, const Corner &v, float q)
{
    float alpha;

    switch (d.fog) {
    case SA_FOG_TABLE:
    case SA_FOG_TABLE2: {
        float z = q * r.fog.density;
        uint32_t b = bits(z < 1.0F ? 1.0F : z > 255.9999F ? 255.9999F : z);

        /* the exponent past 1.0's and the mantissa's top 7 bits */
        return r.fog.gs[(b - 0x3f800000U) >> 16];
    }
    case SA_FOG_VERTEX:
        alpha = v.fog;
        break;
    default:
        return 255;
    }
    alpha = alpha < 0.0F ? 0.0F : alpha > 1.0F ? 1.0F : alpha;
    return static_cast<uint8_t>(255.0F - alpha * 255.0F + 0.5F);
}

/* the corners as the GS takes them, in one packet: RGBAQ, then STQ where
 * textured, then XYZF2. the triangles' corners are pool's, by index, or in
 * pool's order where index is null. pass is 0 for the draw's own, or 1 for
 * a blend's offset, added over it untextured */
void send_packet(Held &r, const Draw &d, const Sent *pool, const uint32_t *index, uint32_t count, int pass)
{
    bool textured = d.texture != nullptr && pass == 0;
    bool fogged = d.fog != SA_FOG_NONE && pass == 0;
    bool high = highlights(d) && pass == 0;
    int regs = textured ? 3 : 2;
    uint64_t prim = GS_SETREG_PRIM(GS_PRIM_PRIM_TRIANGLE, 1, textured ? 1 : 0, fogged ? 1 : 0,
                                   d.blend || pass != 0 ? 1 : 0, 0, 0, 0, 0);
    uint64_t names =
        textured ? (GS_RGBAQ | GS_ST << 4 | GS_XYZF2_REG << 8) : (GS_RGBAQ | GS_XYZF2_REG << 4);
    int offset_x = r.gs->OffsetX, offset_y = r.gs->OffsetY;

    if (count == 0) {
        return;
    }
    /* each corner takes a qword and a half at most, and each packet a few */
    uint32_t words_most = (count * 2 + 16 * (count / (3 * 1024) + 1)) * 4;

    if (pass == 0) {
        begin_draw(r, d, words_most, false);
    } else {
        /* the offset adds over the first pass's pixels, at their depth */
        Draw add = d;

        add.texture = nullptr;
        add.blend = true;
        add.src = SA_BLEND_SRC_ALPHA;
        add.dst = SA_BLEND_ONE;
        add.depth = SA_DEPTH_GEQUAL;
        add.depth_write = false;
        add.cut = false;
        begin_draw(r, add, words_most, false, true);
    }
    /* the GIF's REGLIST form: a register's 64 bits each, half PACKED's
     * room. RGBAQ carries the corner's 1/z, which the GS takes as STQ's Q,
     * then ST, then XYZF2. a packet's loops are at most a GIF tag's 32767,
     * whole triangles, and its words an even count, so an odd one ends in
     * a word the GIF passes over */
    for (uint32_t first = 0; first < count;) {
        uint32_t take = std::min<uint32_t>(count - first, 3 * 1024);
        uint32_t words = take * static_cast<uint32_t>(regs);
        uint32_t qwords = (words + 1) / 2;

        set_prim(r, prim);
        u64 *p = gif(r, qwords + 1);

        *p++ = GIF_TAG(take, 1, 0, 0, GSKIT_GIF_FLG_REGLIST, regs);
        *p++ = names;
        r.triangles += take / 3;
        for (uint32_t k = first; k < first + take; k++) {
            const Sent &s = pool[index != nullptr ? index[k] : k];
            const Corner &v = s.v;
            uint32_t red, green, blue, alpha;

            if (pass != 0) {
                /* the offset, faded as the first pass's fog fades it */
                float keep = d.fog != SA_FOG_NONE ? s.f * (1.0F / 255.0F) : 1.0F;

                red = static_cast<uint32_t>(v.or_ * keep);
                green = static_cast<uint32_t>(v.og * keep);
                blue = static_cast<uint32_t>(v.ob * keep);
                alpha = static_cast<uint32_t>(v.a);
            } else {
                red = static_cast<uint32_t>(v.r);
                green = static_cast<uint32_t>(v.g);
                blue = static_cast<uint32_t>(v.b);
                /* HIGHLIGHT2 adds the alpha to each of the three, and takes
                 * the texel's own alpha */
                alpha = high ? static_cast<uint32_t>(std::max(v.or_, std::max(v.og, v.ob)))
                             : static_cast<uint32_t>(v.a);
            }
            red = red > 255 ? 255 : red;
            green = green > 255 ? 255 : green;
            blue = blue > 255 ? 255 : blue;
            alpha = alpha > 255 ? 255 : alpha;
            *p++ = static_cast<u64>(red | green << 8 | blue << 16 | alpha << 24) | static_cast<u64>(bits(s.q)) << 32;
            if (textured) {
                *p++ = static_cast<u64>(bits(v.u * s.q)) | static_cast<u64>(bits(v.v * s.q)) << 32;
            }
            *p++ = static_cast<u64>(static_cast<uint32_t>(static_cast<int>(s.x * 16.0F) + offset_x) & 0xffff) |
                   static_cast<u64>(static_cast<uint32_t>(static_cast<int>(s.y * 16.0F) + offset_y) & 0xffff) << 16 |
                   (static_cast<u64>(static_cast<uint32_t>(s.z)) & 0xffffffU) << 32 |
                   static_cast<u64>(fogged ? s.f : 255) << 56;
        }
        if (words % 2 != 0) {
            *p++ = 0;
        }
        first += take;
    }
    end_draw(r);
}

/* whether a blend's corners carry an offset to add */
bool lit_offset(const Draw &d, const Sent *pool, const uint32_t *index, uint32_t count)
{
    if (!d.offset || d.texture == nullptr || d.decal || highlights(d)) {
        return false;
    }
    for (uint32_t k = 0; k < count; k++) {
        const Corner &v = pool[index != nullptr ? index[k] : k].v;

        if (v.or_ + v.og + v.ob > 0.0F) {
            return true;
        }
    }
    return false;
}

/* a corner made for the GS from its corner in view space, or in the
 * picture's pixels where screen is set */
void make_sent(const Held &r, const Draw &d, const Screen &s, const Corner &v, bool screen, Sent &t)
{
    float q = screen ? 1.0F : 1.0F / v.z;

    t.v = v;
    t.q = q;
    /* what the screen's own pixels show lies on them whole: a picture of
     * tiles meets at a pixel's edge, where the GS's rule of what a
     * triangle covers leaves no line between two tiles */
    t.x = screen ? floorf(v.x + 0.5F) : s.cx + s.fx * v.x * q;
    t.y = screen ? floorf(v.y + 0.5F) : (s.cy + s.fy * v.y * q - crop()) * y_scale();
    t.z = screen ? (v.z > 1.0F ? DEPTH_MOST / v.z : DEPTH_MOST) : DEPTH_MOST * q;
    t.f = fog_of(r, d, v, screen ? (v.z > 1.0F ? 1.0F / v.z : 1.0F) : q);
}

bool same_place(const Corner &a, const Corner &b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

/* the sides a corner lies outside, a bit each */
uint32_t outside(const Screen &s, const Corner &c, bool screen = false)
{
    float in[5];
    uint32_t mask = 0;

    if (screen) {
        inside_pixels(c, in);
    } else {
        inside(s, c, in);
    }
    for (int side = 0; side < 5; side++) {
        mask |= (in[side] < 0 ? 1U : 0U) << side;
    }
    return mask;
}

/* a draw's corners in view space, and its triangles by their indices,
 * three each, to the GS. each corner goes to view space, is tested against
 * the five sides and projected once, however many triangles share it. a
 * triangle within every side goes whole, one beyond a side goes not at all,
 * and else it is cut, its new corners made beside the draw's. culled as d
 * says, under s. screen is set for corners already in the picture's
 * pixels, whose z is the view's depth. a blend in the world waits for the
 * picture's sort */
void send_draw(Held &r, const Draw &d, const Screen &s, const Corner *corners, uint32_t count,
               const uint32_t *tri, uint32_t indices, bool screen)
{
    std::vector<Sent> &pool = r.sent_corners;
    std::vector<uint32_t> &masks = r.masks, &kept = r.kept_index;

    r.ee_from[r.from] += indices / 3;

    pool.resize(count);
    masks.resize(count);
    kept.clear();
    for (uint32_t i = 0; i < count; i++) {
        masks[i] = outside(s, corners[i], screen);
        /* a corner behind the eye isn't projected: its triangles are cut */
        if ((masks[i] & 1) == 0) {
            make_sent(r, d, s, corners[i], screen, pool[i]);
        }
    }
    for (uint32_t k = 0; k + 2 < indices; k += 3) {
        uint32_t a = tri[k], b = tri[k + 1], c = tri[k + 2];

        /* the walk joins a meshset's strips by triangles of a point twice,
         * which cover nothing */
        if (a >= count || b >= count || c >= count || (masks[a] & masks[b] & masks[c]) != 0 ||
            same_place(corners[a], corners[b]) || same_place(corners[b], corners[c]) ||
            same_place(corners[a], corners[c])) {
            continue;
        }
        uint32_t made[9];
        int n = 0;

        if ((masks[a] | masks[b] | masks[c]) == 0) {
            made[0] = a;
            made[1] = b;
            made[2] = c;
            n = 3;
        } else {
            Corner now[9], next[9];

            now[0] = corners[a];
            now[1] = corners[b];
            now[2] = corners[c];
            n = 3;
            for (int side = 0; side < 5 && n >= 3; side++) {
                int m = 0;

                for (int j = 0; j < n; j++) {
                    const Corner &p = now[j], &q = now[(j + 1) % n];
                    float ip[5], iq[5];

                    if (screen) {
                        inside_pixels(p, ip);
                        inside_pixels(q, iq);
                    } else {
                        inside(s, p, ip);
                        inside(s, q, iq);
                    }
                    if (ip[side] >= 0 && m < 9) {
                        next[m++] = p;
                    }
                    if ((ip[side] >= 0) != (iq[side] >= 0) && m < 9) {
                        next[m++] = between(p, q, ip[side] / (ip[side] - iq[side]));
                    }
                }
                memcpy(now, next, static_cast<size_t>(m) * sizeof *now);
                n = m;
            }
            if (n < 3) {
                continue;
            }
            for (int j = 0; j < n; j++) {
                Sent t;

                make_sent(r, d, s, now[j], screen, t);
                made[j] = static_cast<uint32_t>(pool.size());
                pool.push_back(t);
            }
        }
        /* the polygon's fan: a whole triangle is its one */
        for (int j = 1; j + 1 < n; j++) {
            uint32_t t0 = made[0], t1 = made[j], t2 = made[j + 1];

            if (d.cull != 0) {
                const Sent &p0 = pool[t0], &p1 = pool[t1], &p2 = pool[t2];
                float area = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);

                if ((d.cull == 1 && area > 0) || (d.cull == 2 && area < 0)) {
                    continue;
                }
            }
            if (d.blend && !screen && r.picture) {
                if (blend_room(r, 3)) {
                    Blend bl;

                    bl.d = d;
                    bl.first = static_cast<uint32_t>(r.blend_corners.size());
                    bl.key = depth_key((pool[t0].v.z + pool[t1].v.z + pool[t2].v.z) * (1.0F / 3.0F));
                    r.blend_corners.push_back(pool[t0]);
                    r.blend_corners.push_back(pool[t1]);
                    r.blend_corners.push_back(pool[t2]);
                    r.blends.push_back(bl);
                    continue;
                }
                r.blends_past++;
            }
            kept.push_back(t0);
            kept.push_back(t1);
            kept.push_back(t2);
        }
    }
    uint32_t left = static_cast<uint32_t>(kept.size());

    send_packet(r, d, pool.data(), kept.data(), left, 0);
    if (lit_offset(d, pool.data(), kept.data(), left)) {
        send_packet(r, d, pool.data(), kept.data(), left, 1);
    }
}

/* corners three to a triangle, in order */
void send_triangles(Held &r, const Draw &d, const Screen &s, const Corner *tri, uint32_t count, bool screen)
{
    std::vector<uint32_t> &order = r.order;

    if (order.size() < count) {
        uint32_t from = static_cast<uint32_t>(order.size());

        order.resize(count);
        for (uint32_t i = from; i < count; i++) {
            order[i] = i;
        }
    }
    send_draw(r, d, s, tri, count, order.data(), count - count % 3, screen);
}

/* the picture's waiting blends, the farthest first, each run of one state
 * as a packet */
void send_vu(Held &r, const Draw &d, const Placed &placed, const psp_corner *corners, uint32_t count, bool reversed,
             int pass = 0);
void vu_batch_ref(Held &r, const Draw &d, const ps2_vu_shade *shade, const float *corners, uint32_t count,
                  bool offset_pass = false);

/* whether a model's batch that blends draws its solid pixels' depth. the
 * PowerVR sorts what blends by the pixel, so a model's solid pixels hide
 * what lies behind them on the model itself, whatever its triangles'
 * order, where the picture's sort takes a batch at one depth and a blend
 * writes no depth: character select's shoes, whose soles came over the
 * legs. where the batch's pixels are each clear or solid, its texture's
 * texels so and its alpha the material's whole one (models.h's shade), a
 * blend by the source's alpha draws a solid pixel (alpha 0x80) as an opaque
 * draw does, its depth written, and the rest, clear, by the color alone.
 * a filtered pixel at a texture's edge lies between, and draws as the
 * blend's others; one too faint to show (draw_state's FAINT) draws too,
 * where it was dropped. a batch with alpha between keeps the blend's
 * draw: a first pass of its solid pixels for every such blend took a
 * millisecond of most places */
bool solid_once(const Draw &d, const ps2_vu_shade &shade)
{
    return d.blend && d.depth_write && d.src == SA_BLEND_SRC_ALPHA && d.dst == SA_BLEND_INV_SRC_ALPHA && !d.cut &&
           (d.texture == nullptr || d.texture->whole) && !highlights(d) && shade.scale[3] == 0.0F &&
           shade.add[3] >= 255.0F;
}

void draw_blends(Held &r)
{
    std::vector<Blend> &b = r.blends;
    std::vector<uint32_t> &order = r.blend_order, &run = r.kept_index;
    static uint32_t counts[DEPTH_KEYS];
    uint32_t n = static_cast<uint32_t>(b.size());

    /* the opaque draws go first, sorted, and what draws after the blends'
     * sort draws at once */
    flush_deferred(r);
    r.opaque_sends += r.sends - r.picture_sends;
    if (n == 0) {
        drop_doomed(r);
        return;
    }
    r.most_blends = std::max<uint32_t>(r.most_blends, n);
    r.blend_triangles += n;
    /* by key, the farthest first, each key's in the order they came. a
     * picture's few hundred sort as words of the key's distance from the
     * largest over the index, which order the same, where a counting sort
     * cleared and ran over all DEPTH_KEYS keys each picture; past a few
     * thousand, the counting sort: each key's count, then the place each
     * key starts at, the largest keys from 0, then the triangles in their
     * keys' places */
    order.resize(n);
    if (n <= DEPTH_KEYS / 4) {
        static std::vector<uint64_t> words;

        words.resize(n);
        for (uint32_t i = 0; i < n; i++) {
            words[i] = static_cast<uint64_t>(DEPTH_KEYS - 1 - b[i].key) << 32 | i;
        }
        std::sort(words.begin(), words.end());
        for (uint32_t i = 0; i < n; i++) {
            order[i] = static_cast<uint32_t>(words[i]);
        }
    } else {
        memset(counts, 0, sizeof counts);
        for (const Blend &bl : b) {
            counts[bl.key]++;
        }
        for (uint32_t k = DEPTH_KEYS, at = 0; k-- > 0;) {
            uint32_t here = counts[k];

            counts[k] = at;
            at += here;
        }
        for (uint32_t i = 0; i < n; i++) {
            order[counts[b[i].key]++] = i;
        }
    }
    /* the place a run of cached batches draws under, which stays from one
     * batch to the next of the same: was is the picture's, put back before
     * any other draw and at the end */
    Placed was = r.place;
    uint32_t placed = UINT32_MAX;
    auto put_back = [&]() {
        if (placed != UINT32_MAX) {
            r.place = was;
            r.place_serial++;
            placed = UINT32_MAX;
        }
    };

    for (uint32_t i = 0; i < n;) {
        const Blend &at = b[order[i]];
        const Draw &d = at.d;
        uint32_t j = i;

        /* a cached batch of a model's, by VU1's model program, under its
         * own place and palette */
        if (at.corners != nullptr) {
            if (at.palette != NO_PALETTE && r.vu_palette != r.palette_keys[at.palette]) {
                send_palette(r, at.palette);
            }
            if (placed != at.place) {
                if (placed == UINT32_MAX) {
                    was = r.place;
                }
                r.place = r.places[at.place];
                r.place_serial++;
                placed = at.place;
            }
            if (solid_once(d, at.shade)) {
                Draw solid = d;

                solid.solid = true;
                vu_batch_ref(r, solid, &at.shade, at.corners, at.count);
            } else {
                vu_batch_ref(r, d, &at.shade, at.corners, at.count);
            }
            if (at.lit) {
                /* its offset added over it untextured, as a kept strip's
                 * second pass adds it: each corner's palette entry's
                 * offset for its color (model.vsm), and the GS's fog,
                 * toward black, fading it by the corner's fog */
                Draw add = d;
                ps2_vu_shade lit = at.shade;
                bool fogged = d.fog != SA_FOG_NONE;

                add.texture = nullptr;
                add.blend = true;
                add.src = SA_BLEND_SRC_ALPHA;
                add.dst = SA_BLEND_ONE;
                add.depth = SA_DEPTH_GEQUAL;
                add.depth_write = false;
                add.cut = false;
                add.mip = false;
                for (int k = 0; k < 3; k++) {
                    lit.scale[k] = 1.0F;
                    lit.add[k] = 0.0F;
                }
                lit.scale[3] = 0.0F;
                lit.add[3] = 255.0F;
                if (fogged) {
                    uint64_t black = 0, name = GS_FOGCOL_REG;

                    send_registers(r, &black, &name, 1);
                }
                vu_batch_ref(r, add, &lit, at.corners, at.count, true);
                if (fogged) {
                    uint32_t c = r.fog.color;
                    uint64_t color = static_cast<uint64_t>(c >> 16 & 0xff) | (c >> 8 & 0xff) << 8 | (c & 0xff) << 16,
                             name = GS_FOGCOL_REG;

                    send_registers(r, &color, &name, 1);
                }
                r.blend_lit++;
            }
            i++;
            continue;
        }
        put_back();
        /* a kept strip, by VU1 whole, under its own place, and its
         * offset added over it untextured, at its own depth, as
         * send_packet's second pass adds it */
        if (at.count != 0) {
            send_vu(r, d, r.places[at.place], r.kept + at.first, at.count, false);
            if (at.lit) {
                Draw add = d;

                add.texture = nullptr;
                add.blend = true;
                add.src = SA_BLEND_SRC_ALPHA;
                add.dst = SA_BLEND_ONE;
                add.depth = SA_DEPTH_GEQUAL;
                add.depth_write = false;
                add.cut = false;
                add.mip = false;
                send_vu(r, add, r.places[at.place], r.kept + at.first, at.count, false, 1);
                r.blend_lit++;
            }
            i++;
            continue;
        }
        run.clear();
        while (j < n && b[order[j]].count == 0 && b[order[j]].d.same(d)) {
            uint32_t first = b[order[j]].first;

            run.push_back(first);
            run.push_back(first + 1);
            run.push_back(first + 2);
            j++;
        }
        uint32_t corners = static_cast<uint32_t>(run.size());

        send_packet(r, d, r.blend_corners.data(), run.data(), corners, 0);
        if (lit_offset(d, r.blend_corners.data(), run.data(), corners)) {
            send_packet(r, d, r.blend_corners.data(), run.data(), corners, 1);
        }
        i = j;
    }
    put_back();
    b.clear();
    r.blend_corners.clear();
    drop_doomed(r);
}

/* a full-screen rectangle of color at depth z, under a depth test */
void fill(Held &r, uint32_t argb, uint32_t z, uint64_t ztst, bool zwrite)
{
    uint64_t values[2] = {GS_SETREG_TEST(0, 0, 0, 0, 0, 0, 1, ztst),
                          GS_SETREG_ZBUF(r.gs->ZBuffer / 8192, r.gs->PSMZ, zwrite ? 0 : 1)};
    uint64_t names[2] = {GS_TEST_1, GS_ZBUF_1};

    send_registers(r, values, names, 2);
    r.test = values[0];
    r.zbuf = values[1];
    r.applied_ok = false;
    u64 *p = gif(r, 4);

    p[0] = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 0, 0, 0, 0, 0, 0, 0), GSKIT_GIF_FLG_PACKED,
                   3);
    p[1] = GS_RGBAQ | GS_XYZ2 << 4 | GS_XYZ2 << 8;
    p[2] = static_cast<u64>(argb >> 16 & 0xff) | static_cast<u64>(argb >> 8 & 0xff) << 32;
    p[3] = static_cast<u64>(argb & 0xff) | static_cast<u64>(0x80) << 32;
    p[4] = static_cast<u64>(gsKit_float_to_int_x(r.gs, 0)) | static_cast<u64>(gsKit_float_to_int_y(r.gs, 0)) << 32;
    p[5] = z;
    p[6] = static_cast<u64>(gsKit_float_to_int_x(r.gs, SCREEN_W)) |
           static_cast<u64>(gsKit_float_to_int_y(r.gs, screen_height())) << 32;
    p[7] = z;
}

/* the screen (engine/ps2/RENDERER.md): two buffers of 32 bits, drawn into in
 * turn and shown in turn, and depth at 24 bits, as the GS pairs depth with
 * color by the size of a pixel. a picture's blends keep 8 bits a channel,
 * and the display shows the buffer as it lies: no dither.
 *
 * the display's read circuit 2 shows a buffer. 480i's flicker filter: a
 * line of an interlaced picture shows in one field of two, so a thin line
 * or an edge flickers at 30 Hz. the GS's read circuit 1 shows the same
 * buffer a line lower, and the merge circuit shows each pixel half the one
 * and half the other: each field's line takes half of the line below it,
 * the other field's */
void show_buffer(GSGLOBAL *gs, uint32_t buffer)
{
    uint32_t at = gs->ScreenBuffer[buffer & 1];

    GS_SET_DISPFB2(at / 8192, gs->Width / 64, gs->PSM, 0, 0);
    if (ps2_interlaced && ps2_deflicker && !ps2_fields) {
        GS_SET_DISPFB1(at / 8192, gs->Width / 64, gs->PSM, 0, 1);
        GS_SET_DISPLAY1(gs->StartX + gs->StartXOffset, gs->StartY + gs->StartYOffset, gs->MagH, gs->MagV,
                        gs->DW - 1, gs->DH - 1);
        /* both circuits on, merged by the fixed alpha, half of each */
        GS_SET_PMODE(1, 1, 1, 0, 0, 0x80);
    }
}

/* the flip, at the vertical blank, by its interrupt: a picture's commands
 * go to the GS at the picture's end, and the buffer they draw shows at the
 * first blank after the GS has drawn them (its FINISH), while the EE goes
 * on to the next picture. that one draws into the other buffer, which its
 * commands reach only after the flip, so the EE waits for the display only
 * when it draws faster than it shows, and no picture tears. the handler sets
 * the display's registers and nothing else: it starts no DMA */
GSGLOBAL *flip_gs;

int flip_at_blank(int)
{
    if (flip_pending >= 0 && flip_gs != nullptr && (*GS_CSR & 2) != 0) {
        show_buffer(flip_gs, static_cast<uint32_t>(flip_pending));
        flip_pending = -1;
        sent_to_flip_cycles += cycles() - last_sent_cycles;
        flips_timed++;
    }
    /* no ExitHandler, as engine/ps2/profile.c's sample says */
    return 0;
}

/* VU1's program (engine/ps2/strip.vsm), and its two batches' buffers, by
 * a transfer of their own before the first picture's */
void open_vu(Held &r)
{
    /* each program, and where in VU1's code memory it lies, in
     * instructions */
    const struct {
        const uint32_t *start, *end;
        uint32_t at;
    } programs[] = {{&VU1Strip_CodeStart, &VU1Strip_CodeEnd, 0},
                    {&VU1Model_CodeStart, &VU1Model_CodeEnd, VU_MODEL_AT}};
    uint32_t *w = r.stream[0];
    uint32_t at = 0;

    for (const auto &program : programs) {
        uint32_t dwords = static_cast<uint32_t>(program.end - program.start) / 2;

        if (program.at != 0 && dwords > VU_MODEL_AT) {
            fprintf(stderr, "sa1: VU1's strip program passes the model program's place\n");
        }
        if (program.at + dwords > 2048) {
            fprintf(stderr, "sa1: VU1's model program passes its code's memory, %u doublewords\n",
                    static_cast<unsigned>(program.at + dwords));
        }
        for (uint32_t done = 0; done < dwords;) {
            uint32_t n = std::min<uint32_t>(dwords - done, 256);

            /* MPG's code starts at a doubleword's start */
            while (at % 2 != 1) {
                w[at++] = 0;
            }
            w[at++] = vif_code(VIF_MPG, n & 0xff, program.at + done);
            memcpy(w + at, program.start + done * 2, n * 8);
            at += n * 2;
            done += n;
        }
    }
    w[at++] = vif_code(VIF_BASE, 0, VU_BASE);
    w[at++] = vif_code(VIF_OFFSET, 0, VU_OFFSET);
    w[at++] = vif_code(VIF_STCYCL, 0, 1 | 1 << 8);
    /* the fog table and the palette, before any picture sends its own: an
     * unfogged model's corners read the table all the same (model.vsm),
     * and a fog past 255 there would reach XYZF2's ADC bit */
    while (at % 4 != 3) {
        w[at++] = 0;
    }
    w[at++] = vif_code(UNPACK_V4_32, VU_FOG, 0);
    for (uint32_t i = 0; i < VU_FOG * 4; i++) {
        float none = 255.0F;

        memcpy(w + at++, &none, sizeof none);
    }
    w[at++] = 0;
    w[at++] = 0;
    w[at++] = 0;
    w[at++] = vif_code(UNPACK_V4_32, VU_PALETTE_ENTRIES & 0xff, VU_PALETTE);
    memset(w + at, 0, VU_PALETTE_ENTRIES * 16);
    at += VU_PALETTE_ENTRIES * 4;
    while (at % 4 != 0) {
        w[at++] = 0;
    }
    FlushCache(0);
    *D1_MADR = physical(w);
    *D1_QWC = at / 4;
    *D1_CHCR = 0x101; /* from memory, at once */
    vif_wait();
}

void open_screen(Held &r)
{
    GSGLOBAL *gs;

    dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8,
                1 << DMA_CHANNEL_GIF);
    dmaKit_chan_init(DMA_CHANNEL_GIF);
    /* gsKit's queue takes only its own setup's commands */
    /* gsKit's queues take only its own setting of the screen: the raster
     * sends the GS's commands itself (send_stream) */
    gs = gsKit_init_global_custom(1 << 14, 1 << 12);
    /* 480p, or 480i: the game's pixels map one to one either way, 480i's
     * cropped to its 448 lines (crop) */
    gs->Mode = ps2_interlaced ? GS_MODE_NTSC : GS_MODE_DTV_480P;
    gs->Interlace = ps2_interlaced ? GS_INTERLACED : GS_NONINTERLACED;
    /* 480i's field mode reads every other line of one whole picture, each
     * field its own. its frame mode reads a picture of half the lines whole
     * for each field: under fields, a picture is a field's 224 lines, and
     * both fields show it (RENDERER.md's stage 5) */
    gs->Field = ps2_interlaced && !ps2_fields ? GS_FIELD : GS_FRAME;
    gs->Width = SCREEN_W;
    gs->Height = screen_height();
    /* gsKit's two screen buffers at 32 bits, and depth at 24 (show_buffer) */
    gs->PSM = GS_PSM_CT32;
    gs->PSMZ = GS_PSMZ_24;
    gs->ZBuffering = GS_SETTING_ON;
    gs->DoubleBuffering = GS_SETTING_ON;
    gs->PrimAlphaEnable = GS_SETTING_ON;
    gs->Dithering = GS_SETTING_OFF;
    gsKit_init_screen(gs);
    gsKit_mode_switch(gs, GS_ONESHOT);
    gsKit_queue_exec(gs);
    dmaKit_wait(DMA_CHANNEL_GIF, 0);
    /* the first picture draws into buffer 0 while 1 shows. gsKit's own
     * flip, which waits for the blank, goes unused */
    r.draw_buffer = 0;
    show_buffer(gs, 1);
    flip_gs = gs;
    gsKit_add_vsync_handler(flip_at_blank);
    r.gs = gs;
    r.vram_first = (gs->CurrentPointer + 255) / 256;
    r.kept = static_cast<psp_corner *>(memalign(64, KEPT_CORNERS * sizeof(psp_corner)));
    r.stream[0] = static_cast<uint32_t *>(memalign(64, STREAM_QWORDS * 16));
    r.stream[1] = static_cast<uint32_t *>(memalign(64, STREAM_QWORDS * 16));
    r.out_words = r.stream[0];
    r.out_cap = STREAM_QWORDS * 4;
    r.chain = true;
    for (int i = 0; i < 2; i++) {
        r.staging[i] = static_cast<uint32_t *>(memalign(64, STAGING_QWORDS * 16));
        r.palette_room[i] = static_cast<float *>(memalign(64, PALETTES_MOST * VU_PALETTE_ENTRIES * 16));
    }
    r.ring_at = r.vram_first;
    r.blends.reserve(BLENDS_FIRST);
    r.blend_corners.reserve(3 * BLENDS_FIRST);
    /* the strips kept for the picture's end, room for 2,048 at once: grown
     * by doubling, its old room left holes in a heap the stage had filled,
     * and Perfect Chaos's next 90 KB found none whole */
    r.later.reserve(2048);
    r.opened = r.kept != nullptr && r.stream[0] != nullptr && r.stream[1] != nullptr && r.staging[0] != nullptr &&
               r.staging[1] != nullptr && r.palette_room[0] != nullptr && r.palette_room[1] != nullptr;
    if (r.opened) {
        r.out_words = r.stream[0];
        open_vu(r);
    }
    fprintf(stderr,
            "sa1: the GS's screen is %dx%d, %s, two buffers at 32 bits at %u and %u, the depth at 24 at %u; "
            "%u bytes of its memory free for textures; the display's DH %u, MAGV %u, DY %u, DW %u, MAGH %u, DX %u\n",
            SCREEN_W, screen_height(),
            ps2_interlaced ? (ps2_fields      ? "480i, a field's lines shown in both"
                              : ps2_deflicker ? "480i, its flicker filtered"
                                              : "480i")
                           : "480p",
            static_cast<unsigned>(gs->ScreenBuffer[0]), static_cast<unsigned>(gs->ScreenBuffer[1]),
            static_cast<unsigned>(gs->ZBuffer), 4U * 1024 * 1024 - gs->CurrentPointer, static_cast<unsigned>(gs->DH),
            static_cast<unsigned>(gs->MagV), static_cast<unsigned>(gs->StartY), static_cast<unsigned>(gs->DW),
            static_cast<unsigned>(gs->MagH), static_cast<unsigned>(gs->StartX));
}

/* the PowerVR's register at address, as Ninja's setters wrote it */
uint32_t pvr_register(uint32_t address)
{
    uint32_t word;

    memcpy(&word, console_registers + CONSOLE_PVR + address, sizeof word);
    return word;
}

/* the picture's fog from the PowerVR's registers (engine/sa1/records.c's
 * begin_picture reads them so) */
void read_fog(Held &r)
{
    /* the registers as last read: the table below takes a logarithm an
     * entry, so it's made again only where they changed */
    static uint32_t seen[130];
    static bool read;
    uint32_t now[130];

    now[0] = pvr_register(FOG_DENSITY);
    now[1] = pvr_register(FOG_COLOR);
    for (uint32_t i = 0; i < 128; i++) {
        now[2 + i] = pvr_register(FOG_TABLE + 4 * i);
    }
    if (read && memcmp(now, seen, sizeof now) == 0) {
        return;
    }
    memcpy(seen, now, sizeof now);
    read = true;
    uint32_t density = pvr_register(FOG_DENSITY);
    int mantissa = static_cast<int>(density >> 8 & 0xff);
    int exponent = static_cast<int8_t>(density & 0xff);

    r.fog.density = static_cast<float>(mantissa) / 128.0F * ldexpf(1.0F, exponent);
    r.fog.color = pvr_register(FOG_COLOR);
    for (int i = 0; i < 128; i++) {
        uint32_t entry = pvr_register(FOG_TABLE + 4 * static_cast<uint32_t>(i));

        r.fog.table[i][0] = static_cast<uint8_t>(entry >> 8);
        r.fog.table[i][1] = static_cast<uint8_t>(entry);
    }
    /* the GS's fog at each step's middle, as fog_alpha finds the PowerVR's
     * for that 1/z times the density */
    for (uint32_t i = 0; i < sizeof r.fog.gs; i++) {
        float z;
        uint32_t b = 0x3f800000U + (i << 16) + (1U << 15);

        memcpy(&z, &b, sizeof z);
        float alpha = fog_alpha(r.fog, r.fog.density != 0.0F ? z / r.fog.density : 0.0F);

        alpha = alpha < 0.0F ? 0.0F : alpha > 1.0F ? 1.0F : alpha;
        r.fog.gs[i] = static_cast<uint8_t>(255.0F - alpha * 255.0F + 0.5F);
    }
}

/* take back the open picture's unsent commands: what they would have sent
 * of a texture's texels goes unsent, so its next bind sends it */
void take_back(Held &r)
{
    r.taken_back++;
    if (r.recording) {
        r.recording = false;
        swap_out(r);
    }
    /* its deferred draws go unsent, and the textures they held go */
    r.deferred.clear();
    r.exts.clear();
    r.defer = false;
    /* its blends go unsent too */
    r.blends.clear();
    r.blend_corners.clear();
    drop_doomed(r);
    r.at = 0;
    r.tag = -1;
    r.direct = -1;
    r.model_open = false;
    r.set_open = false;
    r.vu_palette = UINT32_MAX;
    for (Texture *t : r.uploads) {
        unplace(r, t);
    }
    r.uploads.clear();
    r.bound = nullptr;
    r.sent = false;
    r.vu_fog = false;
}

/* open a picture's commands over a screen cleared to black and the
 * farthest depth, under the picture's fog color */
void open_picture(Held &r)
{
    if (r.picture) {
        take_back(r);
    }
    r.sent = false;
    r.bound = nullptr;
    r.vu_fog = false;
    /* the palettes may have changed since the last picture */
    r.vu_palette = UINT32_MAX;
    read_fog(r);
    {
        /* the alpha bits of a 16-bit texel, clear and solid, and the fog's
         * color, the PowerVR's ARGB as the GS's RGB */
        uint32_t c = r.fog.color;
        /* and the buffer the picture draws into, the one not showing */
        uint64_t values[3] = {static_cast<uint64_t>(0x80) << 32,
                              static_cast<uint64_t>(c >> 16 & 0xff) | (c >> 8 & 0xff) << 8 | (c & 0xff) << 16,
                              GS_SETREG_FRAME(r.gs->ScreenBuffer[r.draw_buffer & 1] / 8192, r.gs->Width / 64,
                                              r.gs->PSM, 0)};
        uint64_t names[3] = {GS_TEXA, GS_FOGCOL_REG, GS_FRAME_1};

        send_registers(r, values, names, 3);
    }
    /* the picture's color, the last one the game gave, at the farthest
     * depth: what draws no depth, a sky among them, then stays over it */
    fill(r, r.clear, 0, 1, true);
    r.picture = true;
    r.made_since = sceKernelGetSystemTimeLow();
    r.picture_triangles = r.triangles;
    r.picture_sends = r.sends;
    r.picture_load_us = ps2_walk_load_us;
    r.picture_strip_us = r.strip_us;
    r.picture_bind_us = r.bind_us;
    r.place_kept = false;
    r.places.clear();
    r.later.clear();
    r.blends.clear();
    r.blend_corners.clear();
    r.kept_used = 0;
    /* the picture's opaque draws wait for its blends, in its staging and
     * with its palettes, the room the picture before last used: its
     * stream, which read them, was sent and has ended (send_stream waits
     * for each stream before the next) */
    r.defer = ps2_sort != 0;
    r.deferred.clear();
    r.exts.clear();
    r.parked = {r.staging[r.pictures & 1], 0, STAGING_QWORDS * 4, -1, -1, true, false};
    r.palette_keys.clear();
    r.palette_now = NO_PALETTE;
}

/* the copy of t mirrored past 1 as flip says, 1 for u, 2 for v, 3 for both:
 * twice its side each way it mirrors, its first half t's and its second
 * t's again turned. a copy past the GS's longest side mirrors none */
Texture *mirrored(Held &r, Texture *t, int flip)
{
    if (flip == 0 || t == nullptr) {
        return t;
    }
    if (t->mirrored[flip - 1] != nullptr) {
        return t->mirrored[flip - 1];
    }
    bool mu = (flip & 1) != 0, mv = (flip & 2) != 0;
    uint32_t pw = t->gs.Width, ph = t->gs.Height;
    uint32_t w2 = mu ? pw * 2 : pw, h2 = mv ? ph * 2 : ph;
    uint32_t bits = texel_bits(t->gs.PSM);

    /* a large texture's copy would take more of the EE's memory than its
     * mirror is worth: it repeats instead */
    if (w2 > SIDE_MOST || h2 > SIDE_MOST || pw > MIRROR_MOST || ph > MIRROR_MOST) {
        return t;
    }
    /* nor where the heap is short, by the room at the model cache's last
     * look: Perfect Chaos's copies took 1 MB of it. it's asked again at the
     * texture's next draw */
    if (ps2_models_room < w2 * h2 * bits / 8 + MIRROR_HEAP_KEEP) {
        r.mirrors_short++;
        return t;
    }
    /* till the next look, the room this takes is gone */
    ps2_models_room -= w2 * h2 * bits / 8;
    uint8_t *texels = static_cast<uint8_t *>(memalign(128, w2 * h2 * bits / 8));

    if (texels == nullptr) {
        return t;
    }
    const uint8_t *from = reinterpret_cast<const uint8_t *>(t->gs.Mem);

    memset(texels, 0, w2 * h2 * bits / 8);
    for (uint32_t y = 0; y < h2; y++) {
        uint32_t sy = y < ph ? y : 2 * ph - 1 - y;

        for (uint32_t x = 0; x < w2; x++) {
            uint32_t sx = x < pw ? x : 2 * pw - 1 - x;
            uint32_t to = y * w2 + x, at = sy * pw + sx;

            if (bits == 4) {
                /* two to a byte, the first in the low half */
                texels[to / 2] |= static_cast<uint8_t>((from[at / 2] >> (4 * (at & 1)) & 15) << (4 * (to & 1)));
            } else {
                memcpy(texels + to * bits / 8, from + at * bits / 8, bits / 8);
            }
        }
    }
    Texture *made = new Texture;

    made->gs = t->gs;
    made->gs.Width = w2;
    made->gs.Height = h2;
    made->gs.TBW = tbw_of(w2, t->gs.PSM);
    made->gs.Mem = reinterpret_cast<u32 *>(texels);
    made->gs.Vram = 0;
    /* the copy's own texels, and its texture's CLUT, which outlives it */
    made->clut = t->clut;
    made->clut_colors = t->clut_colors;
    made->width = t->width;
    made->height = t->height;
    /* a texel's place over the copy's sides: u in 0 to 2 spans the copy */
    made->su = mu ? t->su * 0.5F : t->su;
    made->sv = mv ? t->sv * 0.5F : t->sv;
    made->tw = static_cast<uint8_t>(side_log2(w2));
    made->th = static_cast<uint8_t>(side_log2(h2));
    made->cuts = t->cuts;
    made->whole = t->whole;
    size_texture(made);
    FlushCache(0);
    r.texture_bytes += w2 * h2 * bits / 8;
    r.mirrors++;
    t->mirrored[flip - 1] = made;
    return made;
}

/* log2 of x, above 0, within 0.005: its exponent, and a quadratic over its
 * mantissa's [1, 2). the EE's log2f takes a library call each draw, and
 * TEX1's K, in 16ths of a level, needs no more */
float log2_near(float x)
{
    uint32_t bits;
    float m;

    memcpy(&bits, &x, sizeof bits);
    float e = static_cast<float>(static_cast<int>(bits >> 23 & 0xff) - 127);

    bits = (bits & 0x7fffffU) | 0x3f800000U;
    memcpy(&m, &bits, sizeof m);
    return e + (-0.34484843F * m + 2.02466578F) * m - 0.67487759F;
}

Draw draw_of(Held &r, const psp_state &s)
{
    Draw d;
    Texture *t = s.texture != 0 && s.texture <= r.textures.size() ? r.textures[s.texture - 1] : nullptr;

    d.texture = mirrored(r, t, (s.flip_u ? 1 : 0) | (s.flip_v ? 2 : 0));
    d.decal = s.decal != 0;
    d.alpha = s.cut != 0 || s.blend != 0;
    d.clamp_u = s.clamp_u != 0;
    d.clamp_v = s.clamp_v != 0;
    d.linear = s.point == 0;
    d.cut = s.cut != 0;
    d.blend = s.blend != 0;
    d.src = s.src;
    d.dst = s.dst;
    d.depth = s.depth;
    d.depth_write = s.depth_write != 0;
    d.cull = s.cull;
    d.offset = s.offset != 0;
    d.fog = s.fog & 3;
    /* the level at a depth of 1: log2 of the texels a pixel spans there,
     * the density's texels to a unit of view space over the focal length's
     * pixels. the GS's level adds log2 of the depth */
    if (d.texture != nullptr && d.texture->levels > 1 && s.density > 0.0F && r.place.screen[0] > 0.0F) {
        /* the last K made, by its texture's sides, density and focal
         * length: a model's draws ask the same again and again */
        static float made_density, made_focal;
        static uint32_t made_width, made_height;
        static int16_t made_k;

        if (s.density != made_density || r.place.screen[0] != made_focal || d.texture->width != made_width ||
            d.texture->height != made_height) {
            float texels = s.density * sqrtf(static_cast<float>(d.texture->width) * d.texture->height) / 255.0F;
            float k = log2_near(texels / r.place.screen[0]) * 16.0F;

            made_density = s.density;
            made_focal = r.place.screen[0];
            made_width = d.texture->width;
            made_height = d.texture->height;
            made_k = static_cast<int16_t>(k < -2048.0F ? -2048
                                          : k > 2047.0F ? 2047
                                                        : static_cast<int>(k >= 0.0F ? k + 0.5F : k - 0.5F));
        }
        d.mip = true;
        d.k = made_k;
    }
    return d;
}

/* an opaque strip as the GS's own triangle strip, where each of its corners
 * lies within every side: each corner projected and written once, and the
 * GS makes the strip's triangles, those the walk joins its strips by among
 * them, which cover nothing. the GS culls none, so a single-sided strip
 * shows its back too, where the depth of what faces the eye hides it. 0
 * where a corner lies past a side, and the strip goes as triangles */
bool send_strip(Held &r, const Draw &d, const Screen &s, const Corner *corners, uint32_t count)
{
    const uint32_t most = 3 * 1024;
    bool textured = d.texture != nullptr;
    bool fogged = d.fog != SA_FOG_NONE;
    bool high = highlights(d);
    int regs = textured ? 3 : 2;
    int offset_x = r.gs->OffsetX, offset_y = r.gs->OffsetY;

    if (count < 3 || count > most) {
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (outside(s, corners[i]) != 0) {
            return false;
        }
    }
    uint32_t words = count * static_cast<uint32_t>(regs);
    uint32_t qwords = (words + 1) / 2;

    begin_draw(r, d, (qwords + 16) * 4, false);
    set_prim(r, GS_SETREG_PRIM(GS_PRIM_PRIM_TRISTRIP, 1, textured ? 1 : 0, fogged ? 1 : 0, 0, 0, 0, 0, 0));
    u64 *p = gif(r, qwords + 1);

    *p++ = GIF_TAG(count, 1, 0, 0, GSKIT_GIF_FLG_REGLIST, regs);
    *p++ = textured ? (GS_RGBAQ | GS_ST << 4 | GS_XYZF2_REG << 8) : (GS_RGBAQ | GS_XYZF2_REG << 4);
    r.triangles += count - 2;
    for (uint32_t i = 0; i < count; i++) {
        const Corner &v = corners[i];
        float q = 1.0F / v.z;
        float x = s.cx + s.fx * v.x * q;
        float y = (s.cy + s.fy * v.y * q - crop()) * y_scale();
        uint32_t f = fogged ? fog_of(r, d, v, q) : 255;
        uint32_t red = static_cast<uint32_t>(v.r), green = static_cast<uint32_t>(v.g);
        uint32_t blue = static_cast<uint32_t>(v.b);
        uint32_t alpha = high ? static_cast<uint32_t>(std::max(v.or_, std::max(v.og, v.ob))) : static_cast<uint32_t>(v.a);

        red = red > 255 ? 255 : red;
        green = green > 255 ? 255 : green;
        blue = blue > 255 ? 255 : blue;
        alpha = alpha > 255 ? 255 : alpha;
        *p++ = static_cast<u64>(red | green << 8 | blue << 16 | alpha << 24) | static_cast<u64>(bits(q)) << 32;
        if (textured) {
            *p++ = static_cast<u64>(bits(v.u * q)) | static_cast<u64>(bits(v.v * q)) << 32;
        }
        *p++ = static_cast<u64>(static_cast<uint32_t>(static_cast<int>(x * 16.0F) + offset_x) & 0xffff) |
               static_cast<u64>(static_cast<uint32_t>(static_cast<int>(y * 16.0F) + offset_y) & 0xffff) << 16 |
               (static_cast<u64>(static_cast<uint32_t>(DEPTH_MOST * q)) & 0xffffffU) << 32 |
               static_cast<u64>(f) << 56;
    }
    if (words % 2 != 0) {
        *p++ = 0;
    }
    end_draw(r);
    return true;
}

/* whether every point of a strip lies within every side, by the eight
 * corners of the box of its points in the model's space: each side is a
 * plane, so what lies between corners within lies within */
/* the EE's FPU's own least and most of two, without a branch */
inline float least(float a, float b)
{
    float m;

    __asm__("min.s %0, %1, %2" : "=f"(m) : "f"(a), "f"(b));
    return m;
}

inline float most(float a, float b)
{
    float m;

    __asm__("max.s %0, %1, %2" : "=f"(m) : "f"(a), "f"(b));
    return m;
}

static_assert(sizeof(psp_corner) == 24, "send_vu reads a corner as six words");

/* where a strip's box lies: within every side, past one side whole, or
 * across a side */
enum class Box { INSIDE, OUTSIDE, ACROSS };

Box box_of(const Placed &placed, const Screen &s, const psp_corner *corners, uint32_t count, float *depth = nullptr)
{
    const float *m = placed.matrix;
    float lo[3] = {corners[0].x, corners[0].y, corners[0].z};
    float hi[3] = {lo[0], lo[1], lo[2]};

    for (uint32_t i = 1; i < count; i++) {
        const psp_corner &c = corners[i];

        lo[0] = least(lo[0], c.x);
        hi[0] = most(hi[0], c.x);
        lo[1] = least(lo[1], c.y);
        hi[1] = most(hi[1], c.y);
        lo[2] = least(lo[2], c.z);
        hi[2] = most(hi[2], c.z);
    }
    /* the depth of the box's middle */
    if (depth != nullptr) {
        float x = (lo[0] + hi[0]) * 0.5F, y = (lo[1] + hi[1]) * 0.5F, z = (lo[2] + hi[2]) * 0.5F;

        *depth = x * m[2] + y * m[6] + z * m[10] + m[14];
    }
    /* the sides every corner lies past, and those any does */
    uint32_t every = 31, any = 0;

    for (int k = 0; k < 8; k++) {
        float x = (k & 1) != 0 ? hi[0] : lo[0];
        float y = (k & 2) != 0 ? hi[1] : lo[1];
        float z = (k & 4) != 0 ? hi[2] : lo[2];
        Corner v;

        v.x = x * m[0] + y * m[4] + z * m[8] + m[12];
        v.y = x * m[1] + y * m[5] + z * m[9] + m[13];
        v.z = x * m[2] + y * m[6] + z * m[10] + m[14];
        uint32_t past = outside(s, v);

        every &= past;
        any |= past;
    }
    return every != 0 ? Box::OUTSIDE : any != 0 ? Box::ACROSS : Box::INSIDE;
}

/* the picture's fog table to VU1, once its batches before are done: for
 * each step of the square root of 1/z times the density, the GS's fog at
 * the step's middle, in x for strip.vsm and in w for model.vsm */
void send_vu_fog(Held &r)
{
    room(r, 8 + VU_FOG * 4);
    close_direct(r);
    put(r, vif_code(VIF_FLUSHE, 0, 0));
    while (r.at % 4 != 3) {
        put(r, 0);
    }
    put(r, vif_code(UNPACK_V4_32, VU_FOG, 0));
    float *f = reinterpret_cast<float *>(words(r) + r.at);

    for (uint32_t i = 0; i < VU_FOG; i++) {
        float root = (static_cast<float>(i) + 0.5F) * 0.25F;
        float alpha = fog_alpha(r.fog, r.fog.density != 0.0F ? root * root / r.fog.density : 0.0F);

        alpha = alpha < 0.0F ? 0.0F : alpha > 1.0F ? 1.0F : alpha;
        f[4 * i] = f[4 * i + 3] = 255.0F - alpha * 255.0F;
        f[4 * i + 1] = f[4 * i + 2] = 0.0F;
    }
    r.at += VU_FOG * 4;
    r.vu_fog = true;
}

/* an opaque strip within every side, by VU1: batches of VU_CORNERS
 * corners at most, each after the last's last two, each with its head of
 * the place, the screen and the draw's terms (engine/ps2/strip.vsm). the
 * VIF unpacks each corner's point, its u and v, its color and its offset
 * as the corner holds them, four qwords apart. VU1 culls as d says, each
 * triangle by the strip's first's turn, or the other where reversed: a
 * batch starts at an even triangle, so each batch's first turns as the
 * strip's */
void send_vu(Held &r, const Draw &d, const Placed &placed, const psp_corner *corners, uint32_t count, bool reversed,
             int pass)
{
    float turn = d.cull == 1 ? 1.0F : d.cull == 2 ? -1.0F : 0.0F;

    bool textured = d.texture != nullptr, fogged = d.fog != SA_FOG_NONE, high = highlights(d);
    float scale = textured && !d.decal ? 128.0F / 255.0F : 1.0F;
    float su = textured ? d.texture->su / 255.0F : 0.0F, sv = textured ? d.texture->sv / 255.0F : 0.0F;
    /* the offset's pass (send_packet's pass 1) takes the GS's fog out: its
     * color is faded by the corner's fog already */
    uint64_t prim = GS_SETREG_PRIM(GS_PRIM_PRIM_TRISTRIP, 1, textured ? 1 : 0, fogged && pass == 0 ? 1 : 0,
                                   d.blend ? 1 : 0, 0, 0, 0, 0);
    uint64_t regs = GS_ST | GS_RGBAQ << 4 | GS_XYZF2_REG << 8;

    /* the fog table once a picture, to the stream, ahead of every deferred
     * draw it serves */
    if (fogged && !r.vu_fog) {
        send_vu_fog(r);
    }
    begin_draw(r, d, (count + 2 * (count / (VU_CORNERS - 2) + 1)) * 6 + 64 * (count / (VU_CORNERS - 2) + 1), false);
    for (uint32_t first = 0; first + 2 < count; first += VU_CORNERS - 2) {
        uint32_t n = std::min(count - first, VU_CORNERS);
        const psp_corner *c = corners + first;

        room(r, 64 + 6 * n);
        close_direct(r);
        while (r.at % 4 != 3) {
            put(r, 0);
        }
        put(r, vif_code(UNPACK_V4_32, 12, UNPACK_TOPS));
        uint32_t *w = words(r) + r.at;
        u64 *tag = reinterpret_cast<u64 *>(w);
        float *h = reinterpret_cast<float *>(w);

        tag[0] = GIF_TAG(n, 1, 1, prim, GSKIT_GIF_FLG_PACKED, 3);
        tag[1] = regs;
        w[4] = n;
        h[5] = 0.0F;
        h[6] = reversed ? -turn : turn;
        h[7] = 2048.0F;
        memcpy(h + 8, placed.matrix, 16 * sizeof(float));
        h[24] = placed.screen[0];
        h[25] = placed.screen[1] * y_scale();
        h[26] = DEPTH_MOST;
        h[27] = 0.0F;
        h[28] = placed.screen[2] + static_cast<float>(r.gs->OffsetX) / 16.0F;
        h[29] = (placed.screen[3] - crop()) * y_scale() + static_cast<float>(r.gs->OffsetY) / 16.0F;
        h[30] = h[31] = 0.0F;
        h[32] = h[33] = h[34] = scale;
        h[35] = 128.0F / 255.0F;
        h[36] = su;
        h[37] = sv;
        /* the color's own, or the offset's, faded by the fog */
        h[38] = pass != 0 ? 1.0F / 255.0F : 0.0F;
        h[39] = pass != 0 ? 0.0F : 1.0F;
        h[40] = r.fog.density;
        h[41] = fogged ? 1.0F : 0.0F;
        h[42] = 1e30F;
        h[43] = high ? 1.0F : 0.0F;
        h[44] = 4.0F;
        h[45] = 255.99F;
        h[46] = fogged ? 0.0F : 255.0F;
        h[47] = high ? 0.0F : 1.0F;
        r.at += 48;
        put(r, vif_code(VIF_STCYCL, 0, 4 | 1 << 8));
        {
            /* the four fields' unpacks, each its code and its n words or
             * 3n, written in one pass over the corners: a corner's words
             * are u and v, the color, the point's three and the offset */
            typedef uint32_t word __attribute__((may_alias));
            word *out = words(r);
            const word *from = reinterpret_cast<const word *>(c);
            uint32_t at = r.at;
            uint32_t points = at + 1, uvs = points + 3 * n + 1, colors = uvs + n + 1, offsets = colors + n + 1;

            out[at] = vif_code(UNPACK_V3_32, n, UNPACK_TOPS | 12);
            out[uvs - 1] = vif_code(UNPACK_V2_16, n, UNPACK_TOPS | 13);
            out[colors - 1] = vif_code(UNPACK_V4_8, n, UNPACK_TOPS | UNPACK_USN | 14);
            out[offsets - 1] = vif_code(UNPACK_V4_8, n, UNPACK_TOPS | UNPACK_USN | 15);
            for (uint32_t i = 0; i < n; i++, from += 6) {
                uint32_t uv = from[0], color = from[1], x = from[2], y = from[3], z = from[4], offset = from[5];

                out[points + 3 * i] = x;
                out[points + 3 * i + 1] = y;
                out[points + 3 * i + 2] = z;
                out[uvs + i] = uv;
                out[colors + i] = color;
                out[offsets + i] = offset;
            }
            r.at = offsets + n;
        }
        put(r, vif_code(VIF_STCYCL, 0, 1 | 1 << 8));
        put(r, vif_code(VIF_MSCAL, 0, 0));
        r.vu_since = true;
        r.triangles += n - 2;
        r.vu_triangles += n - 2;
        r.vu_batches++;
        if (first + n >= count) {
            break;
        }
    }
    end_draw(r);
}

/* a strip whose box lies wholly past a side draws nothing, and an opaque
 * strip within every side goes to VU1, but under fog by its points, whose
 * fog VU1's program leaves out. false where the EE must draw it */
bool vu_strip(Held &r, const Placed &placed, const Draw &d, const psp_corner *corners, uint32_t count,
              bool reversed)
{
    Screen s = {placed.screen[0], placed.screen[1], placed.screen[2], placed.screen[3]};

    if (!ps2_vu || count < 3) {
        return false;
    }
    Box box = box_of(placed, s, corners, count);

    if (box == Box::OUTSIDE) {
        r.strips_past++;
        return true;
    }
    if (box == Box::ACROSS || d.blend || d.fog == SA_FOG_VERTEX) {
        return false;
    }
    send_vu(r, d, placed, corners, count, reversed);
    return true;
}

/* a strip's or a list's corners under a place and screen, to view space and
 * the GS. each corner goes to view space once, and the triangles name them
 * by index: a strip's turn by turns, so each odd one goes reversed and
 * every triangle turns as the strip's first */
void send_corners(Held &r, const Placed &placed, const psp_state &state, const psp_corner *corners,
                  uint32_t count, bool triangles)
{
    const float *m = placed.matrix;
    Screen s = {placed.screen[0], placed.screen[1], placed.screen[2], placed.screen[3]};
    Draw d = draw_of(r, state);
    std::vector<Corner> &in = r.cut_in;
    std::vector<uint32_t> &tri = r.strip_index;
    float su = d.texture != nullptr ? d.texture->su / 255.0F : 0.0F;
    float sv = d.texture != nullptr ? d.texture->sv / 255.0F : 0.0F;

    if (count < 3) {
        return;
    }
    uint32_t began = stamp();

    if (!triangles && vu_strip(r, placed, d, corners, count, false)) {
        r.strip_us += stamp() - began;
        return;
    }
    in.resize(count);
    for (uint32_t i = 0; i < count; i++) {
        const psp_corner &p = corners[i];
        Corner &c = in[i];

        /* Ninja's matrix takes a point as a row */
        c.x = p.x * m[0] + p.y * m[4] + p.z * m[8] + m[12];
        c.y = p.x * m[1] + p.y * m[5] + p.z * m[9] + m[13];
        c.z = p.x * m[2] + p.y * m[6] + p.z * m[10] + m[14];
        c.u = p.u * su;
        c.v = p.v * sv;
        color_of(p.color, p.offset, d, c);
    }
    /* an opaque strip within every side goes as the GS's own strip */
    if (!triangles && !d.blend && send_strip(r, d, s, in.data(), count)) {
        r.strip_us += stamp() - began;
        return;
    }
    tri.clear();
    if (triangles) {
        for (uint32_t i = 0; i + 2 < count; i += 3) {
            tri.push_back(i);
            tri.push_back(i + 1);
            tri.push_back(i + 2);
        }
    } else {
        for (uint32_t i = 0; i + 2 < count; i++) {
            bool odd = (i & 1) != 0;

            tri.push_back(odd ? i + 1 : i);
            tri.push_back(odd ? i : i + 1);
            tri.push_back(i + 2);
        }
    }
    send_draw(r, d, s, in.data(), count, tri.data(), static_cast<uint32_t>(tri.size()), false);
    r.strip_us += stamp() - began;
}

/* a kept strip within every side goes to the picture's sort whole, by the
 * depth of its box's middle, for VU1 to draw in its place. one that adds
 * its offset over itself takes the EE's second pass, so it stays the EE's,
 * as one fogged by its points does. false where the EE must draw it */
bool vu_blend(Held &r, const Later &l)
{
    bool lit_pass = false;
    const Placed &placed = r.places[l.place];
    const psp_corner *c = r.kept + l.first;
    Screen s = {placed.screen[0], placed.screen[1], placed.screen[2], placed.screen[3]};

    if (!ps2_vu || l.triangles || l.count < 3 || !blend_room(r, 0)) {
        r.kept_why[l.triangles ? 0 : 4] += l.count / (l.triangles ? 3 : 1);
        return false;
    }
    Draw d = draw_of(r, l.state);

    if (!d.blend || d.fog == SA_FOG_VERTEX) {
        r.kept_why[1] += l.count - 2;
        return false;
    }
    if (d.offset && d.texture != nullptr && !d.decal) {
        uint32_t lit = 0;

        for (uint32_t i = 0; i < l.count; i++) {
            lit |= c[i].offset & 0xffffffU;
        }
        /* the offset adds over the strip by a second pass of VU1's */
        lit_pass = lit != 0;
    }
    float depth = l.depth;
    Box box = l.within ? Box::INSIDE : box_of(placed, s, c, l.count, &depth);

    if (box == Box::OUTSIDE) {
        r.strips_past++;
        return true;
    }
    if (box == Box::ACROSS) {
        r.kept_why[3] += l.count - 2;
        return false;
    }
    Blend bl;

    bl.d = d;
    bl.key = depth_key(depth);
    bl.first = l.first;
    bl.place = l.place;
    bl.count = l.count;
    bl.lit = lit_pass;
    r.blends.push_back(bl);
    r.blend_strips++;
    return true;
}

/* the strips the walk kept: they blend, so each goes to the picture's sort,
 * a strip within every side whole for VU1, else triangle by triangle */
void draw_later(Held &r)
{
    for (const Later &l : r.later) {
        if (vu_blend(r, l)) {
            continue;
        }
        r.from = Held::FROM_KEPT;
        send_corners(r, r.places[l.place], l.state, r.kept + l.first, l.count, l.triangles);
        r.from = Held::FROM_SCENE;
    }
    r.later.clear();
    r.kept_used = 0;
}

void keep_place(Held &r)
{
    if (!r.place_kept) {
        r.places.push_back(r.place);
        r.place_kept = true;
    }
}

uint32_t keep_texture(Held &r, Texture *made);

/* a texture of texels laid out as head says (engine/ps2/texels.h), which
 * the raster keeps and frees with the texture: from the pack, or made here
 * of an image */
uint32_t add_texels(Held &r, const ps2::TexelsHead &head, void *texels)
{
    uint32_t pw = 1U << head.tw, ph = 1U << head.th;

    if (!r.opened || texels == nullptr) {
        return 0;
    }
    Texture *made = new Texture;

    made->gs.Width = pw;
    made->gs.Height = ph;
    made->gs.PSM = head.psm == ps2::PSM_32 ? GS_PSM_CT32 : GS_PSM_CT16;
    made->gs.TBW = std::max<uint32_t>(1, pw / 64);
    made->gs.Mem = static_cast<u32 *>(texels);
    made->gs.Filter = GS_FILTER_LINEAR;
    made->width = head.width;
    made->height = head.height;
    made->su = static_cast<float>(head.width) / pw;
    made->sv = static_cast<float>(head.height) / ph;
    made->tw = head.tw;
    made->th = head.th;
    made->cuts = head.cuts != 0;
    size_texture(made);
    if (head.bytes > 512 * 1024) {
        fprintf(stderr, "sa1: a large texture, %ux%u at %u bits: %u bytes\n", static_cast<unsigned>(head.width),
                static_cast<unsigned>(head.height), head.psm == ps2::PSM_32 ? 32U : 16U,
                static_cast<unsigned>(head.bytes));
    }
    FlushCache(0);
    r.texture_bytes += head.bytes;
    return keep_texture(r, made);
}

/* texels of 32 bits in rows of width, stored in the GS's memory at their
 * own sides, not the power-of-two sides tw and th the GS addresses them by:
 * a movie's picture of 320 by 240 takes 320 KB of it so, where 512 by 256
 * took more than the 496 KB the screen leaves. width is a whole number of
 * the GS's buffer widths, 64 texels */
uint32_t add_texels_exact(Held &r, uint32_t width, uint32_t height, uint32_t tw, uint32_t th, void *texels,
                          bool ipu_blocks)
{
    if (!r.opened || texels == nullptr || width % 64 != 0) {
        return 0;
    }
    Texture *made = new Texture;

    made->gs.Width = width;
    made->gs.Height = height;
    made->gs.PSM = GS_PSM_CT32;
    made->gs.TBW = width / 64;
    made->gs.Mem = static_cast<u32 *>(texels);
    made->gs.Filter = GS_FILTER_LINEAR;
    made->width = width;
    made->height = height;
    made->su = static_cast<float>(width) / static_cast<float>(1U << tw);
    made->sv = static_cast<float>(height) / static_cast<float>(1U << th);
    made->tw = tw;
    made->th = th;
    made->cuts = false;
    made->ipu_blocks = ipu_blocks;
    size_texture(made);
    FlushCache(0);
    r.texture_bytes += width * height * 4;
    return keep_texture(r, made);
}

/* a picture of a TIM2's whose texels and CLUT stay in its lender's memory
 * (textures.cpp): the texture gives the lender back at its drop */
uint32_t add_picture(Held &r, const ps2::Lent &lent)
{
    if (!r.opened || lent.texels == nullptr) {
        return 0;
    }
    Texture *made = new Texture;

    made->gs.Width = lent.side_w;
    made->gs.Height = lent.side_h;
    made->gs.PSM = lent.psm;
    made->gs.TBW = tbw_of(lent.side_w, lent.psm);
    made->gs.Mem = static_cast<u32 *>(const_cast<void *>(lent.texels));
    made->gs.Filter = GS_FILTER_LINEAR;
    made->width = lent.width;
    made->height = lent.height;
    made->su = static_cast<float>(lent.width) / lent.side_w;
    made->sv = static_cast<float>(lent.height) / lent.side_h;
    made->tw = static_cast<uint8_t>(side_log2(lent.side_w));
    made->th = static_cast<uint8_t>(side_log2(lent.side_h));
    made->cuts = lent.cuts;
    made->clut = lent.clut;
    made->clut_colors = lent.clut_colors;
    made->lender = lent.lender;
    made->fixed = lent.fixed;
    /* its mip levels, one after another past the texels */
    made->levels = std::max<uint32_t>(1, std::min<uint32_t>(lent.levels, ps2::LEVELS_MOST));
    {
        const uint8_t *at = static_cast<const uint8_t *>(lent.texels);
        uint32_t w = lent.side_w, h = lent.side_h;

        for (uint32_t l = 0; l < made->levels; l++) {
            made->level[l] = {at, w, h, tbw_of(w, lent.psm), 0};
            at += lent.level_bytes[l];
            w /= 2;
            h /= 2;
        }
    }
    size_texture(made);
    r.texture_bytes += lent.side_w * lent.side_h * texel_bits(lent.psm) / 8;
    return keep_texture(r, made);
}

/* a texture made, by its number, 1 and up */
/* whether t's texels are each clear or solid, by the GS's alpha (0x80
 * solid): a 16-bit texture's are, and a 32-bit one's or a CLUT's are where
 * no alpha lies between, at every level */
bool alphas_whole(const Texture *t)
{
    if (t->clut != nullptr) {
        const uint32_t *c = static_cast<const uint32_t *>(t->clut);

        for (uint32_t i = 0; i < t->clut_colors; i++) {
            uint32_t a = c[i] >> 24;

            if (a != 0 && a < 0x80) {
                return false;
            }
        }
        return true;
    }
    if (t->gs.PSM == GS_PSM_CT16 || t->gs.PSM == GS_PSM_CT16S) {
        return true;
    }
    if (t->gs.PSM != GS_PSM_CT32) {
        return false;
    }
    for (uint32_t l = 0; l < t->levels; l++) {
        const uint32_t *texel = static_cast<const uint32_t *>(t->level[l].mem);
        uint32_t n = t->level[l].w * t->level[l].h;

        if (texel == nullptr) {
            return false;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t a = texel[i] >> 24;

            if (a != 0 && a < 0x80) {
                return false;
            }
        }
    }
    return true;
}

uint32_t keep_texture(Held &r, Texture *made)
{
    /* a movie's picture draws opaque, and its every texel would be read */
    made->whole = made->ipu_blocks || alphas_whole(made);
    for (size_t i = 0; i < r.textures.size(); i++) {
        if (r.textures[i] == nullptr) {
            r.textures[i] = made;
            return static_cast<uint32_t>(i + 1);
        }
    }
    r.textures.push_back(made);
    r.most_textures = std::max<uint32_t>(r.most_textures, static_cast<uint32_t>(r.textures.size()));
    return static_cast<uint32_t>(r.textures.size());
}

uint32_t add_image(Held &r, const Image &image)
{
    ps2::TexelsHead head;
    std::vector<uint8_t> &made = r.made_texels;

    if (!r.opened || !ps2::texels_of(image, head, made)) {
        return 0;
    }
    void *texels = memalign(128, head.bytes);

    if (texels == nullptr) {
        return 0;
    }
    memcpy(texels, made.data(), head.bytes);
    uint32_t added = add_texels(r, head, texels);

    if (added == 0) {
        free(texels);
    }
    return added;
}

/* a texture dropped: a stream unsent or sending may still send its texels,
 * so they're freed once it's sent, or its lender given back then */
void drop_now(Held &r, Texture *t)
{
    auto unsent = std::find(r.uploads.begin(), r.uploads.end(), t);
    bool sending = unsent != r.uploads.end() || (*D1_CHCR & CHCR_STR) != 0;

    unplace(r, t);
    /* a texture put out and sent again in one stream lies in it twice */
    r.uploads.erase(std::remove(r.uploads.begin(), r.uploads.end(), t), r.uploads.end());
    /* a texture made after may take its address: the bound one would be
     * taken for it, and not placed */
    if (r.bound == t) {
        r.bound = nullptr;
    }
    r.texture_bytes -= t->gs.Width * t->gs.Height * texel_bits(t->gs.PSM) / 8;
    if (t->lender != nullptr) {
        if (sending) {
            r.returns.push_back(t->lender);
        } else {
            ps2_texture_returned(t->lender);
        }
    } else if (t->ipu_blocks) {
        /* the decoder's (engine/ps2/mpeg.c) */
    } else if (sending) {
        r.dying.push_back(t->gs.Mem);
    } else {
        free(t->gs.Mem);
    }
    delete t;
}

/* a texture the game dropped goes now, or, while the picture's deferred
 * draws or its blends may hold it, once they're sent (flush_deferred,
 * draw_blends). a blend's draw holds its texture till the picture's end:
 * dropped at once, or at the opaque draws' flush, which comes first, a
 * blend bound it freed, and placed it among the resident, whose next put
 * out wrote -1 over what the heap gave its room to: a model batch's VIF
 * code, where VIF1 stopped, in Sky Deck */
void drop_texture(Held &r, Texture *t)
{
    if (!r.deferred.empty() || r.recording || !r.blends.empty()) {
        r.doomed.push_back(t);
        return;
    }
    drop_now(r, t);
}

void free_texture(Held &r, uint32_t texture)
{
    if (texture == 0 || texture > r.textures.size() || r.textures[texture - 1] == nullptr) {
        return;
    }
    Texture *t = r.textures[texture - 1];

    /* a fixed texture stays, its place and texels with it, for the next of
     * the game's loads of it (textures.cpp keeps its number) */
    if (t->fixed) {
        return;
    }
    for (Texture *m : t->mirrored) {
        if (m != nullptr) {
            drop_texture(r, m);
        }
    }
    drop_texture(r, t);
    r.textures[texture - 1] = nullptr;
    /* the last texture sent may be this one's room again */
    r.sent = false;
    r.bound = nullptr;
}

} // namespace

uint32_t psp_texture_add(const Image &image)
{
    return add_image(held, image);
}

/* engine/ps2/textures.cpp's: the pack's texels, which the texture keeps */
uint32_t ps2_texture_add_texels(const ps2::TexelsHead &head, void *texels)
{
    return add_texels(held, head, texels);
}

/* and a TIM2's picture, whose texels its lender keeps */
uint32_t ps2_texture_add_picture(const ps2::Lent &lent)
{
    return add_picture(held, lent);
}

/* the PS2 reads no PVR's texels as they lie: each becomes an image first */
uint32_t psp_texture_add_pvr(const std::vector<uint8_t> &, bool &tried)
{
    tried = false;
    return 0;
}

/* the picture's end: the scene's batches after what the walk drew, every
 * triangle in the world that blends sorted together after the opaque, the
 * screen's own pixels last in the game's order, and the picture shows at
 * the display's next blank */
bool psp_submit(const PictureUniform &picture, uint32_t clear, const std::vector<Vertex> &vertices,
                const std::vector<Batch> &batches, bool sorted, const std::vector<float> *places)
{
    Held &r = held;
    const float *v = picture.view;
    Screen s = {picture.project[0], picture.project[1], picture.project[2], picture.project[3]};
    bool blends_drawn = false;
    std::vector<Corner> &in = r.cut_in;

    if (!r.opened) {
        return false;
    }
    if (!r.picture) {
        r.clear = clear;
        open_picture(r);
    }
    /* the next picture opens on this one's color */
    r.clear = clear;
    r.sent = false;
    /* the walk's kept strips join the sort */
    draw_later(r);
    for (const Batch &batch : batches) {
        const State &st = batch.state;
        bool screen = (st.flags & BATCH_SCREEN) != 0;
        Draw d;

        if (screen && !blends_drawn) {
            draw_blends(r);
            blends_drawn = true;
        }
        Texture *t = nullptr;

        if ((st.flags & BATCH_TEXTURE) != 0 && st.texture != 0 && st.texture <= r.textures.size()) {
            t = r.textures[st.texture - 1];
        }
        d.texture = mirrored(r, t, ((st.sample & SAMPLE_FLIP_U) ? 1 : 0) | ((st.sample & SAMPLE_FLIP_V) ? 2 : 0));
        d.decal = (st.flags & BATCH_DECAL) != 0;
        d.alpha = (st.flags & BATCH_OPAQUE) == 0;
        d.linear = (st.sample & SAMPLE_FILTER) != SA_FILTER_POINT;
        /* what the screen's own pixels show is a picture of tiles: each
         * clamps, so its filter takes no texel from the tile's far edge */
        d.clamp_u = (st.sample & SAMPLE_CLAMP_U) != 0 || screen;
        d.clamp_v = (st.sample & SAMPLE_CLAMP_V) != 0 || screen;
        d.blend = st.blend != 0;
        d.src = st.src;
        d.dst = st.dst;
        /* the background plane lies at the far depth Ninja gives it: drawn
         * here, after the picture's models, it takes only the pixels none
         * of them drew, by the depth's test, where its order put it under
         * them on the PC. drawn whole, it hid Ice Cap's first act */
        d.depth = (st.flags & BATCH_BACK) != 0 ? SA_DEPTH_GEQUAL : st.depth;
        d.depth_write = st.depth_write != 0 && !(sorted && st.blend != 0);
        d.cull = st.cull != 0 && !screen ? 1 : 0;
        d.offset = (st.flags & BATCH_OFFSET) != 0;
        d.fog = static_cast<uint8_t>(st.flags >> BATCH_FOG_SHIFT & 3);
        const float *m = nullptr;

        if (!screen && places != nullptr && st.place != 0 && st.place * 12U <= places->size()) {
            m = &(*places)[(st.place - 1U) * 12U];
        }
        float su = d.texture != nullptr ? d.texture->su : 0.0F;
        float sv = d.texture != nullptr ? d.texture->sv : 0.0F;

        /* the corners into their room in place, where each went by a copy
         * of its own; a corner of the last's words takes the last's color,
         * as a sprite's four share theirs */
        uint32_t end = batch.first + batch.count;
        uint32_t made = 0;

        end = end < batch.first || end > vertices.size() ? static_cast<uint32_t>(vertices.size()) : end;
        in.resize(end > batch.first ? end - batch.first : 0);
        for (uint32_t i = batch.first; i < end; i++) {
            const Vertex &f = vertices[i];
            Corner &c = in[made];
            float x = f.at[0], y = f.at[1], z = f.at[2];

            if (screen) {
                c.x = f.at[0];
                c.y = (f.at[1] - crop()) * y_scale();
                c.z = f.at[2];
            } else {
                if (m != nullptr) {
                    float px = m[0] * x + m[1] * y + m[2] * z + m[3];
                    float py = m[4] * x + m[5] * y + m[6] * z + m[7];
                    float pz = m[8] * x + m[9] * y + m[10] * z + m[11];

                    x = px;
                    y = py;
                    z = pz;
                }
                c.x = v[0] * x + v[1] * y + v[2] * z + v[3];
                c.y = v[4] * x + v[5] * y + v[6] * z + v[7];
                c.z = v[8] * x + v[9] * y + v[10] * z + v[11];
            }
            c.u = f.uv[0] * su;
            c.v = f.uv[1] * sv;
            if (made > 0 && f.base == vertices[i - 1].base && f.offset == vertices[i - 1].offset) {
                const Corner &last = in[made - 1];

                c.r = last.r, c.g = last.g, c.b = last.b, c.a = last.a;
                c.or_ = last.or_, c.og = last.og, c.ob = last.ob, c.fog = last.fog;
            } else {
                color_of(f.base, f.offset, d, c);
            }
            made++;
        }
        r.from = screen ? Held::FROM_SCREEN : Held::FROM_SCENE;
        send_triangles(r, d, s, in.data(), made, screen);
        r.from = Held::FROM_SCENE;
    }
    if (!blends_drawn) {
        draw_blends(r);
    }
    {
        /* the GS's FINISH, once it drew all before */
        uint64_t value = 0, name = GS_FINISH;

        send_registers(r, &value, &name, 1);
    }
    uint32_t made = sceKernelGetSystemTimeLow();

    /* the last picture's copy to the display first, at the blank: it reads
     * the draw buffer this picture's commands draw into. the blank after
     * this picture's FINISH copies it */
    send_stream(r, true);
    flip_pending = static_cast<int32_t>(r.draw_buffer);
    r.draw_buffer ^= 1;
    r.bound = nullptr;
    uint32_t shown = sceKernelGetSystemTimeLow();

    /* the walk's time lies inside the making: direct.cpp says it apart */
    /* a picture that takes a third of a second says what it took */
    if (shown - r.made_since > 300000U) {
        fprintf(stderr,
                "sa1: a slow picture, %u: %u us on the EE and %u on the GS, %u triangles, the strips' %u us, "
                "binds %u us that sent %u textures, the walk's textures %u us; %u bytes of the heap in use, "
                "%u of them textures, and the corners' room %u\n",
                static_cast<unsigned>(r.pictures), static_cast<unsigned>(made - r.made_since),
                static_cast<unsigned>(shown - made), static_cast<unsigned>(r.triangles - r.picture_triangles),
                static_cast<unsigned>(r.strip_us - r.picture_strip_us),
                static_cast<unsigned>(r.bind_us - r.picture_bind_us), static_cast<unsigned>(r.sends - r.picture_sends),
                static_cast<unsigned>(ps2_walk_load_us - r.picture_load_us), static_cast<unsigned>(mallinfo().uordblks),
                static_cast<unsigned>(r.texture_bytes),
                static_cast<unsigned>(r.sent_corners.capacity() * sizeof(Sent) + r.cut_in.capacity() * sizeof(Corner) +
                                      r.blends.capacity() * sizeof(Blend) + r.blend_corners.capacity() * sizeof(Sent)));
    }
    r.make_us += made - r.made_since;
    r.gs_us += shown - made;
    psp_wait_us += shown - made;
    if (++r.timed == 60 || shown - r.reported > 10000000U) {
        r.reported = shown;
        fprintf(stderr,
                "sa1: the GS's last %u pictures: %u triangles, %u us on the EE, %u of them the raster's "
                "strips, %u its binds, which sent %u textures of %u KB, %u the walk's textures and %u its points' "
                "light, and %u us on the GS each; %u of VU1's batches, %u triangles, %u strips dropped whole, "
                "%u palettes sent; the models' path: %u models, %u points, %u boxes, %u corners to VU1, %u on the EE, %u batches cached of %u corners, %u meshsets made, %u changing, %u of new u and v, blends by env %u, offset %u, else %u; %u strips cut by VU1, %u triangles cut on the EE, %u blends, %u of them strips by VU1 and %u models' batches; the EE's triangles from the cut %u, kept strips %u, the scene %u, the screen %u; kept as triangles %u, fog or none %u, lit %u, across %u, else %u; %u lit by VU1; %u textures bound, %u sent before the blends; at most %u draws sorted in %u KB, %u lists sent early, %u wraps of the ring; %u bytes "
                "of the heap in use, %u of them textures; %u pictures taken back\n",
                static_cast<unsigned>(r.timed), static_cast<unsigned>(r.triangles / r.timed),
                static_cast<unsigned>(r.make_us / r.timed), static_cast<unsigned>(r.strip_us / r.timed),
                static_cast<unsigned>(r.bind_us / r.timed), static_cast<unsigned>(r.sends / r.timed), static_cast<unsigned>(r.sent_bytes / r.timed / 1024),
                static_cast<unsigned>(ps2_walk_load_us / r.timed), static_cast<unsigned>(ps2_walk_light_us / r.timed),
                static_cast<unsigned>(r.gs_us / r.timed), static_cast<unsigned>(r.vu_batches / r.timed),
                static_cast<unsigned>(r.vu_triangles / r.timed), static_cast<unsigned>(r.strips_past / r.timed),
                static_cast<unsigned>(r.palettes_sent / r.timed), static_cast<unsigned>(ps2_models_drawn / r.timed),
                static_cast<unsigned>(ps2_models_points / r.timed), static_cast<unsigned>(ps2_models_boxes / r.timed),
                static_cast<unsigned>(ps2_models_corners / r.timed), static_cast<unsigned>(ps2_models_ee / r.timed),
                static_cast<unsigned>(r.batches_cached / r.timed),
                static_cast<unsigned>(ps2_models_cached_corners / r.timed), static_cast<unsigned>(ps2_models_built),
                static_cast<unsigned>(ps2_models_volatile / r.timed), static_cast<unsigned>(ps2_models_new_uv / r.timed),
                static_cast<unsigned>(ps2_models_blend_why[0] / r.timed), static_cast<unsigned>(ps2_models_blend_why[1] / r.timed),
                static_cast<unsigned>(ps2_models_blend_why[3] / r.timed),
                static_cast<unsigned>(r.cut_vu / r.timed),
                static_cast<unsigned>(r.cut_ee / r.timed), static_cast<unsigned>(r.blend_triangles / r.timed),
                static_cast<unsigned>(r.blend_strips / r.timed), static_cast<unsigned>(r.blend_batches / r.timed),
                static_cast<unsigned>(r.ee_from[0] / r.timed), static_cast<unsigned>(r.ee_from[1] / r.timed),
                static_cast<unsigned>(r.ee_from[2] / r.timed), static_cast<unsigned>(r.ee_from[3] / r.timed),
                static_cast<unsigned>(r.kept_why[0] / r.timed), static_cast<unsigned>(r.kept_why[1] / r.timed),
                static_cast<unsigned>(r.kept_why[2] / r.timed), static_cast<unsigned>(r.kept_why[3] / r.timed),
                static_cast<unsigned>(r.kept_why[4] / r.timed), static_cast<unsigned>(r.blend_lit / r.timed),
                static_cast<unsigned>(r.distinct / r.timed),
                static_cast<unsigned>(r.opaque_sends / r.timed), static_cast<unsigned>(r.deferred_most),
                static_cast<unsigned>(r.staging_most / 1024),
                static_cast<unsigned>(r.flushed_early), static_cast<unsigned>(r.ring_wraps),
                static_cast<unsigned>(mallinfo().uordblks),
                static_cast<unsigned>(r.texture_bytes), static_cast<unsigned>(r.taken_back));
        fprintf(stderr,
                "sa1: the models' cache: %u KB of corners; %u meshsets left to the strips for the heap's room, "
                "and %u times it went whole; %u KB of the heap's room at the last look; %u mirrored copies left "
                "for it\n",
                static_cast<unsigned>(ps2_models_kept / 1024), static_cast<unsigned>(ps2_models_short),
                static_cast<unsigned>(ps2_models_emptied), static_cast<unsigned>(ps2_models_room / 1024),
                static_cast<unsigned>(r.mirrors_short));
        fprintf(stderr,
                "sa1: the draws' states: %u applied, %u of them as the last's or apart in K alone; %u draws "
                "joined the last's record; %u meshsets back in the cache from changing\n",
                static_cast<unsigned>(r.applies / r.timed), static_cast<unsigned>(r.applies_kept / r.timed),
                static_cast<unsigned>(r.draws_joined / r.timed), static_cast<unsigned>(ps2_models_settled));
        r.applies = r.applies_kept = r.draws_joined = 0;
        ps2_models_settled = 0;
        fprintf(stderr,
                "sa1: a picture's end waited %u us for the last one's flip and %u for VIF1; the GS's last "
                "stream showed %u us after it went, over %u flips; VIF1 waited on VU1 %u times a picture before "
                "registers and %u before texels\n",
                static_cast<unsigned>(flip_wait_us / r.timed), static_cast<unsigned>(vif_wait_us / r.timed),
                static_cast<unsigned>(flips_timed ? sent_to_flip_cycles / flips_timed / 295U : 0U),
                static_cast<unsigned>(flips_timed), static_cast<unsigned>(r.flushes / r.timed),
                static_cast<unsigned>(r.flushes_texels / r.timed));
        flip_wait_us = vif_wait_us = 0;
        r.flushes = r.flushes_texels = 0;
        sent_to_flip_cycles = flips_timed = 0;
        ps2_models_short = ps2_models_emptied = 0;
        r.mirrors_short = 0;
        r.taken_back = 0;
        ps2_walk_load_us = ps2_walk_light_us = 0;
        r.bind_us = 0;
        r.sends = 0;
        r.sent_bytes = 0;
        r.vu_batches = r.vu_triangles = r.strips_past = r.palettes_sent = 0;
        r.deferred_most = r.flushed_early = r.ring_wraps = r.distinct = r.opaque_sends = r.staging_most = 0;
        r.cut_vu = r.cut_ee = r.blend_triangles = r.blend_strips = r.batches_cached = r.blend_batches = 0;
        memset(r.ee_from, 0, sizeof r.ee_from);
        memset(r.kept_why, 0, sizeof r.kept_why);
        r.blend_lit = 0;
        ps2_models_drawn = ps2_models_points = ps2_models_boxes = ps2_models_corners = ps2_models_ee = 0;
        ps2_models_built = ps2_models_cached_corners = ps2_models_volatile = ps2_models_new_uv = 0;
        memset(ps2_models_blend_why, 0, sizeof ps2_models_blend_why);
        r.timed = r.triangles = 0;
        r.make_us = r.gs_us = r.strip_us = 0;
    }
    /* the model cache's look at the heap's room, once a picture */
    ps2_models_heap_look();
    for (uint32_t texture : r.freed_later) {
        free_texture(r, texture);
    }
    r.freed_later.clear();
    r.picture = false;
    r.pictures++;
    return true;
}

struct Raster::Impl {};

Raster::~Raster() = default;

bool Raster::open(const RasterOptions &, std::string &why)
{
    if (!held.opened) {
        open_screen(held);
    }
    if (!held.opened) {
        why = "no memory for the GS's kept strips";
    }
    return held.opened;
}

std::string Raster::device_name() const
{
    return "the PS2's GS";
}

uint32_t Raster::add_texture(const Image &image, std::string &why)
{
    uint32_t made = add_image(held, image);

    if (made == 0) {
        why = "the GS's raster has no memory for the texture";
    }
    return made;
}

uint32_t Raster::add_pvr(const void *, uint32_t, bool &tried, std::string &)
{
    tried = false;
    return 0;
}

void Raster::free_texture(uint32_t texture)
{
    pc::free_texture(held, texture);
}

float Raster::reach() const
{
    return REACH;
}

bool Raster::submit(uint32_t, const PictureUniform &picture, uint32_t clear, const std::vector<Vertex> &vertices,
                    const std::vector<Batch> &batches, bool sorted, std::string &why,
                    const std::vector<float> *places)
{
    if (!psp_submit(picture, clear, vertices, batches, sorted, places)) {
        why = "the GS's raster isn't open";
        return false;
    }
    return true;
}

void Raster::wide(bool)
{
}

bool Raster::broken(std::string &) const
{
    return false;
}

bool Raster::done(uint32_t)
{
    return true;
}

void Raster::wait(uint32_t)
{
}

uint32_t Raster::lost(uint32_t)
{
    return 0;
}

uint32_t Raster::cut(uint32_t)
{
    return 0;
}

uint64_t Raster::gpu_ns(uint32_t)
{
    return 0;
}

bool Raster::read(uint32_t, void *)
{
    return false;
}

} // namespace pc

using pc::held;

/* the PS2 draws 4:3 alone, so wide goes unread */
extern "C" int psp_picture_open(int)
{
    if (!held.opened) {
        return 0;
    }
    pc::open_picture(held);
    return 1;
}

extern "C" void psp_draw_screen(float focal_x, float focal_y, float center_x, float center_y)
{
    const float p[4] = {focal_x, focal_y, center_x, center_y};

    if (memcmp(p, held.place.screen, sizeof p) != 0) {
        memcpy(held.place.screen, p, sizeof p);
        held.place_kept = false;
        held.place_serial++;
    }
}

extern "C" void psp_draw_place(const float *matrix)
{
    /* the place it holds already, as a run of the land's models under one
     * matrix gives it: nothing moves, and the model's terms stand */
    if (memcmp(matrix, held.place.matrix, sizeof held.place.matrix) == 0) {
        return;
    }
    memcpy(held.place.matrix, matrix, sizeof held.place.matrix);
    held.place_kept = false;
    held.place_serial++;
}

extern "C" void psp_draw_state(const struct psp_state *state)
{
    held.state = *state;
}

extern "C" struct psp_corner *psp_draw_room(uint32_t corners, int later)
{
    pc::Held &r = held;

    if (!r.picture || corners == 0 || corners > 65535) {
        return nullptr;
    }
    if (later != 0) {
        if (r.kept_used + corners > pc::KEPT_CORNERS) {
            return nullptr;
        }
        psp_corner *at = r.kept + r.kept_used;

        r.kept_used += corners;
        return at;
    }
    if (r.room.size() < corners) {
        r.room.resize(corners);
    }
    return r.room.data();
}

extern "C" void psp_draw_strip(const struct psp_corner *corners, uint32_t count)
{
    if (held.picture) {
        pc::send_corners(held, held.place, held.state, corners, count, false);
    }
}

extern "C" void psp_draw_later(float depth, const struct psp_state *state, const struct psp_corner *corners,
                               uint32_t count)
{
    pc::Held &r = held;

    if (!r.picture || corners < r.kept || corners >= r.kept + pc::KEPT_CORNERS) {
        return;
    }
    pc::keep_place(r);
    r.later.push_back(
        {depth, static_cast<uint32_t>(r.places.size() - 1), *state, static_cast<uint32_t>(corners - r.kept), count, false});
}

extern "C" void psp_draw_later_within(float depth, const struct psp_state *state, const struct psp_corner *corners,
                                      uint32_t count)
{
    pc::Held &r = held;

    if (!r.picture || corners < r.kept || corners >= r.kept + pc::KEPT_CORNERS) {
        return;
    }
    pc::keep_place(r);
    r.later.push_back({depth, static_cast<uint32_t>(r.places.size() - 1), *state,
                       static_cast<uint32_t>(corners - r.kept), count, false, true});
}

/* a strip that may reach past the frame: the GS's raster cuts every
 * triangle it sends, so the strip goes as any other, as triangles in the
 * strip's turn. a later one is kept, its corners copied */
extern "C" void psp_draw_cut(const struct psp_corner *corners, uint32_t count, int reversed,
                             const struct psp_state *later, float depth)
{
    pc::Held &r = held;
    std::vector<psp_corner> &tri = r.cut_strip;

    tri.clear();

    if (!r.picture || count < 3) {
        return;
    }
    /* most such strips lie within every side all the same */
    if (later == nullptr) {
        uint32_t began = stamp();
        bool drawn = pc::vu_strip(r, r.place, pc::draw_of(r, r.state), corners, count, reversed != 0);

        r.strip_us += stamp() - began;
        if (drawn) {
            r.cut_vu++;
            return;
        }
    }
    for (uint32_t i = 0; i + 2 < count; i++) {
        bool flip = ((i & 1) != 0) != (reversed != 0);

        tri.push_back(corners[flip ? i + 1 : i]);
        tri.push_back(corners[flip ? i : i + 1]);
        tri.push_back(corners[i + 2]);
    }
    uint32_t made = static_cast<uint32_t>(tri.size());

    if (later == nullptr) {
        r.cut_ee += made / 3;
        r.from = pc::Held::FROM_CUT;
        pc::send_corners(r, r.place, r.state, tri.data(), made, true);
        r.from = pc::Held::FROM_SCENE;
        return;
    }
    if (r.kept_used + made > pc::KEPT_CORNERS) {
        return;
    }
    memcpy(r.kept + r.kept_used, tri.data(), made * sizeof(psp_corner));
    pc::keep_place(r);
    r.later.push_back({depth, static_cast<uint32_t>(r.places.size() - 1), *later, r.kept_used, made, true});
    r.kept_used += made;
}

/* a model batch's head by UNPACK to VU1's buffer, then its corners', whose
 * count ps2_vu_close writes: the room for the most corners goes first, so
 * nothing else writes the stream between */
extern "C" void ps2_vu_palette(uint32_t key, const uint32_t *colors, const uint32_t *offsets)
{
    pc::Held &r = held;

    if (!r.picture || r.model_open || r.set_open) {
        return;
    }
    /* while the picture defers its draws, the palette waits in its room for
     * the sort, which sends it ahead of the draws that light by it */
    if (r.defer) {
        for (uint32_t i = 0; i < r.palette_keys.size(); i++) {
            if (r.palette_keys[i] == key) {
                r.palette_now = i;
                return;
            }
        }
        if (r.palette_keys.size() < pc::PALETTES_MOST) {
            uint32_t index = static_cast<uint32_t>(r.palette_keys.size());
            float *f = r.palette_room[r.pictures & 1] + index * pc::VU_PALETTE_ENTRIES * 4;

            for (uint32_t e = 0; e < pc::VU_PALETTE_ENTRIES; e++) {
                pc::palette_entry(f + 4 * e, colors[e * 2], offsets != nullptr ? offsets[e * 2] : 0);
            }
            r.palette_keys.push_back(key);
            r.palette_now = index;
            return;
        }
        /* past the room's palettes: the deferred draws go now */
        pc::flush_deferred(r);
        r.flushed_early++;
    }
    if (r.vu_palette == key) {
        return;
    }
    /* VU1's batches before read the palette there: it goes after them */
    pc::room(r, 8 + pc::VU_PALETTE_ENTRIES * 4 + 8);
    pc::close_direct(r);
    pc::put(r, pc::vif_code(pc::VIF_FLUSHE, 0, 0));
    while (r.at % 4 != 3) {
        pc::put(r, 0);
    }
    pc::put(r, pc::vif_code(pc::UNPACK_V4_32, pc::VU_PALETTE_ENTRIES & 0xff, pc::VU_PALETTE));
    float *f = reinterpret_cast<float *>(pc::words(r) + r.at);

    for (uint32_t e = 0; e < pc::VU_PALETTE_ENTRIES; e++) {
        pc::palette_entry(f + 4 * e, colors[e * 2], offsets != nullptr ? offsets[e * 2] : 0);
    }
    r.at += pc::VU_PALETTE_ENTRIES * 4;
    r.vu_palette = key;
    r.palettes_sent++;
}

/* a model batch's head as model.vsm takes it, under d, made once for each
 * batch of a meshset's (ps2_vu_set_open) */
static uint32_t model_terms[pc::VU_MODEL_HEAD * 4] __attribute__((aligned(16)));

/* the words of VIF1's a batch takes past its corners' at most: the head's
 * UNPACK at a qword's end, the head, its REF's tags and the MSCAL */
constexpr uint32_t MODEL_BATCH_WORDS = 8 + pc::VU_MODEL_HEAD * 4 + 4 + 8 + 4;

/* the fog table once a picture, to the stream, ahead of every deferred
 * draw it serves; then the draw of d begins */
static void model_begin(pc::Held &r, const pc::Draw &d, uint32_t words_most)
{
    if (d.fog != SA_FOG_NONE && !r.vu_fog) {
        pc::send_vu_fog(r);
    }
    pc::begin_draw(r, d, words_most, true);
}

/* a head of model_terms', by UNPACK to VU1's buffer, with room for
 * corner_words of corners after it in the stream; r.model_head is where it
 * lies (model.vsm) */
static void model_put(pc::Held &r, uint32_t corner_words)
{
    pc::room(r, 8 + pc::VU_MODEL_HEAD * 4 + 4 + corner_words + 8);
    pc::close_direct(r);
    while (r.at % 4 != 3) {
        pc::put(r, 0);
    }
    pc::put(r, pc::vif_code(pc::UNPACK_V4_32, pc::VU_MODEL_HEAD, pc::UNPACK_TOPS));
    /* a qword at a time, by the EE's 128-bit loads and stores: the head
     * starts a qword here, and memcpy, not knowing it, stored halves of
     * doublewords, for every batch. GCC moves a 128-bit type by halves */
    {
        static_assert(pc::VU_MODEL_HEAD % 2 == 0, "the head goes two qwords at a time");
        uint32_t *to = pc::words(r) + r.at;
        const uint32_t *from = model_terms;

        for (uint32_t i = 0; i < pc::VU_MODEL_HEAD * 4; i += 8) {
            __asm__ volatile("lq $8, 0(%0)\n\tlq $9, 16(%0)\n\tsq $8, 0(%1)\n\tsq $9, 16(%1)"
                             :
                             : "r"(from + i), "r"(to + i)
                             : "$8", "$9", "memory");
        }
    }
    r.model_head = r.at;
    r.at += pc::VU_MODEL_HEAD * 4;
}

/* model_terms' words of r's place, its screen and the fog: the same for
 * each draw of a model, so made again only where one of them changed */
static void model_place(pc::Held &r, float *h)
{
    /* the fog's: 4 times the square root of the density, which VU1 takes
     * over the square root of each corner's depth, held to the table's
     * steps, 4 to 63 (model.vsm) */
    float density = r.fog.density;

    h[0] = 4.0F * sqrtf(density > 0.0F ? density : 0.0F);
    h[1] = 4.0F;
    h[2] = 63.0F;
    /* the matrix's rows, each's w its z: a point's w in view space is so
     * its depth, which CLIP tests the rest against */
    memcpy(h + 8, r.place.matrix, 16 * sizeof(float));
    h[11] = h[10];
    h[15] = h[14];
    h[19] = h[18];
    h[23] = h[22];
    h[24] = r.place.screen[0];
    h[25] = r.place.screen[1] * pc::y_scale();
    h[26] = pc::DEPTH_MOST;
    h[28] = r.place.screen[2] + static_cast<float>(r.gs->OffsetX) / 16.0F;
    h[29] = (r.place.screen[3] - pc::crop()) * pc::y_scale() + static_cast<float>(r.gs->OffsetY) / 16.0F;
    /* an env map's u and v from its normal: 127.5 times it, plus 127.5 */
    h[30] = 127.5F;
    h[38] = 1e30F;
    h[39] = 2048.0F;
    /* the palette's entries, 64 to 319; the offset's scale within an
     * entry; the first entry, plus 127.5 */
    h[40] = 64.0F;
    h[41] = 319.0F;
    h[42] = 256.0F;
    h[43] = 191.5F;
    /* the reach's sides for VU1's CLIP, as a corner's pixels before the
     * divide over its depth, each side's the nearer to the center; the
     * near plane's depth, which VU1's clip cuts at, and twice it */
    h[60] = 1.0F / (pc::REACH * 320.0F - fabsf(r.place.screen[2] - 320.0F));
    h[61] = 1.0F / ((pc::REACH * 240.0F - fabsf(r.place.screen[3] - 240.0F)) * pc::y_scale());
    h[62] = 1.0F;
    h[63] = 2.0F;
}

/* model_terms of d's and shade's, under r's place, and r.model_prim */
static void model_make(pc::Held &r, const pc::Draw &d, const struct ps2_vu_shade *shade)
{
    bool textured = d.texture != nullptr, fogged = d.fog != SA_FOG_NONE, high = pc::highlights(d);
    uint32_t *w = model_terms;
    float *h = reinterpret_cast<float *>(w);
    /* the place's words as last made: by its serial, the picture (whose
     * screen's offsets may move) and the fog's density */
    static uint32_t made_serial = 0, made_picture = 0;
    static float made_density = -1.0F;

    if (r.place_serial != made_serial || r.pictures != made_picture || r.fog.density != made_density) {
        made_serial = r.place_serial;
        made_picture = r.pictures;
        made_density = r.fog.density;
        model_place(r, h);
    }
    r.model_prim = GS_SETREG_PRIM(GS_PRIM_PRIM_TRISTRIP, 1, textured ? 1 : 0, fogged ? 1 : 0, d.blend ? 1 : 0, 0, 0,
                                  0, 0);
    /* qword 1's count and packed word are model_tag's and the batch's; the
     * tags, 16 and 17, model_tag's */
    w[4] = w[5] = w[6] = 0;
    /* an env map's u and v, VU1's of each corner's normal */
    w[7] = shade->env ? 1 : 0;
    /* the light, times 127.5, a word of each of three qwords for VU1's
     * dot with each corner's normal */
    h[3] = shade->light[2] * 127.5F;
    h[27] = shade->light[0] * 127.5F;
    h[31] = shade->light[1] * 127.5F;
    /* the GS's 1 is 0x80: alpha halved, the three where a texture
     * modulates them. a highlight's alpha is its offset's most, unscaled */
    float halve = textured && !d.decal ? 128.0F / 255.0F : 1.0F;

    h[32] = h[33] = h[34] = halve;
    h[35] = high ? 1.0F : 128.0F / 255.0F;
    /* the texture's share of its stored sides, as last divided */
    static float made_su = 0.0F, made_sv = 0.0F, su = 0.0F, sv = 0.0F;

    if (!textured) {
        h[36] = h[37] = 0.0F;
    } else {
        if (d.texture->su != made_su || d.texture->sv != made_sv) {
            made_su = d.texture->su;
            made_sv = d.texture->sv;
            su = made_su / 255.0F;
            sv = made_sv / 255.0F;
        }
        h[36] = su;
        h[37] = sv;
    }
    /* the palette color's scale and what adds to it, the palette offset's
     * scale and the corner's own offset's most's: a highlight's alpha is
     * the offset's most, the palette's or each corner's own (batch_ref
     * gives an offset's pass the color's three for the offset's) */
    h[44] = shade->scale[0];
    h[45] = shade->scale[1];
    h[46] = shade->scale[2];
    h[47] = high ? 0.0F : shade->scale[3];
    h[48] = shade->add[0];
    h[49] = shade->add[1];
    h[50] = shade->add[2];
    h[51] = high ? 0.0F : shade->add[3];
    h[52] = h[53] = h[54] = 0.0F;
    h[56] = h[57] = h[58] = 0.0F;
    h[55] = high && !shade->corner_offsets ? 1.0F : 0.0F;
    h[59] = high && shade->corner_offsets ? 1.0F : 0.0F;
}

/* a model batch's head, its draw begun under d, with room for corner_words
 * of corners after it in the stream */
static void model_head(pc::Held &r, const pc::Draw &d, const struct ps2_vu_shade *shade, uint32_t corner_words)
{
    model_begin(r, d, MODEL_BATCH_WORDS + 8 + corner_words);
    model_make(r, d, shade);
    model_put(r, corner_words);
}

extern "C" float *ps2_vu_open(const struct psp_state *state, const struct ps2_vu_shade *shade)
{
    pc::Held &r = held;

    if (!r.picture || r.model_open || r.set_open) {
        return nullptr;
    }
    model_head(r, pc::draw_of(r, *state), shade, PS2_VU_CORNERS * 12);
    r.model_unpack = r.at;
    pc::put(r, 0);
    r.model_open = true;
    return reinterpret_cast<float *>(pc::words(r) + r.at);
}

/* the strip's GIF tag in the head's last qword, the batch's count, and its
 * corners' UNPACK at unpack */
static void model_tag(pc::Held &r, uint32_t count, uint32_t unpack)
{
    uint32_t *w = pc::words(r);
    u64 *tag = reinterpret_cast<u64 *>(w + r.model_head + pc::VU_MODEL_TAG * 4);

    tag[0] = GIF_TAG(count, 1, 1, r.model_prim, GSKIT_GIF_FLG_PACKED, 3);
    tag[1] = GS_ST | GS_RGBAQ << 4 | pc::GS_XYZF2_REG << 8;
    /* a clipped triangle's fan's (model.vsm's model_clip), its count VU1's */
    u64 *fan = reinterpret_cast<u64 *>(w + r.model_head + pc::VU_MODEL_FAN * 4);

    fan[0] = GIF_TAG(0, 0, 1, (r.model_prim & ~UINT64_C(7)) | GS_PRIM_PRIM_TRIFAN, GSKIT_GIF_FLG_PACKED, 3);
    fan[1] = tag[1];
    w[r.model_head + 4] = count;
    if (unpack != UINT32_MAX) {
        w[unpack] = pc::vif_code(pc::UNPACK_V4_32, count * 3, pc::UNPACK_TOPS | pc::VU_MODEL_HEAD);
    }
}

/* VU1's work of a batch, after its corners */
static void model_call(pc::Held &r, uint32_t count)
{
    pc::put(r, pc::vif_code(pc::VIF_MSCAL, 0, pc::VU_MODEL_AT));
    r.vu_since = true;
    r.triangles += count - 2;
    r.vu_triangles += count - 2;
    r.vu_batches++;
}

/* VU1's work of a batch, and its draw's end */
static void model_end(pc::Held &r, uint32_t count)
{
    model_call(r, count);
    pc::end_draw(r);
}

namespace pc {
namespace {
/* a packed batch's qwords: the cycle's two settings and three UNPACKs, the
 * points' 12 bytes and the two halves' 8 each, to a whole qword */
uint32_t packed_qwords(uint32_t count)
{
    return (28 * count + 20 + 15) / 16;
}

int16_t packed_whole(float v)
{
    float n = v >= 0.0F ? v + 0.5F : v - 0.5F;

    return static_cast<int16_t>(n >= 32767.0F ? 32767 : n <= -32767.0F ? -32767 : static_cast<int>(n));
}
} // namespace
} // namespace pc

/* a model batch's corners as the cache keeps them (engine/ps2/sa1/models.h),
 * packed from the twelve floats a corner of VU1's model program takes: the
 * point's x, y and z as they are, and the rest as 16-bit whole numbers,
 * the normal's three times 32767, the corner's offset's most, the u and v,
 * which the meshset holds as whole numbers, and the corner's word. each
 * goes to its qword of the corner by its own UNPACK, a qword of three
 * written (STCYCL 3, 1), and VU1's program turns them to floats. a corner
 * takes 28 bytes where it took 48, and the cache holds near twice the
 * corners in the room the heap leaves it. the block holds its own VIF
 * codes: the batch sends it whole by REF (vu_batch_ref) */
extern "C" uint32_t ps2_vu_packed_bytes(uint32_t count)
{
    return pc::packed_qwords(count) * 16;
}

extern "C" void ps2_vu_pack(void *block, const float *corners, uint32_t count)
{
    uint32_t *w = static_cast<uint32_t *>(block);
    uint32_t at = 0;

    w[at++] = pc::vif_code(pc::VIF_STCYCL, 0, 3 | 1 << 8);
    w[at++] = pc::vif_code(pc::UNPACK_V3_32, count, pc::UNPACK_TOPS | pc::VU_MODEL_HEAD);
    for (uint32_t i = 0; i < count; i++) {
        memcpy(w + at, corners + 12 * i, 12);
        at += 3;
    }
    w[at++] = pc::vif_code(pc::UNPACK_V4_16, count, pc::UNPACK_TOPS | (pc::VU_MODEL_HEAD + 1));
    int16_t *h = reinterpret_cast<int16_t *>(w + at);

    for (uint32_t i = 0; i < count; i++) {
        const float *c = corners + 12 * i;

        h[4 * i] = pc::packed_whole(c[4] * 32767.0F);
        h[4 * i + 1] = pc::packed_whole(c[5] * 32767.0F);
        h[4 * i + 2] = pc::packed_whole(c[6] * 32767.0F);
        h[4 * i + 3] = pc::packed_whole(c[7]);
    }
    at += 2 * count;
    w[at++] = pc::vif_code(pc::UNPACK_V4_16, count, pc::UNPACK_TOPS | (pc::VU_MODEL_HEAD + 2));
    h = reinterpret_cast<int16_t *>(w + at);
    for (uint32_t i = 0; i < count; i++) {
        const float *c = corners + 12 * i;

        h[4 * i] = pc::packed_whole(c[8]);
        h[4 * i + 1] = pc::packed_whole(c[9]);
        h[4 * i + 2] = 0;
        h[4 * i + 3] = pc::packed_whole(c[3]);
    }
    at += 2 * count;
    w[at++] = pc::vif_code(pc::VIF_STCYCL, 0, 1 | 1 << 8);
    while (at % 4 != 0) {
        w[at++] = 0;
    }
}

/* a packed block's u, v, 0 and word, four to a corner, which a meshset's
 * scrolled u and v rewrite in place (models.h's models_new_uv) */
extern "C" int16_t *ps2_vu_packed_uv(void *block, uint32_t count)
{
    return reinterpret_cast<int16_t *>(static_cast<uint32_t *>(block) + 2 + 3 * count + 1 + 2 * count + 1);
}

namespace pc {
namespace {
/* a model batch from the caller's memory, by REF, under d: its corners
 * packed (ps2_vu_pack), with their own UNPACKs, which the head's word tells
 * VU1's program to turn back to floats */
void batch_ref(Held &r, const float *corners, uint32_t count, bool offset_pass = false)
{
    uint32_t qwords = packed_qwords(count);

    model_put(r, 0);
    model_tag(r, count, UINT32_MAX);
    uint32_t *head = pc::words(r) + r.model_head;

    head[5] = 1;
    /* an offset's pass: each corner's palette offset takes the color's
     * scale, and its palette color none (model.vsm's qwords 11 and 13) */
    if (offset_pass) {
        for (int k = 0; k < 3; k++) {
            head[52 + k] = head[44 + k];
            head[44 + k] = 0;
        }
    }
    if (r.recording) {
        pc::Held::Deferred &rec = r.deferred.back();

        if (rec.ext_count == 0) {
            rec.ext_first = static_cast<uint32_t>(r.exts.size());
        }
        r.exts.push_back({corners, r.at, qwords});
        rec.ext_count++;
    } else {
        pc::send_chunk(r, reinterpret_cast<const uint32_t *>(corners), qwords * 4);
    }
    /* past the REF, the MSCAL takes a tag of its own */
    pc::room(r, 4);
    r.batches_cached++;
    model_call(r, count);
}

void vu_batch_ref(Held &r, const Draw &d, const ps2_vu_shade *shade, const float *corners, uint32_t count,
                  bool offset_pass)
{
    model_begin(r, d, MODEL_BATCH_WORDS + 8);
    model_make(r, d, shade);
    batch_ref(r, corners, count, offset_pass);
    pc::end_draw(r);
}
} // namespace
} // namespace pc

extern "C" int ps2_vu_set_open(const struct psp_state *state, const struct ps2_vu_shade *shade, uint32_t batches)
{
    pc::Held &r = held;

    if (!r.picture || r.model_open || r.set_open || batches == 0) {
        return 0;
    }
    pc::Draw d = pc::draw_of(r, *state);

    model_begin(r, d, MODEL_BATCH_WORDS * batches + 8);
    model_make(r, d, shade);
    r.set_open = true;
    return 1;
}

extern "C" void ps2_vu_set_batch(const float *corners, uint32_t count)
{
    pc::Held &r = held;

    if (!r.set_open || count < 3 || count > PS2_VU_CORNERS) {
        return;
    }
    pc::batch_ref(r, corners, count);
}

extern "C" void ps2_vu_set_close(void)
{
    pc::Held &r = held;

    if (r.set_open) {
        r.set_open = false;
        pc::end_draw(r);
    }
}

extern "C" void ps2_vu_batch(const struct psp_state *state, const struct ps2_vu_shade *shade, const float *corners,
                             uint32_t count)
{
    pc::Held &r = held;

    if (!r.picture || r.model_open || r.set_open || count < 3 || count > PS2_VU_CORNERS) {
        return;
    }
    pc::vu_batch_ref(r, pc::draw_of(r, *state), shade, corners, count);
}

extern "C" int ps2_vu_batch_later(float depth, const struct psp_state *state, const struct ps2_vu_shade *shade,
                                  const float *corners, uint32_t count, int offset_pass)
{
    pc::Held &r = held;

    /* the palette waits in the picture's room only while the picture
     * defers its draws */
    if (!r.picture || r.model_open || r.set_open || !r.defer || count < 3 || count > PS2_VU_CORNERS || !pc::blend_room(r, 0)) {
        return 0;
    }
    pc::Blend bl;

    bl.d = pc::draw_of(r, *state);
    bl.key = pc::depth_key(depth);
    bl.first = 0;
    bl.count = count;
    bl.corners = corners;
    bl.shade = *shade;
    bl.palette = r.palette_now;
    bl.lit = offset_pass != 0;
    pc::keep_place(r);
    bl.place = static_cast<uint32_t>(r.places.size() - 1);
    r.blends.push_back(bl);
    r.blend_batches++;
    return 1;
}

/* between pictures, what waits on the GS's reads goes now: once VIF1's DMA
 * has ended, no command reads the dying batches and copies, nor the lent
 * textures given back. send_stream lets them go only two streams on, and a
 * load of the game's draws no picture for a while: the old scene's
 * textures and the forgotten model cache stayed while the new scene's
 * files came, and Perfect Chaos's ran the heap out. a load calls it at its
 * start (engine/ps2/textures.cpp) */
extern "C" void ps2_raster_settle(void)
{
    pc::Held &r = held;

    if (!r.opened || r.picture) {
        return;
    }
    pc::vif_wait();
    for (void *p : r.dying_sent) {
        free(p);
    }
    for (void *p : r.dying) {
        free(p);
    }
    r.dying_sent.clear();
    r.dying.clear();
    std::vector<void *> back;

    back.swap(r.returns_sent);
    back.insert(back.end(), r.returns.begin(), r.returns.end());
    r.returns.clear();
    for (void *lender : back) {
        pc::ps2_texture_returned(lender);
    }
}

extern "C" void ps2_vu_release(void *corners)
{
    if (corners != nullptr) {
        held.dying.push_back(corners);
    }
}

extern "C" void ps2_vu_close(uint32_t count)
{
    pc::Held &r = held;

    if (!r.model_open) {
        return;
    }
    r.model_open = false;
    if (count < 3 || count > PS2_VU_CORNERS) {
        /* the head's UNPACK goes too: the NOPs before it are VIF1's own */
        r.at = r.model_head - 1;
        pc::end_draw(r);
        return;
    }
    /* the strip's GIF tag, the head's last qword, right before the corners
     * VU1 turns into the strip in place */
    model_tag(r, count, r.model_unpack);
    r.at = r.model_unpack + 1 + count * 12;
    model_end(r, count);
}

extern "C" void psp_picture_drop(void)
{
    pc::Held &r = held;

    if (r.picture) {
        pc::take_back(r);
    }
    r.picture = false;
    r.later.clear();
    r.blends.clear();
    r.blend_corners.clear();
    r.kept_used = 0;
}

/* the GS's raster keeps nothing in the loader's work area */
extern "C" void psp_draw_yield(void)
{
}

extern "C" float psp_draw_reach(void)
{
    return pc::REACH;
}

/* the bytes of the textures the GS holds in the heap, for the log */
extern "C" uint32_t ps2_texture_bytes(void)
{
    return pc::held.texture_bytes;
}

/* the textures the GS holds, for the log */
extern "C" uint32_t ps2_textures_held(void)
{
    uint32_t n = 0;

    for (const pc::Texture *t : pc::held.textures) {
        n += t != nullptr;
    }
    return n;
}

extern "C" void psp_draw_report(void)
{
    pc::Held &r = held;

    fprintf(stderr,
            "sa1: the GS drew %u pictures; %u textures at most, %u mirrored, %u bytes of them now, a "
            "picture's commands %u bytes at most, %u triangles lost, %u blends sorted at most and %u "
            "past the sort's room\n",
            static_cast<unsigned>(r.pictures), static_cast<unsigned>(r.most_textures),
            static_cast<unsigned>(r.mirrors), static_cast<unsigned>(r.texture_bytes),
            static_cast<unsigned>(r.most_queue), static_cast<unsigned>(r.lost), static_cast<unsigned>(r.most_blends),
            static_cast<unsigned>(r.blends_past));
}

extern "C" void psp_texture_free(uint32_t texture)
{
    pc::free_texture(held, texture);
}

/* its number stays the texture's till the picture's end, where the
 * picture's screen strips name it: a number freed at once was gone at the
 * picture's end, and the recap's text drew nothing */
extern "C" void psp_texture_free_later(uint32_t texture)
{
    held.freed_later.push_back(texture);
}

/* texels of ARGB1555 in rows, at power-of-two sides the GS takes, straight
 * to its 16 bits: red and blue trade places, and the alpha's bit stays,
 * the same texels pvr_decode's image and texels_of make. the story's recap
 * draws its text in such a texture of 512 by 256, which the game makes
 * again each picture: by the image, 66 ms each. 0 for any other */
uint32_t texels_1555_rows(uint32_t pixel, uint32_t layout, uint32_t width, uint32_t height, const void *texels,
                          uint32_t bytes)
{
    constexpr uint32_t ARGB1555 = 0, RECTANGLE = 0x09;

    if (pixel != ARGB1555 || layout != RECTANGLE || width < 8 || height < 8 || width > ps2::SIDE_MOST ||
        height > ps2::SIDE_MOST || (width & (width - 1)) != 0 || (height & (height - 1)) != 0 ||
        bytes < width * height * 2 || !held.opened) {
        return 0;
    }
    ps2::TexelsHead head;
    uint32_t n = width * height;
    uint16_t *out = static_cast<uint16_t *>(memalign(128, n * 2));
    const uint16_t *in = static_cast<const uint16_t *>(texels);
    uint32_t clear = 0;

    if (out == nullptr) {
        return 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t c = in[i];

        clear |= ~c & 0x8000;
        out[i] = static_cast<uint16_t>((c & 0x83e0) | (c >> 10 & 0x1f) | (c & 0x1f) << 10);
    }
    head.width = static_cast<uint16_t>(width);
    head.height = static_cast<uint16_t>(height);
    head.tw = static_cast<uint8_t>(ps2::side_log2(width));
    head.th = static_cast<uint8_t>(ps2::side_log2(height));
    head.psm = ps2::PSM_16;
    head.cuts = clear != 0;
    head.bytes = n * 2;
    uint32_t added = pc::add_texels(held, head, out);

    if (added == 0) {
        free(out);
    }
    return added;
}

/* a movie's picture as the IPU decodes it (engine/ps2/mpeg.c, movie.c's
 * TEXFMT_PS2_BLOCKS): RGBA32 in 16 by 16 blocks, a block's rows one after
 * another and the blocks in rows of the picture's. the texture holds the
 * decoder's own memory, which goes to the GS a block at a time
 * (transfer_blocks), and is stored at the picture's own sides in a texture
 * of power-of-two sides. the movie's strip draws it opaque, its alpha the
 * strip's, so the IPU's alpha goes unread. 0 for any other */
uint32_t texels_blocks(uint32_t pixel, uint32_t width, uint32_t height, const void *texels)
{
    constexpr uint32_t BLOCKS = 0x7f;

    if (pixel != BLOCKS || width < 64 || height < 16 || width % 64 != 0 || height % 16 != 0 ||
        width > ps2::SIDE_MOST || height > ps2::SIDE_MOST || !held.opened) {
        return 0;
    }
    return pc::add_texels_exact(held, width, height, ps2::side_log2(width), ps2::side_log2(height),
                                const_cast<void *>(texels), true);
}

/* texels the game made in memory, as a PVR's chunk holds them: they become
 * a chunk, which the PC's reader decodes */
extern "C" uint32_t psp_texture_texels(uint32_t pixel, uint32_t layout, uint32_t width, uint32_t height,
                                       const void *texels, uint32_t bytes)
{
    if (uint32_t made = texels_blocks(pixel, width, height, texels)) {
        return made;
    }
    if (uint32_t made = texels_1555_rows(pixel, layout, width, height, texels, bytes)) {
        return made;
    }
    std::vector<uint8_t> chunk(16 + bytes);
    pc::Image image;
    std::string why;
    uint32_t length = 8 + bytes;

    memcpy(chunk.data(), "PVRT", 4);
    memcpy(chunk.data() + 4, &length, 4);
    chunk[8] = static_cast<uint8_t>(pixel);
    chunk[9] = static_cast<uint8_t>(layout);
    chunk[12] = static_cast<uint8_t>(width);
    chunk[13] = static_cast<uint8_t>(width >> 8);
    chunk[14] = static_cast<uint8_t>(height);
    chunk[15] = static_cast<uint8_t>(height >> 8);
    memcpy(chunk.data() + 16, texels, bytes);
    if (!pc::pvr_decode(chunk, 0, image, why)) {
        return 0;
    }
    return pc::add_image(held, image);
}

extern "C" int psp_texture_cuts(uint32_t texture)
{
    return texture != 0 && texture <= held.textures.size() && held.textures[texture - 1] != nullptr &&
           held.textures[texture - 1]->cuts;
}
