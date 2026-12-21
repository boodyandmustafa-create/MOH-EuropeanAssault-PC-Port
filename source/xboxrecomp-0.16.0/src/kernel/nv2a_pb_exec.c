/**
 * Execute the parts of the title's pushbuffer that produce visible pixels.
 *
 * The title builds NV2A commands in guest RAM and advances DMA_PUT; without
 * something consuming them the framebuffer stays whatever it was, which is how
 * a fully booted title renders a black screen. This walks the same command
 * stream nv2a_pb_scan.c surveys and carries out the subset that decides what is
 * on screen: which surface is being drawn into, and clearing it.
 *
 * It also rasterises geometry, but only the part that can be drawn honestly:
 * batches whose attribute 0 is already in screen space, flat-shaded, straight
 * into the same guest framebuffer the clear writes. Titles draw their UI, HUD
 * and 2D overlays that way, so it is the first geometry to appear. Batches that
 * need a vertex program executed are counted and skipped rather than drawn
 * somewhere wrong -- see raster_batch(). Texturing, depth and vertex programs
 * are still a renderer, not a command decoder; the upgrade path is the D3D11
 * translator in src/nv2a/nv2a_pgraph_d3d11.c.
 *
 * Everything this does not handle is counted and ranked by
 * nv2a_pb_exec_report(), so what remains is a list rather than a guess.
 *
 * Enabled with RECOMP_PB_EXEC. RECOMP_RASTER_TEST draws one known triangle
 * after every clear, which separates "the pixel path is broken" from "the title
 * has not given us any vertices". RECOMP_FB_DUMP=<prefix> writes the surface to
 * <prefix>NNN.bmp, so the result can be looked at without a display.
 */
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "kernel.h"   /* XBOX_CONTIG_BASE / XBOX_CONTIG_SIZE */
#include "xbox_memory_layout.h"   /* xbox_Nv2aFrameCounterFlip */
#include "nv2a_flip_hold.h"
#include "platform/host_time.h"   /* xbox_HostNowNs */
/* The swizzle decoder the D3D8 layer already uses -- one implementation of
 * Morton order, not a second one that can disagree with it. */
#include "../d3d/d3d8_swizzle.h"
#include "nv2a_vsh_interp.h"
#include "nv2a_combiner.h"
#include "nv2a_backend.h"
#include "nv2a_gpu.h"
#include "icon_swap.h"
#if defined(_WIN32)
#include <windows.h>
#include <intrin.h>   /* __rdtsc: par_for's spin */
#define NV_TLS __declspec(thread)
#else
#define NV_TLS __thread
#endif

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch);
extern void xbox_FramebufferWindowSetAA(uint32_t sy);
extern uint32_t xbox_Nv2aFenceWordVa(void);
extern int nv2a_pb_dma_walk(void);   /* nv2a_pb_scan.c: RECOMP_PB_WALK=dma */
extern void xbox_FramebufferWindowStart(void);
extern uint32_t g_xbox_image_lo, g_xbox_image_hi;

/* RECOMP_GPU: pixels on the host GPU (nv2a_gpu.c). Decided on the executor
 * thread at first use, since that creates the device. */
static int s_gpu_on = -1;
static int gpu_on(void)
{
    if (s_gpu_on < 0)
        s_gpu_on = nv2a_gpu_enabled();
    return s_gpu_on;
}

/* Would writing this surface land on the title's own image?
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset within the colour DMA object,
 * not a guest virtual address, and this executor has always used it as one.
 * That is harmless while the two happen to agree and catastrophic when they do
 * not: the Xbox Dashboard names surface 0x00088000 at 1280x960x4, so clearing
 * it wrote 4.9 MB of opaque black from 0x00088000 to 0x00538000 -- straight
 * over its own code, its D3D context at 0x000BBFC0 and the register-block
 * pointer at 0x000BE2C4. The symptom was a title that submitted one perfect
 * frame and then spun forever in a pushbuffer-full loop, three layers away,
 * with every D3D global reading 0xFF000000: the clear colour.
 *
 * So refuse, and say so. Getting the address right needs the DMA object base
 * this ignores (NV097_SET_CONTEXT_DMA_COLOR); until that exists, writing
 * nothing is strictly better than writing over the guest, and a title that
 * cannot draw is easier to debug than one that has been overwritten.
 */
static int guest_span_ok(uint64_t addr, uint32_t bytes);

static int surface_hits_image(uint32_t base, uint32_t bytes)
{
    if (!bytes)
        return 0;
    /* The thread stacks sit just above the image. No surface lives there, so
     * a DMA offset that reads as a VA in that range is just as wrong as one
     * that lands on the image. */
    if (base < XBOX_HEAP_BASE && (uint64_t)base + bytes > XBOX_STACK_BASE)
        return 1;
    /* And anything that is not guest memory at all: a clear wrote to
     * 0xC532311B, an offset that names no memory the guest owns. */
    if (!guest_span_ok(base, bytes))
        return 1;
    if (!g_xbox_image_hi)
        return 0;
    return base < g_xbox_image_hi && base + bytes > g_xbox_image_lo;
}

/* Where a DMA-object offset actually lives.
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset inside the colour DMA object,
 * and for a framebuffer that object covers physical memory -- so the offset
 * is a physical address, not a guest VA. Those are the same number in this
 * runtime, which is why treating it as a VA works until it does not: on
 * hardware the image is mapped at VA 0x00010000 from arbitrary physical
 * pages, so a framebuffer at physical 0x84000 does not overlap it. Here it
 * would.
 *
 * The title tells us which it is by where it allocated. Half-Life 2's
 * framebuffer comes from MmAllocateContiguousMemory, which this runtime
 * serves from the window at XBOX_CONTIG_BASE, so physical P is visible at
 * XBOX_CONTIG_BASE + P -- clear of the image, and the same bytes the title's
 * own writes and the framebuffer window reach.
 *
 * So: use the offset as a VA when that is credible, and fall back to the
 * physical mirror exactly when it is not. Titles whose surfaces already sit
 * in ordinary RAM (Wreckless renders to the tiled alias of physical
 * 0x01954000) keep the first path and are unaffected.
 */
static uint32_t dma_resolve(uint32_t offset)
{
    extern uint32_t xbox_ContiguousAllocatedBytes(void);

    /* Did this runtime hand the offset out as contiguous memory? Then the
     * bytes live in the window, and that is not a guess: the arena is a bump
     * allocator from XBOX_CONTIG_BASE, so everything below its high-water
     * mark is memory some MmAllocateContiguousMemory call returned. The
     * title's own writes go through the window, so the executor's must too.
     *
     * Checking this BEFORE the image test is the whole point. The image test
     * only catches an offset that would land on the title's code, and whether
     * it does is an accident of where the image happens to end: Half-Life 2's
     * colour surface is physical 0x00A6C000, which clears the image by 700 KB.
     * So it looked like an ordinary VA, and the executor cleared 1.2 MB of
     * black straight through the guest heap -- which faulted the title three
     * frames later on a pointer that had been overwritten, while the real
     * framebuffer at 0x80A6C000 stayed untouched and the screen stayed black. */
    if (offset < xbox_ContiguousAllocatedBytes())
        return XBOX_CONTIG_BASE + offset;
    if (!surface_hits_image(offset, 1))
        return offset;
    if ((uint64_t)offset < XBOX_CONTIG_SIZE)
        return XBOX_CONTIG_BASE + offset;
    return offset;                         /* nothing better to offer */
}

static int surface_write_refused(uint32_t base, uint32_t bytes, const char *what)
{
    static int said;

    if (!surface_hits_image(base, bytes))
        return 0;
    if (!said) {
        said = 1;
        fprintf(stderr,
                "  [GPU] REFUSING to %s surface 0x%08X..0x%08X: that overlaps "
                "the loaded image (0x%08X..0x%08X), a thread stack, or is "
                "outside guest memory.\n"
                "  [GPU]   SET_SURFACE_COLOR_OFFSET is a DMA-object offset, not "
                "a guest VA, and this executor treats it as one. Writing here "
                "would destroy the title's own code and globals.\n",
                what, base, base + bytes, g_xbox_image_lo, g_xbox_image_hi);
        fflush(stderr);
    }
    return 1;
}

/* NV097 methods this executor acts on. */
/* Blending. The pair this title programs, read from its own pushbuffer
 * rather than guessed: BLEND_ENABLE written 1168 times and left on,
 * SFACTOR 0x0302 (SRC_ALPHA) and DFACTOR 0x0303 (ONE_MINUS_SRC_ALPHA).
 * ALPHA_TEST_ENABLE is written 390 times and left at zero, so this is
 * blending and not an alpha test. */
#define NV097_SET_BLEND_ENABLE            0x0304
#define NV097_SET_BLEND_FUNC_SFACTOR      0x0344
#define NV097_SET_BLEND_FUNC_DFACTOR      0x0348
#define NV_BLEND_SRC_ALPHA                0x0302
#define NV_BLEND_ONE_MINUS_SRC_ALPHA      0x0303
#define NV097_SET_BLEND_COLOR             0x034C
#define NV097_SET_BLEND_EQUATION          0x0350

#define NV097_SET_SURFACE_CLIP_HORIZONTAL 0x0200
#define NV097_SET_SURFACE_CLIP_VERTICAL   0x0204
#define NV097_SET_SURFACE_FORMAT          0x0208
#define NV097_SET_SURFACE_PITCH           0x020C
#define NV097_SET_SURFACE_COLOR_OFFSET    0x0210
#define NV097_SET_COLOR_CLEAR_VALUE       0x1D90
#define NV097_CLEAR_SURFACE               0x1D94
#define NV097_SET_VERTEX_DATA_ARRAY_OFFSET 0x1720   /* +i*4, 16 attributes */
#define NV097_SET_VERTEX_DATA_ARRAY_FORMAT 0x1760   /* +i*4 */
#define NV097_SET_BEGIN_END               0x17FC
#define NV097_SET_TEXTURE_OFFSET          0x1B00   /* +i*0x40 */
#define NV097_SET_TEXTURE_FORMAT          0x1B04
#define NV097_SET_TEXTURE_PALETTE         0x1B20   /* offset | size<<2 | dma */
#define NV097_SET_TEXTURE_ADDRESS         0x1B08
#define NV097_SET_TEXTURE_CONTROL1        0x1B10
#define NV097_SET_TEXTURE_IMAGE_RECT      0x1B1C
/* The buffer flip. A title double-buffers by telling the GPU which buffer
 * the CRTC reads and which it draws into, advancing the write index and
 * then stalling until the flip has happened. Ignoring these means the
 * stall never clears: Half-Life 2's loader submits its initialisation,
 * asks for a flip, and waits for it in a loop that makes no kernel calls
 * and burns no dispatch, which reads as a hang with no cause.
 *
 * The flip completes here at once, because there is no scanout to be in the
 * middle of; what the console's stall did to the title (wait for the vblank
 * the swap asked for) is the flip hold's job: FLIP_STALL arms it, and the
 * ack loop holds the next walk until the guest's vblank count allows the
 * flip (nv2a_flip_hold.h). The swap's interval comes from the NO_OPERATION
 * D3D pushes before it, software method 1. */
#define NV097_NO_OPERATION                0x0100
#define NV097_SET_FLIP_READ               0x0120
#define NV097_SET_FLIP_WRITE              0x0124
#define NV097_SET_FLIP_MODULO             0x0128
#define NV097_FLIP_INCREMENT_WRITE        0x012C
#define NV097_FLIP_STALL                  0x0130
#define NV097_ARRAY_ELEMENT16             0x1800
/* Draw a run of vertices straight out of the arrays, with no index list:
 * bits 0..23 are the first vertex, bits 24..31 the count minus one. It may
 * appear several times inside one BEGIN_END to draw a longer run. */
#define NV097_DRAW_ARRAYS                 0x1810
#define NV097_INLINE_ARRAY                0x1818
/* Immediate-mode vertices. SET_VERTEX3F/4F carry the position, and writing
 * its last component completes a vertex using whatever the SET_VERTEX_DATA*
 * registers currently hold for the other attributes. This is how Half-Life
 * 2's Xbox loader and the game's own 2D drawing submit every quad -- neither
 * uses INLINE_ARRAY -- so without these the executor saw SET_BEGIN_END pairs
 * with nothing attached and reported `draws 0` while a million and a half
 * textured quads a minute went past it. */
#define NV097_SET_VERTEX3F                0x1500   /* +0..0x08, 3 floats */
#define NV097_SET_VERTEX4F                0x1518   /* +0..0x0C, 4 floats */
#define NV097_SET_VERTEX_DATA2F_M         0x1880   /* + attr*8,  2 floats */
#define NV097_SET_VERTEX_DATA4F_M         0x1A00   /* + attr*16, 4 floats */
#define NV097_SET_VERTEX_DATA4UB          0x1940   /* + attr*4,  4 x u8 */
#define NV097_SET_VERTEX_DATA2S           0x1900   /* + attr*4,  2 x s16 */
#define NV097_SET_VERTEX_DATA4S_M         0x1980   /* + attr*8,  4 x s16 */

/* One immediate vertex, as this file packs it for the shared draw path:
 * position float4, diffuse D3DCOLOR, texcoord0 float2. */
/* An immediate-mode vertex: all 16 attributes as float4. */
#define IMM_VERTEX_DWORDS (NV_VERTEX_ATTRS * 4)

#define NV097_CLEAR_COLOR_MASK            0xF0   /* R,G,B,A bits */

/* One vertex attribute stream, as the title describes it. Attribute 0 is
 * position; the rest are colours, texture coordinates and so on. */
typedef struct {
    uint32_t offset;      /* guest address of element 0 */
    uint32_t type;        /* NV097 data type nibble */
    uint32_t size;        /* components per element */
    uint32_t stride;      /* bytes between elements */
} VertexAttr;

#define NV_VERTEX_ATTRS 16
#define NV_MAX_INDICES  65536
#define NV_MAX_INLINE   65536           /* dwords of INLINE_ARRAY per batch */

/* Texture stage 0, decoded from what the title programmed.
 *
 * Only stage 0: it is the only one the dashboard configures, and a stage
 * nothing writes to is a stage nothing can be sampled from. The rest arrive
 * as unhandled methods and are counted as such, which is how the next title
 * that needs them will say so. */
typedef struct {
    uint32_t offset;                    /* guest address of texel (0,0)  */
    uint32_t width, height;             /* from IMAGE_RECT               */
    uint32_t pitch;                     /* bytes per row, from CONTROL1  */
    uint32_t color;                     /* NV097 colour-format code      */
    uint32_t addr_u, addr_v;            /* wrap mode per axis            */
    uint32_t palette;                   /* guest address of the CLUT, P8 */
    uint32_t levels;                    /* mip levels, from FORMAT       */
    uint32_t filter;                    /* SET_TEXTURE_FILTER            */
    uint32_t border;                    /* SET_TEXTURE_BORDER_COLOR      */
    int      border_color;              /* FORMAT: BORDER reads `border` */
    int      cube;                      /* FORMAT: six faces, not one    */
    int      valid;
} Texture;

static struct {
    VertexAttr attr[NV_VERTEX_ATTRS];
    uint32_t   prim;                    /* SET_BEGIN_END parameter, 0 = ended */
    uint32_t   idx[NV_MAX_INDICES];     /* DRAW_ARRAYS starts are 24-bit */
    uint32_t   idx_count;
    /* INLINE_ARRAY payload: vertices written straight into the pushbuffer
     * instead of into a buffer the title points at. Same vertex format, a
     * different place to read them from. */
    uint32_t   inline_buf[NV_MAX_INLINE];
    uint32_t   inline_count;
    /* Current values of the immediate-mode attributes, and how many complete
     * vertices they have produced in this batch. */
    /* Immediate mode: every attribute's current value, as the SET_VERTEX
     * methods leave it. Writing attribute 0 (position) emits a vertex. */
    float      imm_attr[NV_VERTEX_ATTRS][4];
    uint16_t   imm_used;                /* attributes written since BEGIN */
    uint32_t   imm_count;
    int        inline_active;
    uint32_t   draws, verts, nonzero_draws;
    float      min_x, max_x, min_y, max_y;
    uint32_t color_offset, color_base, pitch, format;
    /* The surface the last batch actually drew into. A double-buffered title
     * has already pointed color_offset at the next buffer and cleared it by
     * the time the flip arrives, so dumping the current one dumps the frame
     * that has not been drawn yet -- which is how a correctly rendered
     * sequence came out as 12 black BMPs. */
    uint32_t drawn_offset;
    /* ...and the shape of that surface. A title also draws into small
     * render targets (Burnout 3: 128x128 shadow/reflection maps, pitch 512),
     * often after the main scene, so "last surface drawn" alone picked one of
     * those and read it with the framebuffer's pitch: horizontal noise. The
     * biggest surface drawn since the last flip is the one being presented. */
    uint32_t drawn_pitch, drawn_x, drawn_y, drawn_w, drawn_h, drawn_bpp;
    int drawn_stale;      /* set at a flip: the next draw starts a new frame */
    uint32_t clip_x, clip_w, clip_y, clip_h;       /* real (anti-aliased) pixels */
    uint32_t clip_raw_h, clip_raw_v;    /* SET_SURFACE_CLIP_* as sent: logical */
    float    aa_sx, aa_sy;              /* anti-aliasing scale of the surface */
    uint32_t clear_color;
    uint32_t clears, unhandled_total;
    uint32_t flip_read, flip_write, flip_modulo, flips;
    uint32_t tris_drawn, tris_skipped_offscreen, batches_untransformed;
    /* Why a batch came out flat. "Untextured" has two causes that look
     * identical on screen and want opposite fixes: the batch carried no
     * texture coordinates, or it did and the stage was not usable. */
    uint32_t batches_textured, batches_no_uv, batches_no_tex;
    uint32_t blend_enable, blend_sfactor, blend_dfactor;
    uint32_t blend_equation, blend_color;
    uint32_t color_mask;        /* SET_COLOR_MASK: A<<24 R<<16 G<<8 B */
    /* Visibility tests (D3D's Begin/EndVisibilityTest): pixels that pass the
     * depth test while counting is on, reported by GET_REPORT. */
    uint32_t zpass_enable, zpass_count, reports;
    uint32_t blend_pairs[16];   /* sfactor<<16 | dfactor seen, for the report */
    int blend_npairs;
    Texture  texs[4];                   /* one per texture stage */
    /* Register combiners and the per-pixel state around them. rc_seen: the
     * title has programmed the combiners, so they decide every pixel's
     * colour; until then the old "stage 0 texel * diffuse" stands in. */
    Nv2aCombiner rc;
    int      rc_seen;
    uint32_t clip_plane_mode;           /* SET_SHADER_CLIP_PLANE_MODE */
    uint32_t alpha_test, alpha_func, alpha_ref;
    uint32_t fog_enable, fog_mode, fog_color;
    float    fog_param[2];
    /* Vertex programs (nv2a_vsh_interp.c) and the depth buffer, which
     * together are what a 3D scene needs and a 2D one never used. */
    uint32_t xf_mode;                   /* TRANSFORM_EXECUTION_MODE: 2 = program */
    uint32_t batches_program, verts_program, tris_behind;
    /* Where program-path triangles go, so "nothing drew" has a reason. */
    uint32_t xf_degenerate, xf_offscreen, xf_drawn;
    uint64_t xf_depth_fail, xf_pixels;
    float xf_min[3], xf_max[3];
    uint32_t xf_fmt[16];  /* attribute formats seen: type | size<<4 | slot<<8 */
    int xf_nfmt, xf_seeded;
    uint32_t depth_test, depth_func, depth_mask;
    uint32_t zeta_offset, zstencil_clear;
    /* SET_CLEAR_RECT_HORIZONTAL / _VERTICAL (x0 | x1 << 16, inclusive):
     * the area CLEAR_SURFACE covers on a swizzled surface (clear_surface).
     * clear_rect_set: bit 0 horizontal, bit 1 vertical sent; the rect
     * applies once both have been. */
    uint32_t clear_rect_h, clear_rect_v;
    int clear_rect_set;
    /* Fixed-function transform: the composite matrix (world * view *
     * projection * viewport, as D3D uploads it) and whether the title has
     * sent one. The viewport offset is the constant-file entry c[59]. */
    float    composite[16];
    int      composite_set;
    uint32_t batches_ffp;
} s_gpu;

/* The last value written to every Kelvin method, as the GPU's register file
 * would hold it. State the executor does not model explicitly (lights,
 * material colours, cull and clip state handed to a back end) is read from
 * here. */
static uint32_t s_reg[0x2000 / 4];
static float reg_f(uint32_t method)
{
    float f;
    memcpy(&f, &s_reg[method / 4], 4);
    return f;
}

/* Where BACK_END_WRITE_SEMAPHORE_RELEASE lands; see nv2a_backend.h. */
static uint32_t s_sem_va;
void nv2a_pb_set_semaphore_target(uint32_t guest_va) { s_sem_va = guest_va; }

/* D3D's software methods other than the swap (NO_OPERATION with a value
 * whose low five bits are not 1). On the console PGRAPH traps them to D3D's
 * interrupt handler; here the project that knows what each one does can
 * stand in for it. Without that, a title whose fence wait takes D3D's "GPU
 * far behind" path sleeps on an event nothing ever sets. */
static void (*s_swm_handler)(uint32_t param);
void nv2a_pb_set_swmethod_handler(void (*fn)(uint32_t param)) { s_swm_handler = fn; }

/* WEAPON LIGHTING: set while the walk is between the weapon pass's begin / end markers (see nv2a_gpu.h). Cleared every flip. */
volatile int g_nv_wpn_pass;
static uint32_t g_wpn_marks;                /* begin markers reached (for the [WPN] log) */

/* Unhandled methods, ranked. The interesting output is not that something was
 * skipped but which things dominate, because that is the order to implement
 * them in. */
#define PB_EXEC_MAX_UNHANDLED 2048
typedef struct { uint32_t method, count, last_param; } PbUnhandled;
static PbUnhandled s_unhandled[PB_EXEC_MAX_UNHANDLED];
static int s_unhandled_count;

/* Every texture-stage register, as the title last set it.
 * Texturing is not implemented yet; knowing which formats and sizes a title
 * actually programs is what decides which ones are worth implementing. */
#define NV_TEX_FIRST 0x1B00
#define NV_TEX_LAST  0x1BFC
static uint32_t s_tex_reg[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];
static uint8_t  s_tex_set[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];

/* Formats whose dimensions come from the format word and whose coordinates
 * arrive normalised, rather than from a pitch and SET_TEXTURE_IMAGE_RECT with
 * coordinates in texels. Swizzled and block-compressed are both in this group,
 * and every place that used to test only for swizzled needs the pair. */
static int tex_size_from_format(uint32_t fmt)
{
    return d3d8_format_is_swizzled(fmt) || d3d8_format_dxt_block_bytes(fmt);
}

static void tex_update_valid(Texture *t)
{
    t->valid = t->offset && t->width && t->height
            && (tex_size_from_format(t->color) || t->pitch);
}

static void record_tex_reg(uint32_t method, uint32_t param)
{
    s_tex_reg[(method - NV_TEX_FIRST) / 4] = param;
    s_tex_set[(method - NV_TEX_FIRST) / 4] = 1;
    /* A pitch is a linear texture's property. A swizzled one has no rows and
     * so no pitch, and requiring one here refused every swizzled texture --
     * which is nearly all of them, since swizzled is the Xbox default. That
     * left the title's own textures unsampled and every textured quad drawn in
     * flat vertex colour. */
    tex_update_valid(&s_gpu.texs[0]);
}

/* Every distinct texture a batch was drawn with, and how many batches used it.
 *
 * The per-draw verbose print shows the first few draws of the first frame,
 * which is enough to see that texturing works at all and not enough to answer
 * "is a font page ever bound". This is the same shape as the unhandled-method
 * table below it: a small set, ranked, printed with the rest of the report. */
#define PB_EXEC_MAX_TEXTURES 64
typedef struct {
    uint32_t offset, color, width, height, batches;
} PbTexUse;
static PbTexUse s_tex_use[PB_EXEC_MAX_TEXTURES];
static int s_tex_use_count;

/* Defined below, next to the sampler it goes through. */
static void dump_texture_bmp(uint32_t seq);

/* Repeat dumps are numbered from well past the first-use sequence, so a
 * listing sorts them after the textures they came from and no first-use file
 * is ever overwritten by one. */
#define TEX_DUMP_SEQ_BASE 1000u
#define TEX_DUMP_SEQ_MAX  40u

static void note_texture_use(void)
{
    int i;

    if (!s_gpu.texs[0].valid)
        return;
    for (i = 0; i < s_tex_use_count; i++) {
        if (s_tex_use[i].offset == s_gpu.texs[0].offset
         && s_tex_use[i].color  == s_gpu.texs[0].color) {
            s_tex_use[i].batches++;
            /* Dump a surface that is redrawn, every Nth time it is bound.
             *
             * First use alone cannot tell a decode error that is wrong in
             * every frame from one that accumulates across them. A block
             * transform that is wrong is wrong on its own, in the keyframe
             * as much as anywhere; motion compensation that is wrong starts
             * from a clean keyframe and smears further with each predicted
             * frame after it. In a single frame the two look identical, and
             * in a sequence they look nothing alike -- so the sequence is
             * what has to be captured.
             *
             * It belongs on this side of the return: a video surface keeps
             * one address for the whole film, so after the first frame it is
             * only ever found here, and the first-use dump below never fires
             * for it again. RECOMP_TEX_DUMP_EVERY=<n> sets the interval, and
             * RECOMP_TEX_DUMP still names the files. */
            {
                static int every = -1;
                static unsigned binds, seq;
                if (every < 0) {
                    const char *e = getenv("RECOMP_TEX_DUMP_EVERY");
                    every = e ? atoi(e) : 0;
                }
                if (every > 0 && ++binds % (unsigned)every == 0
                    && seq < TEX_DUMP_SEQ_MAX)
                    dump_texture_bmp(TEX_DUMP_SEQ_BASE + seq++);
            }
            return;
        }
    }
    if (s_tex_use_count < PB_EXEC_MAX_TEXTURES) {
        s_tex_use[s_tex_use_count].offset  = s_gpu.texs[0].offset;
        s_tex_use[s_tex_use_count].color   = s_gpu.texs[0].color;
        s_tex_use[s_tex_use_count].width   = s_gpu.texs[0].width;
        s_tex_use[s_tex_use_count].height  = s_gpu.texs[0].height;
        s_tex_use[s_tex_use_count].batches = 1;
        s_tex_use_count++;
        dump_texture_bmp((uint32_t)s_tex_use_count - 1);
    }
}

/* Slot + 1 of each method in s_unhandled: this runs for every method the
 * executor does not model, millions of times a second, so no search. The
 * report sorts s_unhandled and rebuilds the slots afterwards. */
static uint16_t s_unhandled_slot[0x2000 / 4];

static void note_unhandled(uint32_t method, uint32_t param)
{
    uint16_t *slot = &s_unhandled_slot[(method & 0x1FFC) / 4];

    s_gpu.unhandled_total++;
    if (*slot) {
        s_unhandled[*slot - 1].count++;
        s_unhandled[*slot - 1].last_param = param;
        return;
    }
    if (s_unhandled_count < PB_EXEC_MAX_UNHANDLED) {
        s_unhandled[s_unhandled_count].method = method;
        s_unhandled[s_unhandled_count].count = 1;
        s_unhandled[s_unhandled_count].last_param = param;
        s_unhandled_count++;
        *slot = (uint16_t)s_unhandled_count;
    }
}

/* Is [addr, addr + bytes) inside memory the guest owns? That is ordinary RAM
 * from 0, and the contiguous window at XBOX_CONTIG_BASE. The index of a vertex
 * comes from the title's pushbuffer, 32 bits of it, so after a desync it can
 * be anything; this is the one place every vertex read passes through. */
static int guest_span_ok(uint64_t addr, uint32_t bytes)
{
    uint64_t end = addr + bytes;

    if (end <= (uint64_t)XBOX_CONTIG_SIZE)
        return 1;
    return addr >= XBOX_CONTIG_BASE
        && end <= (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE;
}

/* Bytes one element of attribute `a` occupies, as fetch_attr reads it. */
static uint32_t attr_elem_bytes(const VertexAttr *a)
{
    uint32_t n = a->size < 4 ? a->size : 4;

    switch (a->type) {
    case 0: case 6: return 4;
    case 1: case 5: return 2u * n;
    case 4:         return n;
    default:        return 4u * n;
    }
}

/* Read attribute `a` of vertex `index` as floats. Only the float and the
 * normalised-byte types appear in practice; anything else returns 0 so a
 * caller sees a degenerate vertex rather than reading past the array. */
static int fetch_attr(const VertexAttr *a, uint32_t index, float out[4])
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t i;

    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (!a->size || !a->stride)
        return 0;
    if (s_gpu.inline_active) {
        /* The batch arrived as INLINE_ARRAY, so `offset` is a byte offset into
         * the buffered payload rather than a guest address -- and 0 is a legal
         * one there, which is why the offset test is on the other side of this
         * branch. */
        size_t at = (size_t)a->offset + (size_t)index * a->stride;
        if (at + 4 > (size_t)s_gpu.inline_count * 4)
            return 0;
        p = (const uint8_t *)s_gpu.inline_buf + at;
    } else {
        uint64_t at = (uint64_t)a->offset + (uint64_t)index * a->stride;

        if (!a->offset || !guest_span_ok(at, attr_elem_bytes(a)))
            return 0;
        p = mem + at;
    }

    switch (a->type) {
    case 0:                                  /* D3DCOLOR */
        /* A DWORD 0xAARRGGBB, so little-endian bytes are B,G,R,A -- not the
         * component order of every other format here. Returned as R,G,B,A so
         * callers need not know which format the title chose. */
        out[0] = (float)p[2] / 255.0f;
        out[1] = (float)p[1] / 255.0f;
        out[2] = (float)p[0] / 255.0f;
        out[3] = (float)p[3] / 255.0f;
        return 1;
    case 2:                                  /* float */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const float *)p)[i];
        return 1;
    case 4:                                  /* unsigned byte, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)p[i] / 255.0f;
        return 1;
    /* The formats 3D geometry uses and screen-space quads never did. */
    case 1:                                  /* signed short, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)((const int16_t *)p)[i] / 32767.0f;
        return 1;
    case 5:                                  /* signed short, as is */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)((const int16_t *)p)[i];
        return 1;
    case 6: {                                /* packed 11:11:10 normal */
        uint32_t v = *(const uint32_t *)p;
        out[0] = (float)((int32_t)(v << 21) >> 21) / 1023.0f;
        out[1] = (float)((int32_t)(v << 10) >> 21) / 1023.0f;
        out[2] = (float)((int32_t)v >> 22) / 511.0f;
        return 1;
    }
    default:
        return 0;
    }
}

static uint32_t surface_bpp(void);

static void note_drawn(void)
{
    if (!s_gpu.drawn_stale && s_gpu.drawn_offset
        && s_gpu.clip_w * s_gpu.clip_h < s_gpu.drawn_w * s_gpu.drawn_h)
        return;
    s_gpu.drawn_stale = 0;
    s_gpu.drawn_offset = s_gpu.color_offset;
    s_gpu.drawn_pitch = s_gpu.pitch;
    s_gpu.drawn_bpp = surface_bpp();
    s_gpu.drawn_x = s_gpu.clip_x; s_gpu.drawn_y = s_gpu.clip_y;
    s_gpu.drawn_w = s_gpu.clip_w; s_gpu.drawn_h = s_gpu.clip_h;
}

static uint32_t surface_bpp(void)
{
    /* The surface format says it outright (NV097_SET_SURFACE_FORMAT_COLOR).
     * Deriving it from pitch / clip width -- the only way before -- is right
     * only while the clip spans the whole surface: Burnout 3 narrows the clip
     * to a 250-pixel window to draw its option values, 2560 / 250 came out as
     * 10 bytes a pixel, and every such text quad was refused. */
    switch (s_gpu.format & 0xF) {
    case 0x1: case 0x2: case 0x3: case 0xA:
        return 2;
    case 0x4: case 0x5: case 0x6: case 0x7: case 0x8:
        return 4;
    case 0x9:
        return 1;
    default:
        break;
    }
    /* The pitch and the clip width together give the pixel size, which is more
     * reliable than decoding the format field: the format's colour code is
     * only meaningful alongside a type the title also sets, while the pitch is
     * always exactly how many bytes a row occupies. */
    if (!s_gpu.clip_w)
        return 0;
    return s_gpu.pitch / s_gpu.clip_w;
}


/* Write the current surface out as a 24-bit BMP.
 *
 * A framebuffer window needs someone watching it. A file does not, which makes
 * this the only way to check what a title actually rendered on a machine you
 * are not sitting at -- and the only way to put a picture in a bug report.
 *
 * ponytail: bottom-up 24bpp BMP, no palette, no compression. That is the one
 * format every viewer reads and it is 30 lines; PNG would need a dependency.
 */
/* Set while RECOMP_FB_DUMP_FLIPS is dumping every flip: the report and
 * after-draw dumps stand down then, or they would put duplicate frames into
 * the sequence. */
static int s_flip_dumping;
static const char *s_dump_prefix;   /* overrides RECOMP_FB_DUMP once */

static void dump_surface_bmp(void)
{
    const char *prefix = s_dump_prefix ? s_dump_prefix : getenv("RECOMP_FB_DUMP");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    int drawn = s_gpu.drawn_offset != 0;
    uint32_t offset = drawn ? s_gpu.drawn_offset : s_gpu.color_offset;
    uint32_t pitch = drawn ? s_gpu.drawn_pitch : s_gpu.pitch;
    uint32_t cx = drawn ? s_gpu.drawn_x : s_gpu.clip_x;
    uint32_t cy = drawn ? s_gpu.drawn_y : s_gpu.clip_y;
    static int seq;
    char path[512];
    uint32_t w = drawn ? s_gpu.drawn_w : s_gpu.clip_w;
    uint32_t h = drawn ? s_gpu.drawn_h : s_gpu.clip_h, y, x;
    uint32_t bpp = drawn ? s_gpu.drawn_bpp : surface_bpp();
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    FILE *f;

    if (!prefix || !w || !h || (bpp != 2 && bpp != 4) || !offset)
        return;
    if (s_gpu_on > 0)
        nv2a_gpu_sync_range(dma_resolve(offset), pitch * (cy + h));

    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%05d.bmp", prefix, seq++);
    f = fopen(path, "wb");
    if (!f)
        return;

    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    /* BMP rows run bottom-up. */
    for (y = h; y-- > 0; ) {
        const uint8_t *row = mem + dma_resolve(offset)
                           + (size_t)(cy + y) * pitch;
        for (x = 0; x < w; x++) {
            uint8_t bgr[3];
            if (bpp == 4) {
                uint32_t v = ((const uint32_t *)row)[cx + x];
                bgr[0] = (uint8_t)(v);
                bgr[1] = (uint8_t)(v >> 8);
                bgr[2] = (uint8_t)(v >> 16);
            } else {
                uint16_t v = ((const uint16_t *)row)[cx + x];
                bgr[0] = (uint8_t)(( v        & 0x1F) << 3);
                bgr[1] = (uint8_t)(((v >>  5) & 0x3F) << 2);
                bgr[2] = (uint8_t)(((v >> 11) & 0x1F) << 3);
            }
            fwrite(bgr, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    if (seq == 1)
        fprintf(stderr, "  [GPU] framebuffer dump: %s (%ux%u from 0x%08X %ubpp)\n",
                path, w, h, s_gpu.color_offset, bpp);
}

/* Defined below, next to the rest of the rasteriser; the clear path uses it
 * for RECOMP_RASTER_TEST. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[3][2]);

/* The surface rectangle in real pixels.
 *
 * SET_SURFACE_CLIP_* is in logical pixels; with anti-aliasing on, the surface
 * is larger by the AA factor in SET_SURFACE_FORMAT bits 12-15 (0 = 1x1,
 * 1 = 2x1 "center corner 2", 2 = 2x2 "square offset 4"), and so are the
 * coordinates a vertex program or the composite matrix produces. X-Men
 * Legends renders its 640x480 menu into a 1280x960 surface (pitch 5120),
 * which read as an 8-bytes-per-pixel surface and drew nothing until this was
 * applied. */
static void surface_apply_clip(void)
{
    uint32_t aa = (s_gpu.format >> 12) & 0xF;
    uint32_t sx = aa ? 2 : 1, sy = aa == 2 ? 2 : 1;

    s_gpu.aa_sx = (float)sx;
    s_gpu.aa_sy = (float)sy;

    s_gpu.clip_x = (s_gpu.clip_raw_h & 0xFFFF) * sx;
    s_gpu.clip_w = ((s_gpu.clip_raw_h >> 16) & 0xFFFF) * sx;
    s_gpu.clip_y = (s_gpu.clip_raw_v & 0xFFFF) * sy;
    s_gpu.clip_h = ((s_gpu.clip_raw_v >> 16) & 0xFFFF) * sy;
}

/* ---- Render back end (nv2a_backend.h) ------------------------------- */

static const Nv2aBackend *s_backend;

void nv2a_backend_register(const Nv2aBackend *backend)
{
    s_backend = backend;
}

static int backend_draws(void)
{
    return s_backend && s_backend->draw;
}

static void current_surface(Nv2aSurface *out)
{
    out->color_va        = dma_resolve(s_gpu.color_offset);
    out->width           = s_gpu.clip_w;
    out->height          = s_gpu.clip_h;
    out->pitch           = s_gpu.pitch;
    out->bytes_per_pixel = surface_bpp();
    out->aa_sx           = s_gpu.aa_sx > 1.5f ? 2 : 1;
    out->aa_sy           = s_gpu.aa_sy > 1.5f ? 2 : 1;
}

/* Render state in the NV2A's own values, gathered from what the executor
 * tracks and from the register mirror for what it does not (culling, the
 * depth range). */
static void current_render_state(Nv2aRenderState *r)
{
    r->blend_enable      = s_gpu.blend_enable;
    r->blend_src         = s_gpu.blend_sfactor;
    r->blend_dst         = s_gpu.blend_dfactor;
    r->blend_eq          = s_gpu.blend_equation;
    r->blend_color       = s_gpu.blend_color;
    r->alpha_test_enable = s_gpu.alpha_test;
    r->alpha_func        = s_gpu.alpha_func;
    r->alpha_ref         = s_gpu.alpha_ref;
    r->depth_test_enable = s_gpu.depth_test;
    r->depth_func        = s_gpu.depth_func;
    r->depth_write       = s_gpu.depth_mask;
    r->color_mask        = s_gpu.color_mask;
    r->cull_enable       = s_reg[0x0308 / 4];        /* SET_CULL_FACE_ENABLE */
    r->cull_face         = s_reg[0x039C / 4];        /* SET_CULL_FACE */
    r->front_face        = s_reg[0x03A0 / 4];        /* SET_FRONT_FACE */
    r->zeta_va           = s_gpu.zeta_offset ? dma_resolve(s_gpu.zeta_offset) : 0;
    r->depth_min         = reg_f(0x0394);            /* SET_CLIP_MIN */
    r->depth_max         = reg_f(0x0398);            /* SET_CLIP_MAX */
    r->stencil_enable    = s_reg[0x032C / 4];        /* SET_STENCIL_TEST_ENABLE */
    r->stencil_write_mask = s_reg[0x0360 / 4];       /* SET_STENCIL_MASK */
    r->stencil_func      = s_reg[0x0364 / 4];        /* SET_STENCIL_FUNC */
    r->stencil_ref       = s_reg[0x0368 / 4];        /* SET_STENCIL_FUNC_REF */
    r->stencil_func_mask = s_reg[0x036C / 4];        /* SET_STENCIL_FUNC_MASK */
    r->stencil_fail      = s_reg[0x0370 / 4];        /* SET_STENCIL_OP_FAIL */
    r->stencil_zfail     = s_reg[0x0374 / 4];        /* SET_STENCIL_OP_ZFAIL */
    r->stencil_zpass     = s_reg[0x0378 / 4];        /* SET_STENCIL_OP_ZPASS */
}

static int sample_texture(uint32_t u, uint32_t v, uint32_t *argb);
static void texdec_invalidate_surface(void);

int nv2a_backend_decode_texture(const Nv2aTexture *tex, uint32_t *argb_out)
{
    Texture saved = s_gpu.texs[0];
    uint32_t x, y;
    int ok = 1;

    s_gpu.texs[0].offset = tex->offset;
    s_gpu.texs[0].width  = tex->width;
    s_gpu.texs[0].height = tex->height;
    s_gpu.texs[0].pitch  = tex->pitch;
    s_gpu.texs[0].color  = tex->color;
    s_gpu.texs[0].addr_u = 3;
    s_gpu.texs[0].addr_v = 3;
    s_gpu.texs[0].palette = 0;          /* ponytail: no palettised formats */
    s_gpu.texs[0].levels = 1;
    s_gpu.texs[0].filter = 0;
    s_gpu.texs[0].cube   = 0;
    s_gpu.texs[0].valid  = 1;
    for (y = 0; y < tex->height && ok; y++)
        for (x = 0; x < tex->width; x++)
            if (!sample_texture(x, y, &argb_out[(size_t)y * tex->width + x])) {
                ok = 0;
                break;
            }
    s_gpu.texs[0] = saved;
    return ok;
}

/* Swizzled colour surfaces (SURFACE_FORMAT type 2, log2 width/height in bits
 * 16-19/24-27): render-to-texture. The pixel at (x, y) lives at the same
 * Morton offset a swizzled texture of that size uses, so the texture sampler
 * reads back what was drawn. Written row-major instead, every render target a
 * title samples later comes back scrambled -- SSX 3 draws six 128x128 rider
 * shadow maps per frame and projects them onto the snow. s_swz_* are set with
 * the surface, before the batch's pixels. RECOMP_SWIZZLED_RT=0 writes
 * row-major. */
static int s_swz_on;
static uint32_t s_swz_mx, s_swz_my;

static void surface_swizzle_update(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *e = getenv("RECOMP_SWIZZLED_RT");
        enabled = !(e && e[0] == '0');
    }
    s_swz_on = enabled && ((s_gpu.format >> 8) & 0xF) == 2;
    if (s_swz_on)
        xbox_swizzle_masks(1u << ((s_gpu.format >> 16) & 0xF),
                           1u << ((s_gpu.format >> 24) & 0xF),
                           &s_swz_mx, &s_swz_my);
}

static float zclear_value(void);
static int gpu_surface_desc(Nv2aGpuSurface *d);

static void clear_surface(uint32_t param)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    uint32_t y, x;

    /* A back end clears colour and/or depth/stencil itself (flags are the
     * CLEAR_SURFACE bits: Z 0x1, stencil 0x2, colour 0xF0). */
    if (s_backend && s_backend->clear) {
        Nv2aSurface surf;
        Nv2aRenderState rs;

        if (!s_gpu.color_offset || !s_gpu.pitch || !s_gpu.clip_h || bpp == 0)
            return;
        current_surface(&surf);
        current_render_state(&rs);
        s_backend->clear(&surf, &rs, param, s_gpu.clear_color,
                         s_gpu.zstencil_clear);
        s_gpu.clears++;
        return;
    }
    if (gpu_on()) {
        Nv2aGpuSurface d;
        if (gpu_surface_desc(&d)) {
            uint32_t x0 = s_gpu.clip_x, y0 = s_gpu.clip_y;
            uint32_t x1 = s_gpu.clip_x + s_gpu.clip_w, y1 = s_gpu.clip_y + s_gpu.clip_h;
            float zs = ((s_gpu.format >> 4) & 0xF) == 1 ? 65535.0f : 16777215.0f;
            if (d.swizzled && (s_gpu.clear_rect_set & 3) == 3) {
                /* A swizzled surface clears CLEAR_RECT (see below). */
                x0 = s_gpu.clear_rect_h & 0xFFFF; x1 = (s_gpu.clear_rect_h >> 16) + 1;
                y0 = s_gpu.clear_rect_v & 0xFFFF; y1 = (s_gpu.clear_rect_v >> 16) + 1;
            }
            nv2a_gpu_clear(&d, s_gpu.zeta_offset ? dma_resolve(s_gpu.zeta_offset) : 0,
                           param, s_gpu.clear_color, zclear_value() / zs,
                           s_gpu.zstencil_clear & 0xFF, x0, y0,
                           x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0);
            texdec_invalidate_surface();
        }
        s_gpu.clears++;
        return;
    }
    if (!(param & NV097_CLEAR_COLOR_MASK))
        return;                            /* depth/stencil only */
    if (!s_gpu.color_offset || !s_gpu.pitch || !s_gpu.clip_h || bpp == 0)
        return;
    {
        uint32_t base = dma_resolve(s_gpu.color_offset);
        if (surface_write_refused(base,
                                  (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch,
                                  "clear"))
            return;
        s_gpu.color_base = base;
    }

    surface_swizzle_update();
    texdec_invalidate_surface();
    if (s_swz_on) {
        /* The clear covers CLEAR_RECT, not the surface clip: SSX 3 clears
         * its 128x128 shadow maps whole but draws them through a 124x124
         * clip, and samples them clamped -- the ring the clip leaves must be
         * the clear colour, or everything outside a shadow is dark. */
        uint8_t *base = mem + s_gpu.color_base;
        uint32_t sw = 1u << ((s_gpu.format >> 16) & 0xF);
        uint32_t sh = 1u << ((s_gpu.format >> 24) & 0xF);
        uint32_t x0 = s_gpu.clip_x, x1 = s_gpu.clip_x + s_gpu.clip_w;
        uint32_t y0 = s_gpu.clip_y, y1 = s_gpu.clip_y + s_gpu.clip_h;
        uint16_t v16 = (uint16_t)(((s_gpu.clear_color >> 8) & 0xF800)
                                | ((s_gpu.clear_color >> 5) & 0x07E0)
                                | ((s_gpu.clear_color >> 3) & 0x001F));
        if ((s_gpu.clear_rect_set & 3) == 3) {
            x0 = s_gpu.clear_rect_h & 0xFFFF; x1 = (s_gpu.clear_rect_h >> 16) + 1;
            y0 = s_gpu.clear_rect_v & 0xFFFF; y1 = (s_gpu.clear_rect_v >> 16) + 1;
        }
        if (x1 > sw) x1 = sw;
        if (y1 > sh) y1 = sh;
        for (y = y0; y < y1; y++)
            for (x = x0; x < x1; x++) {
                size_t i = swizzle_deposit(x, s_swz_mx) | swizzle_deposit(y, s_swz_my);
                if (bpp == 4)
                    ((uint32_t *)base)[i] = s_gpu.clear_color;
                else if (bpp == 2)
                    ((uint16_t *)base)[i] = v16;
            }
    } else
    for (y = 0; y < s_gpu.clip_h; y++) {
        uint8_t *row = mem + s_gpu.color_base
                     + (size_t)(s_gpu.clip_y + y) * s_gpu.pitch;
        if (bpp == 4) {
            uint32_t *p = (uint32_t *)row + s_gpu.clip_x;
            for (x = 0; x < s_gpu.clip_w; x++)
                p[x] = s_gpu.clear_color;
        } else if (bpp == 2) {
            /* The clear value is always given as A8R8G8B8; a 16-bit surface
             * takes the same colour reduced to 5:6:5. */
            uint16_t v = (uint16_t)(((s_gpu.clear_color >> 8) & 0xF800)
                                  | ((s_gpu.clear_color >> 5) & 0x07E0)
                                  | ((s_gpu.clear_color >> 3) & 0x001F));
            uint16_t *p = (uint16_t *)row + s_gpu.clip_x;
            for (x = 0; x < s_gpu.clip_w; x++)
                p[x] = v;
        }
    }
    s_gpu.clears++;
    /* Progress markers, interleaved with everything else in the log. The
     * summary says drawing stopped; only a marker next to the surrounding
     * activity says what the title was doing when it stopped. */
    if ((s_gpu.clears % 100) == 0)
        fprintf(stderr, "  [GPU] clear #%u\n", s_gpu.clears);
    /* Distinct clear colours actually used. "Cleared to black" and "the clear
     * never ran" look identical in the framebuffer, and only one of them is a
     * bug -- so record what was asked for, not just how often. */
    {
        static uint32_t seen[8];
        static int n;
        int i;
        for (i = 0; i < n; i++)
            if (seen[i] == s_gpu.clear_color) break;
        if (i == n && n < 8) {
            seen[n++] = s_gpu.clear_color;
            fprintf(stderr, "  [GPU] clear colour 0x%08X -> surface 0x%08X"
                            " (%ubpp)\n",
                    s_gpu.clear_color, s_gpu.color_offset, surface_bpp());
        }
    }

    /* Prove the pixel path end to end, independent of whether the title has
     * given us any geometry yet.
     *
     * "Nothing on screen" has three very different causes -- the surface
     * address or pitch is wrong, the rasteriser is broken, or the title's
     * vertex buffers are empty -- and they are indistinguishable from a black
     * window. RECOMP_RASTER_TEST draws one known triangle into the surface
     * just cleared, so a visible triangle rules out the first two and leaves
     * only the third. On Wreckless it is the third: attribute 0 decodes
     * correctly (float, size 2, stride 16) and the buffer it points at stays
     * zero.
     *
     * ponytail: bring-up aid, not a feature. It costs one branch per clear. */
    static int raster_test = -1;
    if (raster_test < 0)
        raster_test = getenv("RECOMP_RASTER_TEST") != NULL;
    if (raster_test) {
        static int announced;
        /* Every clear, not once: the title clears each frame and double-buffers,
         * so a triangle drawn a single time is erased before anyone sees it. */
        if (s_gpu.clip_w && s_gpu.clip_h) {
            float a[2], b[2], c[2];
            a[0] = s_gpu.clip_w * 0.5f; a[1] = s_gpu.clip_h * 0.15f;
            b[0] = s_gpu.clip_w * 0.85f; b[1] = s_gpu.clip_h * 0.85f;
            c[0] = s_gpu.clip_w * 0.15f; c[1] = s_gpu.clip_h * 0.85f;
            raster_triangle(a, b, c, 0xFFFF00FFu, NULL);  /* magenta: never a clear colour */
            if (announced++ == 0)
            fprintf(stderr, "  [GPU] raster self-test: triangle (%.0f,%.0f)"
                            " (%.0f,%.0f) (%.0f,%.0f) into 0x%08X %ubpp\n",
                    a[0], a[1], b[0], b[1], c[0], c[1],
                    s_gpu.color_offset, surface_bpp());
        }
    }

    /* Show the surface actually being drawn into. A title that double-buffers
     * renders into the back buffer, so following AvSetDisplayMode's address
     * would show the one nothing is writing. */
    /* The window has to read where the pixels actually are, which is the
     * resolved address rather than the DMA-object offset. */
    /* Only until the title flips. Following the draw surface on every scan
     * shows the buffer being written right now, half a frame at a time; past
     * the first flip the window is repointed at the finished one instead. */
    if (s_gpu.flips == 0) {
        xbox_FramebufferWindowSet(dma_resolve(s_gpu.color_offset), s_gpu.pitch);
        xbox_FramebufferWindowSetAA(s_gpu.aa_sy > 1.5f ? 2 : 1);
    }

    /* And open the window, rather than waiting for AvSetDisplayMode to do it.
     *
     * That was the only caller, so a title which draws before setting a display
     * mode -- or never sets one at all -- got no window however much it
     * rendered. The Xbox Dashboard clears a 1280x960 surface at 0x00088000 on
     * its first frame and had not called AvSetDisplayMode by then, so
     * RECOMP_FB_WINDOW=1 was set, the executor knew the address and the pitch,
     * and nothing appeared.
     *
     * Here is the better trigger anyway: this runs when a surface address is
     * known to be real, because a clear just used it. Idempotent and gated on
     * RECOMP_FB_WINDOW, so the cost is one interlocked compare per clear. */
    xbox_FramebufferWindowStart();
}


/* ── Rasteriser ──────────────────────────────────────────────────────────
 *
 * Fills triangles straight into the guest framebuffer, the same memory
 * clear_surface() writes and the framebuffer window already shows. That is the
 * whole reason it is done on the CPU rather than through D3D: nothing new has
 * to be plumbed for the result to be visible.
 *
 * ponytail: flat-shaded, no depth buffer, no texturing, no perspective
 * correction, and only batches whose attribute 0 is already in screen space.
 * A title running a vertex program hands over object-space positions that mean
 * nothing without executing the program, so those batches are counted and
 * skipped rather than drawn somewhere wrong. Upgrade path is the D3D11
 * translator in src/nv2a/nv2a_pgraph_d3d11.c once vertex programs are
 * translated; this exists to get the first geometry on screen for every title,
 * which in practice is UI, HUD and 2D overlays -- all pre-transformed.
 */

/* One texel, in the title's own format.
 *
 * The codes are the NV097 colour field, which is the Xbox D3DFMT_ enum --
 * src/d3d/d3d8_xbox.h is the table, and it is the table to check against
 * rather than recollection: 0x1E is LIN_X8R8G8B8 and not, as this first read
 * it, a byte-reversed BGRA. Getting that one wrong turned an opaque black
 * render target into a screen of pure blue, which is the kind of wrong that
 * looks like content.
 *
 * Only the linear (LIN_) formats are read. A swizzled texture stores its
 * texels in Morton order rather than in rows, so reading one as if it had a
 * pitch does not give a slightly wrong colour, it gives a different image --
 * and inventing that image is exactly what this is not for. An unsupported
 * format samples nothing and the caller keeps the vertex colour, which is
 * visibly wrong rather than quietly wrong.
 *
 * ponytail: nearest texel, no filtering, whatever SET_TEXTURE_FILTER asked
 * for. Bilinear when a title's output actually depends on it.
 */
/* Off the edge of the texture, the way the title asked for.
 *
 * Refusing to sample instead is not neutral: it hands the caller back the
 * vertex colour, so a pass whose coordinates reach the last texel by half a
 * texel gets a bright line down the edge of the screen. The dashboard's
 * resolve does exactly that -- its last column and last row, 1119 pixels of
 * white on a black frame, from a rounding step at the boundary.
 */
static uint32_t wrap_coord(uint32_t c, uint32_t size, uint32_t mode)
{
    /* Coordinates are signed: a bilinear tap one texel left of or above
     * texel 0 is -1, which must wrap to the far edge or clamp to 0 -- as an
     * unsigned value it clamped to the far edge instead. */
    int32_t sc = (int32_t)c, n = (int32_t)size;
    if (!size)
        return 0;
    if (mode == 1)                         /* wrap */
        return (uint32_t)(((sc % n) + n) % n);
    if (mode == 2) {                       /* mirror */
        int32_t m = ((sc % (2 * n)) + 2 * n) % (2 * n);
        return (uint32_t)(m < n ? m : 2 * n - 1 - m);
    }
    return sc < 0 ? 0u : (sc >= n ? size - 1 : c);   /* clamp, and the rest */
}

static uint32_t expand(uint32_t v, uint32_t bits)
{
    return d3d8_expand_channel(v, bits);
}

/* The linear format that decodes the same texels as a swizzled one.
 *
 * Swizzling changes where a texel lives, not what it says: A8R8G8B8 (0x06) and
 * LIN_A8R8G8B8 (0x12) are the same four bytes in the same order. So the whole
 * difference is the address calculation, and one of those lets every format
 * below serve both. Pairs read off the table in d3d8_xbox.h rather than
 * recalled -- the comment above this one is about getting exactly that wrong. */
static uint32_t linear_twin(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: return 0x13;                /* L8        -> LIN_L8        */
    case 0x02: return 0x10;                /* A1R5G5B5  -> LIN_A1R5G5B5  */
    case 0x03: return 0x1C;                /* X1R5G5B5  -> LIN_X1R5G5B5  */
    case 0x04: return 0x1D;                /* A4R4G4B4  -> LIN_A4R4G4B4  */
    case 0x05: return 0x11;                /* R5G6B5    -> LIN_R5G6B5    */
    case 0x06: return 0x12;                /* A8R8G8B8  -> LIN_A8R8G8B8  */
    case 0x07: return 0x1E;                /* X8R8G8B8  -> LIN_X8R8G8B8  */
    case 0x19: return 0x1F;                /* A8        -> LIN_A8        */
    default:   return fmt;                 /* already linear, or unhandled */
    }
}

static int texel_convert(const Texture *t, uint32_t fmt, const uint8_t *p,
                         uint32_t u, uint32_t *argb);

/* Sample texel (u, v) of stage texture `t`; `face` offsets a cube map. */
static int sample_tex(const Texture *t, uint32_t face_offset,
                      uint32_t u, uint32_t v, uint32_t *argb)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t fmt, base = t->offset + face_offset;

    if (!t->valid)
        return 0;
    /* BORDER (4) with FORMAT's border source set to "colour": texels outside
     * the image read SET_TEXTURE_BORDER_COLOR. Projected shadow maps rely on
     * it -- clamped instead, everything outside the projection takes the
     * edge texel and the shadow's frustum is drawn as a dark wedge.
     * (Coordinates are signed in unsigned: a negative one is >= the size.) */
    if (t->border_color
        && ((t->addr_u == 4 && u >= t->width) || (t->addr_v == 4 && v >= t->height))) {
        *argb = t->border;
        return 1;
    }
    u = wrap_coord(u, t->width,  t->addr_u);
    v = wrap_coord(v, t->height, t->addr_v);

    fmt = t->color;
    if (d3d8_format_dxt_block_bytes(fmt)) {
        /* Decoded blocks, direct-mapped by address. Every texel of a DXT
         * texture decodes its whole 4x4 block, and bilinear reads four
         * neighbours that nearly always share one -- this was a tenth of
         * the executor's time. Keyed on the block's bytes as well as its
         * address, so a texture rewritten in place (a render target reused,
         * a streamed mip) never returns stale texels.
         * ponytail: single-threaded executor, so a plain static table. */
        static NV_TLS struct { uintptr_t key; uint32_t fmt; uint64_t raw[2];
                        uint32_t px[16]; } cache[4096];
        uint32_t bb = d3d8_format_dxt_block_bytes(fmt);
        uint32_t bx = u >> 2, by = v >> 2, bw = (t->width + 3) >> 2;
        const uint8_t *blk = mem + base + ((size_t)by * bw + bx) * bb;
        uintptr_t key = (uintptr_t)blk;
        size_t slot = ((key / bb) ^ (key >> 16)) & 4095;
        uint64_t raw[2] = {0, 0};
        memcpy(raw, blk, bb);
        if (cache[slot].key != key || cache[slot].fmt != fmt
            || cache[slot].raw[0] != raw[0] || cache[slot].raw[1] != raw[1]) {
            uint32_t i;
            for (i = 0; i < 16; i++)
                d3d8_dxt_decode_texel(mem + base, fmt, bx * 4 + (i & 3),
                                      by * 4 + (i >> 2), t->width,
                                      &cache[slot].px[i]);
            cache[slot].key = key;
            cache[slot].fmt = fmt;
            cache[slot].raw[0] = raw[0];
            cache[slot].raw[1] = raw[1];
        }
        *argb = cache[slot].px[(v & 3) * 4 + (u & 3)];
        return 1;
    }
    if (d3d8_format_is_swizzled(fmt)) {
        /* Morton order: a texel's index is interleaved from x and y instead of
         * v*pitch + u, so index from the base of the image. The switch below
         * casts to each format's own width, which makes that index a texel
         * index for every one of them. */
        fmt = linear_twin(fmt);
        p = mem + base;
        u = swizzle_offset(u, v, t->width, t->height);
    } else {
        p = mem + base + (size_t)v * t->pitch;
    }
    return texel_convert(t, fmt, p, u, argb);
}

/* Texel `u` of the row at `p`, in linear format `fmt`, as 0xAARRGGBB. For a
 * swizzled image `p` is the image base and `u` the Morton index. */
static int texel_convert(const Texture *t, uint32_t fmt, const uint8_t *p,
                         uint32_t u, uint32_t *argb)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();

    switch (fmt) {

    /* 32-bit, alpha-red-green-blue in the dword. */
    case 0x12:                                      /* LIN_A8R8G8B8 */
        *argb = ((const uint32_t *)p)[u];
        return 1;
    case 0x1E:                                      /* LIN_X8R8G8B8 */
        *argb = ((const uint32_t *)p)[u] | 0xFF000000u;
        return 1;

    /* 8-bit palette index, swizzled. Burnout 3 draws its logo and frontend
     * header art this way; without a case every such quad came out as the
     * unsupported-format fill, a white box where the logo should be. */
    case 0x0B:                                      /* SZ_I8_A8R8G8B8 */
        if (!t->palette)
            return 0;
        *argb = ((const uint32_t *)(mem + t->palette))[p[u]];
        return 1;

    /* 32-bit, other channel orders. The name gives the byte order from the
     * top of the dword down, so each is a permutation of the same four. */
    case 0x3F: {                                    /* LIN_A8B8G8R8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = (t & 0xFF00FF00u) | ((t & 0xFF) << 16) | ((t >> 16) & 0xFF);
        return 1;
    }
    case 0x40: {                                    /* LIN_B8G8R8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24)                 /* A, from the bottom */
              | (((t >>  8) & 0xFFu) << 16)         /* R */
              | (((t >> 16) & 0xFFu) <<  8)         /* G */
              |  ((t >> 24) & 0xFFu);               /* B, from the top */
        return 1;
    }
    case 0x41: {                                    /* LIN_R8G8B8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24) | (t >> 8);
        return 1;
    }

    /* 16-bit. */
    case 0x10: {                                    /* LIN_A1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = ((t & 0x8000u) ? 0xFF000000u : 0u)
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1C: {                                    /* LIN_X1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x11: {                                    /* LIN_R5G6B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 11) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x3F, 6) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1D: {                                    /* LIN_A4R4G4B4 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = (expand((t >> 12) & 0x0F, 4) << 24)
              | (expand((t >>  8) & 0x0F, 4) << 16)
              | (expand((t >>  4) & 0x0F, 4) <<  8)
              |  expand( t        & 0x0F, 4);
        return 1;
    }

    /* 8-bit. */
    case 0x13: {                                    /* LIN_L8 */
        uint32_t t = p[u];
        *argb = 0xFF000000u | (t << 16) | (t << 8) | t;
        return 1;
    }
    case 0x1F:                                      /* LIN_A8 */
        *argb = ((uint32_t)p[u] << 24) | 0x00FFFFFFu;
        return 1;

    /* 4:2:2 packed YUV, two texels per four bytes.
     *
     * This is how a title hands over a decoded video frame, and without it
     * the frame falls through to `default` -- which returns 0, so the caller
     * paints the quad's vertex colour and the movie is a flat rectangle.
     *
     * The chroma pair is shared between an even texel and the one after it,
     * so the group is found by masking the bottom bit of the index. BT.601,
     * the same coefficients the D3D8 upload path converts with, so the two
     * paths agree rather than each having its own idea of the colour. */
    case 0x24:                                      /* LC_CR8YB8CB8YA8, YUY2 */
    case 0x25: {                                    /* LC_YB8CR8YA8CB8, UYVY */
        uint32_t yoff = (fmt == 0x24) ? 0u : 1u;
        const uint8_t *g = p + (size_t)(u & ~1u) * 2;
        int c  = (int)g[(u & 1u) ? 2 + yoff : yoff] - 16;
        int cu = (int)g[1 - yoff] - 128;
        int cv = (int)g[3 - yoff] - 128;
        int r = (298 * c + 409 * cv + 128) >> 8;
        int gg = (298 * c - 100 * cu - 208 * cv + 128) >> 8;
        int b = (298 * c + 516 * cu + 128) >> 8;
        if (r < 0) r = 0;
        if (r > 255) r = 255;
        if (gg < 0) gg = 0;
        if (gg > 255) gg = 255;
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        *argb = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)gg << 8)
              | (uint32_t)b;
        return 1;
    }

    default:
        return 0;
    }
}

static int sample_texture(uint32_t u, uint32_t v, uint32_t *argb)
{
    return sample_tex(&s_gpu.texs[0], 0, u, v, argb);
}

/* Write a bound texture out as a BMP, through the sampler rather than around it.
 *
 * "Which texture is this" is not answerable from an address and a format, and
 * it is the question behind most of the ones that matter -- is that a font
 * page or an icon atlas, did the swizzle decode, is the alpha inverted. Going
 * through sample_texture means the file shows exactly what the rasteriser
 * sees, so a decode bug appears here rather than only as a wrong-looking
 * triangle.
 *
 * ponytail: RGB only, alpha dropped. A glyph page is alpha and would come out
 * black, so alpha is composited onto mid-grey to stay legible; that is a
 * viewing choice, not a decode. One file per distinct texture, first use only.
 */
static void dump_texture_bmp(uint32_t seq)
{
    const char *prefix = getenv("RECOMP_TEX_DUMP");
    uint32_t w = s_gpu.texs[0].width, h = s_gpu.texs[0].height, x, y;
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    char path[512];
    FILE *f;

    if (!prefix || !w || !h || w > 4096 || h > 4096)
        return;
    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%02u_%08X_fmt%02X.bmp",
             prefix, seq, s_gpu.texs[0].offset, s_gpu.texs[0].color);
    f = fopen(path, "wb");
    if (!f)
        return;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint32_t argb = 0, a;
            uint8_t px[3];
            if (!sample_texture(x, h - 1 - y, &argb))
                argb = 0;
            a = (argb >> 24) & 0xFFu;
            /* over mid-grey, so an alpha-only page is visible either way */
            px[0] = (uint8_t)(((argb & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[1] = (uint8_t)((((argb >> 8) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[2] = (uint8_t)((((argb >> 16) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            fwrite(px, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    fprintf(stderr, "  [TEXDUMP] %s (%ux%u fmt 0x%02X)\n",
            path, w, h, s_gpu.texs[0].color);
    fflush(stderr);
}

/* The surface, resolved once per batch.
 *
 * dma_resolve consults the contiguous arena's high-water mark and
 * surface_hits_image walks the image range; both were being done per pixel
 * -- dma_resolve twice -- which cost more than the rasterisation they
 * guarded. Neither answer can change inside a batch, because the colour
 * offset arrives as a method and a method cannot arrive mid-triangle.
 *
 * This is not a micro-optimisation for its own sake: the loader's video
 * paces on frames actually presented, so the rasteriser's throughput is the
 * playback rate. */
static uint8_t *s_surface;          /* host address of surface row 0 */

/* Pixel-write stats, per thread. They used to live in s_gpu next to the clip
 * rectangle and blend state that every pixel reads, so eight raster threads
 * each bumping one shared counter per pixel kept that cache line bouncing
 * between cores -- the stats cost more than some of the shading. Each thread
 * now counts its own; the reports read the executor thread's, which leaves
 * out what the pool drew (XfCount carries that). */
static NV_TLS uint64_t s_px_count;
static NV_TLS uint32_t s_px_max;    /* brightest value any pixel write carried */

/* Element index of pixel (x, y) in the current colour surface, relative to
 * the `row` it sets: the row itself, or the surface base for a swizzled one. */
static inline size_t surface_index(int x, int y, uint8_t **row)
{
    if (s_swz_on) {
        *row = s_surface;
        return swizzle_deposit((uint32_t)x, s_swz_mx)
             | swizzle_deposit((uint32_t)y, s_swz_my);
    }
    *row = s_surface + (size_t)y * s_gpu.pitch;
    return (size_t)x;
}

static int surface_begin_batch(const uint8_t *mem)
{
    uint32_t base = dma_resolve(s_gpu.color_offset);

    surface_swizzle_update();

    if (surface_hits_image(base, (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch))
        return 0;
    s_surface = (uint8_t *)mem + base;
    return 1;
}

static uint32_t pack_color(const float c[4]);

/* One GL blend factor, per channel (r g b a). */
static void blend_factor(uint32_t f, const float s[4], const float d[4],
                         float out[4])
{
    int k;
    for (k = 0; k < 4; k++) {
        float c = (float)((s_gpu.blend_color >> (k == 3 ? 24 : 16 - 8 * k))
                          & 0xFF) / 255.0f;
        switch (f) {
        case 0x0000: out[k] = 0.0f;            break;   /* ZERO                */
        case 0x0001: out[k] = 1.0f;            break;   /* ONE                 */
        case 0x0300: out[k] = s[k];            break;   /* SRC_COLOR           */
        case 0x0301: out[k] = 1.0f - s[k];     break;
        case 0x0302: out[k] = s[3];            break;   /* SRC_ALPHA           */
        case 0x0303: out[k] = 1.0f - s[3];     break;
        case 0x0304: out[k] = d[3];            break;   /* DST_ALPHA           */
        case 0x0305: out[k] = 1.0f - d[3];     break;
        case 0x0306: out[k] = d[k];            break;   /* DST_COLOR           */
        case 0x0307: out[k] = 1.0f - d[k];     break;
        case 0x0308: out[k] = k == 3 ? 1.0f : fminf(s[3], 1.0f - d[3]); break;
        case 0x8001: out[k] = c;               break;   /* CONSTANT_COLOR      */
        case 0x8002: out[k] = 1.0f - c;        break;
        case 0x8003: out[k] = (float)(s_gpu.blend_color >> 24) / 255.0f; break;
        case 0x8004: out[k] = 1.0f - (float)(s_gpu.blend_color >> 24) / 255.0f; break;
        default:     out[k] = f ? 1.0f : 0.0f; break;
        }
    }
}

static int s_ftrace;            /* frame trace state, defined below */

static void put_pixel(uint8_t *mem, uint32_t bpp, int x, int y, uint32_t argb)
{
    uint8_t *row;
    size_t xi;
    uint32_t src_argb = argb;   /* RECOMP_RED_WATCH */

    (void)mem;
    if (x < (int)s_gpu.clip_x || x >= (int)(s_gpu.clip_x + s_gpu.clip_w))
        return;
    if (y < (int)s_gpu.clip_y || y >= (int)(s_gpu.clip_y + s_gpu.clip_h))
        return;
    /* A swizzled target is 1<<log on a side, whatever the clip says: past
     * it the swizzle index wraps onto other texels (xemu bounds it too). */
    if (s_swz_on && ((uint32_t)x >> ((s_gpu.format >> 16) & 0xF)
                     || (uint32_t)y >> ((s_gpu.format >> 24) & 0xF)))
        return;
    s_px_count++;
    if ((argb & 0x00FFFFFFu) > (s_px_max & 0x00FFFFFFu))
        s_px_max = argb;
    xi = surface_index(x, y, &row);

    /* Blending, with the GL factor set and equations the NV2A takes.
     *
     * Only SRC_ALPHA / ONE_MINUS_SRC_ALPHA used to be honoured and every other
     * pair was written opaque. Menus never noticed; a race does: Burnout 3
     * finishes its 3D frame with screen-space passes that modulate or add
     * over the scene, and written opaque they paint the whole view over. */
    if (s_gpu.blend_enable
        && !(s_gpu.blend_sfactor == 1 && s_gpu.blend_dfactor == 0)) {
        uint32_t dst = 0xFF000000u;
        float sc[4], dc[4], sf[4], df[4], out[4];
        int k;
        if (bpp == 4) {
            dst = ((const uint32_t *)row)[xi];
        } else if (bpp == 2) {
            uint32_t t = ((const uint16_t *)row)[xi];
            dst = 0xFF000000u | ((t & 0xF800u) << 8) | ((t & 0x07E0u) << 5)
                | ((t & 0x001Fu) << 3);
        }
        for (k = 0; k < 4; k++) {           /* r g b a, 0..1 */
            int sh = k == 3 ? 24 : 16 - 8 * k;
            sc[k] = (float)((argb >> sh) & 0xFF) / 255.0f;
            dc[k] = (float)((dst  >> sh) & 0xFF) / 255.0f;
        }
        blend_factor(s_gpu.blend_sfactor, sc, dc, sf);
        blend_factor(s_gpu.blend_dfactor, sc, dc, df);
        for (k = 0; k < 4; k++) {
            float a = sc[k] * sf[k], b = dc[k] * df[k];
            switch (s_gpu.blend_equation) {
            case 0x800A: out[k] = a - b; break;               /* SUBTRACT     */
            case 0x800B: out[k] = b - a; break;               /* REV_SUBTRACT */
            case 0x8007: out[k] = fminf(sc[k], dc[k]); break; /* MIN          */
            case 0x8008: out[k] = fmaxf(sc[k], dc[k]); break; /* MAX          */
            default:     out[k] = a + b; break;               /* ADD          */
            }
        }
        argb = pack_color(out);
    }

    if (s_gpu.color_mask != 0x01010101u) {
        uint32_t keep = 0, old;
        if (!(s_gpu.color_mask & 0x01000000u)) keep |= 0xFF000000u;
        if (!(s_gpu.color_mask & 0x00010000u)) keep |= 0x00FF0000u;
        if (!(s_gpu.color_mask & 0x00000100u)) keep |= 0x0000FF00u;
        if (!(s_gpu.color_mask & 0x00000001u)) keep |= 0x000000FFu;
        if (keep == 0xFFFFFFFFu)
            return;
        if (bpp == 4) {
            old = ((const uint32_t *)row)[xi];
        } else {
            uint32_t t = ((const uint16_t *)row)[xi];
            old = ((t & 0xF800u) << 8) | ((t & 0x07E0u) << 5) | ((t & 0x001Fu) << 3);
        }
        argb = (argb & ~keep) | (old & keep);
    }
    /* RECOMP_RED_WATCH during a traced frame: the first pixels that come
     * out saturated red, with what the batch sent and what was there. */
    if (s_ftrace == 2 && ((argb >> 16) & 0xFF) > 200 && ((argb >> 8) & 0xFF) < 60
        && (argb & 0xFF) < 60) {
        static int on = -1, left = 40;
        if (on < 0)
            on = getenv("RECOMP_RED_WATCH") != NULL;
        if (on && left > 0) {
            left--;
            fprintf(stderr, "[REDWATCH] %d,%d src %08X -> %08X dst-before %08X blend %u %X/%X eq %X mask %08X\n",
                    x, y, src_argb, argb, bpp == 4 ? ((const uint32_t *)row)[xi] : 0,
                    s_gpu.blend_enable, s_gpu.blend_sfactor, s_gpu.blend_dfactor,
                    s_gpu.blend_equation, s_gpu.color_mask);
        }
    }
    if (bpp == 4) {
        ((uint32_t *)row)[xi] = argb;
    } else if (bpp == 2) {
        ((uint16_t *)row)[xi] = (uint16_t)(((argb >> 8) & 0xF800)
                                        | ((argb >> 5) & 0x07E0)
                                        | ((argb >> 3) & 0x001F));
    }
}

/* Half-space fill. Barycentric edge functions rather than scanline slopes:
 * the same test decides both windings, so a title that emits clockwise
 * triangles does not silently render nothing. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[3][2])
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    float area;
    int minx, maxx, miny, maxy, x, y;
    int textured = uv && s_gpu.texs[0].valid;

    if (bpp != 4 && bpp != 2)
        return;

    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    if (area == 0.0f)
        return;                            /* degenerate */

    /* Where this batch writes. The same check the per-pixel path made, made
     * once: a surface address landing on the title's own image is no safer
     * one pixel at a time than 4.9 MB at once. */
    if (!surface_begin_batch(mem))
        return;
    texdec_invalidate_surface();

    minx = (int)floorf(fminf(a[0], fminf(b[0], c[0])));
    maxx = (int)ceilf (fmaxf(a[0], fmaxf(b[0], c[0])));
    miny = (int)floorf(fminf(a[1], fminf(b[1], c[1])));
    maxy = (int)ceilf (fmaxf(a[1], fmaxf(b[1], c[1])));

    if (minx < (int)s_gpu.clip_x) minx = (int)s_gpu.clip_x;
    if (miny < (int)s_gpu.clip_y) miny = (int)s_gpu.clip_y;
    if (maxx > (int)(s_gpu.clip_x + s_gpu.clip_w)) maxx = (int)(s_gpu.clip_x + s_gpu.clip_w);
    if (maxy > (int)(s_gpu.clip_y + s_gpu.clip_h)) maxy = (int)(s_gpu.clip_y + s_gpu.clip_h);
    if (minx >= maxx || miny >= maxy) {
        s_gpu.tris_skipped_offscreen++;
        return;
    }

    for (y = miny; y < maxy; y++) {
        for (x = minx; x < maxx; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float w0 = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
            float w1 = (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0]);
            float w2 = (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0]);
            if (!((w0 >= 0 && w1 >= 0 && w2 >= 0)
               || (w0 <= 0 && w1 <= 0 && w2 <= 0)))
                continue;
            if (textured) {
                /* Barycentric, straight from the edge functions already
                 * computed: w1 is the area opposite a, w2 opposite b, w0
                 * opposite c, and the three sum to the whole triangle.
                 *
                 * No perspective divide. These are screen-space vertices with
                 * no w to divide by -- which is exactly the case a full-screen
                 * pass is, and the only case that reaches here. */
                uint32_t texel;
                float su = (w1 * uv[0][0] + w2 * uv[1][0] + w0 * uv[2][0]) / area;
                float sv = (w1 * uv[0][1] + w2 * uv[1][1] + w0 * uv[2][1]) / area;
                if (su < 0.0f) su = 0.0f;
                if (sv < 0.0f) sv = 0.0f;
                if (sample_texture((uint32_t)su, (uint32_t)sv, &texel)) {
                    put_pixel(mem, bpp, x, y, texel);
                    continue;
                }
            }
            put_pixel(mem, bpp, x, y, argb);
        }
    }
    s_gpu.tris_drawn++;
    note_drawn();
}

/* Attribute 3 is diffuse colour in every NV2A layout that sets one. Absent it,
 * white -- a visible wrong colour beats an invisible correct one during
 * bring-up. */
/* Which attribute carries the colour.
 *
 * Slot 3 is diffuse by convention and titles that follow it are read straight
 * from there. Half-Life 2 does not: its vertex is position, colour, texcoord
 * at stride 24, and the colour arrives in slot 5. So fall back to the format
 * rather than the slot number -- D3DCOLOR is the one attribute type that is
 * only ever a colour, which makes it a stronger signal than the convention. */
static const VertexAttr *color_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[3].offset && s_gpu.attr[3].stride)
        return &s_gpu.attr[3];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 0 && s_gpu.attr[a].size == 4
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[3];
}

/* Attribute 9 is texture coordinate 0 in the NV2A vertex layout, the same way
 * 0 is position and 3 is diffuse -- for a title that follows the convention.
 *
 * Half-Life 2 does not, in either place. Its menu and HUD vertex is position,
 * colour, texcoord at stride 24, with the colour in slot 5 and the texcoords
 * in slot 7, so reading slot 9 found nothing and every batch drew untextured.
 * That is invisible rather than wrong-looking: the menu paints a full-screen
 * quad and then draws its text over it, and with no sampling both come out
 * white, so the screen is blank white and nothing suggests the text was ever
 * drawn.
 *
 * Falling back to the format works because the three attributes of such a
 * vertex are distinguishable: position is float3, colour is D3DCOLOR, and a
 * float2 is a texture coordinate and nothing else.
 *
 * ponytail: takes the first float2 it finds, so a title with two texcoord sets
 * gets stage 0's -- which is what this single-texture rasteriser samples
 * anyway. Multi-texture wants the D3D11 translator, not another heuristic. */
static const VertexAttr *texcoord_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[9].offset && s_gpu.attr[9].stride)
        return &s_gpu.attr[9];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 2 && s_gpu.attr[a].size == 2
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[9];
}

/* Texel coordinates, whichever convention the title used.
 *
 * The two are not interchangeable and the format decides which is in force: a
 * swizzled texture is addressed in [0,1], a linear one in texels. Both are
 * scaled to texels here so that everything downstream -- the barycentric
 * interpolation and the sampler -- works in one unit.
 *
 * This mattered the moment swizzled formats became samplable. Normalised
 * coordinates truncated to a texel index land on texel 0 for any coordinate
 * below 1.0, so a whole quad sampled a single texel and came out flat: the
 * background painted one near-black colour, which looks like a texture that
 * decoded wrong rather than one that was never indexed. */
static int fetch_texcoord(uint32_t index, float out[2])
{
    float t[4];

    if (!fetch_attr(texcoord_attr(), index, t))
        return 0;
    out[0] = t[0];
    out[1] = t[1];
    if (tex_size_from_format(s_gpu.texs[0].color)) {
        out[0] *= (float)s_gpu.texs[0].width;
        out[1] *= (float)s_gpu.texs[0].height;
    }
    return 1;
}

static uint32_t vertex_color(uint32_t index)
{
    float c[4];

    if (!fetch_attr(color_attr(), index, c))
        return 0xFFFFFFFFu;
    return ((uint32_t)(c[3] * 255.0f) << 24)
         | ((uint32_t)(c[0] * 255.0f) << 16)
         | ((uint32_t)(c[1] * 255.0f) <<  8)
         |  (uint32_t)(c[2] * 255.0f);
}

/* ---- Fixed-function transform and lighting --------------------------------
 *
 * With TRANSFORM_EXECUTION_MODE on "fixed" (not "program") and a composite
 * matrix uploaded, attribute 0 is an object-space position and the hardware
 * computes
 *     clip[i] = sum_j M[4i+j] * pos[j]
 * with the 16 floats in the order the methods deliver them (translation in
 * M[3], M[7], M[11]; X-Men Legends' menu matrix ends in the row 0 0 0 1), then
 *     screen = clip.xyz / clip.w + viewport offset (c[59]).
 * The composite matrix carries the viewport scale for the *logical* surface;
 * with anti-aliasing the result is scaled up to the real surface.
 *
 * The result is handed on in the same shape a vertex program produces
 * (Nv2aVshOutput, position already in screen space, w the clip w), so a
 * fixed-function batch shares the program path's near-plane clipping,
 * texturing, combiners and depth buffer.
 *
 * ponytail: no texture-coordinate generation or texture matrices (texture
 * coordinates are taken from the attribute streams as they are), no fog
 * coordinate, no specular, no point sprites. */

/* Is this batch transformed by the fixed-function unit? Inline-array batches
 * are left to the screen-space path, as they were before. */
static int batch_is_ffp(void)
{
    return s_gpu.composite_set && (s_gpu.xf_mode & 3) != 2
        && !s_gpu.inline_active;
}

/* Fixed-function vertex lighting (SET_LIGHTING_ENABLE).
 *
 * With lighting on, the diffuse colour the combiners see is computed per
 * vertex from the normal and up to eight lights; the vertex's own colour
 * stream is ignored unless SET_COLOR_MATERIAL routes it in. Using the colour
 * stream anyway is what drew every lit mesh -- characters, streets -- black.
 *
 * XDK D3D pre-multiplies material into the light colours and folds
 * emission + material ambient * global ambient into SCENE_AMBIENT_COLOR, so
 * the hardware sum is simply
 *   colour = scene_ambient + sum_i atten_i * (ambient_i + diffuse_i * max(0, N.L_i))
 * with alpha from SET_MATERIAL_ALPHA. Everything is in eye space.
 *
 * ponytail: normals go through the model-view matrix itself rather than the
 * inverse transpose (exact for rotations and uniform scale), no specular, no
 * spot cones, no back-face colours, no skinning. Add them when a mesh looks
 * wrong rather than dark. */
#define NV_LIGHTS 8

/* RECOMP_FFP_FLIP_NORMALS: a compatibility option, off by default. See
 * lit_color(). */
static int ffp_flip_normals(void)
{
    static int on = -1;

    if (on < 0)
        on = getenv("RECOMP_FFP_FLIP_NORMALS") != NULL;
    return on;
}

static int lit_color(uint32_t index, float out[4])
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    float pos[4], nrm[4], vc[4], e[3], n[3], len;
    uint32_t mask = s_reg[0x03BC / 4], colmat = s_reg[0x0298 / 4];
    int i, have_vc;

    if (!s_reg[0x0314 / 4] || !s_gpu.attr[2].size)
        return 0;
    if (!fetch_attr(&s_gpu.attr[0], index, pos)
     || !fetch_attr(&s_gpu.attr[2], index, nrm))
        return 0;
    have_vc = fetch_attr(color_attr(), index, vc);

    for (i = 0; i < 3; i++) {
        e[i] = mv[4 * i] * pos[0] + mv[4 * i + 1] * pos[1]
             + mv[4 * i + 2] * pos[2] + mv[4 * i + 3];
        n[i] = mv[4 * i] * nrm[0] + mv[4 * i + 1] * nrm[1]
             + mv[4 * i + 2] * nrm[2];
    }
    len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len > 1e-8f) { n[0] /= len; n[1] /= len; n[2] /= len; }
    /* Optional (RECOMP_FFP_FLIP_NORMALS): light the side the viewer sees.
     * Some meshes carry normals that face away from the camera (X-Men
     * Legends' streets and sidewalks: authentic file data, drawn with culling
     * off), and lighting them as stored leaves only the light's ambient term
     * -- black ground. Flipping a normal that points away from the eye is
     * two-sided lighting with the back material equal to the front one.
     * This is NOT hardware behaviour: it applies even when the title left
     * two-sided lighting off (NV097_SET_TWO_SIDE_LIGHT_EN, method 0x17C4,
     * which X-Men Legends writes as 0), and how the hardware makes such a mesh
     * look right is not established. So it is a compatibility option a game
     * project turns on for meshes it has seen need it, and off otherwise, so
     * it cannot change how any other title is lit.
     * ponytail: per vertex, not per face; exact for flat ground, a vertex on
     * a silhouette may pick the other side. */
    if (ffp_flip_normals() && n[0] * e[0] + n[1] * e[1] + n[2] * e[2] > 0.0f) {
        n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
    }

    out[0] = reg_f(0x0A10); out[1] = reg_f(0x0A14); out[2] = reg_f(0x0A18);
    for (i = 0; i < NV_LIGHTS; i++) {
        uint32_t kind = (mask >> (2 * i)) & 3, b = 0x1000 + (uint32_t)i * 0x80;
        float l[3], att = 1.0f, ndl, amb[3], dif[3];
        int k;

        if (!kind)
            continue;
        if (kind == 1) {                                    /* infinite */
            l[0] = reg_f(b + 0x34); l[1] = reg_f(b + 0x38); l[2] = reg_f(b + 0x3C);
        } else {                                            /* local / spot */
            float d;
            l[0] = reg_f(b + 0x5C) - e[0];
            l[1] = reg_f(b + 0x60) - e[1];
            l[2] = reg_f(b + 0x64) - e[2];
            d = sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
            if (d > reg_f(b + 0x24) && reg_f(b + 0x24) > 0.0f)
                continue;                                   /* out of range */
            if (d > 1e-8f) { l[0] /= d; l[1] /= d; l[2] /= d; }
            att = reg_f(b + 0x68) + reg_f(b + 0x6C) * d + reg_f(b + 0x70) * d * d;
            att = att > 1e-8f ? 1.0f / att : 1.0f;
        }
        ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
        if (ndl < 0.0f) ndl = 0.0f;
        for (k = 0; k < 3; k++) {
            amb[k] = reg_f(b + 0x00 + 4 * k);
            dif[k] = reg_f(b + 0x0C + 4 * k);
            /* COLOR_MATERIAL: 1 in the ambient (bits 2-3) or diffuse (bits
             * 4-5) field takes that material colour from the vertex. */
            if (have_vc && ((colmat >> 2) & 3) == 1) amb[k] *= vc[k];
            if (have_vc && ((colmat >> 4) & 3) == 1) dif[k] *= vc[k];
            out[k] += att * (amb[k] + dif[k] * ndl);
        }
    }
    out[3] = (have_vc && ((colmat >> 4) & 3) == 1) ? vc[3] : reg_f(0x03B4);
    for (i = 0; i < 4; i++)
        out[i] = out[i] < 0.0f ? 0.0f : out[i] > 1.0f ? 1.0f : out[i];
    return 1;
}

/* One fixed-function vertex, in the shape a vertex program produces. */
static int ffp_vertex(uint32_t index, Nv2aVshOutput *out)
{
    const float *m = s_gpu.composite, *off = nv2a_vsh_constant(59);
    float in[4], clip[4], c[4], w;
    uint32_t st;
    int i;

    if (!fetch_attr(&s_gpu.attr[0], index, in))
        return 0;
    for (i = 0; i < 4; i++)
        clip[i] = m[4 * i] * in[0] + m[4 * i + 1] * in[1]
                + m[4 * i + 2] * in[2] + m[4 * i + 3] * in[3];
    /* A vertex behind the camera (w < 0) is kept: the clipper cuts it at the
     * near plane, and rejecting it dropped every batch that reached behind
     * the eye -- X-Men Legends' street and sidewalk meshes, which extend past
     * a top-down camera. Only w = 0 has no image. */
    w = clip[3];
    if (fabsf(w) <= 1e-6f)
        return 0;

    memset(out, 0, sizeof *out);
    out->pos[0] = (clip[0] / w + off[0]) * s_gpu.aa_sx;
    out->pos[1] = (clip[1] / w + off[1]) * s_gpu.aa_sy;
    out->pos[2] = clip[2] / w + off[2];
    out->pos[3] = w;

    if (!lit_color(index, c) && !fetch_attr(color_attr(), index, c))
        c[0] = c[1] = c[2] = c[3] = 1.0f;
    for (i = 0; i < 4; i++)
        out->d0[i] = c[i] < 0.0f ? 0.0f : c[i] > 1.0f ? 1.0f : c[i];

    fetch_attr(texcoord_attr(), index, out->tex[0]);
    for (st = 1; st < 4; st++)
        fetch_attr(&s_gpu.attr[9 + st], index, out->tex[st]);
    return 1;
}

/* An untransformed batch drawn as if it were screen space smears a few pixels
 * into the corner, so the batch has to be classified before it is rasterised.
 *
 * This used to demand that every vertex land inside the surface, which is a
 * different question and the wrong one: geometry that extends past the
 * viewport is ordinary, and clipping it is raster_triangle's job (it clamps
 * its span to the clip rect). The dashboard is exactly the case that exposed
 * it -- a full-screen pass drawn as one oversized triangle, vertices at
 * (-0.5,-0.5), (2*w,-0.5), (-0.5,2*h), all correct and all rejected.
 *
 * What actually separates the two is scale. Object-space positions are model
 * units, a handful either side of the origin; screen-space ones are measured
 * in pixels of a surface hundreds of pixels wide. So: the batch has to be able
 * to touch the surface at all, and it has to be bigger than object space.
 *
 * ponytail: a genuinely tiny screen-space sprite reads as object space and is
 * skipped. It is counted as skipped rather than silently dropped, and the
 * unambiguous answer needs the vertex-program state, which is not tracked yet.
 */
#define OBJECT_SPACE_SPAN 8.0f

/* The surface's anti-aliasing scale, never below 1, for positions that arrive
 * in logical pixels (pre-transformed vertices) and must land in real ones. */
static float aa_scale_x(void) { return s_gpu.aa_sx > 1.0f ? s_gpu.aa_sx : 1.0f; }
static float aa_scale_y(void) { return s_gpu.aa_sy > 1.0f ? s_gpu.aa_sy : 1.0f; }

static int batch_is_screen_space(void)
{
    float p[4], lo_x, hi_x, lo_y, hi_y;
    uint32_t i;

    if (!s_gpu.clip_w || !s_gpu.clip_h || !s_gpu.idx_count)
        return 0;
    if (!fetch_attr(&s_gpu.attr[0], s_gpu.idx[0], p))
        return 0;
    lo_x = hi_x = p[0];
    lo_y = hi_y = p[1];
    for (i = 1; i < s_gpu.idx_count; i++) {
        if (!fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], p))
            return 0;
        if (p[0] < lo_x) lo_x = p[0];
        if (p[0] > hi_x) hi_x = p[0];
        if (p[1] < lo_y) lo_y = p[1];
        if (p[1] > hi_y) hi_y = p[1];
    }

    /* Entirely off the surface: nothing to draw under either reading. The
     * positions are in logical pixels and the clip rect is in real ones. */
    if (hi_x * aa_scale_x() < (float)s_gpu.clip_x
     || lo_x * aa_scale_x() > (float)(s_gpu.clip_x + s_gpu.clip_w)
     || hi_y * aa_scale_y() < (float)s_gpu.clip_y
     || lo_y * aa_scale_y() > (float)(s_gpu.clip_y + s_gpu.clip_h))
        return 0;

    /* Small enough to be model units rather than pixels. */
    if (hi_x - lo_x < OBJECT_SPACE_SPAN && hi_y - lo_y < OBJECT_SPACE_SPAN)
        return 0;

    return 1;
}

/* NV097 primitive types.
 *
 * These are the operand of SET_BEGIN_END, where 0 is END and the list starts
 * at 1. They were each one too low, so every title's geometry was decomposed
 * as the primitive below the one it asked for -- a strip as a fan, a fan as
 * quads, and TRIANGLES, the one case whose vertex count must be a multiple
 * of three, as a strip.
 *
 * The vertex order says which numbering is right without taking a table on
 * trust: a strip arrives in Z order and a fan in cyclic order, and they only
 * line up with the primitive under this one. */
#define NV_PRIM_POINTS         1
#define NV_PRIM_LINES          2
#define NV_PRIM_LINE_LOOP      3
#define NV_PRIM_LINE_STRIP     4
#define NV_PRIM_TRIANGLES      5
#define NV_PRIM_TRIANGLE_STRIP 6
#define NV_PRIM_TRIANGLE_FAN   7
#define NV_PRIM_QUADS          8
#define NV_PRIM_QUAD_STRIP     9
#define NV_PRIM_POLYGON        10

/* How many post-draw captures to keep: enough to see whether the geometry
 * is stable from frame to frame, few enough not to fill a directory. */
#define FB_DUMP_AFTER_DRAW 8
static int s_drawn_dumps;

static void dump_surface_bmp(void);

/* A fixed-function batch without texture coordinates is drawn untextured, as
 * the screen-space path does, whatever stale texture the stage still holds. */
static int s_xf_no_tex;

/* Triangles bound for a back end: collected for the whole batch, handed over
 * in one draw() call by backend_flush(). Whatever feeds them -- the program
 * and fixed-function paths here, or the screen-space path below -- the back
 * end only ever sees surface pixels. Past the cap the rest of the batch is
 * dropped. */
#define NV_BACKEND_MAX_VERTS (NV_MAX_INDICES * 3)
static Nv2aVertex *s_bverts;     /* about 5.5 MB: allocated by the first vertex */
static uint32_t   s_bcount;

static Nv2aVertex *backend_slot(void)
{
    if (!s_bverts
        && !(s_bverts = (Nv2aVertex *)calloc(NV_BACKEND_MAX_VERTS, sizeof *s_bverts)))
        return NULL;
    if (s_bcount + 3 > NV_BACKEND_MAX_VERTS)
        return NULL;
    return &s_bverts[s_bcount];
}

static void backend_from_xf(const Nv2aVshOutput *v, Nv2aVertex *o)
{
    float su = 1.0f, sv = 1.0f;

    if (tex_size_from_format(s_gpu.texs[0].color)) {
        su = (float)s_gpu.texs[0].width;
        sv = (float)s_gpu.texs[0].height;
    }
    o->x = v->pos[0];
    o->y = v->pos[1];
    o->z = v->pos[2];
    o->rhw = 1.0f / v->pos[3];
    o->diffuse = pack_color(v->d0);
    o->u = v->tex[0][0] * su;
    o->v = v->tex[0][1] * sv;
}

/* `textured`: the batch carried texture coordinates, so the bound texture is
 * part of it. */
static void backend_flush(int textured)
{
    Nv2aSurface surf;
    Nv2aRenderState rs;
    Nv2aTexture tex;
    Nv2aBatch batch;

    if (!s_bcount)
        return;
    current_surface(&surf);
    current_render_state(&rs);
    batch.vertices = s_bverts;
    batch.count = s_bcount;
    batch.texture = NULL;
    batch.state = &rs;
    if (textured && s_gpu.texs[0].valid) {
        tex.offset = s_gpu.texs[0].offset;
        tex.width  = s_gpu.texs[0].width;
        tex.height = s_gpu.texs[0].height;
        tex.pitch  = s_gpu.texs[0].pitch;
        tex.color  = s_gpu.texs[0].color;
        tex.addr_u = s_gpu.texs[0].addr_u;
        tex.addr_v = s_gpu.texs[0].addr_v;
        tex.levels = s_gpu.texs[0].pitch ? 1 : s_gpu.texs[0].levels;
        tex.filter = s_gpu.texs[0].filter;
        batch.texture = &tex;
    }
    s_backend->draw(&surf, &batch);
    s_gpu.tris_drawn += s_bcount / 3;
    s_bcount = 0;
    note_drawn();
}

/* One triangle by vertex index: gather position and, if the batch has one,
 * texture coordinate 0. A vertex whose position cannot be read is not drawn;
 * a batch whose texcoords cannot be read is drawn untextured rather than not
 * at all, so a missing coordinate stream costs the colour and not the shape.
 */
static void raster_indexed(uint32_t i0, uint32_t i1, uint32_t i2, uint32_t argb)
{
    float p[3][4], uv[3][2];
    int textured, j;

    if (!fetch_attr(&s_gpu.attr[0], i0, p[0])
     || !fetch_attr(&s_gpu.attr[0], i1, p[1])
     || !fetch_attr(&s_gpu.attr[0], i2, p[2]))
        return;
    for (j = 0; j < 3; j++) {                        /* logical -> real pixels */
        p[j][0] *= aa_scale_x();
        p[j][1] *= aa_scale_y();
    }

    textured = fetch_texcoord(i0, uv[0])
            && fetch_texcoord(i1, uv[1])
            && fetch_texcoord(i2, uv[2]);

    if (backend_draws()) {                 /* a back end rasterises */
        Nv2aVertex *o = backend_slot();
        const uint32_t ix[3] = { i0, i1, i2 };
        int k;

        if (!o)
            return;
        for (k = 0; k < 3; k++) {
            o[k].x = p[k][0];
            o[k].y = p[k][1];
            o[k].z = p[k][2];
            o[k].rhw = p[k][3];
            o[k].diffuse = vertex_color(ix[k]);
            o[k].u = textured ? uv[k][0] : 0.0f;
            o[k].v = textured ? uv[k][1] : 0.0f;
        }
        s_bcount += 3;
        return;
    }
    raster_triangle(p[0], p[1], p[2], argb,
                    textured ? (const float (*)[2])uv : NULL);
}

/* ---- 3D: vertex programs and depth -------------------------------------
 *
 * A batch drawn while TRANSFORM_EXECUTION_MODE says "program" carries
 * model-space positions. Each vertex is run through the title's own vertex
 * program (nv2a_vsh_interp.c), whose oPos output on Xbox D3D is already
 * screen space -- the runtime appends the viewport transform and the divide
 * by w -- with the clip-space w left in oPos.w. So the rasteriser gets pixel
 * coordinates and a depth, and w for perspective-correct texturing.
 *
 * ponytail: no clipping. A triangle with any vertex behind the eye (w <= 0)
 * is dropped rather than clipped, which loses the slivers that cross the near
 * plane; road right under the camera is where that shows. Clip in
 * homogeneous space if it matters. */

/* Depth buffers, host-side, one per zeta surface the title uses. The real one
 * lives in guest memory in a tiled format nothing here decodes, and nothing
 * the title does reads it back, so a float buffer per zeta offset is enough. */
#define NV_ZBUF_W 1280   /* 640x480 at 2x2 anti-aliasing */
#define NV_ZBUF_H 1024
static struct { uint32_t offset; float *z; } s_zbufs[4];
static int s_ftrace;            /* frame trace: 0 idle, 2 tracing, 3 done */
static int s_pixwatch_x = -1, s_pixwatch_y = -1;   /* RECOMP_PIXEL_WATCH */
static int s_zbuf_next;

static float zclear_value(void)
{
    /* Zeta format in SURFACE_FORMAT bits 4-7: 1 is Z16, 2 is Z24S8. */
    uint32_t zf = (s_gpu.format >> 4) & 0xF;
    return zf == 1 ? (float)(s_gpu.zstencil_clear & 0xFFFF)
                   : (float)(s_gpu.zstencil_clear >> 8);
}

static float *zbuf_current(int create)
{
    int i;
    size_t k;

    for (i = 0; i < 4; i++)
        if (s_zbufs[i].z && s_zbufs[i].offset == s_gpu.zeta_offset)
            return s_zbufs[i].z;
    if (!create)
        return NULL;
    i = s_zbuf_next++ & 3;
    if (!s_zbufs[i].z)
        s_zbufs[i].z = (float *)malloc(sizeof(float) * NV_ZBUF_W * NV_ZBUF_H);
    if (!s_zbufs[i].z)
        return NULL;
    s_zbufs[i].offset = s_gpu.zeta_offset;
    for (k = 0; k < (size_t)NV_ZBUF_W * NV_ZBUF_H; k++)
        s_zbufs[i].z[k] = 3.4e38f;
    return s_zbufs[i].z;
}

static void zbuf_clear(void)
{
    float *z = zbuf_current(1), v = zclear_value();
    size_t k;
    if (z)
        for (k = 0; k < (size_t)NV_ZBUF_W * NV_ZBUF_H; k++)
            z[k] = v;
}

static int depth_pass(float z, float stored)
{
    switch (s_gpu.depth_func) {                   /* GL enums, as the NV2A */
    case 0x200: return 0;
    case 0x201: return z <  stored;
    case 0x202: return z == stored;
    case 0x203: return z <= stored;
    case 0x204: return z >  stored;
    case 0x205: return z != stored;
    case 0x206: return z >= stored;
    default:    return 1;
    }
}

static uint32_t pack_color(const float c[4])
{
    int i;
    uint32_t b[4];
    for (i = 0; i < 4; i++) {
        float f = c[i] < 0.0f ? 0.0f : (c[i] > 1.0f ? 1.0f : c[i]);
        b[i] = (uint32_t)(f * 255.0f + 0.5f);
    }
    return (b[3] << 24) | (b[0] << 16) | (b[1] << 8) | b[2];
}

static uint32_t modulate(uint32_t t, const float c[4])
{
    float f[4];
    f[0] = (float)((t >> 16) & 0xFF) / 255.0f * c[0];
    f[1] = (float)((t >> 8) & 0xFF) / 255.0f * c[1];
    f[2] = (float)(t & 0xFF) / 255.0f * c[2];
    f[3] = (float)(t >> 24) / 255.0f * c[3];
    return pack_color(f);
}

/* Bytes one texel of a (non-DXT) format takes, for cube-face strides. */
static uint32_t tex_texel_bytes(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: case 0x01: case 0x0B: case 0x13: case 0x19: case 0x1F:
        return 1;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x10: case 0x11:
    case 0x1C: case 0x1D:
        return 2;
    default:
        return 4;
    }
}

/* Bytes between cube faces: one face with all its mip levels, rounded up to
 * the NV2A's 128-byte face alignment (xemu texture.c). */
static uint32_t tex_face_stride(const Texture *t)
{
    uint32_t w = t->width, h = t->height, lv, total = 0;
    uint32_t block = d3d8_format_dxt_block_bytes(t->color);
    uint32_t levels = t->levels ? t->levels : 1;

    if (!tex_size_from_format(t->color))
        return (t->pitch * t->height + 127u) & ~127u;
    for (lv = 0; lv < levels; lv++) {
        uint32_t lw = (w >> lv) ? (w >> lv) : 1, lh = (h >> lv) ? (h >> lv) : 1;
        total += block ? ((lw + 3) / 4) * ((lh + 3) / 4) * block
                       : lw * lh * tex_texel_bytes(t->color);
    }
    return (total + 127u) & ~127u;
}

/* Decoded textures, level 0 as plain 0xAARRGGBB rows.
 *
 * Every texel read used to go through sample_tex: wrap, then a DXT block
 * lookup that copies and compares the block's bytes, or a Morton index and a
 * palette load -- four times per pixel and stage with bilinear filtering. A
 * level's textures are a few dozen small DXT and palette images sampled
 * millions of times a frame, so each is decoded once per frame instead and
 * the pixel loop indexes the result.
 *
 * Staleness: an entry is trusted for the rest of the frame it was checked
 * in, and dropped outright when the GPU writes memory it was decoded from (a
 * render target reused as a texture) -- every draw and clear reports its
 * surface to texdec_invalidate_range. In a later frame it is re-checked
 * against a hash of its source bytes, which costs a read of the texture
 * rather than a decode of it. A title rewriting a texture with the CPU
 * mid-frame sees the new texels from the next frame on.
 * Linear formats are not cached: they are already one load per texel, and
 * they are what render targets are made of.
 * The table is only touched on the executor thread (texdec_prepare runs
 * before the pool is woken); workers read s_texdec[] and nothing else. */
/* 256 slots thrashed in busy scenes (MoH level 3: ~300 decodes and GPU texture
 * re-creations per frame, the executor 8x slower); the GPU side keeps one
 * texture per slot (GPU_TEX_SLOTS in nv2a_gpu.c), which must stay >= this. */
#define TEXDEC_SLOTS 1024
#define TEXDEC_MAX_TEXELS (1024u * 1024u)
#define TEXDEC_MAX_LEVELS 12
typedef struct {
    uint32_t offset, color, width, height, palette;
    uint32_t lo, hi;              /* guest bytes it was decoded from */
    uint32_t gen;                 /* s_texdec_gen when last checked, 0 = empty */
    uint64_t hash;                /* of the source bytes (texdec_hash) */
    uint32_t used;                /* last s_texdec_tick it was looked up */
    uint32_t cap;                 /* texels allocated */
    uint32_t version;             /* s_texdec_serial at its decode */
    uint32_t texmod;              /* s_texmod_ep at its decode: a change of the replaced textures decodes it again */
    uint32_t *argb;               /* every level, level 0 first */
    uint32_t nlv;                 /* levels decoded */
    uint32_t lv_off[TEXDEC_MAX_LEVELS], lv_w[TEXDEC_MAX_LEVELS],
             lv_h[TEXDEC_MAX_LEVELS];
    int      icon;                /* a button icon of the game: console control + 1 (icon_swap.c) */
    uint32_t icon_state;          /* the icon_swap_serial its pixels were drawn for */
    uint32_t *icon_orig;          /* the game's own pixels, every level */
    int      icon_hires;          /* laid out at the sharp size, drawn by icon_swap_fill_hires, no icon_orig */
    int      tm_pending;          /* the game's pixels for now: its replacement picture is still being loaded */
    uint64_t phash;               /* palettized textures only: hash of the decoded level 0 (texdec_pixel_hash), else 0 */
    uint64_t tm_key;              /* the hash its replacement picture is filed under (hash or phash) */
} TexDec;
static TexDec s_texdec_tab[TEXDEC_SLOTS];
/* Where a texture was last found: slot + 1 by a hash of what identifies it.
 * A hint only -- the slot is compared in full -- so a stale one costs the
 * scan of the table it saves (each lookup scanned all 256 entries, a cache
 * line apiece, for every texture of every batch). */
#define TEXDEC_HINTS 1024
static uint16_t s_texdec_hint[TEXDEC_HINTS];
static uint32_t s_texdec_gen = 1, s_texdec_tick, s_texdec_serial;
static volatile uint32_t s_texmod_on = 2, s_texmod_ep = 1;   /* on: 2 = not read yet; ep: bumped by every change */

int texdec_texmod_get(void)
{
    if (s_texmod_on == 2) {
        const char *e = getenv("RECOMP_TEXMOD");
        s_texmod_on = !(e && e[0] == '0');
    }
    return (int)s_texmod_on;
}

void texdec_texmod_set(int on)
{
    s_texmod_on = on ? 1u : 0u;
    s_texmod_ep++;
    if (++s_texdec_gen == 0)
        s_texdec_gen = 1;
}

/* Blood stains (blood_stain.c) set this to the guest address of the pixels of the decal texture they rewrite: a decode of
 * that texture logs what the GPU really sees (levels, palette address, alpha per level). */
volatile uint32_t g_stain_tex_pix;
volatile uint32_t g_stain_tex_pal;     /* the palette address the GPU used for it (0 = not decoded yet) */
/* The hi-res picture (blood_stain.c): every mip level back to back (level 0 = w x h, halved down to 1x1, at most 12
 * levels), `total` texels. The buffer is never changed once published (a new colour = a new buffer). */
volatile const uint32_t *volatile g_stain_atlas;
volatile uint32_t g_stain_atlas_w, g_stain_atlas_h, g_stain_atlas_total;

/* For the report: decodes, the texels they wrote, and hash re-checks. */
static uint64_t s_texdec_decodes, s_texdec_texels, s_texdec_rechecks;
static uint64_t s_texdec_changed, s_texdec_invals;
/* Per stage, for the batch being drawn: the decoded texture or NULL. */
static const TexDec *s_texdec[4];

static int texdec_cacheable(const Texture *t)
{
    uint32_t fmt = t->color;
    if (!t->valid || t->cube || !t->width || !t->height
        || (uint64_t)t->width * t->height > TEXDEC_MAX_TEXELS)
        return 0;
    if (d3d8_format_dxt_block_bytes(fmt))
        return 1;
    if (fmt == 0x0B)                               /* SZ_I8_A8R8G8B8 */
        return t->palette != 0;
    /* Linear images too when the GPU draws: it needs every texture as an
     * image, and render targets sampled as textures are kept current by
     * the read-back in texdec_lookup. */
    if (!tex_size_from_format(fmt) && s_gpu_on > 0 && t->pitch) {
        switch (fmt) {
        case 0x10: case 0x11: case 0x12: case 0x13: case 0x1C: case 0x1D:
        case 0x1E: case 0x1F: case 0x24: case 0x25: case 0x3F: case 0x40:
        case 0x41:
            return 1;
        default:
            return 0;
        }
    }
    return d3d8_format_is_swizzled(fmt) && linear_twin(fmt) != fmt;
}

/* The guest range of every valid slot, packed apart from the (~150 byte)
 * entries: this runs after every draw, and walking the entries themselves
 * touched a cache line each, 1024 of them, per draw. An empty slot holds
 * lo > hi, which no range overlaps. s_texdec_epoch counts slots becoming
 * valid: the same range with no new slot since needs no second walk. */
static uint32_t s_texdec_rng[TEXDEC_SLOTS][2];
static uint32_t s_texdec_epoch = 1;

static void texdec_invalidate_range(uint32_t base, uint32_t bytes)
{
    static uint32_t last_lo, last_hi, last_epoch;
    uint32_t lo = base & 0x0FFFFFFFu, hi = lo + bytes, i;
    if (!bytes)
        return;
    if (lo == last_lo && hi == last_hi && s_texdec_epoch == last_epoch)
        return;
    for (i = 0; i < TEXDEC_SLOTS; i++) {
        if (s_texdec_rng[i][0] < hi && lo < s_texdec_rng[i][1]) {
            TexDec *e = &s_texdec_tab[i];
            if (e->gen) {
                e->gen = 0;
                s_texdec_invals++;
            }
            s_texdec_rng[i][0] = 1;
            s_texdec_rng[i][1] = 0;
        }
    }
    last_lo = lo;
    last_hi = hi;
    last_epoch = s_texdec_epoch;
}

/* The colour surface's guest bytes, for invalidation. */
static void texdec_invalidate_surface(void)
{
    uint32_t rows = s_gpu.clip_y + s_gpu.clip_h, bytes = s_gpu.pitch * rows;
    if (s_swz_on) {
        uint32_t lw = (s_gpu.format >> 16) & 0xF, lh = (s_gpu.format >> 24) & 0xF;
        uint32_t sz = (1u << lw) * (1u << lh) * surface_bpp();
        if (sz > bytes)
            bytes = sz;
    }
    if (s_gpu.color_offset)
        texdec_invalidate_range(dma_resolve(s_gpu.color_offset), bytes);
}

/* Mip levels a texture stores: FORMAT's count, but never past 1x1. */
static uint32_t texdec_levels(const Texture *t)
{
    if (!tex_size_from_format(t->color))
        return 1;                         /* a linear image has one level */
    uint32_t n = t->levels ? t->levels : 1, m = 1, w = t->width, h = t->height;
    while ((w > 1 || h > 1) && m < TEXDEC_MAX_LEVELS) {
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
        m++;
    }
    return n < m ? n : m;
}

/* Bytes of one level, as the NV2A lays them out back to back. */
static uint32_t texdec_level_bytes(const Texture *t, uint32_t lw, uint32_t lh)
{
    uint32_t block = d3d8_format_dxt_block_bytes(t->color);
    if (block)
        return ((lw + 3) / 4) * ((lh + 3) / 4) * block;
    if (!tex_size_from_format(t->color))
        return t->pitch * lh;
    return lw * lh * tex_texel_bytes(t->color);
}

/* Every level's bytes (the palette's are hashed separately). */
static uint32_t texdec_bytes(const Texture *t)
{
    uint32_t lv, n = texdec_levels(t), total = 0, w = t->width, h = t->height;
    for (lv = 0; lv < n; lv++) {
        total += texdec_level_bytes(t, w, h);
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    return total;
}

/* Four independent lanes, folded at the end: one lane's multiply chain was
 * the whole cost of re-checking every texture each frame (4% of the
 * executor), and four keep the multiplier busy instead of waiting on it. */
static uint64_t texdec_hash_bytes(uint64_t h, const uint8_t *p, size_t n)
{
    uint64_t l0 = h, l1 = h ^ 0x9E3779B97F4A7C15ull,
             l2 = h ^ 0xC2B2AE3D27D4EB4Full, l3 = h ^ 0x165667B19E3779F9ull;
    size_t i;
    for (i = 0; i + 32 <= n; i += 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, p + i, 8);
        memcpy(&w1, p + i + 8, 8);
        memcpy(&w2, p + i + 16, 8);
        memcpy(&w3, p + i + 24, 8);
        l0 = (l0 ^ w0) * 0x100000001B3ull; l0 ^= l0 >> 29;
        l1 = (l1 ^ w1) * 0x100000001B3ull; l1 ^= l1 >> 29;
        l2 = (l2 ^ w2) * 0x100000001B3ull; l2 ^= l2 >> 29;
        l3 = (l3 ^ w3) * 0x100000001B3ull; l3 ^= l3 >> 29;
    }
    h = ((l0 * 31 + l1) * 31 + l2) * 31 + l3;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001B3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

static uint64_t texdec_hash(const Texture *t)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint64_t h = texdec_hash_bytes(0xCBF29CE484222325ull, mem + t->offset,
                                   texdec_bytes(t));
    if (t->color == 0x0B)
        h = texdec_hash_bytes(h, mem + t->palette, 256 * 4);
    return h;
}

/* A palettized (P8) texture's texdec_hash covers its indices and all 256 palette entries (1 KB, whatever the image
 * uses), so the same picture comes out under many hashes (a 16x16 image 5712 times in a dump). This one hashes what
 * is drawn: the decoded level 0 and its size. It names the dump file, and mods\textures accepts it as well as the
 * old hash (the old name still wins, so packs made from old dumps keep working). */
static uint64_t texdec_pixel_hash(const uint32_t *argb, uint32_t w, uint32_t h)
{
    uint32_t dim[2];
    uint64_t hh = texdec_hash_bytes(0x50384D4F44494E58ull, (const uint8_t *)argb, (size_t)w * h * 4);
    dim[0] = w;
    dim[1] = h;
    return texdec_hash_bytes(hh, (const uint8_t *)dim, 8);
}

/* A picture in mods\\textures named after this texture's hash replaces its pixels (icon_swap.c texmod_load):
 * the picture is every size it comes in, with a full mip chain made here. The slot's hash stays the game's. */
/* The slot's levels laid out for a rw x rh picture with a full mip chain (the pixels are the caller's to write).
 * 0 = no memory, the slot is as it was. */
static int texdec_relayout(TexDec *e, uint32_t rw, uint32_t rh)
{
    uint32_t lv, n, w, h, total = 0;
    uint32_t lw[TEXDEC_MAX_LEVELS], lh[TEXDEC_MAX_LEVELS], lo[TEXDEC_MAX_LEVELS];

    n = 0;
    w = rw;
    h = rh;
    for (;;) {
        lw[n] = w; lh[n] = h; lo[n] = total;
        total += w * h;
        n++;
        if ((w <= 1 && h <= 1) || n >= TEXDEC_MAX_LEVELS)
            break;
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    if (e->cap < total) {
        uint32_t *p = (uint32_t *)realloc(e->argb, (size_t)total * 4);
        if (!p)
            return 0;
        e->argb = p;
        e->cap = total;
    }
    for (lv = 0; lv < n; lv++) {
        e->lv_off[lv] = lo[lv];
        e->lv_w[lv] = lw[lv];
        e->lv_h[lv] = lh[lv];
    }
    e->nlv = n;
    return 1;
}

/* The decal texture the blood stains rewrite is drawn from their hi-res atlas (the 32x32 palettised pixels the game
 * hashes stay as they are: a colour change rewrites them, which decodes the slot again). 1 = done. */
static int texdec_stain_hires(TexDec *e, const Texture *t)
{
    const uint32_t *buf = (const uint32_t *)g_stain_atlas;
    uint32_t aw = g_stain_atlas_w, ah = g_stain_atlas_h, total;
    if (!buf || !g_stain_tex_pix || (t->offset & 0x0FFFFFFFu) != (g_stain_tex_pix & 0x0FFFFFFFu))
        return 0;
    if (!texdec_relayout(e, aw, ah))
        return 0;
    total = e->lv_off[e->nlv - 1] + e->lv_w[e->nlv - 1] * e->lv_h[e->nlv - 1];
    if (total != g_stain_atlas_total)
        return 0;
    memcpy(e->argb, buf, (size_t)total * 4);
    return 1;
}

/* The pictures are read and mipped by worker threads (icon_swap.c texmod_async_take): the slot keeps the game's pixels
 * until its picture is ready (tm_pending), and texdec_lookup_raw asks again on the slot's next re-check. A ready
 * picture is taken as it is (no copy); at most TM_FRAME_BYTES of them per frame, since each one is a GPU upload. */
#define TM_FRAME_BYTES (24u << 20)
static uint32_t s_tm_left = TM_FRAME_BYTES, s_tm_gen;

static uint64_t texdec_tm_limit(void)
{
    if (s_tm_gen != s_texdec_gen) {
        s_tm_gen = s_texdec_gen;
        s_tm_left = TM_FRAME_BYTES;
    }
    return s_tm_left == TM_FRAME_BYTES ? ~0ull : (uint64_t)s_tm_left;      /* the first one of a frame always goes */
}

/* 1 when the slot now holds the replaced picture (the slot's version moves on, the GPU makes its texture again) */
static int texdec_texmod_poll(TexDec *e)
{
    uint32_t *buf = NULL, rw = 0, rh = 0, total = 0, n = 0, w, h, sum = 0, lo[TEXDEC_MAX_LEVELS],
             lw[TEXDEC_MAX_LEVELS], lh[TEXDEC_MAX_LEVELS];
    int was_pending = e->tm_pending;
    int r = e->tm_key ? texmod_async_take(e->tm_key, texdec_tm_limit(), &buf, &rw, &rh, &total) : 0;

    e->tm_pending = r == 1;
    if (r != 2)
        return 0;
    w = rw;
    h = rh;
    for (;;) {
        lo[n] = sum;
        lw[n] = w;
        lh[n] = h;
        sum += w * h;
        n++;
        if ((w <= 1 && h <= 1) || n >= TEXDEC_MAX_LEVELS)
            break;
        w = w > 1 ? w >> 1 : 1;
        h = h > 1 ? h >> 1 : 1;
    }
    if (sum != total) {                       /* cannot happen: the loader lays out the same chain */
        free(buf);
        return 0;
    }
    memcpy(e->lv_off, lo, n * sizeof lo[0]);
    memcpy(e->lv_w, lw, n * sizeof lw[0]);
    memcpy(e->lv_h, lh, n * sizeof lh[0]);
    free(e->argb);
    e->argb = buf;
    e->cap = total;
    e->nlv = n;
    s_tm_left = (uint64_t)total * 4 >= s_tm_left ? 0u : s_tm_left - total * 4u;
    e->version = ++s_texdec_serial;
    {
        static uint32_t swapped;
        swapped++;
        if (swapped <= 40 || (swapped % 100) == 0)
            fprintf(stderr, "  [TEXMOD] picture %u swapped in: %016llx %ux%u (%u texels, %s)\n", swapped,
                    (unsigned long long)e->hash, rw, rh, total, was_pending ? "after waiting" : "ready at once");
    }
    return 1;
}

static void texdec_texmod_install(TexDec *e)
{
    e->tm_pending = 0;
    e->tm_key = 0;
    if (!texdec_texmod_get())
        return;
    if (texmod_has(e->hash))
        e->tm_key = e->hash;
    else if (e->phash && texmod_has(e->phash))
        e->tm_key = e->phash;
    if (e->tm_key)
        texdec_texmod_poll(e);
}

/* The game's own aiming crosshair lives in the shared HUD sheet (hash eb0d3f9abd2b0110, 256x256): the four arms of the
 * dynamic crosshair and its centre dot (hudart2.xml: crosshair_left/down/up/right, crosshair_dot). With the setting on
 * those cells are made see-through here, in the game's pixels and in a replaced picture alike, so the hit marker is the
 * only thing at the centre. A change of the setting makes every texture decode again (the same epoch as the texmods). */
#define XH_SHEET_HASH 0xeb0d3f9abd2b0110ull
static volatile int s_xh_hide = -1;                   /* -1 = not read yet (env RECOMP_HIDE_CROSSHAIR, default on) */

int texdec_crosshair_hide_get(void)
{
    if (s_xh_hide < 0) {
        const char *e = getenv("RECOMP_HIDE_CROSSHAIR");
        s_xh_hide = !(e && e[0] == '0');
    }
    return s_xh_hide;
}

void texdec_crosshair_hide_set(int on)
{
    s_xh_hide = on ? 1 : 0;
    s_texmod_ep++;
}

/* More cells of the same sheet (Recomp Settings "HUD: ..." rows), one bit each: 1 = the red damage-direction arcs
 * (hit_indicator 173,76 - 256,133), 2 = the compass markers (the orange / blue / green arrows, the star and the
 * nemesis mark, x 0-30, y 127-169 and x 18-30, y 170-182; the health ring's bar at x 4-13, y 174-179 is left alone). */
static volatile int s_xh_cells;

int texdec_hudcells_get(void)       { return s_xh_cells; }
void texdec_hudcells_set(int mask)
{
    if (mask != s_xh_cells) {
        s_xh_cells = mask;
        s_texmod_ep++;
    }
}

static void texdec_clear_rect(TexDec *e, uint32_t rx0, uint32_t ry0, uint32_t rx1, uint32_t ry1)   /* sheet pixels, x1 / y1 exclusive */
{
    uint32_t lv;

    for (lv = 0; lv < e->nlv; lv++) {
        uint32_t w = e->lv_w[lv], h = e->lv_h[lv], x, y;
        uint32_t x0 = rx0 * w / 256u, x1 = (rx1 * w + 255u) / 256u;
        uint32_t y0 = ry0 * h / 256u, y1 = (ry1 * h + 255u) / 256u;
        uint32_t *px = e->argb + e->lv_off[lv];
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        for (y = y0; y < y1; y++)
            for (x = x0; x < x1; x++)
                px[(size_t)y * w + x] = 0u;
    }
}

static void texdec_crosshair_clear(TexDec *e)
{
    if (e->hash != XH_SHEET_HASH || e->width != 256 || e->height != 256)
        return;
    if (texdec_crosshair_hide_get())
        texdec_clear_rect(e, 131u, 94u, 143u, 126u);
    if (s_xh_cells & 1)
        texdec_clear_rect(e, 173u, 76u, 256u, 133u);
    if (s_xh_cells & 2) {
        texdec_clear_rect(e, 0u, 127u, 31u, 170u);
        texdec_clear_rect(e, 18u, 170u, 31u, 183u);
    }
}

static const TexDec *texdec_lookup_raw(const Texture *t)
{
    uint32_t i, x, y, hk;
    TexDec *e = NULL;
    uint64_t n;

    if (!texdec_cacheable(t))
        return NULL;
    s_texdec_tick++;
    hk = ((t->offset * 0x9E3779B1u) ^ (((t->width << 16) | t->height) * 0x85EBCA6Bu)
          ^ (t->color * 0xC2B2AE35u) ^ t->palette) >> 22;
    for (i = 0; i < TEXDEC_SLOTS; i++) {
        /* The hinted slot first, then the table in order. */
        uint32_t si = i == 0 && s_texdec_hint[hk] ? s_texdec_hint[hk] - 1u
                    : i;
        TexDec *c = &s_texdec_tab[si];
        if (i == 0 && s_texdec_hint[hk] && !(c->gen && c->offset == t->offset
            && c->color == t->color && c->width == t->width
            && c->height == t->height && c->palette == t->palette)) {
            s_texdec_hint[hk] = 0;      /* stale: scan from slot 0 */
            i = (uint32_t)-1;
            continue;
        }
        if (c->gen && c->offset == t->offset
            && c->color == t->color && c->width == t->width
            && c->height == t->height && c->palette == t->palette) {
            uint64_t h;
            s_texdec_hint[hk] = (uint16_t)(si + 1u);
            if (c->gen == s_texdec_gen) {
                c->used = s_texdec_tick;
                return c;
            }
            /* Decoded in an earlier frame: still the same bytes? */
            if (s_gpu_on > 0)
                nv2a_gpu_sync_range(t->offset, tex_face_stride(t));
            h = texdec_hash(t);
            s_texdec_rechecks++;
            if (h == c->hash && c->texmod == s_texmod_ep) {
                if (c->tm_pending && texdec_texmod_poll(c))      /* its picture came in: swap it in */
                    texdec_crosshair_clear(c);
                c->gen = s_texdec_gen;
                c->used = s_texdec_tick;
                return c;
            }
            s_texdec_changed++;
            e = c;                /* changed: decode it again, here */
            break;
        }
        /* Replace an empty slot first, else the least recently used. */
        if (!e || (e->gen && (!c->gen || c->used < e->used)))
            e = c;
    }
    e->gen = 0;                   /* not a valid entry until fully decoded */
    e->icon = 0;
    e->icon_hires = 0;
    e->tm_pending = 0;
    if (e->icon_orig) {
        free(e->icon_orig);
        e->icon_orig = NULL;
    }
    s_texdec_rng[e - s_texdec_tab][0] = 1;
    s_texdec_rng[e - s_texdec_tab][1] = 0;
    if (s_gpu_on > 0)
        nv2a_gpu_sync_range(t->offset, tex_face_stride(t));
    s_texdec_decodes++;
    {
        uint32_t lv, w = t->width, h = t->height;
        e->nlv = texdec_levels(t);
        n = 0;
        for (lv = 0; lv < e->nlv; lv++) {
            e->lv_off[lv] = (uint32_t)n;
            e->lv_w[lv] = w;
            e->lv_h[lv] = h;
            n += (uint64_t)w * h;
            w = w > 1 ? w >> 1 : 1;
            h = h > 1 ? h >> 1 : 1;
        }
    }
    s_texdec_texels += n;
    if (e->cap < n) {
        uint32_t *p = (uint32_t *)realloc(e->argb, (size_t)n * 4);
        if (!p)
            return NULL;
        e->argb = p;
        e->cap = (uint32_t)n;
    }
    {
        /* The same texels sample_tex reads, a whole image at a time: DXT a
         * block per 16 texels instead of a cache probe per texel, swizzled
         * images by masked increment instead of a deposit per texel. Both
         * end in the converters sample_tex uses, so they cannot disagree. */
        const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
        const uint8_t *src = mem + t->offset;
        uint32_t lv;

        for (lv = 0; lv < e->nlv; lv++) {
            uint32_t *dst = e->argb + e->lv_off[lv], w = e->lv_w[lv], h = e->lv_h[lv];

            if (!tex_size_from_format(t->color)) {
                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++)
                        if (!texel_convert(t, t->color, src + (size_t)y * t->pitch, x,
                                           &dst[(size_t)y * w + x]))
                            return NULL;
            } else if (d3d8_format_dxt_block_bytes(t->color)) {
                /* A block at a time (d3d8_dxt_decode_block, fuzz-checked
                 * against the per-texel decoder). */
                uint32_t bx, by, i, blk[16];
                uint32_t bb = d3d8_format_dxt_block_bytes(t->color), bpr = (w + 3u) / 4u;
                for (by = 0; by < h; by += 4)
                    for (bx = 0; bx < w; bx += 4) {
                        if (!d3d8_dxt_decode_block(src + ((size_t)(by >> 2) * bpr
                                                          + (bx >> 2)) * bb,
                                                   t->color, blk))
                            return NULL;
                        for (i = 0; i < 16; i++) {
                            uint32_t px = bx + (i & 3), py = by + (i >> 2);
                            if (px >= w || py >= h)
                                continue;
                            dst[(size_t)py * w + px] = blk[i];
                        }
                    }
            } else {
                uint32_t fmt = linear_twin(t->color), mx, my, oy = 0;
                xbox_swizzle_masks(w, h, &mx, &my);
                for (y = 0; y < h; y++) {
                    uint32_t ox = 0;
                    for (x = 0; x < w; x++) {
                        if (!texel_convert(t, fmt, src, oy | ox, &dst[(size_t)y * w + x]))
                            return NULL;
                        ox = (ox - mx) & mx;
                    }
                    oy = (oy - my) & my;
                }
            }
            src += texdec_level_bytes(t, w, h);
        }
    }
    if (g_stain_tex_pix && (t->offset & 0x0FFFFFFFu) == (g_stain_tex_pix & 0x0FFFFFFFu)) {
        static int nlog;
        g_stain_tex_pal = t->palette;
        if (nlog++ < 12) {
            uint32_t lv2, k2;
            fprintf(stderr, "[STAINTEX] decode offset %08X fmt %02X %ux%u levels(FORMAT) %u decoded %u palette %08X pitch %u\n",
                    t->offset, t->color, t->width, t->height, t->levels, e->nlv, t->palette, t->pitch);
            for (lv2 = 0; lv2 < e->nlv; lv2++) {
                const uint32_t *d2 = e->argb + e->lv_off[lv2];
                uint32_t cnt = 0, tot = e->lv_w[lv2] * e->lv_h[lv2];
                for (k2 = 0; k2 < tot; k2++)
                    if (d2[k2] >> 24)
                        cnt++;
                fprintf(stderr, "[STAINTEX]   level %u %ux%u: texels with alpha %u of %u, first %08X %08X, centre %08X\n", lv2,
                        e->lv_w[lv2], e->lv_h[lv2], cnt, tot, d2[0], tot > 1 ? d2[1] : 0, d2[tot / 2 + e->lv_w[lv2] / 2]);
            }
        }
    }
    e->offset = t->offset;
    e->color = t->color;
    e->width = t->width;
    e->height = t->height;
    e->palette = t->palette;
    e->lo = t->offset & 0x0FFFFFFFu;
    e->hi = e->lo + tex_face_stride(t);
    e->hash = texdec_hash(t);
    e->phash = t->color == 0x0B ? texdec_pixel_hash(e->argb, e->lv_w[0], e->lv_h[0]) : 0;
    e->version = ++s_texdec_serial;
    e->texmod = s_texmod_ep;
    e->gen = s_texdec_gen;
    e->used = s_texdec_tick;
    s_texdec_rng[e - s_texdec_tab][0] = e->lo;
    s_texdec_rng[e - s_texdec_tab][1] = e->hi;
    s_texdec_epoch++;
    s_texdec_hint[hk] = (uint16_t)(e - s_texdec_tab + 1);
    /* One of the game's button icons? Keep its own pixels; they are redrawn from the input layer's
     * view when it changes (texdec_lookup). Also the optional dump of what the game uploads. */
    {
        uint32_t blk = d3d8_format_dxt_block_bytes(t->color);
        int sheet = icon_swap_match_sheet(t->width, t->height, t->color, e->hash);
        if (sheet) {
            e->icon_orig = (uint32_t *)malloc((size_t)n * 4);
            if (e->icon_orig) {
                memcpy(e->icon_orig, e->argb, (size_t)n * 4);
                e->icon = sheet;
                e->icon_state = 0;
                fprintf(stderr, "  [ICONS] prompt sheet %ux%u fmt %02x hash %016llx\n", t->width, t->height,
                        t->color, (unsigned long long)e->hash);
            }
        } else if (blk) {
            uint64_t ih = 0;
            int m = icon_swap_match(t->width, t->height, blk,
                                    (const uint8_t *)xbox_GetMemoryOffset() + t->offset,
                                    texdec_level_bytes(t, t->width, t->height), &ih);
            if (m) {
                e->icon_orig = (uint32_t *)malloc((size_t)n * 4);
                if (e->icon_orig) {
                    memcpy(e->icon_orig, e->argb, (size_t)n * 4);
                    e->icon = m;
                    e->icon_state = 0;
                }
            }
        }
        icon_swap_dump(e->argb, e->width, e->height, e->color, e->phash ? e->phash : e->hash);   /* the game's own pixels */
        if (!e->icon && tex_size_from_format(t->color) && !t->cube && !texdec_stain_hires(e, t))
            texdec_texmod_install(e);
        texdec_crosshair_clear(e);
        if (e->icon && texdec_texmod_get()) {              /* the user's button sheets: made sharp, not at 32 px */
            uint32_t hw = 0, hh = 0;
            if (icon_swap_hires_size(e->icon, &hw, &hh) && texdec_relayout(e, hw, hh)) {
                free(e->icon_orig);
                e->icon_orig = NULL;
                e->icon_hires = 1;
                e->icon_state = (uint32_t)-1;              /* drawn by the first texdec_lookup */
            }
        }
    }
    return e;
}

/* The pixels of a button icon redrawn for the current view (icon_swap.c). The slot's version moves
 * on so the GPU texture is made again; e->hash stays that of the game's bytes, so the per-frame
 * re-check does not take it for a changed texture. */
static void texdec_icon_apply(TexDec *e)
{
    uint32_t lv, ser = icon_swap_serial();
    if (e->icon_hires) {
        if (icon_swap_fill_hires(e->icon, e->argb + e->lv_off[0], e->lv_w[0], e->lv_h[0]))
            for (lv = 1; lv < e->nlv; lv++)
                texmod_downsample(e->argb + e->lv_off[lv - 1], e->lv_w[lv - 1], e->lv_h[lv - 1],
                                  e->argb + e->lv_off[lv]);
        e->icon_state = ser;
        e->version = ++s_texdec_serial;
        return;
    }
    for (lv = 0; lv < e->nlv; lv++) {
        uint32_t *d = e->argb + e->lv_off[lv];
        if (e->icon == 100) {                 /* the prompt sheet: the game's pixels, then its cells redrawn */
            memcpy(d, e->icon_orig + e->lv_off[lv], (size_t)e->lv_w[lv] * e->lv_h[lv] * 4);
            icon_swap_fill_sheet(d, e->lv_w[lv], e->lv_h[lv]);
        } else if (!icon_swap_fill(e->icon - 1, d, e->lv_w[lv], e->lv_h[lv])) {
            memcpy(d, e->icon_orig + e->lv_off[lv], (size_t)e->lv_w[lv] * e->lv_h[lv] * 4);
        }
    }
    e->icon_state = ser;
    e->version = ++s_texdec_serial;
}

static const TexDec *texdec_lookup(const Texture *t)
{
    const TexDec *c = texdec_lookup_raw(t);
    if (c && c->icon && c->icon_state != icon_swap_serial())
        texdec_icon_apply((TexDec *)c);
    return c;
}

/* The combiner program of the batch being drawn, decoded once for all its
 * pixels (nv2a_rc_compile). Written by texdec_prepare, read by the pool. */
static Nv2aRcProg s_rc_prog;
/* gpu_batch_flush keeps s_rc_prog while the combiner is unchanged; anything
 * else that compiles into it clears this. */
static int s_rc_cache_ok;

/* Executor thread, before a run of triangles is drawn: per-batch state the
 * pixel loop would otherwise re-derive per pixel. */
static void texdec_prepare(void)
{
    int st;
    nv2a_rc_compile(&s_gpu.rc, &s_rc_prog);
    s_rc_cache_ok = 0;
    for (st = 0; st < 4; st++) {
        uint32_t mode = (s_gpu.rc.stage_program >> (st * 5)) & 0x1F;
        /* The fixed path samples stage 0 whatever stage_program says. */
        s_texdec[st] = (st == 0 || mode == 1 || mode == 2)
                     ? texdec_lookup(&s_gpu.texs[st]) : NULL;
    }
}

/* One texel of a decoded level w x h, with the stage's addressing. */
static inline uint32_t texdec_fetch(const Texture *t, const uint32_t *d,
                                    uint32_t w, uint32_t h,
                                    uint32_t u, uint32_t v)
{
    if (t->border_color
        && ((t->addr_u == 4 && u >= w) || (t->addr_v == 4 && v >= h)))
        return t->border;
    if (t->addr_u == 1 && !(w & (w - 1)))
        u &= w - 1;
    else
        u = wrap_coord(u, w, t->addr_u);
    if (t->addr_v == 1 && !(h & (h - 1)))
        v &= h - 1;
    else
        v = wrap_coord(v, h, t->addr_v);
    return d[(size_t)v * w + u];
}

/* One texel at normalised (swizzled/DXT) or texel (linear) coordinates, as
 * floats. An unusable stage reads white, so a missing texture multiplies
 * through instead of blacking the pixel out. */
static void rc_texel(const Texture *t, uint32_t face, float u, float v,
                     const float *duv, float out[4])
{
    uint32_t texel, mag = (t->filter >> 24) & 0xF, min = (t->filter >> 16) & 0xFF;
    const TexDec *td = face ? NULL : s_texdec[t - s_gpu.texs];
    if (td) {
        /* Level of detail from how many texels one pixel step crosses
         * (duv: du/dx dv/dx du/dy dv/dy, normalised). The nearest level:
         * level k once rho^2 >= 2^(2k-1), i.e. log2(rho) rounded. MIN 3-6
         * are the mipmapped modes; a pixel that magnifies uses MAG. */
        uint32_t lv = 0, w, h;
        const uint32_t *dec;
        int bilinear;
        float rho2 = 0.0f;
        if (duv) {
            float ux = duv[0] * (float)td->lv_w[0], vx = duv[1] * (float)td->lv_h[0];
            float uy = duv[2] * (float)td->lv_w[0], vy = duv[3] * (float)td->lv_h[0];
            float rx = ux * ux + vx * vx, ry = uy * uy + vy * vy;
            rho2 = rx > ry ? rx : ry;
            if (min >= 3 && min <= 6) {
                float th = 2.0f;
                while (lv + 1 < td->nlv && rho2 >= th) {
                    lv++;
                    th *= 4.0f;
                }
            }
        }
        bilinear = rho2 > 1.0f ? (min == 2 || min == 4 || min == 6)
                               : (mag == 2 || (!duv && (min == 2 || min == 4 || min == 6)));
        w = td->lv_w[lv];
        h = td->lv_h[lv];
        dec = td->argb + td->lv_off[lv];
        u *= (float)w;
        v *= (float)h;
        if (bilinear) {
            float fu = u - 0.5f, fv = v - 0.5f, wu, wv, c[4][4];
            int32_t iu = (int32_t)floorf(fu), iv = (int32_t)floorf(fv);
            int k, j;
            wu = fu - (float)iu;
            wv = fv - (float)iv;
            for (k = 0; k < 4; k++)
                nv2a_rc_unpack(texdec_fetch(t, dec, w, h, (uint32_t)(iu + (k & 1)),
                                            (uint32_t)(iv + (k >> 1))), c[k]);
            for (j = 0; j < 4; j++)
                out[j] = (c[0][j] * (1.0f - wu) + c[1][j] * wu) * (1.0f - wv)
                       + (c[2][j] * (1.0f - wu) + c[3][j] * wu) * wv;
            return;
        }
        nv2a_rc_unpack(texdec_fetch(t, dec, w, h, (uint32_t)(int32_t)floorf(u),
                                    (uint32_t)(int32_t)floorf(v)), out);
        return;
    }
    if (tex_size_from_format(t->color)) {
        u *= (float)t->width;
        v *= (float)t->height;
    }
    /* TENT (bilinear) when the title asks for it, magnifying or minifying:
     * a 64x32 sky gradient stretched over the screen is blocks with nearest
     * texels and a gradient with four. MAG 2 is tent; MIN 2 is tent at LOD 0
     * and 4/6 the tent mip modes.
     * ponytail: level 0 only, no mip selection -- minified textures shimmer.
     * Add LOD from the screen-space derivative when that shows. */
    if (mag == 2 || min == 2 || min == 4 || min == 6) {
        float fu = u - 0.5f, fv = v - 0.5f, wu, wv, c[4][4];
        int32_t iu = (int32_t)floorf(fu), iv = (int32_t)floorf(fv), k, j;
        wu = fu - (float)iu;
        wv = fv - (float)iv;
        for (k = 0; k < 4; k++) {
            if (sample_tex(t, face, (uint32_t)(iu + (k & 1)),
                           (uint32_t)(iv + (k >> 1)), &texel))
                nv2a_rc_unpack(texel, c[k]);
            else
                c[k][0] = c[k][1] = c[k][2] = c[k][3] = 1.0f;
        }
        for (j = 0; j < 4; j++)
            out[j] = (c[0][j] * (1.0f - wu) + c[1][j] * wu) * (1.0f - wv)
                   + (c[2][j] * (1.0f - wu) + c[3][j] * wu) * wv;
        return;
    }
    if (sample_tex(t, face, (uint32_t)(int32_t)floorf(u),
                   (uint32_t)(int32_t)floorf(v), &texel))
        nv2a_rc_unpack(texel, out);
    else
        out[0] = out[1] = out[2] = out[3] = 1.0f;
}

/* What texture stage `st` contributes, by its SHADER_STAGE_PROGRAM mode
 * (xemu psh.c). Returns 0 when a clip-plane stage kills the pixel. */
static int rc_stage_fetch(int st, const float c[4], const float *duv,
                          float out[4])
{
    const Texture *t = &s_gpu.texs[st];
    uint32_t mode = (s_gpu.rc.stage_program >> (st * 5)) & 0x1F, j;
    float q = c[3] != 0.0f ? c[3] : 1.0f;

    switch (mode) {
    case 0:                                       /* NONE */
        out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
        return 1;
    case 1: case 2:                               /* PROJECT2D / 3D */
        rc_texel(t, 0, c[0] / q, c[1] / q, duv, out);
        return 1;
    case 3: {                                     /* CUBEMAP */
        float x = c[0], y = c[1], z = c[2];
        float ax = fabsf(x), ay = fabsf(y), az = fabsf(z), ma, sc, tc;
        uint32_t face;
        if (!t->cube) {
            rc_texel(t, 0, c[0], c[1], NULL, out);
            return 1;
        }
        if (ax >= ay && ax >= az) {
            face = x > 0 ? 0 : 1; ma = ax; sc = x > 0 ? -z : z; tc = -y;
        } else if (ay >= az) {
            face = y > 0 ? 2 : 3; ma = ay; sc = x; tc = y > 0 ? z : -z;
        } else {
            face = z > 0 ? 4 : 5; ma = az; sc = z > 0 ? x : -x; tc = -y;
        }
        if (ma == 0.0f)
            ma = 1.0f;
        rc_texel(t, face * tex_face_stride(t), (sc / ma + 1.0f) * 0.5f,
                 (tc / ma + 1.0f) * 0.5f, NULL, out);
        return 1;
    }
    case 4:                                       /* PASSTHRU */
        for (j = 0; j < 4; j++)
            out[j] = c[j] < 0.0f ? 0.0f : (c[j] > 1.0f ? 1.0f : c[j]);
        return 1;
    case 5:                                       /* CLIPPLANE */
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        for (j = 0; j < 4; j++) {
            int ge = (s_gpu.clip_plane_mode >> (st * 4 + j)) & 1;
            if (ge ? c[j] >= 0.0f : c[j] < 0.0f)
                return 0;
        }
        return 1;
    default:
        /* ponytail: bump-env and dot-product modes read zero; they are water
         * and bump effects -- add them when a title's look depends on one. */
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        return 1;
    }
}

/* RECOMP_FOG_MULT=<x>: the game's fog starts/ends x times farther (the fog slope is divided by x; works for
 * linear and exponential modes). RECOMP_FOG_LOG=1 prints each distinct fog state the game sets. */
extern volatile long g_mkb_fog_steps;           /* F2 / F3 (input/mkb_input.c) */
static float s_fog_m = -1.0f;

/* the multiplier in effect; fog_mult_poll() applies F2 / F3 steps of 0.5 (1 to 20) */
static float fog_mult(void)
{
    if (s_fog_m < 0.0f) {
        const char *e = getenv("RECOMP_FOG_MULT");
        s_fog_m = e ? (float)atof(e) : 1.0f;
        if (s_fog_m < 0.05f || s_fog_m > 100.0f)
            s_fog_m = 1.0f;
    }
    return s_fog_m;
}

static void fog_mult_poll(void)
{
    long steps = g_mkb_fog_steps;
    if (steps) {
        float v = fog_mult() + 0.5f * (float)steps;
        g_mkb_fog_steps -= steps;
        s_fog_m = v < 1.0f ? 1.0f : v > 20.0f ? 20.0f : v;
        fprintf(stderr, "[FOG] distance multiplier now %.2f\n", s_fog_m);
    }
}

/* For the title's settings screen: the fog distance multiplier (1..20), read and set. */
float nv2a_fog_mult_get(void)
{
    return fog_mult();
}

void nv2a_fog_mult_set(float v)
{
    s_fog_m = v < 1.0f ? 1.0f : v > 20.0f ? 20.0f : v;
    fprintf(stderr, "[FOG] distance multiplier now %.2f (settings menu)\n", s_fog_m);
}

static void fog_note(void)
{
    static int on = -1, n;
    static uint32_t le = ~0u, lm = ~0u;
    static float l0 = 1e30f, l1 = 1e30f;
    if (on < 0) {
        const char *e = getenv("RECOMP_FOG_LOG");
        on = e && *e == '1';
    }
    if (!on || n >= 200)
        return;
    if (le == s_gpu.fog_enable && lm == s_gpu.fog_mode && l0 == s_gpu.fog_param[0] && l1 == s_gpu.fog_param[1])
        return;
    le = s_gpu.fog_enable; lm = s_gpu.fog_mode; l0 = s_gpu.fog_param[0]; l1 = s_gpu.fog_param[1];
    n++;
    fprintf(stderr, "[FOG] enable %u mode 0x%X param %.6f %.6f color %08X\n", le, lm, l0, l1, s_gpu.fog_color);
}

/* The fixed-function fog unit, per vertex, from the program's oFog.x
 * (xemu vsh.c). Fog disabled reads as factor 1: no fog. */
static float fog_factor(float d)
{
    float f, px = s_gpu.fog_param[0], py = s_gpu.fog_param[1] / fog_mult();
    if (!s_gpu.fog_enable)
        return 1.0f;
    switch (s_gpu.fog_mode) {
    case 0x800: case 0x802:                       /* EXP, EXP_ABS */
        f = px + exp2f(d * py * 16.0f) - 1.5f;
        break;
    case 0x801: case 0x803:                       /* EXP2, EXP2_ABS */
        f = px + exp2f(-d * d * py * py * 32.0f) - 1.5f;
        break;
    default:                                      /* LINEAR, LINEAR_ABS */
        f = px + d * py - 1.0f;
        break;
    }
    if (s_gpu.fog_mode == 0x802 || s_gpu.fog_mode == 0x803
        || s_gpu.fog_mode == 0x804)
        f = fabsf(f);
    if (f != f)
        f = 1.0f;
    return f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
}

static int alpha_test_pass(float a)
{
    int v = (int)(a * 255.0f + 0.5f), r = (int)(s_gpu.alpha_ref & 0xFF);
    switch (s_gpu.alpha_func) {
    case 0x200: return 0;                         /* NEVER    */
    case 0x201: return v <  r;                    /* LESS     */
    case 0x202: return v == r;                    /* EQUAL    */
    case 0x203: return v <= r;                    /* LEQUAL   */
    case 0x204: return v >  r;                    /* GREATER  */
    case 0x205: return v != r;                    /* NOTEQUAL */
    case 0x206: return v >= r;                    /* GEQUAL   */
    default:    return 1;                         /* ALWAYS   */
    }
}

/* Everything a triangle's pixels need, computed once per triangle, so the
 * pixel loop can run over any subset of rows on any thread. */
typedef struct {
    uint8_t *mem;
    uint32_t bpp;
    const Nv2aVshOutput *va, *vb, *vc;
    const float *a, *b, *c;
    float iw[3], uv[3][2], stc[3][4][4], vfog[3], fogc[4], inv_area;
    /* d/dx and d/dy of 1/w and of each stage's s/w, t/w: what texture LOD
     * needs (du/dx = (d(s/w)/dx - u d(1/w)/dx) / (1/w)). */
    float giw[2], gst[4][2][2];
    float *zb;
    int minx, maxx, miny, maxy, use_rc, textured;
} XfTri;

typedef struct { uint64_t depth_fail, pixels; uint32_t zpass; } XfCount;

/* Rows y0, y0+step, ... < maxy of triangle T. */
static void xf_rows(const XfTri *T, int y0, int step, XfCount *cnt)
{
    const float *a = T->a, *b = T->b, *c = T->c;
    const Nv2aVshOutput *va = T->va, *vb = T->vb, *vc = T->vc;
    int x, y, k;

    for (y = y0; y < T->maxy; y += step) {
        for (x = T->minx; x < T->maxx; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float w0 = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
            float w1 = (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0]);
            float w2 = (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0]);
            float l0, l1, l2, z, col[4], pw;
            uint32_t argb;
            if (!((w0 >= 0 && w1 >= 0 && w2 >= 0)
               || (w0 <= 0 && w1 <= 0 && w2 <= 0)))
                continue;
            /* w1 is opposite a, w2 opposite b, w0 opposite c. */
            l0 = w1 * T->inv_area; l1 = w2 * T->inv_area; l2 = w0 * T->inv_area;
            z = l0 * a[2] + l1 * b[2] + l2 * c[2];
            {
                float *zp = T->zb ? &T->zb[(size_t)y * NV_ZBUF_W + x] : NULL;
                int shade = (s_gpu.color_mask & 0x01010101u) || s_gpu.alpha_test;
                /* Depth test, then shade, then alpha test, and only then the
                 * depth write: an alpha-tested texel that is cut away must
                 * not leave its depth behind (foliage, fences). */
                if (zp && s_gpu.depth_test && !depth_pass(z, *zp)) {
                    cnt->depth_fail++;
                    continue;
                }
                argb = 0;
                if (shade) {
                    for (k = 0; k < 4; k++)
                        col[k] = l0 * va->d0[k] + l1 * vb->d0[k] + l2 * vc->d0[k];
                    pw = l0 * T->iw[0] + l1 * T->iw[1] + l2 * T->iw[2];
                    if (T->use_rc) {
                        float d1[4], fog[4], t[4][4], out[4], tc[4];
                        int st, j, keep = 1;
                        for (k = 0; k < 4; k++)
                            d1[k] = l0 * va->d1[k] + l1 * vb->d1[k] + l2 * vc->d1[k];
                        fog[0] = T->fogc[0]; fog[1] = T->fogc[1]; fog[2] = T->fogc[2];
                        fog[3] = l0 * T->vfog[0] + l1 * T->vfog[1] + l2 * T->vfog[2];
                        for (st = 0; st < 4 && keep; st++) {
                            if (!((s_gpu.rc.stage_program >> (st * 5)) & 0x1F)) {
                                t[st][0] = t[st][1] = t[st][2] = 0.0f;
                                t[st][3] = 1.0f;
                                continue;
                            }
                            for (j = 0; j < 4; j++)
                                tc[j] = (l0 * T->stc[0][st][j] + l1 * T->stc[1][st][j]
                                       + l2 * T->stc[2][st][j]) / pw;
                            if (s_texdec[st] && s_texdec[st]->nlv > 1) {
                                float duv[4], ipw = 1.0f / pw;
                                duv[0] = (T->gst[st][0][0] - tc[0] * T->giw[0]) * ipw;
                                duv[1] = (T->gst[st][1][0] - tc[1] * T->giw[0]) * ipw;
                                duv[2] = (T->gst[st][0][1] - tc[0] * T->giw[1]) * ipw;
                                duv[3] = (T->gst[st][1][1] - tc[1] * T->giw[1]) * ipw;
                                keep = rc_stage_fetch(st, tc, duv, t[st]);
                            } else {
                                keep = rc_stage_fetch(st, tc, NULL, t[st]);
                            }
                        }
                        if (!keep)
                            continue;
                        nv2a_rc_run(&s_rc_prog, col, d1, fog,
                                     (const float (*)[4])t, out);
                        /* RECOMP_PIXEL_WATCH=x,y during a RECOMP_FRAME_TRACE
                         * frame: every combiner input and the result at one
                         * pixel, printed before its batch's [FTRACE] line. */
                        static int red_left = 10;
                        if (s_ftrace == 2 && ((x == s_pixwatch_x && y == s_pixwatch_y)
                            || (s_pixwatch_x == -2 && out[0] > 0.7f && out[1] < 0.2f
                                && out[2] < 0.2f && red_left-- > 0)))
                            fprintf(stderr, "[PIXWATCH] %d,%d v0 %.3f %.3f %.3f %.3f"
                                    " v1 %.3f %.3f %.3f %.3f fog %.3f"
                                    " t0 %.3f %.3f %.3f %.3f t1 %.3f %.3f %.3f %.3f"
                                    " t2 %.3f %.3f %.3f %.3f t3 %.3f %.3f %.3f %.3f"
                                    " -> %.3f %.3f %.3f %.3f\n", x, y,
                                    col[0], col[1], col[2], col[3],
                                    d1[0], d1[1], d1[2], d1[3], fog[3],
                                    t[0][0], t[0][1], t[0][2], t[0][3],
                                    t[1][0], t[1][1], t[1][2], t[1][3],
                                    t[2][0], t[2][1], t[2][2], t[2][3],
                                    t[3][0], t[3][1], t[3][2], t[3][3],
                                    out[0], out[1], out[2], out[3]);
                        if (s_gpu.alpha_test && !alpha_test_pass(out[3]))
                            continue;
                        argb = pack_color(out);
                    } else {
                        argb = pack_color(col);
                        if (T->textured) {
                            uint32_t texel;
                            float tu, tv;
                            tu = (l0 * T->uv[0][0] + l1 * T->uv[1][0] + l2 * T->uv[2][0]) / pw;
                            tv = (l0 * T->uv[0][1] + l1 * T->uv[1][1] + l2 * T->uv[2][1]) / pw;
                            if (s_texdec[0]) {
                                texel = texdec_fetch(&s_gpu.texs[0], s_texdec[0]->argb,
                                                     s_texdec[0]->lv_w[0], s_texdec[0]->lv_h[0],
                                                     (uint32_t)(int32_t)floorf(tu),
                                                     (uint32_t)(int32_t)floorf(tv));
                                argb = modulate(texel, col);
                            } else if (sample_texture((uint32_t)(int32_t)floorf(tu),
                                               (uint32_t)(int32_t)floorf(tv), &texel))
                                argb = modulate(texel, col);
                        }
                        if (s_gpu.alpha_test
                            && !alpha_test_pass((float)(argb >> 24) / 255.0f))
                            continue;
                    }
                }
                if (zp && s_gpu.depth_mask)
                    *zp = z;
                if (s_gpu.zpass_enable)
                    cnt->zpass++;
                if (!(s_gpu.color_mask & 0x01010101u))
                    continue;              /* colour writes off: depth only */
                cnt->pixels++;
            }
            put_pixel(T->mem, T->bpp, x, y, argb);
        }
    }
}

/* Worker threads for big triangles.
 *
 * The rasteriser is a software GPU, and a Burnout 3 frame is dominated by a
 * handful of full-screen passes -- composites, blurs, the menu backdrops --
 * each two triangles of 300,000 pixels through the register combiners. Those
 * split cleanly by row: every pixel reads only its own depth and colour, so
 * interleaved rows on N threads need no locking. Small triangles stay on the
 * executor thread, where waking workers would cost more than it saves.
 * RECOMP_RASTER_THREADS=<n> sets the count (1 = off); the default leaves a
 * few cores for the title and the host.
 * The pixel stats put_pixel keeps are per thread (s_px_count). */
#define NV_RASTER_MAX_THREADS 16
#define NV_RASTER_MT_MIN_PIXELS 8192

/* Bounding-box pixels a run needs before the pool is woken for it.
 * RECOMP_RASTER_MT_MIN=<px> overrides NV_RASTER_MT_MIN_PIXELS. */
static long raster_mt_min(void)
{
    static long v = -1;
    if (v < 0) {
        const char *e = getenv("RECOMP_RASTER_MT_MIN");
        v = e ? atol(e) : NV_RASTER_MT_MIN_PIXELS;
        if (v < 0) v = 0;
    }
    return v;
}

#if defined(_WIN32)
static struct {
    int n;                                  /* threads incl. the caller */
    HANDLE start[NV_RASTER_MAX_THREADS], done;
    volatile LONG pending;
    const XfTri *tris;
    int ntris;
    XfCount cnt[NV_RASTER_MAX_THREADS];
} s_pool;

/* Worker k owns the rows y with y % n == k, for every triangle of the run,
 * in submission order. Each pixel therefore sees its triangles in the order
 * the title drew them, whichever thread draws it. */
static void xf_rows_owned(const XfTri *tris, int ntris, int k, int n,
                          XfCount *cnt)
{
    int i;
    for (i = 0; i < ntris; i++) {
        int y0 = tris[i].miny + ((k - tris[i].miny) % n + n) % n;
        xf_rows(&tris[i], y0, n, cnt);
    }
}

static DWORD WINAPI raster_worker(LPVOID arg)
{
    int k = (int)(intptr_t)arg;
    for (;;) {
        WaitForSingleObject(s_pool.start[k], INFINITE);
        /* Count on the stack: the cnt[] entries are 24 bytes apart, so
         * workers bumping them per pixel would share cache lines. */
        XfCount mine = {0, 0, 0};
        xf_rows_owned(s_pool.tris, s_pool.ntris, k, s_pool.n, &mine);
        s_pool.cnt[k] = mine;
        if (InterlockedDecrement(&s_pool.pending) == 0)
            SetEvent(s_pool.done);
    }
    return 0;
}

static int raster_pool_size(void)
{
    static int init;
    if (!init) {
        const char *e = getenv("RECOMP_RASTER_THREADS");
        SYSTEM_INFO si;
        int n, k;
        init = 1;
        GetSystemInfo(&si);
        n = e ? atoi(e) : (int)si.dwNumberOfProcessors - 4;
        if (n < 1) n = 1;
        if (n > NV_RASTER_MAX_THREADS) n = NV_RASTER_MAX_THREADS;
        s_pool.n = n;
        if (n > 1) {
            s_pool.done = CreateEventA(NULL, FALSE, FALSE, NULL);
            for (k = 0; k < n - 1; k++) {
                s_pool.start[k] = CreateEventA(NULL, FALSE, FALSE, NULL);
                CloseHandle(CreateThread(NULL, 0, raster_worker,
                                         (LPVOID)(intptr_t)k, 0, NULL));
            }
        }
    }
    return s_pool.n;
}

static void xf_rows_parallel(const XfTri *T, int ntris, long px,
                             XfCount *total)
{
    int n = raster_pool_size(), k;

    if (n <= 1 || px < raster_mt_min()) {
        for (k = 0; k < ntris; k++)
            xf_rows(&T[k], T[k].miny, 1, total);
        return;
    }
    s_pool.tris = T;
    s_pool.ntris = ntris;
    s_pool.pending = n - 1;
    for (k = 0; k < n - 1; k++)
        SetEvent(s_pool.start[k]);
    {
        XfCount mine = {0, 0, 0};
        xf_rows_owned(T, ntris, n - 1, n, &mine);
        WaitForSingleObject(s_pool.done, INFINITE);
        total->depth_fail += mine.depth_fail;
        total->pixels += mine.pixels;
        total->zpass += mine.zpass;
    }
    for (k = 0; k < n - 1; k++) {
        total->depth_fail += s_pool.cnt[k].depth_fail;
        total->pixels += s_pool.cnt[k].pixels;
        total->zpass += s_pool.cnt[k].zpass;
    }
}
#else
static void xf_rows_parallel(const XfTri *T, int ntris, long px,
                             XfCount *total)
{
    int k;
    (void)px;
    for (k = 0; k < ntris; k++)
        xf_rows(&T[k], T[k].miny, 1, total);
}
#endif

/* Triangles waiting for the end of their batch.
 *
 * A level is thousands of small triangles, each far below the size worth
 * waking the pool for, so they all drew on the executor thread while the
 * workers slept: Fallout: Brotherhood of Steel's first level ran at 5 fps
 * with the executor at 100% and every worker idle. Queuing a batch's
 * triangles and handing the whole run over at once costs one wake per batch.
 * GPU state cannot change inside a batch, so drawing later reads the same
 * state. The vertices are copied: near-plane clipping passes stack locals.
 * ponytail: a fixed-size queue flushed when full; 2048 covers a typical
 * batch, and a bigger one just splits into several runs. */
#define XF_QUEUE_MAX 2048
typedef struct { XfTri t; Nv2aVshOutput v[3]; } XfQueued;
static XfQueued *s_xfq;
static XfTri s_xfq_tris[XF_QUEUE_MAX];
static int s_xfq_n;
static long s_xfq_px;

/* GPU path: the batch's triangles, as nv2a_gpu draws them. */
static Nv2aGpuVertex *s_gv;
static uint32_t s_gv_n, s_gv_cap;
/* When nonzero, s_gv is drawn through these indices (fast_assemble: every
 * distinct vertex sent once, three indices a triangle) rather than in
 * order. */
static uint32_t *s_gi;
static uint32_t s_gi_n, s_gi_cap;
/* The GPU runs this batch's vertex program (nv2a_gpu_draw_program): its
 * distinct vertices' inputs are in s_vin, nused float4s each, and s_gi
 * holds the triangles as indices into them. */
static int s_gvs, s_gvs_check;
static float (*s_vin)[4];
static uint32_t s_vin_cap, s_vin_nused, s_vin_n;
static uint32_t s_vin_slot[16];
static float s_xf_o[3];             /* (defined with the viewport, below) */
static Nv2aVshOutput *s_u_out;       /* (with vs_range, below) */
static uint32_t s_u_used;            /* (with vs_range, below) */

static void gpu_push(const Nv2aVshOutput *v)
{
    Nv2aGpuVertex *o;
    if (s_gv_n == s_gv_cap) {
        uint32_t cap = s_gv_cap ? s_gv_cap * 2 : 3 * 4096;
        Nv2aGpuVertex *p = (Nv2aGpuVertex *)realloc(s_gv, (size_t)cap * sizeof *p);
        if (!p)
            return;
        s_gv = p;
        s_gv_cap = cap;
    }
    o = &s_gv[s_gv_n++];
    memcpy(o->pos, v->pos, sizeof o->pos);
    memcpy(o->d0, v->d0, sizeof o->d0);
    memcpy(o->d1, v->d1, sizeof o->d1);
    o->fog[0] = fog_factor(v->fog[0]);
    o->fog[1] = o->fog[2] = o->fog[3] = 0.0f;
    memcpy(o->tex, v->tex, sizeof o->tex);
}

/* The colour surface being drawn into, as nv2a_gpu sees it. 0: none usable
 * (no surface, or one the software path would also refuse). */
static int gpu_surface_desc(Nv2aGpuSurface *d)
{
    uint32_t bpp = surface_bpp(), base;
    if ((bpp != 2 && bpp != 4) || !s_gpu.color_offset || !s_gpu.pitch)
        return 0;
    base = dma_resolve(s_gpu.color_offset);
    surface_swizzle_update();
    memset(d, 0, sizeof *d);
    d->va = base;
    d->bpp = bpp;
    if (s_swz_on) {
        d->swizzled = 1;
        d->width = 1u << ((s_gpu.format >> 16) & 0xF);
        d->height = 1u << ((s_gpu.format >> 24) & 0xF);
        d->pitch = d->width * bpp;
    } else {
        d->pitch = s_gpu.pitch;
        d->width = s_gpu.pitch / bpp;
        d->height = s_gpu.clip_y + s_gpu.clip_h;
    }
    if (!d->width || !d->height
        || surface_hits_image(base, d->swizzled ? d->pitch * d->height
                                                : (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch))
        return 0;
    return 1;
}

/* RECOMP_FLUSH_PROF=1: TSC cycles per flushed batch in each part of
 * gpu_batch_flush (state, textures, the GPU call, the tail), printed with the
 * RECOMP_GPU_STATS line. */
static int s_fp_on = -1;
static uint64_t s_fp[4], s_fp_t, s_fp_n;
#define FP_MARK(k) do { if (s_fp_on > 0) { uint64_t _t = __rdtsc(); \
    s_fp[k] += _t - s_fp_t; s_fp_t = _t; } } while (0)

void nv2a_pb_flush_prof_report(void)
{
    if (s_fp_on <= 0 || !s_fp_n)
        return;
    fprintf(stderr, "[FLUSH-PROF] cycles/batch over %llu batches: state %llu"
            " textures %llu gpu-call %llu tail %llu\n",
            (unsigned long long)s_fp_n, (unsigned long long)(s_fp[0] / s_fp_n),
            (unsigned long long)(s_fp[1] / s_fp_n),
            (unsigned long long)(s_fp[2] / s_fp_n),
            (unsigned long long)(s_fp[3] / s_fp_n));
    memset(s_fp, 0, sizeof s_fp);
    s_fp_n = 0;
}

/* RECOMP_MESH_DUMP=<dir>: every distinct vertex-shader batch of 100+ triangles is written once as
 * <dir>\m<hash>_<verts>v_<tris>t.bin (+ .obj for a look in Blender). The .bin: "MSH1", verts, tris,
 * attribute mask, shader length, texture hash (u64) + its size, c[0..191] as floats, then per vertex
 * every used attribute as 4 floats (position v0, blend weights, normal v2, uv v9 ...), then the
 * triangle indices (u32). Where a character is: whatever has weights among its attributes. */
static void mesh_dump_batch(const Nv2aGpuState *st)
{
    static int state = -1;
    static char dir[260];
    static uint64_t seen[4096];
    static int files;
    uint32_t j, a, nattr = 0, nins = 0, ntri, slot = 0xFFFFFFFFu;
    uint64_t h = 0xCBF29CE484222325ull, th = 0;
    char path[320];
    FILE *f;
    const float (*cst)[4];
    uint32_t cver;

    static unsigned snap_n;
    static DWORD snap_until;
    static int snap_key;
    int snapping = 0;

    if (state < 0) {
        const char *e = getenv("RECOMP_MESH_DUMP");
        state = e && *e && *e != '0';
        if (state) {
            snprintf(dir, sizeof dir, "%s", strlen(e) > 1 ? e : "mesh_dump");
            CreateDirectoryA(dir, NULL);
            fprintf(stderr, "[MESH] dumping batches to %s\n", dir);
        } else if ((e = getenv("RECOMP_MESH_SNAP")) != NULL && *e) {
            /* RECOMP_MESH_SNAP=<dir>: Pause/Break writes every batch of 60+ triangles of the frames drawn in the
             * next 0.4 s (no once-only filter), files s<press>_<n>_...: to look at the bone matrices of a body */
            state = 2;
            snprintf(dir, sizeof dir, "%s", e);
            CreateDirectoryA(dir, NULL);
            fprintf(stderr, "[MESH] snapshot mode, Pause/Break writes to %s\n", dir);
        }
    }
    if (state == 2) {
        int k = (GetAsyncKeyState(VK_PAUSE) & 0x8000) != 0;
        if (k && !snap_key) {
            snap_until = GetTickCount() + 400u;
            snap_n++;
            files = 0;
            fprintf(stderr, "[MESH] snapshot %u\n", snap_n);
        }
        snap_key = k;
        snapping = GetTickCount() < snap_until;
        if (!snapping)
            return;
    }
    ntri = s_gi_n / 3;
    if (snapping ? (ntri < 60 || !s_vin_n || files >= 400)
                 : (state != 1 || ntri < 100 || !s_vin_n || files >= 700))
        return;
    for (j = 0; j < s_vin_n && j < 64; j++) {
        const float *p = s_vin[(size_t)j * s_vin_nused + s_vin_slot[0]];
        uint32_t u[3];
        memcpy(u, p, 12);
        h = (h ^ u[0]) * 0x100000001B3ull;
        h = (h ^ u[1]) * 0x100000001B3ull;
        h = (h ^ u[2]) * 0x100000001B3ull;
    }
    h = (h ^ s_vin_n) * 0x100000001B3ull;
    h = (h ^ ntri) * 0x100000001B3ull;
    if (!snapping) {
        uint32_t k = (uint32_t)(h ^ (h >> 32)) & 4095u;
        while (seen[k]) {
            if (seen[k] == (h | 1ull))
                return;
            k = (k + 1) & 4095u;
        }
        seen[k] = h | 1ull;
    }
    files++;
    nv2a_vsh_program(&nins, &cver);
    cst = nv2a_vsh_constants(&cver);
    if (st->tex[0].valid) {
        slot = st->tex[0].slot;
        if (slot < TEXDEC_SLOTS)
            th = s_texdec_tab[slot].hash;
    }
    for (a = 0; a < 16; a++)
        if (s_u_used & (1u << a))
            nattr++;
    if (snapping)
        snprintf(path, sizeof path, "%s\\s%u_%03d_m%08x_%uv_%ut.bin", dir, snap_n, files, (uint32_t)(h >> 32), s_vin_n,
                 ntri);
    else
        snprintf(path, sizeof path, "%s\\m%08x_%uv_%ut.bin", dir, (uint32_t)(h >> 32), s_vin_n, ntri);
    f = fopen(path, "wb");
    if (!f)
        return;
    {
        uint32_t hd[6] = { 0x3148534Du, s_vin_n, ntri, s_u_used, nins, 0 };
        uint32_t tw = st->tex[0].valid ? st->tex[0].lv_w[0] : 0, tH = st->tex[0].valid ? st->tex[0].lv_h[0] : 0;
        hd[5] = nattr;
        fwrite(hd, 4, 6, f);
        fwrite(&th, 8, 1, f);
        fwrite(&tw, 4, 1, f);
        fwrite(&tH, 4, 1, f);
        fwrite(cst, 16, NV2A_VSH_CONSTANTS, f);
        for (j = 0; j < s_vin_n; j++)
            for (a = 0; a < 16; a++)
                if (s_u_used & (1u << a))
                    fwrite(s_vin[(size_t)j * s_vin_nused + s_vin_slot[a]], 4, 4, f);
        for (j = 0; j < ntri * 3; j++) {
            uint32_t ix = s_gi[j] < s_vin_n ? s_gi[j] : 0;
            fwrite(&ix, 4, 1, f);
        }
    }
    fclose(f);
    snprintf(path + strlen(path) - 4, 8, ".obj");
    f = fopen(path, "w");
    if (f) {
        int has_uv = (s_u_used & (1u << 9)) != 0, has_n = (s_u_used & (1u << 2)) != 0;
        for (j = 0; j < s_vin_n; j++) {
            const float *p = s_vin[(size_t)j * s_vin_nused + s_vin_slot[0]];
            fprintf(f, "v %g %g %g\n", p[0], p[1], p[2]);
        }
        if (has_uv)
            for (j = 0; j < s_vin_n; j++) {
                const float *p = s_vin[(size_t)j * s_vin_nused + s_vin_slot[9]];
                fprintf(f, "vt %g %g\n", p[0], 1.0f - p[1]);
            }
        if (has_n)
            for (j = 0; j < s_vin_n; j++) {
                const float *p = s_vin[(size_t)j * s_vin_nused + s_vin_slot[2]];
                fprintf(f, "vn %g %g %g\n", p[0], p[1], p[2]);
            }
        for (j = 0; j < ntri * 3; j += 3) {
            uint32_t i0 = s_gi[j] + 1, i1 = s_gi[j + 1] + 1, i2 = s_gi[j + 2] + 1;
            if (has_uv && has_n)
                fprintf(f, "f %u/%u/%u %u/%u/%u %u/%u/%u\n", i0, i0, i0, i1, i1, i1, i2, i2, i2);
            else if (has_uv)
                fprintf(f, "f %u/%u %u/%u %u/%u\n", i0, i0, i1, i1, i2, i2);
            else
                fprintf(f, "f %u %u %u\n", i0, i1, i2);
        }
        fclose(f);
    }
    fprintf(stderr, "[MESH] %uv %ut attrs 0x%04x shader %u ops tex %016llx %ux%u prim %u -> %s\n", s_vin_n, ntri,
            s_u_used, nins, (unsigned long long)th, st->tex[0].valid ? st->tex[0].lv_w[0] : 0,
            st->tex[0].valid ? st->tex[0].lv_h[0] : 0, s_gpu.prim, path);
}

/* RECOMP_VSH_PROBE=1 (third-person research): the first 3 distinct vertex programs used by skinned character batches (attribute mask 0x1f,
 * 100+ triangles) are disassembled to the log with constant rows 0..95 of their first draw, so the bone matrix layout and where the
 * view-projection enters can be read. Lines start with [VSHPROBE]. */
static void vsh_probe(void)
{
    static int on = -1;
    static uint32_t seen[8], nseen;
    uint32_t nins, ver, cv, i, r;
    const float (*cst)[4];
    if (on < 0) {
        const char *e = getenv("RECOMP_VSH_PROBE");
        on = e && *e == '1';
    }
    if (!on || s_u_used != 0x1Fu || s_gi_n < 300 || !s_vin_n || nseen >= 3)
        return;
    nv2a_vsh_program(&nins, &ver);
    for (i = 0; i < nseen; i++)
        if (seen[i] == ver)
            return;
    seen[nseen++] = ver;
    cst = nv2a_vsh_constants(&cv);
    fprintf(stderr, "[VSHPROBE] program v%u, %u instructions, %u vertices, %u tris, bone attr4 of vertex 0 = %g\n", ver, nins, s_vin_n,
            s_gi_n / 3, (double)s_vin[(size_t)0 * s_vin_nused + s_vin_slot[4]][0]);
    nv2a_vsh_dump_current();
    for (r = 0; r < 96; r++)
        fprintf(stderr, "[VSHPROBE] c[%u] %g %g %g %g\n", r, (double)cst[r][0], (double)cst[r][1], (double)cst[r][2], (double)cst[r][3]);
}

/* RECOMP_HUDPROBE=1 (ultrawide research): one [HUDPROBE] line per distinct (vertex program, texture, depth / blend state, attribute 0
 * shape) of the GPU-vertex-program batches while a wide gameplay picture is on: which programs draw the HUD, and what screen
 * range their input positions span (screen pixels 0..640 x 0..480 for a pre-transformed HUD vertex). Capped at 600 lines. */
static void hud_probe(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    static int on = -1;
    static uint64_t seen[1024];
    static uint32_t lines;
    uint64_t h = 0xCBF29CE484222325ull, th = 0;
    uint32_t j, k, slot;
    float lo[3], hi[3];
    if (on < 0) {
        const char *e = getenv("RECOMP_HUDPROBE");
        on = e && *e == '1';
    }
    if (!on || lines >= 600 || !s_vin_n || !pg->prog || recomp_present_aspect(0.0f) <= 0.0f)
        return;
    for (j = 0; j < pg->nins * 4u && j < 136u * 4u; j++)
        h = (h ^ ((const uint32_t *)pg->prog)[j]) * 0x100000001B3ull;
    if (st->tex[0].valid) {
        slot = st->tex[0].slot;
        if (slot < TEXDEC_SLOTS)
            th = s_texdec_tab[slot].hash;
    }
    for (k = 0; k < 3; k++) {
        lo[k] = 1e30f;
        hi[k] = -1e30f;
    }
    for (j = 0; j < s_vin_n; j++) {
        const float *p = s_vin[(size_t)j * s_vin_nused + s_vin_slot[0]];
        for (k = 0; k < 3; k++) {
            if (p[k] < lo[k]) lo[k] = p[k];
            if (p[k] > hi[k]) hi[k] = p[k];
        }
    }
    {
        uint64_t key = h ^ (th * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)st->rs.depth_test_enable << 1) ^ ((uint64_t)st->rs.blend_enable << 2)
                     ^ ((uint64_t)(hi[0] - lo[0] > 400.0f) << 3) ^ ((uint64_t)(hi[0] <= 700.0f && lo[0] >= -50.0f) << 4)
                     ^ ((uint64_t)s_u_used << 8);
        uint32_t i = (uint32_t)(key ^ (key >> 32)) & 1023u;
        while (seen[i]) {
            if (seen[i] == (key | 1ull))
                return;
            i = (i + 1) & 1023u;
        }
        seen[i] = key | 1ull;
    }
    lines++;
    fprintf(stderr, "[HUDPROBE] prog %08x %uins verts %u tris %u attrs %04x tex %016llx %ux%u zt %u zw %u blend %u pos0 x %.1f..%.1f y %.1f..%.1f z %.2f..%.2f xf %u"
                    " surf %ux%u\n",
            (uint32_t)(h >> 32), pg->nins, s_vin_n, s_gi_n / 3, s_u_used, (unsigned long long)th,
            st->tex[0].valid && st->tex[0].lv_w ? st->tex[0].lv_w[0] : 0, st->tex[0].valid && st->tex[0].lv_h ? st->tex[0].lv_h[0] : 0,
            st->rs.depth_test_enable, st->rs.depth_write,
            st->rs.blend_enable, (double)lo[0], (double)hi[0], (double)lo[1], (double)hi[1], (double)lo[2], (double)hi[2], s_gpu.xf_mode,
            s_gpu.clip_w, s_gpu.clip_h);
}

/* ULTRAWIDE HUD (found with RECOMP_HUDPROBE on European Assault): the HUD is drawn by two small vertex programs on the 640x480 frame.
 *   867f4f50 (9 instructions, attributes 0x209): sprites whose input positions are screen pixels at constant z = 1.0 with depth test and
 *            write on; the same program also draws particles and billboards in world space (depth write off, other z), which are left alone.
 *   b4ff95b4 (3 instructions): the pre-transformed pass-through (text and the like, z at the far end).
 * In a wide gameplay picture their x is pulled toward the centre by (16:9) / aspect, so the HUD keeps the 16:9 shape (and the game's own
 * anamorphic look) instead of stretching across the whole width. The shader leaves vertices on the picture's edges, so full-screen
 * quads (fades, tints) still cover everything. 0 = not a HUD batch / no wide picture. */
static float hud_batch_k(const Nv2aGpuState *st, Nv2aGpuProgram *pg, float *shift)
{
    uint64_t h = 0xCBF29CE484222325ull;
    uint32_t j, ph;
    float k;
    *shift = 0.0f;
    pg->hud_anchor_x=0;
    pg->scope_mask=0;
    if ((pg->nins != 9 && pg->nins != 3) || !pg->prog || !s_vin_n)
        return 0.0f;
    k = recomp_wide_hud_k();
    if (k == 0.0f)
        return 0.0f;
    float height = s_gpu.clip_h / (s_gpu.aa_sy > 1.0f ? s_gpu.aa_sy : 1.0f);
    float width=s_gpu.clip_w / (s_gpu.aa_sx > 1.0f ? s_gpu.aa_sx : 1.0f);
    int quarter=k<0 && width>=318 && width<=322;
    if ((!quarter && width!=640) || (k<0 ? (height<236 || height>242) : height!=480))
        return 0.0f;
    for (j = 0; j < pg->nins * 4u; j++)
        h = (h ^ ((const uint32_t *)pg->prog)[j]) * 0x100000001B3ull;
    ph = (uint32_t)(h >> 32);
    if (ph == 0x867f4f50u) {
        if (!st->rs.depth_test_enable || !st->rs.depth_write)
            return 0.0f;
        for (j = 0; j < s_vin_n; j++) {
            float z = s_vin[(size_t)j * s_vin_nused + s_vin_slot[0]][2];
            if (z < 0.99f || z > 1.01f)
                return 0.0f;
        }
    } else if (ph != 0xb4ff95b4u) {
        return 0.0f;
    }
    if (k < 0.0f) {
        /* The viewport expands by two after the vertex shader. Restore
         * the original 640x480 pixel spacing and the campaign safe area
         * (48,36) on all four sides, keeping each batch rigid. */
        float l=1e30f,r=-1e30f,t=1e30f,b=-1e30f;
        for (j=0;j<s_vin_n;j++) {
            const float *p=s_vin[(size_t)j*s_vin_nused+s_vin_slot[0]];
            if (p[0]<l) l=p[0];
            if (p[0]>r) r=p[0];
            if (p[1]<t) t=p[1];
            if (p[1]>b) b=p[1];
        }
        float base=s_gpu.clip_y>120 ? 240.f : 0.f;
        float side=s_gpu.clip_x>160 ? 320.f : 0.f;
        int absolute=ph==0xb4ff95b4u;
        float y=(t+b)*.5f-(absolute ? base : 0);
        float x=(l+r)*.5f-(absolute ? side : 0);
        /* The scope may be submitted as separate quadrants. Give all
         * tiles a common optical centre in campaign 640x480 space. The
         * ordinary HUD path anchors each tile separately, and the full
         * screen exclusion previously stretched the tall ones. */
        extern volatile int g_mkb_scoped;
        if (g_mkb_scoped && r-l>=width*.2f && b-t>=60.f &&
            fabsf(x-width*.5f)<=(r-l)*.5f+2.f && fabsf(y-120.f)<=(b-t)*.5f+2.f) {
            pg->scope_mask=1;
            pg->hud_anchor_x=side+width*.5f;
            *shift=base+120.f;
            /* Quarter views expand equally on both axes. Half views
             * double only Y. Retain the same 16:10 adjustment as SP. */
            return quarter ? 2.f*k : k;
        }
        if (b-t>160 || r-l>width-4) return 0;
        /* A tall centered reticle is not the lower corner compass.
         * Keep it fixed on both axes for every viewport. */
        int reticle=fabsf(x-width*.5f)<40.f && fabsf(y-120.f)<22.f;
        int dial=!reticle && b-t>55 && y>118;
        *shift=base+(y<80 ? (base ? 36.f : 0.f) :
                     y>142 || dial ? (base ? 240.f : 204.f) : 120.f);
        if (quarter) {
            int center=reticle || (y>=80 && y<=142 && !dial && x>120 && x<200);
            pg->hud_anchor_x=side+(center ? 160.f :
                x<(side ? 136.f : 184.f) ? (side ? 48.f : 0.f) : (side ? 320.f : 272.f));
        }
        return k;
    }
    {   /* the whole batch moves as one piece (text and icons keep their own proportions): to the left edge, the right edge, or stays
         * in the middle, by where the batch's centre is */
        float lo = 1e30f, hi = -1e30f, c, l, r, t;
        for (j = 0; j < s_vin_n; j++) {
            float x = s_vin[(size_t)j * s_vin_nused + s_vin_slot[0]][0];
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        if (hi > lo + 0.01f) {
            c = (lo + hi) * 0.5f / 640.0f;
            t = (c - 0.35f) / 0.10f; t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t; l = 1.0f - t * t * (3.0f - 2.0f * t);
            t = (c - 0.55f) / 0.10f; t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t; r = t * t * (3.0f - 2.0f * t);
            *shift = (1.0f - k) * 0.5f * (r - l);
        }
    }
    return k;
}

/* WEAPON LIGHTING: is this program draw one of the first-person weapon's? Between the weapon pass markers, opaque and depth-tested
 * with a texture, and not a HUD batch. A [WPN] line a second (RECOMP_WPN_LOG=1) says how many draws were inside the markers and
 * how many were not, and the first distinct (program, texture) pairs inside are listed: if the markers are in the right place the
 * inside count is small and steady and the pairs are the gun and the hands. */
static uint32_t wf_in, wf_cand, wf_el, wf_bad;     /* this frame: draws inside the weapon markers, weapon-like ones, lit ones, why not lit */
static uint32_t wf_calls, wf_out_cand;             /* this frame: all program draws, weapon-like ones outside the markers */

/* Called at every flip (nv2a_gpu.c wpn_tick): a frame where the weapon was lit before and now is not, or where only some of its draws
 * were lit, is a blink. The first 80 are logged with the draw counts and the reasons (bit 0 no depth test, 1 no depth write, 2 no
 * texture, 3 texture is a surface, 4 HUD batch), then a summary every 10 s. Always on, nothing is done unless the weapon lighting is on. */
void nv2a_gpu_weapon_frame_end(void)
{
    static uint32_t prev_marks, prev_el, prev_cand, frames, blinks, tot_frames, tot_blinks, lines;
    static time_t last;
    uint32_t begun = g_wpn_marks - prev_marks;
    int blink;
    prev_marks = g_wpn_marks;
    if (nv2a_gpu_weapon_level() <= 0) {
        wf_in = wf_cand = wf_el = wf_bad = wf_calls = wf_out_cand = 0;
        prev_el = prev_cand = 0;
        return;
    }
    frames++;
    blink = (prev_cand > 0 && wf_cand == 0) || (wf_cand > 0 && wf_el < wf_cand) || (prev_el > 0 && begun == 0);
    if (blink) {
        blinks++;
        if (lines < 80) {
            lines++;
            fprintf(stderr, "[WPNBLINK] #%u begins %u inside %u weapon-like %u lit %u (previous frame: %u / %u) reasons %x; program draws %u, weapon-like outside %u\n",
                    blinks, begun, wf_in, wf_cand, wf_el, prev_cand, prev_el, wf_bad, wf_calls, wf_out_cand);
        }
    }
    prev_el = wf_el;
    prev_cand = wf_cand;
    wf_in = wf_cand = wf_el = wf_bad = wf_calls = wf_out_cand = 0;
    {
        time_t now = time(NULL);
        if (now - last >= 10) {
            if (last && blinks)
                fprintf(stderr, "[WPNBLINK] last 10 s: %u frames, %u blinks\n", frames, blinks);
            last = now;
            tot_frames += frames;
            tot_blinks += blinks;
            frames = blinks = 0;
        }
    }
    (void)tot_frames;
    (void)tot_blinks;
}

static int wpn_batch(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    static int log_on = -1;
    static uint32_t n_in, n_el, n_out, n_marks_seen, lines;
    static uint64_t seen[256];
    static time_t last;
    int el;
    if (log_on < 0) {
        const char *e = getenv("RECOMP_WPN_LOG");
        log_on = e && *e == '1';
    }
    /* The bracket holds more than the gun (the first log showed HUD sprites, billboards and a full-screen render-target copy inside
     * it, the weapon's own draws are blended with the blend on): so the weapon is the skinned mesh program (34 instructions,
     * attributes 0x1F, the same one soldiers use) that writes depth. */
    el = g_nv_wpn_pass && nv2a_gpu_weapon_level() > 0 && pg->nins == 34 && s_u_used == 0x1Fu && st->rs.depth_test_enable
         && st->rs.depth_write && st->tex[0].valid && !st->tex[0].from_surface && pg->hud_k <= 0.0f;
    if (nv2a_gpu_weapon_level() > 0) {
        wf_calls++;
        if (!g_nv_wpn_pass && pg->nins == 34 && s_u_used == 0x1Fu && st->rs.depth_write)
            wf_out_cand++;
    }
    if (g_nv_wpn_pass && nv2a_gpu_weapon_level() > 0) {         /* per-frame counts for the blink detector (nv2a_gpu_weapon_frame_end) */
        wf_in++;
        if (pg->nins == 34 && s_u_used == 0x1Fu) {
            wf_cand++;
            if (el)
                wf_el++;
            else
                wf_bad |= (uint32_t)(!st->rs.depth_test_enable) | ((uint32_t)(!st->rs.depth_write) << 1) | ((uint32_t)(!st->tex[0].valid) << 2)
                          | ((uint32_t)(st->tex[0].from_surface != 0) << 3) | ((uint32_t)(pg->hud_k > 0.0f) << 4);
        }
    }
    if (log_on) {
        time_t now = time(NULL);
        if (g_nv_wpn_pass) {
            n_in++;
            if (el)
                n_el++;
            if (lines < 80) {
                uint64_t h = 0xCBF29CE484222325ull, th = 0, key;
                uint32_t j, i;
                for (j = 0; j < pg->nins * 4u && j < 136u * 4u; j++)
                    h = (h ^ ((const uint32_t *)pg->prog)[j]) * 0x100000001B3ull;
                if (st->tex[0].valid && st->tex[0].slot < TEXDEC_SLOTS)
                    th = s_texdec_tab[st->tex[0].slot].hash;
                key = h ^ (th * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)st->rs.blend_enable << 1) ^ ((uint64_t)s_u_used << 8);
                i = (uint32_t)(key ^ (key >> 32)) & 255u;
                while (seen[i] && seen[i] != (key | 1ull))
                    i = (i + 1) & 255u;
                if (!seen[i]) {
                    seen[i] = key | 1ull;
                    lines++;
                    fprintf(stderr, "[WPN] inside: prog %08x %uins attrs %04x tex %016llx %ux%u blend %u (%x/%x) zt %u zw %u verts %u tris %u eligible %d\n",
                            (uint32_t)(h >> 32), pg->nins, s_u_used, (unsigned long long)th,
                            st->tex[0].lv_w ? st->tex[0].lv_w[0] : 0, st->tex[0].lv_h ? st->tex[0].lv_h[0] : 0, st->rs.blend_enable,
                            st->rs.blend_src, st->rs.blend_dst, st->rs.depth_test_enable, st->rs.depth_write, s_vin_n, s_gi_n / 3, el);
                }
            }
        } else
            n_out++;
        if (now != last) {
            last = now;
            float th, tv;
            nv2a_gpu_weapon_get_tan(&th, &tv);
            fprintf(stderr, "[WPN] level %d markers %u (+%u) draws inside %u eligible %u outside %u tan %.3f %.3f\n", nv2a_gpu_weapon_level(),
                    g_wpn_marks, g_wpn_marks - n_marks_seen, n_in, n_el, n_out, (double)th, (double)tv);
            n_marks_seen = g_wpn_marks;
            n_in = n_el = n_out = 0;
        }
    }
    return el;
}

/* GHOST BODY (third person, last build). In single player the player has no body, so one is drawn from a soldier's meshes, kept in a cache.
 *   Cache   One soldier who stands upright and still for half a second, 1..15 m away: every skinned body batch of his that frame (same
 *           feet position, attribute mask 0x1F, 34-op program, pure-yaw object matrix) is copied: vertices, indices, the program, the render
 *           state with the combiner and the texture decodes, and his bone matrices c[0..55] = the frozen idle pose. Always the same man.
 *           A key (Numpad .) throws him away and takes another type.
 *   Math    What the program reads (decoded from the vertex program and the dumps): c[0..55] 14 bone matrices (object-local, 3x4),
 *           c[160..163] the plain view V, c[164..167] K = SP * V * A (object to clip), c[168..171] A (object to world: yaw + feet).
 *           Every soldier batch gives SP = K * A^-1 * V^-1 (projection + viewport: constant while the fov is). A body at A' with the view
 *           V_now is K' = SP * V_now * A'.
 *   Draw    Every frame, at the Nth draw whose view V has the third-person camera's eye (the main pass; shadow, reflection, sky and
 *           the first-person passes have other eyes), the cached batches are drawn at the player's feet with his heading: no soldier has
 *           to be on screen. Fallback while that finds nothing: right after a soldier body draw of the capture's pass (V of that draw).
 *   Takes   One loop of bone matrices of a MOVING soldier of the cached type (any speed above 0.6 m/s), per batch and time stamped. The
 *           copy plays it when the player moves, at the rate player speed / soldier speed (0.6..1.8); standing, or while no loop is
 *           recorded yet: the frozen idle pose. A live soldier's pose is never used.
 * Texture decodes of the cache are checked each draw (slot + version): a stale one throws the cache away and a soldier is captured again.
 * g_nv_ghost is written by the game side (recomp_manual.c third_view); its mirror there must have the same fields. */
typedef struct {
    int on;
    uint32_t frame;             /* the game's frame counter: one per main view update */
    float pos[3];               /* the player's feet */
    float yaw;                  /* world heading of the camera (radians, atan2(y, x)) */
    int yawk;                   /* which model axis is "forward": heading - yawk * 90 degrees */
    float speed;                /* the player's ground speed, m/s over the last quarter second */
    float eyeh;                 /* eye height above the feet (stance) */
    int cycle;                  /* raised by a key: the next soldier type */
    float eye[3];               /* the third-person camera's eye, world */
    int fp;                     /* first-person body: no loop playback, head and arms hidden, shifted back, hidden when crouched */
    float back;                 /* first-person body: metres behind the feet position (along the heading) */
} NvGhost;
NvGhost g_nv_ghost;

#define GH_MAXB 8
#define GH_FR 150
#define GH_EYE_DRAW 30          /* the draw (of the main pass) after which the body is drawn */
typedef struct { double t; float pal[224]; } GhSample;
static GhSample gh_smp[GH_MAXB][GH_FR];
static int gh_sn[GH_MAXB];
static struct { int ready, rec; double t0, tlast, spd_sum; int spd_n; } gh_take;
typedef struct {
    uint64_t hash;
    uint32_t vin_n, nused, slot[16], gi_n, nins, prog_ver;
    float *vin;
    uint32_t *gi;
    uint32_t prog[40][4];
    Nv2aGpuState st;
    Nv2aRcProg rcp;
    float pal[224];             /* c[0..55] when captured: the frozen idle pose */
} GhBatch;
static GhBatch gh_b[GH_MAXB];
static int gh_bn, gh_cache_ok, gh_capturing, gh_cap_ei = -1;
static uint32_t gh_cap_frame, gh_cva, gh_cw, gh_ch;
static float gh_cap_pos[3];
static uint64_t gh_ban[GH_MAXB * 4];
static int gh_ban_n;
static float gh_sp[16], gh_sp_drift;
static int gh_sp_ok;
static float gh_base[192][4];   /* the constants of the last soldier batch: lighting and the rest */
static uint32_t gh_drawn_frame = 0xFFFFFFFFu, gh_eye_frame;
static double gh_ft;
typedef struct {
    float pos[3], ppos[3];
    double ppos_t, still_t;
    uint32_t frame;
    float spd;
    int used, have, rej;
} GhNpc;
static GhNpc gh_npc[24];

static double gh_now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER n;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    return (double)n.QuadPart / (double)f.QuadPart;
}

static void gh_m4mul(float o[16], const float a[16], const float b[16])
{
    float t[16];
    int r, c, k;
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++) {
            float s = 0.0f;
            for (k = 0; k < 4; k++)
                s += a[r * 4 + k] * b[k * 4 + c];
            t[r * 4 + c] = s;
        }
    memcpy(o, t, sizeof t);
}

/* inverse of an affine 4x4 (bottom row 0 0 0 1): 0 if the 3x3 is singular */
static int gh_m4inv(float o[16], const float m[16])
{
    float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g), id, r[9];
    int j;
    if (fabsf(det) < 1e-6f)
        return 0;
    id = 1.0f / det;
    r[0] = (e * i - f * h) * id;  r[1] = (c * h - b * i) * id;  r[2] = (b * f - c * e) * id;
    r[3] = (f * g - d * i) * id;  r[4] = (a * i - c * g) * id;  r[5] = (c * d - a * f) * id;
    r[6] = (d * h - e * g) * id;  r[7] = (b * g - a * h) * id;  r[8] = (a * e - b * d) * id;
    for (j = 0; j < 3; j++) {
        o[j * 4 + 0] = r[j * 3 + 0]; o[j * 4 + 1] = r[j * 3 + 1]; o[j * 4 + 2] = r[j * 3 + 2];
        o[j * 4 + 3] = -(r[j * 3 + 0] * m[3] + r[j * 3 + 1] * m[7] + r[j * 3 + 2] * m[11]);
    }
    o[12] = o[13] = o[14] = 0.0f; o[15] = 1.0f;
    return 1;
}

static void gh_take_reset(void)
{
    memset(gh_sn, 0, sizeof gh_sn);
    gh_take.ready = 0;
    gh_take.rec = -1;
    gh_take.t0 = gh_take.tlast = gh_take.spd_sum = 0.0;
    gh_take.spd_n = 0;
}

static void gh_free_cache(void)
{
    int i;
    for (i = 0; i < GH_MAXB; i++) {
        free(gh_b[i].vin);
        free(gh_b[i].gi);
        gh_b[i].vin = NULL;
        gh_b[i].gi = NULL;
    }
    gh_bn = 0;
    gh_cache_ok = 0;
    gh_capturing = 0;
    gh_take_reset();
}

/* The batch's name, as the mesh dump hashes it (first 64 vertices' positions + vertex count + triangle count). */
static uint64_t gh_hash(const Nv2aGpuProgram *pg, uint32_t vin_n, uint32_t gi_n)
{
    uint64_t hh = 0xCBF29CE484222325ull;
    uint32_t i;
    for (i = 0; i < vin_n && i < 64; i++) {
        const float *p = pg->vin[(size_t)i * pg->nused + pg->slot[0]];
        uint32_t u[3];
        memcpy(u, p, 12);
        hh = (hh ^ u[0]) * 0x100000001B3ull; hh = (hh ^ u[1]) * 0x100000001B3ull; hh = (hh ^ u[2]) * 0x100000001B3ull;
    }
    hh = (hh ^ vin_n) * 0x100000001B3ull;
    hh = (hh ^ (gi_n / 3)) * 0x100000001B3ull;
    return hh;
}

/* Height of the cached body in its frozen pose: the vertices skinned by their bone, the spread along the object's up axis. A man who
 * lies on the ground (a corpse stands still for ever) is a few tenths of a metre, an upright one 1.5 m and more. */
static float gh_height(void)
{
    float zmin = 1e30f, zmax = -1e30f;
    int i;
    for (i = 0; i < gh_bn; i++) {
        const GhBatch *b = &gh_b[i];
        uint32_t v;
        for (v = 0; v < b->vin_n; v++) {
            const float *p = b->vin + ((size_t)v * b->nused + b->slot[0]) * 4;
            const float *bi = b->vin + ((size_t)v * b->nused + b->slot[4]) * 4;
            int row = (int)(bi[0] + 96.5f);
            const float *m;
            float z;
            if (row < 0 || row > 53)
                continue;
            m = b->pal + (row + 2) * 4;
            z = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
            if (z < zmin) zmin = z;
            if (z > zmax) zmax = z;
        }
    }
    return zmax > zmin ? zmax - zmin : 0.0f;
}

/* First-person body, made once per capture from the frozen pose (object space, feet = lowest vertex):
 *   gh_auto_k  which model axis is "forward" (k * 90 degrees, 0 = +x, 1 = +y, 2 = -x, 3 = -y): the legs spread more sideways than
 *              front to back, and the boots reach forward of the calves.
 *   gh_cut     bones to hide: per batch and bone (row / 4), a bone whose vertices sit high (head, helmet) or far from the body's
 *              vertical axis at chest height (arms). His own sleeves and hands are drawn by the game. */
static uint8_t gh_cut[GH_MAXB][16];
static int gh_auto_k = 1;

static int gh_skin(const GhBatch *b, uint32_t v, float o[3])
{
    const float *p = b->vin + ((size_t)v * b->nused + b->slot[0]) * 4;
    const float *bi = b->vin + ((size_t)v * b->nused + b->slot[4]) * 4;
    int row = (int)(bi[0] + 96.5f), k;
    if (row < 0 || row > 53)
        return -1;
    for (k = 0; k < 3; k++) {
        const float *m = b->pal + (row + k) * 4;
        o[k] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
    }
    return row;
}

static void gh_analyse(void)
{
    float zmin = 1e30f, zmax = -1e30f, h, o[3];
    double sx = 0, sy = 0, sxx = 0, syy = 0, nl = 0, cx = 0, cy = 0;
    double bs[GH_MAXB][16][4];
    int cnt[GH_MAXB][16], i, r;
    uint32_t v;
    memset(gh_cut, 0, sizeof gh_cut);
    memset(bs, 0, sizeof bs);
    memset(cnt, 0, sizeof cnt);
    for (i = 0; i < gh_bn; i++)
        for (v = 0; v < gh_b[i].vin_n; v++)
            if (gh_skin(&gh_b[i], v, o) >= 0) {
                if (o[2] < zmin) zmin = o[2];
                if (o[2] > zmax) zmax = o[2];
            }
    h = zmax - zmin;
    if (h < 1.0f)
        return;
    for (i = 0; i < gh_bn; i++)
        for (v = 0; v < gh_b[i].vin_n; v++) {
            float z;
            r = gh_skin(&gh_b[i], v, o);
            if (r < 0)
                continue;
            z = o[2] - zmin;
            if (z >= 0.12f * h && z <= 0.42f * h) {                 /* the legs: spread along each axis */
                sx += o[0]; sy += o[1]; sxx += (double)o[0] * o[0]; syy += (double)o[1] * o[1]; nl += 1.0;
            }
        }
    if (nl < 20.0)
        return;
    {
        double mx = sx / nl, my = sy / nl, vx = sxx / nl - mx * mx, vy = syy / nl - my * my, fb = 0, fc = 0, ncv = 0, nbv = 0, shift;
        int axis = vx > vy ? 1 : 0;                                  /* the smaller variance = front to back */
        cx = mx; cy = my;
        for (i = 0; i < gh_bn; i++)
            for (v = 0; v < gh_b[i].vin_n; v++) {
                float z;
                r = gh_skin(&gh_b[i], v, o);
                if (r < 0)
                    continue;
                z = o[2] - zmin;
                if (z < 0.06f * h) { fb += o[axis]; nbv += 1.0; }
                else if (z >= 0.15f * h && z <= 0.30f * h) { fc += o[axis]; ncv += 1.0; }
            }
        shift = (nbv > 0 && ncv > 0) ? fb / nbv - fc / ncv : 0.0;
        gh_auto_k = axis == 0 ? (shift >= 0 ? 0 : 2) : (shift >= 0 ? 1 : 3);
        fprintf(stderr, "[GHOST4] FP axes: leg variance x %.4f y %.4f -> forward axis %c, boot-calf shift %.3f m -> k %d | height %.2f, axis centre %.2f %.2f\n",
                vx, vy, axis ? 'y' : 'x', shift, gh_auto_k, (double)h, cx, cy);
    }
    for (i = 0; i < gh_bn; i++)
        for (v = 0; v < gh_b[i].vin_n; v++) {
            r = gh_skin(&gh_b[i], v, o);
            if (r < 0)
                continue;
            bs[i][r >> 2][0] += o[0]; bs[i][r >> 2][1] += o[1]; bs[i][r >> 2][2] += o[2] - zmin;
            cnt[i][r >> 2]++;
        }
    for (i = 0; i < gh_bn; i++)
        for (r = 0; r < 14; r++) {
            double n = cnt[i][r], mx, my, mz, rr;
            int cut;
            if (n <= 0)
                continue;
            mx = bs[i][r][0] / n; my = bs[i][r][1] / n; mz = bs[i][r][2] / n;
            rr = sqrt((mx - cx) * (mx - cx) + (my - cy) * (my - cy));
            cut = mz > 0.78 * h || (mz > 0.45 * h && rr > 0.17);
            gh_cut[i][r] = (uint8_t)cut;
            fprintf(stderr, "[GHOST4] FP bone batch %d row %d: %d verts, mean %.2f %.2f z %.2f (%.0f%% of height), r %.2f -> %s\n", i, r * 4, cnt[i][r],
                    mx, my, mz, 100.0 * mz / h, rr, cut ? "HIDE" : "keep");
        }
}

static void gh_cap_add(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n, uint64_t hh)
{
    GhBatch *b;
    int i, k;
    if (gh_bn >= GH_MAXB || pg->nins > 40 || !st->prog || vin_n > 40000 || pg->nused > 16)
        return;
    for (i = 0; i < gh_bn; i++)
        if (gh_b[i].hash == hh)
            return;
    for (k = 0; k < 4; k++)
        if (st->tex[k].valid && st->tex[k].from_surface)
            return;
    b = &gh_b[gh_bn];
    b->vin = (float *)malloc((size_t)vin_n * pg->nused * 16);
    b->gi = (uint32_t *)malloc((size_t)gi_n * 4);
    if (!b->vin || !b->gi) {
        free(b->vin);
        free(b->gi);
        b->vin = NULL;
        b->gi = NULL;
        return;
    }
    memcpy(b->vin, pg->vin, (size_t)vin_n * pg->nused * 16);
    memcpy(b->gi, gi, (size_t)gi_n * 4);
    b->hash = hh;
    b->vin_n = vin_n;
    b->nused = pg->nused;
    memcpy(b->slot, pg->slot, sizeof b->slot);
    b->gi_n = gi_n;
    b->nins = pg->nins;
    b->prog_ver = pg->prog_version;
    memcpy(b->prog, pg->prog, (size_t)pg->nins * 16);
    b->st = *st;
    b->rcp = *st->prog;
    b->st.prog = &b->rcp;
    memcpy(b->pal, pg->consts, sizeof b->pal);
    gh_bn++;
}

static void gh_finalize(void)
{
    float h = gh_bn >= 4 ? gh_height() : 0.0f;
    gh_capturing = 0;
    if (gh_bn >= 4 && h >= 1.35f) {
        gh_cache_ok = 1;
        fprintf(stderr, "[GHOST4] captured soldier %d: %d batches, height %.2f m, pass %ux%u\n", gh_cap_ei, gh_bn, (double)h, gh_cw, gh_ch);
        {
            int i;
            for (i = 0; i < gh_bn; i++)
                fprintf(stderr, "[GHOST4] batch %d: hash %016llX, %u verts, %u tris\n", i, (unsigned long long)gh_b[i].hash, gh_b[i].vin_n, gh_b[i].gi_n / 3);
        }
        gh_analyse();
    } else {
        fprintf(stderr, "[GHOST4] capture rejected (soldier %d): %d batches, height %.2f m\n", gh_cap_ei, gh_bn, (double)h);
        if (gh_cap_ei >= 0)
            gh_npc[gh_cap_ei].rej = 1;
        gh_free_cache();
    }
}

static uint32_t gh_n_drawn, gh_n_notrig, gh_n_texbad, gh_n_eyedraw, gh_n_soldierdraw, gh_n_eye_last;
static int gh_pmove, gh_play;
static int gh_pk[GH_MAXB];
static double gh_play_ph, gh_play_rate, gh_last_ft;
static int gh_last_cycle, gh_prev_cache_ok;

/* Once per game frame, at the first draw seen after the frame counter changed (any kind of draw). */
static void gh_frame_begin(void)
{
    double dt;
    float sp;
    int i2, s;
    if (gh_capturing && gh_cap_frame != g_nv_ghost.frame)
        gh_finalize();
    if (gh_prev_cache_ok && gh_drawn_frame != g_nv_ghost.frame - 1u && gh_last_ft > 0.0)
        gh_n_notrig++;
    gh_n_eye_last = 0;
    gh_ft = gh_now();
    dt = gh_last_ft > 0.0 ? gh_ft - gh_last_ft : 0.0;
    if (dt > 0.1) dt = 0.1;
    gh_last_ft = gh_ft;
    if (g_nv_ghost.cycle != gh_last_cycle) {                   /* key: throw this type away, take another */
        gh_last_cycle = g_nv_ghost.cycle;
        for (i2 = 0; i2 < gh_bn && gh_ban_n < GH_MAXB * 4; i2++)
            gh_ban[gh_ban_n++] = gh_b[i2].hash;
        if (gh_ban_n >= GH_MAXB * 4 - GH_MAXB)
            gh_ban_n = 0;
        gh_free_cache();
        fprintf(stderr, "[GHOST4] next soldier type\n");
    }
    gh_prev_cache_ok = gh_cache_ok;
    if (gh_take.rec >= 0 && !gh_take.ready) {                  /* a loop being recorded: the soldier is gone, or stopped for long */
        const GhNpc *rn = &gh_npc[gh_take.rec];
        if (!rn->used || g_nv_ghost.frame - rn->frame > 30u || gh_ft - gh_take.tlast > 1.5)
            gh_take_reset();
        else if (gh_take.tlast - gh_take.t0 >= 0.6) {
            int ok = 0;
            for (s = 0; s < gh_bn; s++)
                if (gh_sn[s] >= 2)
                    ok++;
            if (ok == gh_bn || (ok >= 1 && gh_take.tlast - gh_take.t0 >= 1.2)) {
                gh_take.ready = 1;
                fprintf(stderr, "[GHOST4] loop ready: %.2f s, soldier speed %.2f m/s, samples %d %d %d %d %d\n", gh_take.tlast - gh_take.t0,
                        gh_take.spd_n ? gh_take.spd_sum / gh_take.spd_n : 0.0, gh_sn[0], gh_sn[1], gh_sn[2], gh_sn[3], gh_sn[4]);
            }
        }
    }
    sp = g_nv_ghost.speed;                                      /* does the player move: with hysteresis */
    if (!gh_pmove) { if (sp > 0.5f) gh_pmove = 1; }
    else if (sp < 0.15f) gh_pmove = 0;
    gh_play = gh_pmove && gh_take.ready && gh_cache_ok && !g_nv_ghost.fp;
    for (s = 0; s < GH_MAXB; s++)
        gh_pk[s] = -1;
    if (gh_play) {
        double dur = gh_take.tlast - gh_take.t0, mean = gh_take.spd_n ? gh_take.spd_sum / gh_take.spd_n : 1.5, ph;
        if (mean < 0.6) mean = 0.6;
        gh_play_rate = (double)sp / mean;
        if (gh_play_rate < 0.6) gh_play_rate = 0.6;
        if (gh_play_rate > 1.8) gh_play_rate = 1.8;
        gh_play_ph += dt * gh_play_rate;
        if (dur > 0.05) {
            ph = gh_take.t0 + fmod(gh_play_ph, dur);
            for (s = 0; s < gh_bn; s++) {
                int n = gh_sn[s], k;
                if (!n)
                    continue;
                gh_pk[s] = 0;
                for (k = 0; k < n; k++)
                    if (gh_smp[s][k].t <= ph)
                        gh_pk[s] = k;
            }
        }
    } else
        gh_play_ph = 0.0;
}

/* The body of the player: V = the view of the draw this is called from. */
static void gh_do_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const float V[16])
{
    static uint32_t ver, nlog;
    static float gc[192][4];
    float Ap[16], T[16], Cp[16], cs, sn, th;
    uint32_t r, b;
    int i2, k;
    static int nodraw = -1;
    if (nodraw < 0) {
        const char *en = getenv("RECOMP_GHOST_DRAW");
        nodraw = en && en[0] == '0';
    }
    if (nodraw || !gh_cache_ok || !gh_sp_ok || gh_drawn_frame == g_nv_ghost.frame)
        return;
    if (g_nv_ghost.fp && g_nv_ghost.eyeh < 1.25f)               /* crouched or prone: a standing body would fill the view */
        return;
    for (i2 = 0; i2 < gh_bn; i2++) {                            /* the textures of the copy must still be what they were */
        int bad = 0;
        for (k = 0; k < 4; k++) {
            const Nv2aGpuTexture *g = &gh_b[i2].st.tex[k];
            if (g->valid && !g->from_surface) {
                const TexDec *td = &s_texdec_tab[g->slot];
                if (td->version != g->version || td->argb != g->argb)
                    bad = 1;
            }
        }
        if (bad) {
            gh_n_texbad++;
            fprintf(stderr, "[GHOST4] texture decode changed (batch %d): the cache is dropped\n", i2);
            gh_free_cache();
            return;
        }
    }
    for (i2 = 0; i2 < gh_bn; i2++)                              /* keep the decodes from being evicted */
        for (k = 0; k < 4; k++) {
            const Nv2aGpuTexture *g = &gh_b[i2].st.tex[k];
            if (g->valid && !g->from_surface)
                s_texdec_tab[g->slot].used = s_texdec_tick;
        }
    th = g_nv_ghost.yaw - (float)(g_nv_ghost.yawk >= 0 ? g_nv_ghost.yawk : gh_auto_k) * 1.57079633f;
    cs = cosf(th); sn = sinf(th);
    memset(Ap, 0, sizeof Ap);
    Ap[0] = cs;  Ap[1] = -sn; Ap[4] = sn; Ap[5] = cs; Ap[10] = 1.0f; Ap[15] = 1.0f;
    Ap[3] = g_nv_ghost.pos[0]; Ap[7] = g_nv_ghost.pos[1]; Ap[11] = g_nv_ghost.pos[2];
    if (g_nv_ghost.fp) {                                        /* the camera is at the neck: the body stands a little behind it */
        Ap[3] -= g_nv_ghost.back * cosf(g_nv_ghost.yaw);
        Ap[7] -= g_nv_ghost.back * sinf(g_nv_ghost.yaw);
    }
    gh_m4mul(T, V, Ap);
    gh_m4mul(Cp, gh_sp, T);                                     /* K' = SP * V * A' (the whole 4x4, the bottom row is the clip w) */
    memcpy(gc, gh_base, sizeof gc);
    for (r = 0; r < 4; r++)
        for (b = 0; b < 4; b++) {
            gc[160 + r][b] = V[r * 4 + b];
            gc[164 + r][b] = Cp[r * 4 + b];
        }
    for (r = 0; r < 3; r++)
        for (b = 0; b < 4; b++)
            gc[168 + r][b] = Ap[r * 4 + b];
    gh_drawn_frame = g_nv_ghost.frame;
    gh_n_drawn++;
    if (nlog < 4) {
        nlog++;
        fprintf(stderr, "[GHOST4] draw %d batches at %.2f %.2f %.2f yaw %.1f deg (k %d)\n", gh_bn, (double)Ap[3], (double)Ap[7], (double)Ap[11],
                (double)(th * 57.29578f), g_nv_ghost.yawk);
    }
    for (i2 = 0; i2 < gh_bn; i2++) {
        const GhBatch *gb = &gh_b[i2];
        Nv2aGpuState s2 = gb->st;
        Nv2aGpuProgram g2 = *pg;
        const float *pal = gb->pal;
        const uint32_t (*prog)[4] = (const uint32_t (*)[4])gb->prog;
        s2.color = st->color;
        s2.zeta_va = st->zeta_va;
        s2.zscale = st->zscale;
        s2.clip_x = st->clip_x; s2.clip_y = st->clip_y; s2.clip_w = st->clip_w; s2.clip_h = st->clip_h;
        s2.trace = 0;
        if (gh_play && gh_pk[i2] >= 0)
            pal = gh_smp[i2][gh_pk[i2]].pal;
        memcpy(gc, pal, sizeof gb->pal);                        /* rows 0..55 (the rest of gc stays) */
        if (g_nv_ghost.fp)
            for (k = 0; k < 14; k++)
                if (gh_cut[i2][k])                              /* a bone with all-zero matrix rows: its vertices collapse to a point, nothing is drawn */
                    memset(gc[k * 4], 0, 4 * sizeof gc[0]);
        if (i2 && gb->nins == gh_b[0].nins && gb->prog_ver == gh_b[0].prog_ver && !memcmp(gb->prog, gh_b[0].prog, (size_t)gb->nins * 16))
            prog = (const uint32_t (*)[4])gh_b[0].prog;         /* one program pointer: the GPU loads it once for all of them */
        g2.prog = prog;
        g2.nins = gb->nins;
        g2.prog_version = gb->prog_ver;
        g2.vin = (const float (*)[4])gb->vin;
        g2.nused = gb->nused;
        memcpy(g2.slot, gb->slot, sizeof g2.slot);
        g2.consts = (const float (*)[4])gc;
        g2.const_version = 0xF0000000u + (++ver & 0x0FFFFFFFu);
        nv2a_gpu_draw_program(&s2, &g2, gb->vin_n, gb->gi, gb->gi_n);
    }
}

/* A skinned soldier body draw: capture, tracking, loops. Returns the draw's view in V when it qualifies as a trigger. */
static void ghost_soldier(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    static double last_log;
    static uint32_t n_seen, n_still, n_near;
    float C[16], A[16], Ai[16], Ci[16], K[16], T[16];
    const float (*c)[4] = pg->consts;
    uint64_t hh;
    uint32_t r, b;
    int i2, ei = -1;
    float bd = 1.5f;
    GhNpc *e;

    if (pg->nins != 34 || s_u_used != 0x1Fu || !c || !gi_n)
        return;
    for (r = 0; r < 4; r++)
        for (b = 0; b < 4; b++) {
            C[r * 4 + b] = c[160 + r][b];
            A[r * 4 + b] = c[168 + r][b];
            K[r * 4 + b] = c[164 + r][b];
        }
    if (C[12] != 0.0f || C[13] != 0.0f || C[14] != 0.0f || C[15] != 1.0f || A[12] != 0.0f || A[13] != 0.0f || A[14] != 0.0f || A[15] != 1.0f)
        return;
    {   /* a world body: both rotations are unit (the first-person hands have a scaled C) */
        float l0 = C[0] * C[0] + C[1] * C[1] + C[2] * C[2], l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
        if (l0 < 0.96f || l0 > 1.04f || l1 < 0.96f || l1 > 1.04f)
            return;
    }
    /* a soldier's body has a pure yaw A (row 2 = 0 0 1); weapons and other attached things do not */
    if (fabsf(A[2]) > 1e-3f || fabsf(A[6]) > 1e-3f || fabsf(A[8]) > 1e-3f || fabsf(A[9]) > 1e-3f || fabsf(A[10] - 1.0f) > 1e-3f)
        return;
    /* the first-person hands and the weapon pass have a unit C and A at the player's own feet: not a soldier */
    if (fabsf(A[3] - g_nv_ghost.pos[0]) < 0.75f && fabsf(A[7] - g_nv_ghost.pos[1]) < 0.75f && fabsf(A[11] - g_nv_ghost.pos[2]) < 1.5f)
        return;
    if (!gh_m4inv(Ai, A) || !gh_m4inv(Ci, C))
        return;
    memcpy(gh_base, c, sizeof gh_base);
    gh_m4mul(T, K, Ai);
    gh_m4mul(T, T, Ci);                                         /* SP = K * A^-1 * V^-1 */
    if (gh_sp_ok) {
        float dm = 0.0f;
        int k;
        for (k = 0; k < 16; k++) {
            float d = fabsf(T[k] - gh_sp[k]);
            if (d > dm) dm = d;
        }
        if (dm > gh_sp_drift)
            gh_sp_drift = dm;
    }
    memcpy(gh_sp, T, sizeof gh_sp);
    gh_sp_ok = 1;

    /* this soldier's entry: the nearest one seen lately, or a new one */
    for (i2 = 0; i2 < 24; i2++) {
        float dx, dy, d;
        if (!gh_npc[i2].used || g_nv_ghost.frame - gh_npc[i2].frame > 240u)
            continue;
        dx = A[3] - gh_npc[i2].pos[0]; dy = A[7] - gh_npc[i2].pos[1];
        d = sqrtf(dx * dx + dy * dy);
        if (d < bd) { bd = d; ei = i2; }
    }
    if (ei < 0) {
        uint32_t oldest = 0;
        for (i2 = 0; i2 < 24; i2++)
            if (!gh_npc[i2].used || g_nv_ghost.frame - gh_npc[i2].frame > 240u) { ei = i2; break; }
        if (ei < 0)
            for (i2 = 0; i2 < 24; i2++)
                if (g_nv_ghost.frame - gh_npc[i2].frame >= oldest) { oldest = g_nv_ghost.frame - gh_npc[i2].frame; ei = i2; }
        memset(&gh_npc[ei], 0, sizeof gh_npc[ei]);
        gh_npc[ei].used = 1;
        gh_npc[ei].ppos[0] = A[3]; gh_npc[ei].ppos[1] = A[7]; gh_npc[ei].ppos[2] = A[11];
        gh_npc[ei].ppos_t = gh_ft;
        gh_npc[ei].frame = g_nv_ghost.frame - 1u;
    }
    e = &gh_npc[ei];
    if (e->frame != g_nv_ghost.frame) {                         /* first batch of this soldier this frame: speed, stillness */
        double dt = gh_ft - e->ppos_t;
        if (dt >= 0.1) {
            float dx = A[3] - e->ppos[0], dy = A[7] - e->ppos[1], inst = sqrtf(dx * dx + dy * dy) / (float)dt;
            if (inst > 12.0f) inst = 12.0f;
            e->spd = e->have ? e->spd * 0.6f + inst * 0.4f : inst;
            e->have = 1;
            e->ppos[0] = A[3]; e->ppos[1] = A[7]; e->ppos[2] = A[11];
            e->ppos_t = gh_ft;
        }
        e->frame = g_nv_ghost.frame;
        if (e->have) {
            if (e->spd < 0.25f) { if (e->still_t == 0.0) e->still_t = gh_ft; }
            else e->still_t = 0.0;
        }
        if (gh_take.rec == ei && !gh_take.ready && e->spd > 0.6f) {
            gh_take.spd_sum += e->spd;
            gh_take.spd_n++;
        }
    }
    e->pos[0] = A[3]; e->pos[1] = A[7]; e->pos[2] = A[11];
    hh = gh_hash(pg, vin_n, gi_n);

    if (!gh_cache_ok) {                                         /* no body yet: wait for a good soldier, then copy him in one frame */
        n_seen++;
        if (gh_capturing) {
            if (gh_cap_frame == g_nv_ghost.frame && A[3] == gh_cap_pos[0] && A[7] == gh_cap_pos[1] && A[11] == gh_cap_pos[2])
                gh_cap_add(st, pg, vin_n, gi, gi_n, hh);
        } else if (!e->rej && e->still_t != 0.0 && gh_ft - e->still_t >= 0.5) {
            float dx = A[3] - g_nv_ghost.pos[0], dy = A[7] - g_nv_ghost.pos[1], d = sqrtf(dx * dx + dy * dy);
            int banned = 0;
            for (i2 = 0; i2 < gh_ban_n; i2++)
                if (gh_ban[i2] == hh)
                    banned = 1;
            n_still++;
            if (d >= 1.0f && d <= 15.0f && fabsf(A[11] - g_nv_ghost.pos[2]) < 3.0f) {
                n_near++;
                if (!banned) {
                    gh_capturing = 1;
                    gh_cap_ei = ei;
                    gh_cap_frame = g_nv_ghost.frame;
                    gh_cap_pos[0] = A[3]; gh_cap_pos[1] = A[7]; gh_cap_pos[2] = A[11];
                    gh_cva = st->color.va; gh_cw = st->color.width; gh_ch = st->color.height;
                    gh_bn = 0;
                    gh_cap_add(st, pg, vin_n, gi, gi_n, hh);
                }
            }
        }
        if (gh_ft - last_log > 1.5) {
            last_log = gh_ft;
            fprintf(stderr, "[GHOST4] NO BODY yet: soldier batches %u, of them still %u, in range %u | capturing %d, player at %.1f %.1f\n", n_seen,
                    n_still, n_near, gh_capturing, (double)g_nv_ghost.pos[0], (double)g_nv_ghost.pos[1]);
            n_seen = n_still = n_near = 0;
        }
        return;
    }

    if (!g_nv_ghost.fp && !gh_take.ready && e->have && e->spd > 0.6f) {   /* recording: a moving soldier of the cached type, one loop */
        int s;
        for (s = 0; s < gh_bn; s++)
            if (gh_b[s].hash == hh)
                break;
        if (s < gh_bn) {
            if (gh_take.rec < 0) {
                gh_take_reset();
                gh_take.rec = ei;
                gh_take.t0 = gh_take.tlast = gh_ft;
            }
            if (gh_take.rec == ei) {
                int n = gh_sn[s];
                if (n < GH_FR && (n == 0 || gh_ft - gh_smp[s][n - 1].t >= 0.016)) {
                    gh_smp[s][n].t = gh_ft;
                    memcpy(gh_smp[s][n].pal, c, sizeof gh_smp[s][n].pal);
                    gh_sn[s] = n + 1;
                }
                gh_take.tlast = gh_ft;
            }
        }
    }
    /* fallback while the eye test finds no draw: right after a body draw of the pass the body was copied from */
    if (gh_drawn_frame != g_nv_ghost.frame && g_nv_ghost.frame - gh_eye_frame > 30u && st->color.va == gh_cva && st->color.width == gh_cw
        && st->color.height == gh_ch) {
        gh_n_soldierdraw++;
        gh_do_draw(st, pg, C);
    }
}

/* Is the view in c[160..163] the third-person camera's: unit rotation rows, bottom row 0 0 0 1, eye within 0.3 m. */
static int gh_eye_match(const float (*c)[4])
{
    int i;
    float e[3], e2[3], d2 = 0.0f, d3 = 0.0f;
    if (c[163][0] != 0.0f || c[163][1] != 0.0f || c[163][2] != 0.0f || c[163][3] != 1.0f)
        return 0;
    for (i = 0; i < 3; i++) {
        float l = c[160 + i][0] * c[160 + i][0] + c[160 + i][1] * c[160 + i][1] + c[160 + i][2] * c[160 + i][2];
        if (!(l > 0.96f && l < 1.04f))
            return 0;
    }
    for (i = 0; i < 3; i++) {
        e[i] = -(c[160][i] * c[160][3] + c[161][i] * c[161][3] + c[162][i] * c[162][3]);
        d2 += (e[i] - g_nv_ghost.eye[i]) * (e[i] - g_nv_ghost.eye[i]);
        e2[i] = -(c[160 + i][0] * c[160][3] + c[160 + i][1] * c[161][3] + c[160 + i][2] * c[162][3]);   /* the other layout (V rows against t) */
        d3 += (e2[i] - g_nv_ghost.eye[i]) * (e2[i] - g_nv_ghost.eye[i]);
    }
    return d2 < 0.09f || d3 < 0.09f;
}

static void ghost_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    static uint32_t last_frame = 0xFFFFFFFFu;
    static double last_log;
    const float (*c)[4] = pg->consts;
    if (!g_nv_ghost.on)
        return;
    if (g_nv_ghost.frame != last_frame) {
        last_frame = g_nv_ghost.frame;
        gh_frame_begin();
    }
    ghost_soldier(st, pg, vin_n, gi, gi_n);
    if (gh_cache_ok && gh_sp_ok && c && gh_drawn_frame != g_nv_ghost.frame && gh_eye_match(c)) {
        gh_n_eye_last++;
        if (gh_n_eye_last == (g_nv_ghost.fp ? 2u : GH_EYE_DRAW)) {      /* looking at the floor culls most draws: the body must not wait for the 30th */
            float V[16];
            uint32_t r, b;
            for (r = 0; r < 4; r++)
                for (b = 0; b < 4; b++)
                    V[r * 4 + b] = c[160 + r][b];
            gh_n_eyedraw++;
            gh_eye_frame = g_nv_ghost.frame;
            gh_do_draw(st, pg, V);
        }
    }
    if (gh_cache_ok && gh_ft - last_log > 1.5) {
        last_log = gh_ft;
        fprintf(stderr, "[GHOST4] cache %d batches | frames: drawn %u (eye path %u, soldier path %u), no trigger %u, texture-invalid %u | eye-matching draws last frame %u | SP drift %g | loop %s %.2f s rate %.2f | player speed %.2f moving %d eye height %.2f\n",
                gh_bn, gh_n_drawn, gh_n_eyedraw, gh_n_soldierdraw, gh_n_notrig, gh_n_texbad, gh_n_eye_last, (double)gh_sp_drift,
                gh_take.ready ? "ready" : gh_take.rec >= 0 ? "recording" : "none", gh_take.tlast - gh_take.t0, gh_play_rate,
                (double)g_nv_ghost.speed, gh_pmove, (double)g_nv_ghost.eyeh);
    }
}

/* mods\models\*.mdl: a stand-in for one character draw, made from the mesh dump by tools\mesh\char_pipeline.py
 * (subdivided in Blender, or edited by hand). A draw is recognised the way mesh_dump_batch names it: the hash of its
 * first vertices' positions + vertex count + triangle count (+ attribute mask and vertex program length). The game's
 * bone matrices still drive it: each vertex keeps its bone value. RECOMP_CHAR_MODELS=0 turns it off; with
 * RECOMP_DEV_KEYS=1 Scroll Lock switches it on and off live (to compare in the same scene). */
typedef struct {
    uint32_t h32, nins, onv, ont, mask, nattr, nv, nt;
    uint32_t *idx;
    float *attr;                /* nv * nattr * 4, attribute order ascending */
    float *vin;                 /* the same vertices in this draw's input layout, built at the first match */
    uint32_t vin_nused, vin_slot[16];
    int logged;
} CharMdl;
static CharMdl *s_cm;
static uint32_t s_cm_n;
static int s_cm_on = -1;        /* -1 not loaded yet, 0 none, 1 replacing */

static void charmdl_load(void)
{
    WIN32_FIND_DATAA fd;
    HANDLE hf;
    const char *e = getenv("RECOMP_CHAR_MODELS");

    s_cm_on = 0;
    if (e && e[0] == '0')
        return;
    hf = FindFirstFileA("mods\\models\\*.mdl", &fd);
    if (hf == INVALID_HANDLE_VALUE)
        return;
    do {
        char path[300];
        FILE *f;
        uint32_t hd[9], j;
        CharMdl m, *grown;
        size_t na;

        snprintf(path, sizeof path, "mods\\models\\%s", fd.cFileName);
        f = fopen(path, "rb");
        if (!f)
            continue;
        if (fread(hd, 4, 9, f) != 9 || hd[0] != 0x314C444Du || hd[6] == 0 || hd[6] > 16 || hd[7] == 0
            || hd[7] > 100000 || hd[8] == 0 || hd[8] > 400000) {
            fprintf(stderr, "[CHARMOD] %s: bad header, skipped\n", fd.cFileName);
            fclose(f);
            continue;
        }
        memset(&m, 0, sizeof m);
        m.h32 = hd[1]; m.nins = hd[2]; m.onv = hd[3]; m.ont = hd[4];
        m.mask = hd[5]; m.nattr = hd[6]; m.nv = hd[7]; m.nt = hd[8];
        na = (size_t)m.nv * m.nattr * 4;
        m.attr = (float *)malloc(na * 4);
        m.idx = (uint32_t *)malloc((size_t)m.nt * 12);
        if (!m.attr || !m.idx || fread(m.attr, 4, na, f) != na
            || fread(m.idx, 4, (size_t)m.nt * 3, f) != (size_t)m.nt * 3) {
            fprintf(stderr, "[CHARMOD] %s: short file, skipped\n", fd.cFileName);
            free(m.attr);
            free(m.idx);
            fclose(f);
            continue;
        }
        fclose(f);
        for (j = 0; j < m.nt * 3; j++)
            if (m.idx[j] >= m.nv)
                break;
        if (j < m.nt * 3) {
            fprintf(stderr, "[CHARMOD] %s: index out of range, skipped\n", fd.cFileName);
            free(m.attr);
            free(m.idx);
            continue;
        }
        grown = (CharMdl *)realloc(s_cm, (size_t)(s_cm_n + 1) * sizeof *s_cm);
        if (!grown) {
            free(m.attr);
            free(m.idx);
            continue;
        }
        s_cm = grown;
        s_cm[s_cm_n++] = m;
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    if (s_cm_n) {
        s_cm_on = 1;
        fprintf(stderr, "[CHARMOD] %u replacement models loaded from mods\\models\n", s_cm_n);
    }
}

/* Called for every vertex-program draw before it goes to the GPU: swaps its vertices and indices for the
 * replacement model when one matches. */
static void charmdl_replace(Nv2aGpuProgram *pg, uint32_t *vin_n, const uint32_t **gi, uint32_t *gi_n)
{
    static int dev = -1, user_off;
    static DWORD last_poll;
    static int key_was;
    uint64_t h = 0xCBF29CE484222325ull;
    uint32_t j, a, k, ntri = *gi_n / 3, h32;

    if (s_cm_on < 0)
        charmdl_load();
    if (s_cm_on <= 0)
        return;
    if (dev < 0) {
        const char *e = getenv("RECOMP_DEV_KEYS");
        dev = e && e[0] == '1';
    }
    if (dev) {
        DWORD t = GetTickCount();
        if (t - last_poll >= 50) {
            int k2 = (GetAsyncKeyState(VK_SCROLL) & 0x8000) != 0;
            last_poll = t;
            if (k2 && !key_was) {
                user_off = !user_off;
                fprintf(stderr, "[CHARMOD] replacement models %s\n", user_off ? "OFF" : "ON");
            }
            key_was = k2;
        }
        if (user_off)
            return;
    }
    if (ntri < 100 || *vin_n < 2)
        return;
    for (j = 0; j < *vin_n && j < 64; j++) {
        const float *p = s_vin[(size_t)j * s_vin_nused + s_vin_slot[0]];
        uint32_t u[3];
        memcpy(u, p, 12);
        h = (h ^ u[0]) * 0x100000001B3ull;
        h = (h ^ u[1]) * 0x100000001B3ull;
        h = (h ^ u[2]) * 0x100000001B3ull;
    }
    h = (h ^ *vin_n) * 0x100000001B3ull;
    h = (h ^ ntri) * 0x100000001B3ull;
    h32 = (uint32_t)(h >> 32);
    for (k = 0; k < s_cm_n; k++) {
        CharMdl *m = &s_cm[k];
        int same = 0;
        if (m->h32 != h32 || m->onv != *vin_n || m->ont != ntri || m->mask != s_u_used || m->nins != pg->nins)
            continue;
        if (!m->vin || m->vin_nused != s_vin_nused)
            same = 0;
        else {
            same = 1;
            for (a = 0; a < 16; a++)
                if ((s_u_used & (1u << a)) && m->vin_slot[a] != s_vin_slot[a])
                    same = 0;
        }
        if (!same) {                 /* the same vertices laid out the way this draw's inputs are */
            float *v = (float *)realloc(m->vin, (size_t)m->nv * s_vin_nused * 16);
            uint32_t src;
            if (!v)
                return;
            m->vin = v;
            memset(v, 0, (size_t)m->nv * s_vin_nused * 16);
            for (j = 0; j < m->nv; j++) {
                src = 0;
                for (a = 0; a < 16; a++)
                    if (s_u_used & (1u << a)) {
                        memcpy(v + ((size_t)j * s_vin_nused + s_vin_slot[a]) * 4,
                               m->attr + ((size_t)j * m->nattr + src) * 4, 16);
                        src++;
                    }
            }
            m->vin_nused = s_vin_nused;
            memcpy(m->vin_slot, s_vin_slot, sizeof m->vin_slot);
        }
        if (!m->logged) {
            m->logged = 1;
            fprintf(stderr, "[CHARMOD] first draw of m%08x: %u -> %u vertices, %u -> %u triangles\n", m->h32,
                    *vin_n, m->nv, ntri, m->nt);
        }
        pg->vin = (const float (*)[4])m->vin;
        *vin_n = m->nv;
        *gi = m->idx;
        *gi_n = m->nt * 3;
        return;
    }
}

static void gpu_batch_flush(void)
{
    static int no_rc = -1;
    Nv2aGpuState st;
    int k;

    if (!s_gv_n && !s_gvs) {
        s_gi_n = 0;
        return;
    }
    if (s_fp_on < 0)
        s_fp_on = getenv("RECOMP_FLUSH_PROF") != NULL;
    if (s_fp_on > 0) {
        s_fp_t = __rdtsc();
        s_fp_n++;
    }
    if (no_rc < 0)
        no_rc = getenv("RECOMP_NO_COMBINERS") != NULL;
    memset(&st, 0, sizeof st);
    if (!gpu_surface_desc(&st.color)) {
        s_gv_n = 0;
        s_gi_n = 0;
        s_gvs = 0;
        return;
    }
    st.zeta_va = s_gpu.zeta_offset ? dma_resolve(s_gpu.zeta_offset) : 0;
    st.zscale = ((s_gpu.format >> 4) & 0xF) == 1 ? 65535.0f : 16777215.0f;
    st.clip_x = s_gpu.clip_x;
    st.clip_y = s_gpu.clip_y;
    st.clip_w = s_gpu.clip_w;
    st.clip_h = s_gpu.clip_h;
    current_render_state(&st.rs);
    st.use_rc = s_gpu.rc_seen && !no_rc;
    st.textured = s_gpu.texs[0].valid && !s_xf_no_tex;
    {
        /* Most draws run the combiner the draw before did: compile it (and,
         * in nv2a_gpu, build its pixel constants) only when it changed. */
        static Nv2aCombiner last_rc;
        static uint32_t rc_ver;
        if (!s_rc_cache_ok || memcmp(&last_rc, &s_gpu.rc, sizeof last_rc)) {
            nv2a_rc_compile(&s_gpu.rc, &s_rc_prog);
            last_rc = s_gpu.rc;
            s_rc_cache_ok = 1;
            rc_ver++;
        }
        st.prog_ver = rc_ver;
    }
    st.prog = &s_rc_prog;
    st.stage_program = s_gpu.rc.stage_program;
    st.clip_plane_mode = s_gpu.clip_plane_mode;
    /* FOG_COLOR is R in bits 0-7, the reverse of a D3DCOLOR. */
    nv2a_rc_unpack(s_gpu.fog_color, st.fog_color);
    { float r = st.fog_color[2]; st.fog_color[2] = st.fog_color[0]; st.fog_color[0] = r; }
    st.alpha_test = s_gpu.alpha_test;
    st.alpha_func = s_gpu.alpha_func;
    st.alpha_ref = s_gpu.alpha_ref;
    st.zpass = s_gpu.zpass_enable != 0;
    st.trace = s_ftrace == 2;
    FP_MARK(0);
    for (k = 0; k < 4; k++) {
        const TexDec *td;
        const Texture *t = &s_gpu.texs[k];
        Nv2aGpuTexture *g = &st.tex[k];
        uint32_t mode = (s_gpu.rc.stage_program >> (k * 5)) & 0x1F;
        uint32_t sbpp = 0;
        if (st.use_rc && mode > 5) {
            /* Bump-env and the dot-product modes: not modelled yet, they
             * read zero. Say which ones a title uses, once each. */
            static uint32_t seen;
            if (!(seen & (1u << mode))) {
                seen |= 1u << mode;
                fprintf(stderr, "[NV2A-GPU] stage %d mode %u not modelled"
                        " (program %05X, tex %08X %ux%u fmt %02X)\n", k, mode,
                        s_gpu.rc.stage_program, t->offset, t->width,
                        t->height, t->color);
            }
        }
        int sswz = 0;
        if (st.use_rc ? !(mode == 1 || mode == 2 || mode == 3)
                      : !(k == 0 && st.textured))
            continue;
        if (!t->valid)
            continue;
        g->addr_u = t->addr_u;
        g->addr_v = t->addr_v;
        g->border = t->border;
        g->border_color = t->border_color;
        g->mag = (t->filter >> 24) & 0xF;
        g->min = (t->filter >> 16) & 0xFF;
        g->normalized = tex_size_from_format(t->color);
        /* Render-to-texture: a surface the GPU drew, sampled where it is
         * instead of read back and decoded. Only the formats a colour
         * surface is written in, in the layout it was written in. */
        switch (t->color) {
        case 0x06: case 0x07: sbpp = 4; sswz = 1; break;   /* A8R8G8B8, X8 */
        case 0x12: case 0x1E: sbpp = 4; sswz = 0; break;   /* LIN_ variants */
        case 0x05:            sbpp = 2; sswz = 1; break;   /* R5G6B5 */
        case 0x11:            sbpp = 2; sswz = 0; break;   /* LIN_R5G6B5 */
        default: break;
        }
        if (sbpp && !t->cube
            && nv2a_gpu_surface_texture(t->offset, sbpp, t->width, t->height,
                                        t->pitch, sswz)) {
            g->valid = 1;
            g->from_surface = 1;
            g->surf_va = t->offset;
            g->surf_bpp = sbpp;
            g->surf_w = t->width;
            g->surf_h = t->height;
            g->surf_pitch = t->pitch;
            g->surf_swizzled = sswz;
            g->force_alpha = t->color == 0x07 || t->color == 0x1E;
            continue;
        }
        td = texdec_lookup(t);
        if (!td)
            continue;
        g->valid = 1;
        g->slot = (uint32_t)(td - s_texdec_tab);
        g->version = td->version;
        g->argb = td->argb;
        g->levels = td->nlv;
        g->lv_off = td->lv_off;
        g->lv_w = td->lv_w;
        g->lv_h = td->lv_h;
    }
    FP_MARK(1);
    if (s_gvs) {
        Nv2aGpuProgram pg;
        mesh_dump_batch(&st);
        vsh_probe();
        static int near_z = -1;
        if (near_z < 0) {
            const char *e = getenv("RECOMP_CLIP_NEAR_Z");
            near_z = !(e && e[0] == '0');
        }
        memset(&pg, 0, sizeof pg);
        pg.prog = nv2a_vsh_program(&pg.nins, &pg.prog_version);
        pg.consts = nv2a_vsh_constants(&pg.const_version);
        pg.vin = (const float (*)[4])s_vin;
        pg.nused = s_vin_nused;
        memcpy(pg.slot, s_vin_slot, sizeof pg.slot);
        hud_probe(&st, &pg);
        pg.hud_k = hud_batch_k(&st, &pg, &pg.hud_shift);
        pg.weapon = wpn_batch(&st, &pg);
        uint32_t d_vin_n = s_vin_n, d_gi_n = s_gi_n;
        const uint32_t *d_gi = s_gi;
        if (!s_gvs_check)
            charmdl_replace(&pg, &d_vin_n, &d_gi, &d_gi_n);
        pg.aa_sx = s_gpu.aa_sx;
        pg.aa_sy = s_gpu.aa_sy;
        pg.near_o2 = s_xf_o[2];
        pg.near_z = near_z;
        pg.fog_enable = s_gpu.fog_enable != 0;
        pg.fog_mode = s_gpu.fog_mode;
        pg.fog_param[0] = s_gpu.fog_param[0];
        fog_mult_poll();
        pg.fog_param[1] = s_gpu.fog_param[1] / fog_mult();
        if (s_gi_n && s_gvs_check) {
            static float *cap;
            static uint32_t cap_n, bad, checked;
            static uint32_t reported[64];
            static int nrep;
            uint32_t j, k;
            if (s_vin_n > cap_n) {
                free(cap);
                cap_n = s_vin_n;
                cap = (float *)malloc((size_t)cap_n * 34 * 4);
            }
            if (cap && nv2a_gpu_program_capture(cap)) {
                nv2a_gpu_draw_program(&st, &pg, s_vin_n, s_gi, s_gi_n);
                checked++;
                for (j = 0; j < s_vin_n; j++) {
                    const Nv2aVshOutput *c = &s_u_out[j];
                    const float *gq = cap + (size_t)j * 34;
                    float w = c->pos[3], e[34];
                    const char *what = NULL;
                    if (!(c->pos[0] - c->pos[0] == 0 && c->pos[1] - c->pos[1] == 0
                          && c->pos[2] - c->pos[2] == 0 && w - w == 0))
                        continue;                  /* dropped either way */
                    e[0] = (c->pos[0] / (float)st.color.width * 2.0f - 1.0f) * w;
                    e[1] = (1.0f - c->pos[1] / (float)st.color.height * 2.0f) * w;
                    e[2] = c->pos[2] / (st.zscale > 0 ? st.zscale : 16777215.0f) * w;
                    e[3] = w;
                    memcpy(e + 4, c->d0, 16);
                    memcpy(e + 8, c->d1, 16);
                    e[12] = fog_factor(c->fog[0]); e[13] = e[14] = e[15] = 0;
                    memcpy(e + 16, c->tex, 64);
                    for (k = 0; k < 32 && !what; k++) {
                        float d = fabsf(e[k] - gq[k]), m = fmaxf(fabsf(e[k]), fabsf(gq[k]));
                        if (!(d <= 1e-3f + 1e-3f * m))
                            what = k < 4 ? "pos" : k < 8 ? "d0" : k < 12 ? "d1"
                                 : k < 16 ? "fog" : "tex";
                    }
                    if (what) {
                        int seen = 0, r;
                        bad++;
                        for (r = 0; r < nrep; r++)
                            if (reported[r] == pg.prog_version) seen = 1;
                        if (!seen && nrep < 64) {
                            reported[nrep++] = pg.prog_version;
                            fprintf(stderr, "[VS-CHECK] program v%u (%u instructions)"
                                    " vertex %u: %s differs\n"
                                    "[VS-CHECK]   cpu pos %g %g %g %g d0 %g %g %g %g"
                                    " t0 %g %g %g %g\n"
                                    "[VS-CHECK]   gpu pos %g %g %g %g d0 %g %g %g %g"
                                    " t0 %g %g %g %g\n", pg.prog_version, pg.nins,
                                    j, what, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7],
                                    e[16], e[17], e[18], e[19], gq[0], gq[1], gq[2], gq[3],
                                    gq[4], gq[5], gq[6], gq[7], gq[16], gq[17], gq[18], gq[19]);
                            nv2a_vsh_dump_current();
                            {
                                /* How many of the batch differ, and the
                                 * first one's inputs as fetched. */
                                uint32_t jj, nbad = 0, a2;
                                for (jj = j; jj < s_vin_n; jj++) {
                                    const float *g2 = cap + (size_t)jj * 34;
                                    if (g2[0] != g2[0])
                                        nbad++;
                                }
                                fprintf(stderr, "[VS-CHECK]   %u of %u vertices from %u"
                                        " come out NaN; vertex %u inputs:", nbad,
                                        s_vin_n, j, j);
                                for (a2 = 0; a2 < 16; a2++)
                                    if (s_u_used & (1u << a2)) {
                                        const float *iv = s_vin[(size_t)j * s_vin_nused + s_vin_slot[a2]];
                                        fprintf(stderr, " v%u(%g %g %g %g)", a2,
                                                iv[0], iv[1], iv[2], iv[3]);
                                    }
                                fprintf(stderr, "\n");
                            }
                        }
                        break;
                    }
                }
                if (s_ftrace == 2 && s_vin_n) {
                    const float *gq = cap;
                    fprintf(stderr, "[VS-TRACE] prim %u n %u: gpu v0 %g %g %g %g cd %g %g"
                            " | cpu v0 %g %g %g %g | o2 %g%s", s_gpu.prim, s_gpu.idx_count,
                            gq[0], gq[1], gq[2], gq[3], gq[32], gq[33],
                            s_u_out[0].pos[0], s_u_out[0].pos[1], s_u_out[0].pos[2],
                            s_u_out[0].pos[3], s_xf_o[2], "\n");
                }
                if (checked % 200 == 0)
                    fprintf(stderr, "[VS-CHECK] %u batches checked, %u differ\n",
                            checked, bad);
            } else
                nv2a_gpu_draw_program(&st, &pg, d_vin_n, d_gi, d_gi_n);
        } else if (d_gi_n) {
            nv2a_gpu_draw_program(&st, &pg, d_vin_n, d_gi, d_gi_n);
            ghost_draw(&st, &pg, d_vin_n, d_gi, d_gi_n);
        }
        s_gvs = 0;
        s_gvs_check = 0;
    } else {
        /* RECOMP_GPU_NO_INDEX: the fast path's triangles expanded back into
         * a plain list before they go to the GPU (test of the indexed draw). */
        static int no_index = -1;
        static Nv2aGpuVertex *flat;
        static uint32_t flat_cap;
        if (no_index < 0)
            no_index = getenv("RECOMP_GPU_NO_INDEX") != NULL;
        if (s_gi_n && no_index) {
            uint32_t k;
            if (s_gi_n > flat_cap) {
                free(flat);
                flat_cap = s_gi_n * 2;
                flat = (Nv2aGpuVertex *)malloc((size_t)flat_cap * sizeof *flat);
            }
            if (flat) {
                for (k = 0; k < s_gi_n; k++)
                    flat[k] = s_gv[s_gi[k]];
                nv2a_gpu_draw(&st, flat, s_gi_n);
            }
        } else if (s_gi_n)
            nv2a_gpu_draw_indexed(&st, s_gv, s_gv_n, s_gi, s_gi_n);
        else
            nv2a_gpu_draw(&st, s_gv, s_gv_n);
    }
    FP_MARK(2);
    s_gv_n = 0;
    s_gi_n = 0;
    note_drawn();
    /* Decoded copies of what was just drawn over are stale now. */
    texdec_invalidate_surface();
    FP_MARK(3);
}

static void xf_queue_flush(void)
{
    XfCount cnt = {0, 0, 0};
    int i;

    if (s_gpu_on > 0) {
        gpu_batch_flush();
        return;
    }

    if (!s_xfq_n)
        return;
    for (i = 0; i < s_xfq_n; i++)
        s_xfq_tris[i] = s_xfq[i].t;
    texdec_prepare();
    xf_rows_parallel(s_xfq_tris, s_xfq_n, s_xfq_px, &cnt);
    texdec_invalidate_surface();
    s_gpu.xf_depth_fail += cnt.depth_fail;
    s_gpu.xf_pixels += cnt.pixels;
    s_gpu.zpass_count += cnt.zpass;
    s_xfq_n = 0;
    s_xfq_px = 0;
}

static void xf_queue_push(const XfTri *T)
{
    XfQueued *q;

    if (!s_xfq && !(s_xfq = (XfQueued *)malloc(XF_QUEUE_MAX * sizeof *s_xfq))) {
        XfCount cnt = {0, 0, 0};
        texdec_prepare();
        xf_rows_parallel(T, 1, 0, &cnt);
        texdec_invalidate_surface();
        return;
    }
    if (s_xfq_n == XF_QUEUE_MAX)
        xf_queue_flush();
    q = &s_xfq[s_xfq_n++];
    q->t = *T;
    q->v[0] = *T->va; q->v[1] = *T->vb; q->v[2] = *T->vc;
    q->t.va = &q->v[0]; q->t.vb = &q->v[1]; q->t.vc = &q->v[2];
    q->t.a = q->v[0].pos; q->t.b = q->v[1].pos; q->t.c = q->v[2].pos;
    s_xfq_px += (long)(T->maxx - T->minx) * (T->maxy - T->miny);
}

static void raster_xf_triangle(const Nv2aVshOutput *va, const Nv2aVshOutput *vb,
                               const Nv2aVshOutput *vc)
{
    XfTri T;
    XfCount cnt = {0, 0, 0};
    const Nv2aVshOutput *v[3];
    const float *a, *b, *c;
    float area, su = 1.0f, sv = 1.0f;
    int k;
    static int no_rc = -1;

    if (no_rc < 0)
        no_rc = getenv("RECOMP_NO_COMBINERS") != NULL;
    memset(&T, 0, sizeof T);
    T.mem = (uint8_t *)xbox_GetMemoryOffset();
    T.bpp = surface_bpp();
    T.textured = s_gpu.texs[0].valid && !s_xf_no_tex;
    T.use_rc = s_gpu.rc_seen && !no_rc;
    T.va = va; T.vb = vb; T.vc = vc;

    v[0] = va; v[1] = vb; v[2] = vc;
    a = va->pos; b = vb->pos; c = vc->pos;
    T.a = a; T.b = b; T.c = c;
    if (T.bpp != 4 && T.bpp != 2)
        return;
    if (a[3] <= 0.0f || b[3] <= 0.0f || c[3] <= 0.0f) {
        s_gpu.tris_behind++;
        return;
    }
    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    if (area == 0.0f || area != area) {
        s_gpu.xf_degenerate++;
        return;
    }
    /* RECOMP_HUGE_TRI: the first triangles that span more than 20000 pixels,
     * which is what a stretched "ray" or giant sheet on screen is made of. */
    {
        static int huge = -1, left = 40;
        if (huge < 0)
            huge = getenv("RECOMP_HUGE_TRI") != NULL;
        if (huge && left > 0) {
            float ext = fmaxf(fmaxf(fabsf(a[0]), fabsf(b[0])), fabsf(c[0]));
            ext = fmaxf(ext, fmaxf(fmaxf(fabsf(a[1]), fabsf(b[1])), fabsf(c[1])));
            float x0 = fminf(fminf(a[0], b[0]), c[0]), x1 = fmaxf(fmaxf(a[0], b[0]), c[0]);
            float y0 = fminf(fminf(a[1], b[1]), c[1]), y1 = fmaxf(fmaxf(a[1], b[1]), c[1]);
            if (ext > 4000.0f && x1 > 0 && y1 > 0 && x0 < (float)(s_gpu.clip_x + s_gpu.clip_w)
                && y0 < (float)(s_gpu.clip_y + s_gpu.clip_h) && s_gpu.flips > 700) {
                left--;
                fprintf(stderr, "[HUGE] prim %u n %u xf %u | (%g %g %g w %g) (%g %g %g w %g) (%g %g %g w %g)"
                        " | t0 %g %g | v0 fmt t%u/%u stride %u\n",
                        s_gpu.prim, s_gpu.idx_count, s_gpu.xf_mode,
                        a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], c[0], c[1], c[2], c[3],
                        va->tex[0][0], va->tex[0][1], s_gpu.attr[0].type,
                        s_gpu.attr[0].size, s_gpu.attr[0].stride);
            }
        }
    }
    if (gpu_on()) {                            /* the host GPU rasterises */
        gpu_push(va);
        gpu_push(vb);
        gpu_push(vc);
        s_gpu.xf_drawn++;
        s_gpu.tris_drawn++;
        return;
    }
    if (backend_draws()) {                     /* a back end rasterises */
        Nv2aVertex *o = backend_slot();
        if (o) {
            backend_from_xf(va, &o[0]);
            backend_from_xf(vb, &o[1]);
            backend_from_xf(vc, &o[2]);
            s_bcount += 3;
        }
        return;
    }
    for (k = 0; k < 3; k++) {
        if (!s_gpu.xf_seeded)
            s_gpu.xf_min[k] = s_gpu.xf_max[k] = a[k];
        if (a[k] < s_gpu.xf_min[k]) s_gpu.xf_min[k] = a[k];
        if (a[k] > s_gpu.xf_max[k]) s_gpu.xf_max[k] = a[k];
    }
    s_gpu.xf_seeded = 1;
    if (!surface_begin_batch(T.mem))
        return;
    if (s_gpu.depth_test || s_gpu.depth_mask)
        T.zb = zbuf_current(1);
    if (tex_size_from_format(s_gpu.texs[0].color)) {
        su = (float)s_gpu.texs[0].width;
        sv = (float)s_gpu.texs[0].height;
    }
    for (k = 0; k < 3; k++) {
        T.iw[k] = 1.0f / v[k]->pos[3];
        T.uv[k][0] = v[k]->tex[0][0] * su * T.iw[k];
        T.uv[k][1] = v[k]->tex[0][1] * sv * T.iw[k];
    }
    if (T.use_rc) {
        int st, j;
        for (k = 0; k < 3; k++) {
            for (st = 0; st < 4; st++)
                for (j = 0; j < 4; j++)
                    T.stc[k][st][j] = v[k]->tex[st][j] * T.iw[k];
            T.vfog[k] = fog_factor(v[k]->fog[0]);
        }
        /* FOG_COLOR is R in bits 0-7, the reverse of a D3DCOLOR. */
        nv2a_rc_unpack(s_gpu.fog_color, T.fogc);
        { float r = T.fogc[2]; T.fogc[2] = T.fogc[0]; T.fogc[0] = r; }
    }

    T.minx = (int)floorf(fminf(a[0], fminf(b[0], c[0])));
    T.maxx = (int)ceilf (fmaxf(a[0], fmaxf(b[0], c[0])));
    T.miny = (int)floorf(fminf(a[1], fminf(b[1], c[1])));
    T.maxy = (int)ceilf (fmaxf(a[1], fmaxf(b[1], c[1])));
    if (T.minx < (int)s_gpu.clip_x) T.minx = (int)s_gpu.clip_x;
    if (T.miny < (int)s_gpu.clip_y) T.miny = (int)s_gpu.clip_y;
    if (T.maxx > (int)(s_gpu.clip_x + s_gpu.clip_w)) T.maxx = (int)(s_gpu.clip_x + s_gpu.clip_w);
    if (T.maxy > (int)(s_gpu.clip_y + s_gpu.clip_h)) T.maxy = (int)(s_gpu.clip_y + s_gpu.clip_h);
    if (T.maxx > NV_ZBUF_W) T.maxx = NV_ZBUF_W;
    if (T.maxy > NV_ZBUF_H) T.maxy = NV_ZBUF_H;
    if (T.minx >= T.maxx || T.miny >= T.maxy) {
        s_gpu.tris_skipped_offscreen++;
        s_gpu.xf_offscreen++;
        return;
    }
    s_gpu.xf_drawn++;
    T.inv_area = 1.0f / area;
    {
        /* Barycentric gradients, from the edge functions xf_rows uses. */
        float dl[3][2];
        int st, j, ax;
        dl[0][0] = -(c[1] - b[1]) * T.inv_area; dl[0][1] = (c[0] - b[0]) * T.inv_area;
        dl[1][0] = -(a[1] - c[1]) * T.inv_area; dl[1][1] = (a[0] - c[0]) * T.inv_area;
        dl[2][0] = -(b[1] - a[1]) * T.inv_area; dl[2][1] = (b[0] - a[0]) * T.inv_area;
        for (ax = 0; ax < 2; ax++) {
            T.giw[ax] = dl[0][ax] * T.iw[0] + dl[1][ax] * T.iw[1] + dl[2][ax] * T.iw[2];
            if (T.use_rc)
                for (st = 0; st < 4; st++)
                    for (j = 0; j < 2; j++)
                        T.gst[st][j][ax] = dl[0][ax] * T.stc[0][st][j]
                                         + dl[1][ax] * T.stc[1][st][j]
                                         + dl[2][ax] * T.stc[2][st][j];
        }
    }

    xf_queue_push(&T);
    (void)cnt;
    s_gpu.tris_drawn++;
    note_drawn();
}


/* Near-plane clipping.
 *
 * A triangle with a vertex behind the eye (w <= 0) used to be dropped whole.
 * That is invisible for distant geometry and ruinous close up: in a chase
 * view the road under the camera is exactly the set of triangles that reach
 * behind it, so the bottom of the frame showed a hole -- a quarter of every
 * race frame's triangles went this way.
 *
 * Clipping has to happen in clip space, but the D3D epilogue has already
 * divided x, y and z by w and applied the viewport, leaving w alone. Each
 * vertex is taken to (x*w, y*w, z*w, w): screen = clip / w * scale + offset
 * makes that an affine image of clip space, so clipping and interpolating
 * there is exact without knowing the scale. That matters: the viewport is
 * the title's own business -- c[58]/c[59] for most, but SSX 3's programs
 * keep it elsewhere and c[58] reads 0, which turned every clipped triangle
 * into a point. Everything else the vertex carries -- colours, fog, texture
 * coordinates -- is linear in clip space and is interpolated directly.
 *
 * The polygon is clipped against w = NV_CLIP_W and then the near plane
 * z = 0 (Sutherland-Hodgman), divided back by w, and fanned. The near plane
 * is screen z = the viewport's z offset (s_xf_o[2], 0 for D3D). Clipping at
 * w alone let geometry between the eye and the near plane through at huge
 * screen coordinates: torn streaks at the frame's edges. RECOMP_CLIP_NEAR_Z=0
 * clips at w only.
 * ponytail: near planes only; x/y/far fall to the rasteriser's bounds
 * check, which is correct, just slower for huge off-screen triangles. */
#define NV_CLIP_W 1e-3f

/* The z offset of the current batch's screen-space transform (the near
 * plane, see above), scaled like the vertices. Set by xf_set_viewport(). */
static float s_xf_o[3];

static void xf_lerp(const Nv2aVshOutput *a, const Nv2aVshOutput *b, float t,
                    Nv2aVshOutput *out)
{
    const float *pa = (const float *)a, *pb = (const float *)b;
    float *po = (float *)out;
    size_t i, n = sizeof(Nv2aVshOutput) / sizeof(float);
    for (i = 0; i < n; i++)
        po[i] = pa[i] + (pb[i] - pa[i]) * t;
}

/* Signed distance of a vertex in (x*w, y*w, z*w, w) to clip plane `pl`:
 * 0 is w = NV_CLIP_W, 1 the near plane. */
static float xf_clip_dist(const Nv2aVshOutput *v, int pl)
{
    return pl == 0 ? v->pos[3] - NV_CLIP_W : v->pos[2] - s_xf_o[2] * v->pos[3];
}

/* Sutherland-Hodgman: clip polygon in[0..n) against plane pl into out. */
static int xf_clip_poly(const Nv2aVshOutput *in, int n, int pl,
                        Nv2aVshOutput *out)
{
    int i, m = 0;
    for (i = 0; i < n; i++) {
        const Nv2aVshOutput *p = &in[i], *q = &in[(i + 1) % n];
        float dp = xf_clip_dist(p, pl), dq = xf_clip_dist(q, pl);
        if (dp >= 0.0f)
            out[m++] = *p;
        if ((dp >= 0.0f) != (dq >= 0.0f)) {
            Nv2aVshOutput *v = &out[m++];
            xf_lerp(p, q, dp / (dp - dq), v);
            /* Exactly on the plane: at w in the 1e4s the lerp's rounding is
             * bigger than NV_CLIP_W, and a w <= 0 divides to inf/NaN. */
            if (pl == 0)
                v->pos[3] = NV_CLIP_W;
            else
                v->pos[2] = s_xf_o[2] * v->pos[3];
        }
    }
    return m;
}

static void raster_xf_clipped(const Nv2aVshOutput *a, const Nv2aVshOutput *b,
                              const Nv2aVshOutput *c)
{
    static int near_z = -1;
    const Nv2aVshOutput *in[3];
    Nv2aVshOutput p0[8], p1[8];
    int n = 3, i, j, pl, planes, inside = 1;

    if (near_z < 0) {
        const char *e = getenv("RECOMP_CLIP_NEAR_Z");
        near_z = !(e && e[0] == '0');
    }
    planes = near_z ? 2 : 1;
    in[0] = a; in[1] = b; in[2] = c;
    for (i = 0; i < 3; i++) {
        p0[i] = *in[i];
        for (j = 0; j < 3; j++)
            p0[i].pos[j] = in[i]->pos[j] * in[i]->pos[3];
        for (pl = 0; pl < planes; pl++) {
            float d = xf_clip_dist(&p0[i], pl);
            if (d != d || d - d != 0.0f)
                return;                       /* not finite: no position at all */
            if (d < 0.0f)
                inside = 0;
        }
    }
    if (inside) {
        raster_xf_triangle(a, b, c);
        return;
    }
    n = xf_clip_poly(p0, n, 0, p1);
    if (planes > 1 && n)
        n = xf_clip_poly(p1, n, 1, p0);
    else
        memcpy(p0, p1, sizeof p1);
    if (n < 3) {
        s_gpu.tris_behind++;                  /* wholly clipped away */
        return;
    }
    /* Back to screen space: divide by the (now positive) w. */
    for (i = 0; i < n; i++)
        for (j = 0; j < 3; j++)
            p0[i].pos[j] /= p0[i].pos[3];
    for (i = 1; i + 1 < n; i++)
        raster_xf_triangle(&p0[0], &p0[i], &p0[i + 1]);
}

/* About 7 MB, so allocated by the first batch that transforms rather than
 * carried in every build that never turns the executor on. */
static Nv2aVshOutput *s_xf;

/* Does this batch run the title's vertex program? RECOMP_NO_VSH turns the
 * interpreter off (the batch then falls to the screen-space heuristics). */
static int batch_uses_program(void)
{
    static int no_vsh = -1;

    if (no_vsh < 0)
        no_vsh = getenv("RECOMP_NO_VSH") != NULL;
    return (s_gpu.xf_mode & 3) == 2 && !no_vsh;
}

static void post_vertex(Nv2aVshOutput *out);

static int transform_vertex(uint32_t index, Nv2aVshOutput *out)
{
    float in[NV2A_VSH_INPUTS][4];
    uint32_t a;

    if (!batch_uses_program())
        return ffp_vertex(index, out);
    for (a = 0; a < NV2A_VSH_INPUTS; a++) {
        /* An attribute with no array (size 0) reads its current value, the
         * one the SET_VERTEX_DATA* methods left -- as the hardware does --
         * not a fixed 0,0,0,1. SSX 3's sprite program passes its 4x4
         * transforms in v8..v15 this way, set per batch with
         * SET_VERTEX_DATA4F; reading 0,0,0,1 there sent every vertex of
         * its front end to the viewport offset. imm_attr starts at 0,0,0,1,
         * so an attribute nobody set still reads the old default. */
        if (!s_gpu.attr[a].size && a < NV_VERTEX_ATTRS)
            memcpy(in[a], s_gpu.imm_attr[a], sizeof in[a]);
        else
            fetch_attr(&s_gpu.attr[a], index, in[a]);   /* absent: 0,0,0,1 */
    }
    if (!nv2a_vsh_run((const float (*)[4])in, out))
        return 0;
    post_vertex(out);
    return 1;
}

/* What every program vertex gets after the program, wherever it ran. */
static void post_vertex(Nv2aVshOutput *out)
{
    /* oPos.w == 0 comes from a program that never divided by w: x, y and z
     * are already surface units. The hardware draws such a vertex (xemu
     * clamps w away from zero, in front of the eye), but raster_xf_clipped
     * would count it behind the eye. w = 1 draws it at the same place and
     * keeps 1/w finite. -0 stays behind the eye and is clipped, as on xemu. */
    /* ...but a 3D program's vertex can sit exactly on the eye plane too, and
     * then its x, y, z are the clip coordinates times RCC's clamped 1/w,
     * 1.884467e19. Taken as w = 1, such a vertex lands ~1e19 pixels away in
     * front of the eye: a triangle through it is a ray or a sheet across the
     * whole screen (MoH: European Assault's harbour, every few frames). Its w
     * is instead clamped away from zero the way RCC clamps the reciprocal
     * (xemu's clampAwayZeroInf), so x*w gives back the clip coordinate and
     * the near-plane clipper cuts the triangle where the hardware would.
     * The same for any w below RCC's floor. */
    if (out->pos[3] == 0.0f && !signbit(out->pos[3])
        && fabsf(out->pos[0]) < 1e15f && fabsf(out->pos[1]) < 1e15f)
        out->pos[3] = 1.0f;
    else if (fabsf(out->pos[3]) < 5.421011e-20f)
        out->pos[3] = signbit(out->pos[3]) ? -5.421011e-20f : 5.421011e-20f;
    /* The program's viewport is in logical pixels; the surface may be larger
     * (anti-aliasing). */
    out->pos[0] *= s_gpu.aa_sx;
    out->pos[1] *= s_gpu.aa_sy;
}

static void xf_set_viewport(void)
{
    const float *of = nv2a_vsh_constant(59);

    s_xf_o[0] = of[0] * s_gpu.aa_sx;
    s_xf_o[1] = of[1] * s_gpu.aa_sy;
    s_xf_o[2] = of[2];
}

/* Vertex programs on several threads.
 *
 * With the pixels on the GPU, running vertex programs became the executor's
 * largest cost, on one core while the raster pool's sat idle. A batch's
 * vertices are independent (no CXT_WRITE), so the distinct ones are split
 * across a pool of their own: contiguous ranges, one per thread, the caller
 * taking the last. Small batches stay on the executor, where waking the pool
 * would cost more than it saves. */
#define NV_VS_MT_MIN 128
/* At most this many threads (the executor among them): a batch is a few
 * hundred vertices, and every extra thread is one more spinning core. */
#define NV_VS_MT_MAX 4
/* How long an idle worker spins for the next batch before it sleeps, in TSC
 * cycles (~50 us). Batches come tens of microseconds apart while a frame is
 * drawn; waking a sleeping thread and waiting for the last one to finish
 * cost more than the work of a small batch (6% of the executor with events
 * alone), so the pool stays hot through a frame and sleeps between them. */
#define PAR_SPIN_CYCLES 200000ull
typedef void (*ParFn)(uint32_t begin, uint32_t end);
static struct {
    int n;
    HANDLE start[NV_RASTER_MAX_THREADS];
    volatile LONG gen;                  /* bumped once per par_for */
    volatile LONG pending;              /* workers still running this one */
    volatile LONG asleep[NV_RASTER_MAX_THREADS];
    ParFn fn;
    uint32_t total;
} s_par;

static void par_range(int k, uint32_t *b, uint32_t *e)
{
    uint32_t per = (s_par.total + (uint32_t)s_par.n - 1) / (uint32_t)s_par.n;
    *b = per * (uint32_t)k;
    *e = *b + per < s_par.total ? *b + per : s_par.total;
}

static DWORD WINAPI par_worker(LPVOID arg)
{
    int k = (int)(intptr_t)arg;
    LONG seen = 0;
    for (;;) {
        uint64_t t0 = __rdtsc();
        LONG g;
        while ((g = s_par.gen) == seen && __rdtsc() - t0 < PAR_SPIN_CYCLES)
            YieldProcessor();
        if (g == seen) {
            /* Asleep, then look once more: par_for bumps gen before it
             * reads asleep, so one of the two sees the other. */
            InterlockedExchange(&s_par.asleep[k], 1);
            if (s_par.gen == seen)
                WaitForSingleObject(s_par.start[k], INFINITE);
            InterlockedExchange(&s_par.asleep[k], 0);
            continue;
        }
        seen = g;
        {
            uint32_t b, e;
            par_range(k, &b, &e);
            if (b < e)
                s_par.fn(b, e);
        }
        InterlockedDecrement(&s_par.pending);
    }
    return 0;
}

static void par_for(uint32_t total, ParFn fn)
{
    int k;
    if (!s_par.n) {
        s_par.n = raster_pool_size();
        if (s_par.n > NV_VS_MT_MAX)
            s_par.n = NV_VS_MT_MAX;
        for (k = 0; k < s_par.n - 1; k++) {
            s_par.start[k] = CreateEventA(NULL, FALSE, FALSE, NULL);
            CloseHandle(CreateThread(NULL, 0, par_worker, (LPVOID)(intptr_t)k, 0, NULL));
        }
    }
    if (s_par.n <= 1) {
        fn(0, total);
        return;
    }
    s_par.fn = fn;
    s_par.total = total;
    InterlockedExchange(&s_par.pending, s_par.n - 1);
    InterlockedIncrement(&s_par.gen);
    for (k = 0; k < s_par.n - 1; k++)
        if (s_par.asleep[k])
            SetEvent(s_par.start[k]);
    {
        uint32_t b, e;
        par_range(s_par.n - 1, &b, &e);
        if (b < e)
            fn(b, e);
    }
    while (s_par.pending)
        YieldProcessor();
}

static uint32_t *s_u_idx, *s_u_map;
static Nv2aVshOutput *s_u_out;
static volatile LONG s_u_failed;
static uint32_t s_u_used;           /* the program's inputs, for vs_range */

/* A program batch's distinct vertices, four at a time (nv2a_vsh_run4), and
 * only the inputs the program reads fetched: the scalar path fetched all
 * sixteen attributes of every vertex. */
static void vs_range(uint32_t b, uint32_t e)
{
    uint32_t j;
    for (j = b; j < e; j += 4) {
        float in[4][NV2A_VSH_INPUTS][4];
        const float (*ptr[4])[4];
        uint32_t l, a, lanes = e - j < 4 ? e - j : 4;

        for (l = 0; l < lanes; l++) {
            uint32_t ix = s_u_idx[j + l];
            for (a = 0; a < NV2A_VSH_INPUTS; a++) {
                if (!(s_u_used & (1u << a)))
                    continue;
                /* As transform_vertex: an attribute with no array reads
                 * its current value. */
                if (!s_gpu.attr[a].size && a < NV_VERTEX_ATTRS)
                    memcpy(in[l][a], s_gpu.imm_attr[a], sizeof in[l][a]);
                else
                    fetch_attr(&s_gpu.attr[a], ix, in[l][a]);
            }
            ptr[l] = (const float (*)[4])in[l];
        }
        for (; l < 4; l++)
            ptr[l] = ptr[0];
        if (!nv2a_vsh_run4(ptr, lanes, &s_u_out[j])) {
            InterlockedExchange(&s_u_failed, 1);
            return;
        }
        for (l = 0; l < lanes; l++)
            post_vertex(&s_u_out[j + l]);
        {
            /* RECOMP_VSH_CHECK: the same vertices through the scalar
             * interpreter and transform_vertex, compared bit for bit. */
            static int chk = -1;
            static volatile LONG bad, total;
            if (chk < 0)
                chk = getenv("RECOMP_VSH_CHECK") != NULL;
            if (chk)
                for (l = 0; l < lanes; l++) {
                    Nv2aVshOutput ref;
                    LONG t = InterlockedIncrement(&total);
                    if (transform_vertex(s_u_idx[j + l], &ref)
                        && memcmp(&ref, &s_u_out[j + l], sizeof ref)) {
                        const float *x = (const float *)&ref, *y = (const float *)&s_u_out[j + l];
                        int k, nan = 1;
                        for (k = 0; k < (int)(sizeof ref / 4); k++)
                            if (memcmp(&x[k], &y[k], 4) && !(x[k] != x[k] && y[k] != y[k]))
                                nan = 0;
                        if (!nan && InterlockedIncrement(&bad) <= 10)
                            fprintf(stderr, "[VSH-CHECK] vertex %u differs: pos %g %g %g %g"
                                    " vs %g %g %g %g\n", s_u_idx[j + l], x[0], x[1], x[2],
                                    x[3], y[0], y[1], y[2], y[3]);
                    }
                    if (t % 2000000 == 0)
                        fprintf(stderr, "[VSH-CHECK] %ld vertices, %ld differ\n",
                                (long)t, (long)bad);
                }
        }
    }
}

/* Triangles straight from the distinct vertices, for the host GPU.
 *
 * Each triangle used to go through raster_xf_clipped and raster_xf_triangle
 * on its own: three 112-byte vertex copies to test the clip planes, the
 * software rasteriser's setup cleared and filled, then gpu_push converting
 * each corner -- the fog factor included -- again for every triangle a
 * vertex belongs to, five or six in a mesh. Here the plane test and the
 * conversion are done once per distinct vertex, each goes to the GPU once,
 * and a triangle wholly in front of both planes is three indices
 * (nv2a_gpu_draw_indexed). One that crosses a plane still takes
 * raster_xf_clipped, its pieces appended and indexed in order, so what is
 * drawn is unchanged: the same per-vertex arithmetic, the same degenerate
 * and non-finite drops. */
static uint8_t *s_uflag;            /* 0 inside, 1 outside a plane, 2 not finite */
static uint32_t s_u_n;

static int gi_reserve(uint32_t n)
{
    if (s_gi_n + n > s_gi_cap) {
        uint32_t cap = s_gi_cap ? s_gi_cap : 3 * 8192;
        uint32_t *q;
        while (cap < s_gi_n + n)
            cap *= 2;
        q = (uint32_t *)realloc(s_gi, (size_t)cap * sizeof *q);
        if (!q)
            return 0;
        s_gi = q;
        s_gi_cap = cap;
    }
    return 1;
}

static int gv_reserve(uint32_t n)
{
    if (s_gv_n + n > s_gv_cap) {
        uint32_t cap = s_gv_cap ? s_gv_cap : 3 * 4096;
        Nv2aGpuVertex *q;
        while (cap < s_gv_n + n)
            cap *= 2;
        q = (Nv2aGpuVertex *)realloc(s_gv, (size_t)cap * sizeof *q);
        if (!q)
            return 0;
        s_gv = q;
        s_gv_cap = cap;
    }
    return 1;
}

/* RECOMP_WILD_TRIS: count triangles in front of the eye whose corners land
 * more than 100000 pixels out -- the stretched sheets and ribbons -- and say
 * where the first few came from. A check, not a fix. */
static void wild_tri_check(const float *a, const float *b, const float *c)
{
    static int on = -1;
    static unsigned count, shown;
    static DWORD last;
    float m;
    if (on < 0)
        on = getenv("RECOMP_WILD_TRIS") != NULL;
    if (!on)
        return;
    m = fmaxf(fmaxf(fabsf(a[0]), fabsf(b[0])), fabsf(c[0]));
    m = fmaxf(m, fmaxf(fmaxf(fabsf(a[1]), fabsf(b[1])), fabsf(c[1])));
    if (m > 100000.0f) {
        count++;
        if (shown++ < 12)
            fprintf(stderr, "[WILD] flip %u prim %u n %u: (%g %g w %g) (%g %g w %g)"
                    " (%g %g w %g) attr0 %08X stride %u\n", s_gpu.flips, s_gpu.prim,
                    s_gpu.idx_count, a[0], a[1], a[3], b[0], b[1], b[3], c[0], c[1],
                    c[3], s_gpu.attr[0].offset, s_gpu.attr[0].stride);
    }
    if (GetTickCount() - last > 5000) {
        last = GetTickCount();
        fprintf(stderr, "[WILD] %u wild triangles so far (flip %u)\n", count, s_gpu.flips);
    }
}

static void fast_tri(uint32_t base, uint32_t i0, uint32_t i1, uint32_t i2);
static void fast_assemble(uint32_t n)
{
    static int near_z = -1;
    uint32_t u, i, base, j;
    int planes;

    if (near_z < 0) {
        const char *e = getenv("RECOMP_CLIP_NEAR_Z");
        near_z = !(e && e[0] == '0');
    }
    planes = near_z ? 2 : 1;
    /* Anything already queued (nothing, normally) is drawn in order. */
    if (!gi_reserve(s_gv_n))
        return;
    for (j = 0; j < s_gv_n; j++)
        s_gi[s_gi_n++] = j;
    base = s_gv_n;
    if (!gv_reserve(s_u_n))
        return;
    for (u = 0; u < s_u_n; u++) {
        const Nv2aVshOutput *v = &s_u_out[u];
        Nv2aVshOutput c;
        uint8_t f = 0;
        int pl, k;
        c.pos[3] = v->pos[3];
        for (k = 0; k < 3; k++)
            c.pos[k] = v->pos[k] * v->pos[3];
        for (pl = 0; pl < planes; pl++) {
            float d = xf_clip_dist(&c, pl);
            if (d != d || d - d != 0.0f) {
                f = 2;
                break;
            }
            if (d < 0.0f)
                f = 1;
        }
        s_uflag[u] = f;
        if (!f) {
            Nv2aGpuVertex *o = &s_gv[base + u];
            memcpy(o, v, sizeof *o);        /* same layout up to the fog */
            o->fog[0] = fog_factor(v->fog[0]);
            o->fog[1] = o->fog[2] = o->fog[3] = 0.0f;
        }
    }
    s_gv_n = base + s_u_n;
    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3)
            fast_tri(base, i, i + 1, i + 2);
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++)
            fast_tri(base, i, i + 1, i + 2);
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < n; i++)
            fast_tri(base, 0, i, i + 1);
        break;
    case NV_PRIM_QUADS:
        for (i = 0; i + 3 < n; i += 4) {
            fast_tri(base, i, i + 1, i + 2);
            fast_tri(base, i, i + 2, i + 3);
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += 2) {
            fast_tri(base, i, i + 1, i + 3);
            fast_tri(base, i, i + 3, i + 2);
        }
        break;
    default:
        break;
    }
}

static void fast_tri(uint32_t base, uint32_t i0, uint32_t i1, uint32_t i2)
{
    uint32_t u0 = s_u_map[i0], u1 = s_u_map[i1], u2 = s_u_map[i2];
    uint8_t f = s_uflag[u0] | s_uflag[u1] | s_uflag[u2];
    const float *a, *b, *c;
    float area;

    if (f & 2)
        return;                               /* as raster_xf_clipped */
    if (f) {
        /* Crosses a plane: clipped as before, its pieces appended to s_gv
         * by gpu_push, and indexed in the order they were pushed. */
        uint32_t before = s_gv_n, j;
        raster_xf_clipped(&s_u_out[u0], &s_u_out[u1], &s_u_out[u2]);
        if (s_gv_n > before && gi_reserve(s_gv_n - before))
            for (j = before; j < s_gv_n; j++)
                s_gi[s_gi_n++] = j;
        return;
    }
    a = s_u_out[u0].pos; b = s_u_out[u1].pos; c = s_u_out[u2].pos;
    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    if (area == 0.0f || area != area) {
        s_gpu.xf_degenerate++;
        return;
    }
    wild_tri_check(a, b, c);
    if (!gi_reserve(3))
        return;
    s_gi[s_gi_n++] = base + u0;
    s_gi[s_gi_n++] = base + u1;
    s_gi[s_gi_n++] = base + u2;
    s_gpu.xf_drawn++;
    s_gpu.tris_drawn++;
}

static void slow_assemble(uint32_t n);

/* One input of a batch, resolved once for all its vertices: fetch_attr's
 * checks and lookups (the memory base, the span test, the element size)
 * per vertex per attribute were most of vin_range. Same values out: a
 * vertex past the span reads 0,0,0,1, as fetch_attr's refusal does. */
typedef struct {
    int kind;                   /* 0 constant (imm or refused), 1 array */
    uint32_t type, size, stride, max_ix;
    const uint8_t *base;
    float imm[4];
    float *dst;                 /* s_vin column for this input */
} FastAttr;
static FastAttr s_fa[NV2A_VSH_INPUTS];
static uint32_t s_fa_n;

static void fast_attr_setup(void)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t a;
    s_fa_n = 0;
    for (a = 0; a < NV2A_VSH_INPUTS; a++) {
        const VertexAttr *at = &s_gpu.attr[a];
        FastAttr *f;
        if (!(s_u_used & (1u << a)))
            continue;
        f = &s_fa[s_fa_n++];
        memset(f, 0, sizeof *f);
        f->dst = s_vin[s_vin_slot[a]];
        f->imm[3] = 1.0f;
        if (!at->size && a < NV_VERTEX_ATTRS) {
            memcpy(f->imm, s_gpu.imm_attr[a], 16);
            continue;
        }
        if (!at->size || !at->stride)
            continue;
        if (at->type != 0 && at->type != 1 && at->type != 2 && at->type != 4
            && at->type != 5 && at->type != 6)
            continue;                           /* fetch_attr refuses it */
        f->type = at->type;
        f->size = at->size < 4 ? at->size : 4;
        f->stride = at->stride;
        if (s_gpu.inline_active) {
            /* fetch_attr: at + 4 <= inline_count * 4 */
            uint64_t lim = (uint64_t)s_gpu.inline_count * 4;
            if ((uint64_t)at->offset + 4 > lim)
                continue;
            f->max_ix = (uint32_t)((lim - 4 - at->offset) / at->stride);
            f->base = (const uint8_t *)s_gpu.inline_buf + at->offset;
        } else {
            uint64_t lim, need = attr_elem_bytes(at);
            if (!at->offset)
                continue;
            if ((uint64_t)at->offset + need <= (uint64_t)XBOX_CONTIG_SIZE)
                lim = XBOX_CONTIG_SIZE;
            else if (at->offset >= XBOX_CONTIG_BASE
                     && (uint64_t)at->offset + need
                        <= (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE)
                lim = (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE;
            else
                continue;
            f->max_ix = (uint32_t)((lim - need - at->offset) / at->stride);
            f->base = mem + at->offset;
        }
        f->kind = 1;
    }
}

static void vin_range(uint32_t b, uint32_t e)
{
    uint32_t j, k, nu = s_vin_nused;
    for (k = 0; k < s_fa_n; k++) {
        const FastAttr *f = &s_fa[k];
        float *d = f->dst + (size_t)b * nu * 4;
        if (f->kind && f->type == 2 && f->size >= 2) {
            /* Float arrays, nearly every input: a straight copy of size
             * floats and the (0,0,0,1) fill for the rest, no zeroing first
             * and no per-component loop. The same values out as below. */
            const uint32_t sz = f->size;
            for (j = b; j < e; j++, d += (size_t)nu * 4) {
                uint32_t ix = s_u_idx[j];
                if (ix > f->max_ix) {
                    d[0] = d[1] = d[2] = 0.0f; d[3] = 1.0f;
                    continue;
                }
                {
                    const float *q = (const float *)(f->base + (size_t)ix * f->stride);
                    if (sz == 3) {
                        d[0] = q[0]; d[1] = q[1]; d[2] = q[2]; d[3] = 1.0f;
                    } else if (sz == 4) {
                        d[0] = q[0]; d[1] = q[1]; d[2] = q[2]; d[3] = q[3];
                    } else {                               /* 2 */
                        d[0] = q[0]; d[1] = q[1]; d[2] = 0.0f; d[3] = 1.0f;
                    }
                }
            }
            continue;
        }
        for (j = b; j < e; j++, d += (size_t)nu * 4) {
            uint32_t ix = s_u_idx[j], i;
            const uint8_t *q;
            if (!f->kind || ix > f->max_ix) {
                if (f->kind) { d[0] = d[1] = d[2] = 0.0f; d[3] = 1.0f; }
                else memcpy(d, f->imm, 16);
                continue;
            }
            q = f->base + (size_t)ix * f->stride;
            d[0] = d[1] = d[2] = 0.0f;
            d[3] = 1.0f;
            switch (f->type) {
            case 0:
                d[0] = (float)q[2] / 255.0f; d[1] = (float)q[1] / 255.0f;
                d[2] = (float)q[0] / 255.0f; d[3] = (float)q[3] / 255.0f;
                break;
            case 2:
                for (i = 0; i < f->size; i++) d[i] = ((const float *)q)[i];
                break;
            case 4:
                for (i = 0; i < f->size; i++) d[i] = (float)q[i] / 255.0f;
                break;
            case 1:
                for (i = 0; i < f->size; i++) d[i] = (float)((const int16_t *)q)[i] / 32767.0f;
                break;
            case 5:
                for (i = 0; i < f->size; i++) d[i] = (float)((const int16_t *)q)[i];
                break;
            case 6: {
                uint32_t v = *(const uint32_t *)q;
                d[0] = (float)((int32_t)(v << 21) >> 21) / 1023.0f;
                d[1] = (float)((int32_t)(v << 10) >> 21) / 1023.0f;
                d[2] = (float)((int32_t)v >> 22) / 511.0f;
                break;
            }
            }
        }
    }
}

/* The batch's triangles as indices into its distinct vertices, in the order
 * slow_assemble draws them. Clipping and the rest happen on the GPU. */
static void gvs_assemble(uint32_t n)
{
    uint32_t i, tris = 0;
    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:      tris = n / 3; break;
    case NV_PRIM_TRIANGLE_STRIP:
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:        tris = n >= 3 ? n - 2 : 0; break;
    case NV_PRIM_QUADS:          tris = (n / 4) * 2; break;
    case NV_PRIM_QUAD_STRIP:     tris = n >= 4 ? ((n - 2) / 2) * 2 : 0; break;
    default: break;
    }
    if (!tris || !gi_reserve(tris * 3))
        return;
#define GVS_TRI(x, y, z) do { s_gi[s_gi_n++] = s_u_map[x]; \
        s_gi[s_gi_n++] = s_u_map[y]; s_gi[s_gi_n++] = s_u_map[z]; } while (0)
    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3) GVS_TRI(i, i + 1, i + 2);
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++) GVS_TRI(i, i + 1, i + 2);
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < n; i++) GVS_TRI(0, i, i + 1);
        break;
    case NV_PRIM_QUADS:
        for (i = 0; i + 3 < n; i += 4) {
            GVS_TRI(i, i + 1, i + 2);
            GVS_TRI(i, i + 2, i + 3);
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += 2) {
            GVS_TRI(i, i + 1, i + 3);
            GVS_TRI(i, i + 3, i + 2);
        }
        break;
    default:
        break;
    }
#undef GVS_TRI
    s_gpu.xf_drawn += tris;
    s_gpu.tris_drawn += tris;
}

/* RECOMP_FLUSH_PROF: where raster_batch_program spends its cycles. */
static uint64_t s_gp[9], s_gp_t, s_gp_n, s_gp_nu, s_gp_nidx, s_gp_nattr;
#define GP_MARK(k) do { if (s_fp_on > 0) { uint64_t _t = __rdtsc();     s_gp[k] += _t - s_gp_t; s_gp_t = _t; } } while (0)

void nv2a_pb_gather_prof_report(void)
{
    if (s_fp_on <= 0 || !s_gp_n)
        return;
    fprintf(stderr, "[GATHER-PROF] cycles/batch over %llu batches: dedup %llu"
            " vin %llu rest %llu fmt+tex %llu assemble %llu flush-call %llu\n",
            (unsigned long long)s_gp_n, (unsigned long long)(s_gp[0] / s_gp_n),
            (unsigned long long)(s_gp[1] / s_gp_n),
            (unsigned long long)(s_gp[2] / s_gp_n),
            (unsigned long long)(s_gp[3] / s_gp_n),
            (unsigned long long)(s_gp[4] / s_gp_n),
            (unsigned long long)(s_gp[5] / s_gp_n));
    fprintf(stderr, "[GATHER-PROF]   vin split: prepare %llu attr-setup %llu"
            " fetch %llu | per batch: %llu distinct vertices, %llu indices,"
            " %llu inputs\n",
            (unsigned long long)(s_gp[6] / s_gp_n),
            (unsigned long long)(s_gp[7] / s_gp_n),
            (unsigned long long)(s_gp[8] / s_gp_n),
            (unsigned long long)(s_gp_nu / s_gp_n),
            (unsigned long long)(s_gp_nidx / s_gp_n),
            (unsigned long long)(s_gp_nattr / s_gp_n));
    memset(s_gp, 0, sizeof s_gp);
    s_gp_n = s_gp_nu = s_gp_nidx = s_gp_nattr = 0;
}

static void raster_batch_program(void)
{
    int fast = 0;
    s_gvs = 0;
    uint32_t i, n = s_gpu.idx_count;
    if (s_fp_on > 0) {
        s_gp_t = __rdtsc();
        s_gp_n++;
    }

    /* Indexed meshes name most vertices several times; a vertex's result
     * depends only on its index for the whole batch, so each is run once.
     * Direct-mapped by index, holding the slot in s_xf that has it. Not
     * when the program writes constants (CXT_WRITE), where a later vertex
     * can see what an earlier one wrote. */
    enum { VCACHE = 4096 };
    static uint32_t vc_idx[VCACHE], vc_slot[VCACHE], vc_batch[VCACHE], batch_no;
    int reuse = batch_uses_program() ? !nv2a_vsh_cxt_write() : 1;

    if (!s_xf && !(s_xf = (Nv2aVshOutput *)calloc(NV_MAX_INDICES, sizeof *s_xf)))
        return;
    if (++batch_no == 0) {                 /* wrapped: forget every entry */
        memset(vc_batch, 0, sizeof vc_batch);
        batch_no = 1;
    }
    /* Every program batch without constant writes, large or small: the
     * four-wide interpreter is the cheaper one either way, and only the
     * large ones go to the pool. */
    if (reuse && batch_uses_program() && !nv2a_vsh_cxt_write()
        && (s_ftrace != 2 || getenv("RECOMP_GPU_VS_TRACE"))
        && (s_u_idx || ((s_u_idx = (uint32_t *)malloc(NV_MAX_INDICES * 4))
                        && (s_u_map = (uint32_t *)malloc(NV_MAX_INDICES * 4))
                        && (s_u_out = (Nv2aVshOutput *)malloc(NV_MAX_INDICES * sizeof *s_u_out))))
        && s_u_map && s_u_out) {
        /* The distinct vertices, in first-use order; then all of them at
         * once on the pool; then every index takes its vertex's result. */
        uint32_t nu = 0;
        for (i = 0; i < n; i++) {
            uint32_t ix = s_gpu.idx[i], h = (ix ^ (ix >> 12)) & (VCACHE - 1);
            if (vc_batch[h] == batch_no && vc_idx[h] == ix) {
                s_u_map[i] = vc_slot[h];
                continue;
            }
            s_u_idx[nu] = ix;
            s_u_map[i] = nu;
            vc_batch[h] = batch_no;
            vc_idx[h] = ix;
            vc_slot[h] = nu++;
        }
        GP_MARK(0);
        nv2a_vsh_prepare();
        s_u_used = nv2a_vsh_inputs_used();     /* decoded here, not on the pool */
        s_u_failed = 0;
        {
            /* The GPU runs the program (RECOMP_GPU_VS=0: the CPU does). */
            static int gvs_env = -1;
            uint32_t bpp = surface_bpp(), a, k = 0;
            if (gvs_env < 0) {
                /* On unless RECOMP_GPU_VS=0 (played through on MoH: European
                 * Assault's heaviest scenes, 2026-10-23). */
                const char *e = getenv("RECOMP_GPU_VS");
                gvs_env = !(e && e[0] == '0');
            }
            if (gvs_env && gpu_on() && !backend_draws() && (bpp == 2 || bpp == 4)
                && nv2a_gpu_program_ok()) {
                uint32_t pn, pv;
                nv2a_vsh_program(&pn, &pv);
                for (a = 0; a < NV2A_VSH_INPUTS; a++)
                    s_vin_slot[a] = (s_u_used & (1u << a)) ? k++ : 0;
                s_vin_nused = k ? k : 1;
                if ((size_t)nu * s_vin_nused > s_vin_cap) {
                    free(s_vin);
                    s_vin_cap = (uint32_t)((size_t)nu * s_vin_nused * 2);
                    s_vin = (float (*)[4])malloc((size_t)s_vin_cap * 16);
                    if (!s_vin)
                        s_vin_cap = 0;
                }
                if (s_vin && pn) {
                    if (!k)
                        memset(s_vin, 0, (size_t)nu * 16);
                    GP_MARK(6);
                    fast_attr_setup();
                    GP_MARK(7);
                    /* A fetch is cheap: only big batches are worth the
                     * pool's wake-up and join. */
                    if (nu >= 2048 && raster_pool_size() > 1)
                        par_for(nu, vin_range);
                    else
                        vin_range(0, nu);
                    GP_MARK(8);
                    s_gp_nu += nu;
                    s_gp_nidx += n;
                    s_gp_nattr += s_fa_n;
                    s_vin_n = nu;
                    s_u_n = nu;
                    s_gvs = 1;
                    {
                        /* RECOMP_GPU_VS_CHECK: one batch in 25 also on the
                         * CPU, to compare at the flush. */
                        static int chk = -1;
                        static unsigned cnt;
                        if (chk < 0)
                            chk = getenv("RECOMP_GPU_VS_CHECK") != NULL;
                        s_gvs_check = chk && ((cnt++ % 25) == 0 || s_ftrace == 2);
                        if (s_gvs_check) {
                            if (nu >= NV_VS_MT_MIN && raster_pool_size() > 1)
                                par_for(nu, vs_range);
                            else
                                vs_range(0, nu);
                            if (s_u_failed)
                                s_gvs_check = 0;
                        }
                    }
                }
            }
        }
        GP_MARK(1);
        if (!s_gvs) {
            if (nu >= NV_VS_MT_MIN && raster_pool_size() > 1)
                par_for(nu, vs_range);
            else
                vs_range(0, nu);
            if (s_u_failed)
                return;                                /* no program loaded */
        }
        {
            static int huge = -1;
            uint32_t bpp = surface_bpp();
            if (huge < 0)
                huge = getenv("RECOMP_HUGE_TRI") != NULL;
            if (!s_uflag)
                s_uflag = (uint8_t *)malloc(NV_MAX_INDICES);
            /* Off unless RECOMP_GPU_FAST=1: in some places of MoH: European
             * Assault (fixed spots, fixed shapes) it drew large stray
             * triangles that the per-triangle path does not, and the cause is
             * not found yet. RECOMP_GPU_CHECK_FAST compares the two. */
            static int no_fast = -1;
            if (no_fast < 0) {
                const char *e = getenv("RECOMP_GPU_FAST");
                no_fast = !(e && *e == '1') || getenv("RECOMP_GPU_NO_FAST") != NULL;
            }
            fast = gpu_on() && !backend_draws() && (bpp == 2 || bpp == 4)
                   && !huge && !no_fast && s_uflag;
            s_u_n = nu;
        }
        /* The fast path reads the distinct vertices; s_xf only feeds the
         * traces then, which look at the first few. The GPU path has no
         * transformed vertices here at all. */
        if (s_gvs || s_ftrace == 2)
            fast = 0;
        else
            for (i = 0; i < (fast && n > 4 ? 4u : n); i++)
                s_xf[i] = s_u_out[s_u_map[i]];
    } else
    for (i = 0; i < n; i++) {
        uint32_t ix = s_gpu.idx[i], h = (ix ^ (ix >> 12)) & (VCACHE - 1);
        if (reuse && vc_batch[h] == batch_no && vc_idx[h] == ix) {
            s_xf[i] = s_xf[vc_slot[h]];
            continue;
        }
        if (!transform_vertex(ix, &s_xf[i]))
            return;                                    /* no program loaded */
        /* RECOMP_PIXEL_WATCH=-2,-2 in a traced frame: step through the first
         * vertex that comes out saturated red, once. */
        if (s_ftrace == 2 && s_pixwatch_x == -2 && batch_uses_program()
            && s_xf[i].d0[0] > 0.99f && s_xf[i].d0[1] < 0.01f) {
            static int stepped;
            extern int nv2a_vsh_step_trace;
            if (!stepped++) {
                Nv2aVshOutput tmp;
                nv2a_vsh_step_trace = 1;
                transform_vertex(ix, &tmp);
                nv2a_vsh_step_trace = 0;
            }
        }
        vc_batch[h] = batch_no;
        vc_idx[h] = ix;
        vc_slot[h] = i;
    }
    GP_MARK(2);
    xf_set_viewport();
    {
        const VertexAttr *tc = texcoord_attr();
        s_xf_no_tex = !batch_uses_program() && !(tc->offset && tc->stride);
    }
    if (batch_uses_program()) {
        s_gpu.batches_program++;
        s_gpu.verts_program += n;
    } else {
        static int ftrace = -1;

        s_gpu.batches_ffp++;
        /* RECOMP_FFP_TRACE: the matrix and the first vertices of the first few
         * fixed-function batches, raw and transformed -- the one view that
         * tells a wrong matrix layout from wrong vertex data. */
        if (ftrace < 0)
            ftrace = getenv("RECOMP_FFP_TRACE") != NULL;
        if (ftrace && s_gpu.batches_ffp <= 4) {
            const float *m = s_gpu.composite;
            float in[4];

            fprintf(stderr, "  [FFP] batch %u prim %u n %u mode 0x%X"
                            " clip %ux%u+%u+%u aa %gx%g\n"
                            "  [FFP]   M = %g %g %g %g | %g %g %g %g |"
                            " %g %g %g %g | %g %g %g %g\n",
                    s_gpu.batches_ffp, s_gpu.prim, n, s_gpu.xf_mode,
                    s_gpu.clip_w, s_gpu.clip_h, s_gpu.clip_x, s_gpu.clip_y,
                    s_gpu.aa_sx, s_gpu.aa_sy,
                    m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
                    m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
            for (i = 0; i < n && i < 4; i++) {
                fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], in);
                fprintf(stderr, "  [FFP]   v%u (%g %g %g %g) -> (%g %g %g, w %g)\n",
                        s_gpu.idx[i], in[0], in[1], in[2], in[3],
                        s_xf[i].pos[0], s_xf[i].pos[1], s_xf[i].pos[2],
                        s_xf[i].pos[3]);
            }
        }
    }
    if (s_gpu.blend_enable) {
        uint32_t pair = s_gpu.blend_sfactor << 16 | (s_gpu.blend_dfactor & 0xFFFF);
        int j;
        for (j = 0; j < s_gpu.blend_npairs && s_gpu.blend_pairs[j] != pair; j++)
            ;
        if (j == s_gpu.blend_npairs && j < 16)
            s_gpu.blend_pairs[s_gpu.blend_npairs++] = pair;
    }
    {
        /* RECOMP_VSH_TRACE=<n>: print n program batches -- attribute setup,
         * raw inputs, key constants, and what came out. */
        static int left = -1;
        if (left < 0) {
            const char *t = getenv("RECOMP_VSH_TRACE");
            left = t ? atoi(t) : 0;
        }
        /* Spread out: one every 20000 program batches, so a run that spends
         * its first half in menus still traces the 3D scene. */
        if (left > 0 && n >= 3 && s_gpu.batches_program % 20000 == 0) {
            float in[4];
            left--;
            fprintf(stderr, "[VTRACE] prim %u n %u idx %u %u %u\n", s_gpu.prim,
                    n, s_gpu.idx[0], s_gpu.idx[1], s_gpu.idx[2]);
            for (i = 0; i < NV_VERTEX_ATTRS; i++) {
                const VertexAttr *at = &s_gpu.attr[i];
                if (!at->size)
                    continue;
                fetch_attr(at, s_gpu.idx[0], in);
                fprintf(stderr, "[VTRACE]   v%u off %08X type %u size %u"
                        " stride %u = %g %g %g %g\n", i, at->offset, at->type,
                        at->size, at->stride, in[0], in[1], in[2], in[3]);
            }
            {
                static const uint32_t cs[] = {58, 59, 96, 97, 112, 113, 114, 115};
                for (i = 0; i < 8; i++) {
                    const float *c = nv2a_vsh_constant(cs[i]);
                    fprintf(stderr, "[VTRACE]   c[%u] %g %g %g %g%c", cs[i],
                            c[0], c[1], c[2], c[3], 10);
                }
            }
            for (i = 0; i < 3; i++)
                fprintf(stderr, "[VTRACE]   out%u pos %g %g %g %g\n", i,
                        s_xf[i].pos[0], s_xf[i].pos[1], s_xf[i].pos[2],
                        s_xf[i].pos[3]);
        }
    }
    for (i = 0; i < NV2A_VSH_INPUTS; i++) {
        const VertexAttr *at = &s_gpu.attr[i];
        uint32_t f = at->type | (at->size << 4) | (i << 8), j;
        if (!at->size || !at->stride)
            continue;
        for (j = 0; j < (uint32_t)s_gpu.xf_nfmt && s_gpu.xf_fmt[j] != f; j++)
            ;
        if (j == (uint32_t)s_gpu.xf_nfmt && s_gpu.xf_nfmt < 16)
            s_gpu.xf_fmt[s_gpu.xf_nfmt++] = f;
    }
    if (s_gpu.texs[0].valid)
        note_texture_use();

    GP_MARK(3);
    if (s_gvs)
        gvs_assemble(n);
    else if (fast) {
        /* RECOMP_GPU_CHECK_FAST: draw the batch the old way as well and
         * compare, vertex for vertex, what the GPU would be given. */
        static int check = -1;
        if (check < 0)
            check = getenv("RECOMP_GPU_CHECK_FAST") != NULL;
        if (check && s_gv_n == 0 && s_gi_n == 0) {
            static Nv2aGpuVertex *ref;
            static uint32_t ref_cap, bad, batches;
            uint32_t nref, k;
            for (i = 0; i < n; i++)
                s_xf[i] = s_u_out[s_u_map[i]];
            slow_assemble(n);
            nref = s_gv_n;
            if (nref > ref_cap) {
                free(ref);
                ref_cap = nref * 2;
                ref = (Nv2aGpuVertex *)malloc((size_t)ref_cap * sizeof *ref);
            }
            if (ref && nref)
                memcpy(ref, s_gv, (size_t)nref * sizeof *ref);
            s_gv_n = 0;
            fast_assemble(n);
            batches++;
            {
                int diff = s_gi_n != nref;
                uint32_t at = 0;
                for (k = 0; !diff && k < nref; k++)
                    if (memcmp(&ref[k], &s_gv[s_gi[k]], sizeof *ref)) {
                        diff = 1;
                        at = k;
                    }
                if (diff && bad++ < 20) {
                    fprintf(stderr, "[CHECK-FAST] batch %u prim %u n %u uniq %u: old %u"
                            " vertices, fast %u indices%s\n", batches,
                            s_gpu.prim, n, s_u_n, nref, s_gi_n,
                            s_gi_n == nref ? " (contents differ)" : "");
                    if (s_gi_n == nref)
                        fprintf(stderr, "[CHECK-FAST]   at %u (index %u): old pos %g %g %g %g"
                                " fast %g %g %g %g\n", at, s_gi[at],
                                ref[at].pos[0], ref[at].pos[1], ref[at].pos[2], ref[at].pos[3],
                                s_gv[s_gi[at]].pos[0], s_gv[s_gi[at]].pos[1],
                                s_gv[s_gi[at]].pos[2], s_gv[s_gi[at]].pos[3]);
                }
                if (batches % 20000 == 0)
                    fprintf(stderr, "[CHECK-FAST] %u batches, %u differ\n",
                            batches, bad);
            }
        } else {
            if (check) {
                static unsigned skipped;
                if (skipped++ < 20)
                    fprintf(stderr, "[CHECK-FAST] not checked: %u vertices and %u"
                            " indices already queued (prim %u n %u)\n",
                            s_gv_n, s_gi_n, s_gpu.prim, n);
            }
            fast_assemble(n);
        }
    } else
        slow_assemble(n);
    GP_MARK(4);
    /* The batch's triangles, all at once (see xf_queue_push). */
    xf_queue_flush();
    if (backend_draws())
        backend_flush(!s_xf_no_tex);
    GP_MARK(5);
}

/* Triangles one at a time through raster_xf_clipped, from s_xf. */
static void slow_assemble(uint32_t n)
{
    uint32_t i;
    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3)
            raster_xf_clipped(&s_xf[i], &s_xf[i+1], &s_xf[i+2]);
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++)
            raster_xf_clipped(&s_xf[i], &s_xf[i+1], &s_xf[i+2]);
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < n; i++)
            raster_xf_clipped(&s_xf[0], &s_xf[i], &s_xf[i+1]);
        break;
    case NV_PRIM_QUADS:
        for (i = 0; i + 3 < n; i += 4) {
            raster_xf_clipped(&s_xf[i], &s_xf[i+1], &s_xf[i+2]);
            raster_xf_clipped(&s_xf[i], &s_xf[i+2], &s_xf[i+3]);
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += 2) {
            raster_xf_clipped(&s_xf[i], &s_xf[i+1], &s_xf[i+3]);
            raster_xf_clipped(&s_xf[i], &s_xf[i+3], &s_xf[i+2]);
        }
        break;
    default:
        break;
    }
}

static void raster_batch_screen(void);

static void raster_batch(void)
{
    if (s_gpu.idx_count < 3)
        return;
    if (batch_uses_program() || batch_is_ffp()) {
        raster_batch_program();
        return;
    }
    if (!batch_is_screen_space()) {
        s_gpu.batches_untransformed++;
        return;
    }
    /* The CPU draws this one into guest memory: what the GPU drew there
     * goes back first, and the GPU copy takes the result afterwards. */
    if (gpu_on() && s_gpu.color_offset && s_gpu.pitch) {
        uint32_t base = dma_resolve(s_gpu.color_offset);
        uint32_t bytes = (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch;
        nv2a_gpu_cpu_write(base, bytes, 0);
        raster_batch_screen();
        nv2a_gpu_cpu_write(base, bytes, 1);
        return;
    }
    raster_batch_screen();
}

/* raster_batch's screen-space half: triangles the CPU draws itself. */
static void raster_batch_screen(void)
{
    uint32_t i;
    uint32_t before = s_gpu.tris_drawn;
    int textured = 0;

    /* Count why, once per batch: the texture stage cannot change inside one. */
    {
        const VertexAttr *tc = texcoord_attr();

        if (!(tc->offset && tc->stride))
            s_gpu.batches_no_uv++;
        else if (!s_gpu.texs[0].valid)
            s_gpu.batches_no_tex++;
        else {
            s_gpu.batches_textured++;
            textured = 1;
            note_texture_use();
        }
    }

    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < s_gpu.idx_count; i += 3)
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+2],
                           vertex_color(s_gpu.idx[i]));
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < s_gpu.idx_count; i++)
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+2],
                           vertex_color(s_gpu.idx[i]));
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < s_gpu.idx_count; i++)
            raster_indexed(s_gpu.idx[0], s_gpu.idx[i], s_gpu.idx[i+1],
                           vertex_color(s_gpu.idx[0]));
        break;
    case NV_PRIM_QUADS:
        /* Independent quads, four vertices each. A batch of eight is two
         * quads, not one six-triangle fan around the first vertex; with
         * exactly four the two agreed, which is why sharing the fan arm
         * looked right. */
        for (i = 0; i + 3 < s_gpu.idx_count; i += 4) {
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+2],
                           vertex_color(s_gpu.idx[i]));
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+2], s_gpu.idx[i+3],
                           vertex_color(s_gpu.idx[i]));
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        /* Each vertex pair past the first closes another quad against the
         * pair before it. */
        for (i = 0; i + 3 < s_gpu.idx_count; i += 2) {
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+3],
                           vertex_color(s_gpu.idx[i]));
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+3], s_gpu.idx[i+2],
                           vertex_color(s_gpu.idx[i]));
        }
        break;
    default:
        break;                             /* points and lines: not yet */
    }
    if (backend_draws())
        backend_flush(textured);

    if (s_gpu.tris_drawn && (s_gpu.tris_drawn % 500) == 0)
        fprintf(stderr, "  [GPU] %u triangles rasterised\n", s_gpu.tris_drawn);

    /* Capture the surface while the geometry is still on it.
     *
     * The periodic report dumps too, but a title clears every frame and draws
     * in only some of them, so a report almost always lands on a surface that
     * was wiped a moment ago -- which reads as "nothing was drawn" when the
     * triangles went down correctly just before it. A few frames that actually
     * contain geometry are worth more than any number of clears. */
    if (s_gpu.tris_drawn != before && s_drawn_dumps < FB_DUMP_AFTER_DRAW
        && !s_flip_dumping) {
        s_drawn_dumps++;
        dump_surface_bmp();
    }
}

/* What a batch actually contains. Before anything can be rasterised, the
 * question is what space attribute 0 arrives in: a title running a vertex
 * program hands over object-space positions that mean nothing without running
 * it, while pre-transformed screen-space coordinates can be drawn directly. */
/* RECOMP_FRAME_TRACE=<flag file>: once the file exists, log every batch of
 * the next whole frame (flip to flip) -- where it drew, with what texture,
 * blend and depth state, and how many pixels it actually wrote. "The frame
 * is black" has many causes and this is what tells them apart. */

extern void nv2a_gpu_diag_header(void);

/* The head of a Ctrl+F12 report frame: how big the caches are, so a report says what state the session was in. */
static void report_header(void)
{
    typedef struct { DWORD cb, PageFaultCount; SIZE_T Peak, WS, QPPP, QPNPP, Pf, PfPeak, Pagefile, PagefilePeak, Private; } Pmc;
    typedef BOOL (WINAPI *PmiFn)(HANDLE, Pmc *, DWORD);
    uint32_t i, used = 0;
    Pmc pm;
    PmiFn fn = (PmiFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
    MEMORYSTATUSEX ms;

    for (i = 0; i < TEXDEC_SLOTS; i++)
        if (s_texdec_tab[i].gen)
            used++;
    fprintf(stderr, "[BDIAG] ---- black-ground report: flip %u, uptime %lu s ----\n", s_gpu.flips,
            (unsigned long)(GetTickCount64() / 1000ull));
    fprintf(stderr, "[BDIAG] texdec: slots in use %u/%u decodes %llu texels %llu rechecks %llu changed %llu invals %llu"
                    " | tick %u serial %u gen %u epoch %u\n",
            used, (unsigned)TEXDEC_SLOTS, (unsigned long long)s_texdec_decodes, (unsigned long long)s_texdec_texels,
            (unsigned long long)s_texdec_rechecks, (unsigned long long)s_texdec_changed,
            (unsigned long long)s_texdec_invals, s_texdec_tick, s_texdec_serial, s_texdec_gen, s_texdec_epoch);
    memset(&pm, 0, sizeof pm);
    pm.cb = sizeof pm;
    ms.dwLength = sizeof ms;
    if (fn && fn(GetCurrentProcess(), &pm, sizeof pm) && GlobalMemoryStatusEx(&ms))
        fprintf(stderr, "[BDIAG] memory: process private %llu MB working set %llu MB | system free %llu of %llu MB\n",
                (unsigned long long)(pm.Private >> 20), (unsigned long long)(pm.WS >> 20),
                (unsigned long long)(ms.ullAvailPhys >> 20), (unsigned long long)(ms.ullTotalPhys >> 20));
    nv2a_gpu_diag_header();
}

static void frame_trace_flip(void)
{
    static const char *flag = (const char *)-1;
    static int capturing, report;
    LONG req;
    extern volatile LONG g_fb_capture_request;

    /* F9 in the window (fb_present.c): trace the next frame, then save its
     * picture as captures\capNNNNN.bmp beside the log. Ctrl+F12 (request 2)
     * is the player's report: the same trace plus report_header, no bitmap
     * (F12's own screenshot is the picture). */
    if (capturing && s_ftrace == 2) {
        s_ftrace = 0;
        capturing = 0;
        fprintf(stderr, "[FTRACE] end of frame (%s)\n", report ? "report" : "F9 capture");
        if (!report) {
            CreateDirectoryA("captures", NULL);
            s_dump_prefix = "captures\\cap";
            dump_surface_bmp();
            s_dump_prefix = NULL;
        }
        report = 0;
        fflush(stderr);
        return;
    }
    if (flag == (const char *)-1 && getenv("RECOMP_PIXEL_WATCH"))
        sscanf(getenv("RECOMP_PIXEL_WATCH"), "%d,%d", &s_pixwatch_x, &s_pixwatch_y);
    if (s_ftrace == 0 && (req = InterlockedExchange(&g_fb_capture_request, 0)) != 0) {
        capturing = 1;
        report = req == 2;
        s_ftrace = 2;
        if (report)
            report_header();
        fprintf(stderr, "[FTRACE] frame begins (flip %u, %s)\n", s_gpu.flips, report ? "report" : "F9 capture");
        return;
    }
    if (flag == (const char *)-1) {
        flag = getenv("RECOMP_FRAME_TRACE");
        /* Read for an F9 capture too, not only a flag-file trace. */
        if (getenv("RECOMP_PIXEL_WATCH"))
            sscanf(getenv("RECOMP_PIXEL_WATCH"), "%d,%d", &s_pixwatch_x, &s_pixwatch_y);
    }
    if (!flag)
        return;
    if (s_ftrace == 3) {
        /* Deleting the flag file re-arms the trace for the next time it
         * appears, so one run can trace several moments. */
        FILE *f = fopen(flag, "rb");
        if (f)
            fclose(f);
        else
            s_ftrace = 0;
        return;
    }
    if (s_ftrace == 2) {
        s_ftrace = 3;
        fprintf(stderr, "[FTRACE] end of frame\n");
        return;
    }
    if (s_ftrace == 0) {
        FILE *f = fopen(flag, "rb");
        if (!f)
            return;
        fclose(f);
        s_ftrace = 2;
        fprintf(stderr, "[FTRACE] frame begins (flip %u)\n", s_gpu.flips);
    }
}

static void draw_primitive(void)
{
    float v[4];
    uint32_t i;

    if (!s_gpu.prim || !s_gpu.idx_count)
        return;
    s_gpu.draws++;
    if ((s_gpu.draws % 200) == 0) {
        static int drawlog = -1;
        if (drawlog < 0)
            drawlog = getenv("RECOMP_GPU_DRAWLOG") != NULL;
        if (drawlog)
            fprintf(stderr, "  [GPU] draw #%u\n", s_gpu.draws);
    }
    s_gpu.verts += s_gpu.idx_count;

    /* How many batches carry coordinates at all, and what range they span.
     * A pipeline that decodes perfectly and draws nothing is indistinguishable
     * from one that never ran, unless the vertices themselves are measured. */
    {
        float p[4];
        if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[0], p)) {
            if (p[0] != 0.0f || p[1] != 0.0f || p[2] != 0.0f) {
                s_gpu.nonzero_draws++;
                if (p[0] < s_gpu.min_x) s_gpu.min_x = p[0];
                if (p[0] > s_gpu.max_x) s_gpu.max_x = p[0];
                if (p[1] < s_gpu.min_y) s_gpu.min_y = p[1];
                if (p[1] > s_gpu.max_y) s_gpu.max_y = p[1];
            }
        }
    }

    {
        uint32_t t0 = s_gpu.tris_drawn;
        uint64_t p0 = s_px_count;
        raster_batch();
        if (s_ftrace == 2) {
            fprintf(stderr, "[FTRACE] %s prim %u n %u surf %08X %ux%u+%u+%u"
                    " pitch %u | tex %s %08X %ux%u fmt %02X | blend %u %X/%X"
                    " eq %X | z test %u func %X mask %u | tris %u px %llu\n",
                    (s_gpu.xf_mode & 3) == 2 ? "PRG" : "FIX", s_gpu.prim,
                    s_gpu.idx_count, s_gpu.color_offset, s_gpu.clip_w,
                    s_gpu.clip_h, s_gpu.clip_x, s_gpu.clip_y, s_gpu.pitch,
                    s_gpu.texs[0].valid ? "on" : "off", s_gpu.texs[0].offset,
                    s_gpu.texs[0].width, s_gpu.texs[0].height, s_gpu.texs[0].color,
                    s_gpu.blend_enable, s_gpu.blend_sfactor,
                    s_gpu.blend_dfactor, s_gpu.blend_equation,
                    s_gpu.depth_test, s_gpu.depth_func, s_gpu.depth_mask,
                    s_gpu.tris_drawn - t0,
                    (unsigned long long)(s_px_count - p0));
            if ((s_gpu.xf_mode & 3) == 2 && s_xf)
                fprintf(stderr, "[FTRACE]     v0 %g %g %g %g  v1 %g %g  v2 %g %g%c",
                        s_xf[0].pos[0], s_xf[0].pos[1], s_xf[0].pos[2],
                        s_xf[0].pos[3], s_xf[1].pos[0], s_xf[1].pos[1],
                        s_xf[2].pos[0], s_xf[2].pos[1], 10);
            if ((s_gpu.xf_mode & 3) == 2 && s_xf && s_gpu.idx_count) {
                uint32_t a, k, nf = 0;
                float bx0 = 1e30f, bx1 = -1e30f, by0 = 1e30f, by1 = -1e30f;
                /* Where the batch lands on screen: a sheet or a ray across
                 * the frame shows up as a bounding box far past it. */
                for (k = 0; k < s_gpu.idx_count; k++) {
                    const float *q = s_xf[k].pos;
                    if (!(q[3] > 0.0f))
                        continue;
                    nf++;
                    if (q[0] < bx0) bx0 = q[0];
                    if (q[0] > bx1) bx1 = q[0];
                    if (q[1] < by0) by0 = q[1];
                    if (q[1] > by1) by1 = q[1];
                }
                fprintf(stderr, "[FTRACE]     bbox x %g..%g y %g..%g (%u of %u in front)\n",
                        bx0, bx1, by0, by1, nf, s_gpu.idx_count);
                fprintf(stderr, "[FTRACE]     d0 %.3f %.3f %.3f %.3f  d1 %.3f %.3f %.3f | attrs",
                        s_xf[0].d0[0], s_xf[0].d0[1], s_xf[0].d0[2], s_xf[0].d0[3],
                        s_xf[0].d1[0], s_xf[0].d1[1], s_xf[0].d1[2]);
                for (a = 0; a < NV_VERTEX_ATTRS; a++) {
                    float in[4];
                    if (s_gpu.attr[a].size) {
                        fetch_attr(&s_gpu.attr[a], s_gpu.idx[0], in);
                        fprintf(stderr, " v%u:t%u/%u(%g %g %g %g)", a, s_gpu.attr[a].type,
                                s_gpu.attr[a].size, in[0], in[1], in[2], in[3]);
                    } else if (s_gpu.imm_attr[a][0] != 0.0f || s_gpu.imm_attr[a][1] != 0.0f
                               || s_gpu.imm_attr[a][2] != 0.0f) {
                        fprintf(stderr, " v%u:imm(%g %g %g %g)", a, s_gpu.imm_attr[a][0],
                                s_gpu.imm_attr[a][1], s_gpu.imm_attr[a][2], s_gpu.imm_attr[a][3]);
                    }
                }
                fputc('\n', stderr);
            }
            if (s_gpu.rc_seen) {
                int st;
                fprintf(stderr, "[FTRACE]     rc stages %u ctl %08X prog %05X fin %08X %08X",
                        s_gpu.rc.control & 0xFF, s_gpu.rc.control,
                        s_gpu.rc.stage_program, s_gpu.rc.final0, s_gpu.rc.final1);
                for (st = 0; st < 4; st++)
                    if ((s_gpu.rc.stage_program >> (st * 5)) & 0x1F)
                        fprintf(stderr, " | t%d %08X %ux%u fmt %02X lv %u filt %08X addr %u/%u%s", st,
                                s_gpu.texs[st].offset, s_gpu.texs[st].width,
                                s_gpu.texs[st].height, s_gpu.texs[st].color,
                                s_gpu.texs[st].levels, s_gpu.texs[st].filter,
                                s_gpu.texs[st].addr_u, s_gpu.texs[st].addr_v,
                                s_gpu.texs[st].valid ? "" : " (invalid)");
                fputc(10, stderr);
                for (st = 0; st < (int)(s_gpu.rc.control & 0xFF) && st < 8; st++)
                    fprintf(stderr, "[FTRACE]       s%d icw %08X %08X ocw %08X %08X c %08X %08X%c",
                            st, s_gpu.rc.color_icw[st], s_gpu.rc.alpha_icw[st],
                            s_gpu.rc.color_ocw[st], s_gpu.rc.alpha_ocw[st],
                            s_gpu.rc.factor0[st], s_gpu.rc.factor1[st], 10);
            }
            if ((s_gpu.xf_mode & 3) == 2) {
                uint32_t r;
                for (r = 112; r < 116; r++) {
                    const float *c = nv2a_vsh_constant(r);
                    fprintf(stderr, "[FTRACE]     c[%u] %g %g %g %g%c", r,
                            c[0], c[1], c[2], c[3], 10);
                }
            }
        }
    }

    static int verbose_prims = -1;      /* getenv per draw was 5% of the walk */
    if (verbose_prims < 0)
        verbose_prims = getenv("RECOMP_PB_EXEC_VERBOSE") != NULL;
    if (verbose_prims) {
        static int shown;
        if (shown++ < 6) {
            fprintf(stderr, "  [GPU] prim %u, %u indices, pos attr:"
                            " off 0x%08X type %u size %u stride %u\n",
                    s_gpu.prim, s_gpu.idx_count, s_gpu.attr[0].offset,
                    s_gpu.attr[0].type, s_gpu.attr[0].size, s_gpu.attr[0].stride);
            /* The texture stage, for either kind of batch. This used to print
             * only for inline batches, which meant a title drawing through
             * vertex arrays -- Half-Life 2's menu, for one -- showed no
             * texture state at all, and the reason a quad sampled flat was
             * invisible. */
            fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                            " colour 0x%02X swizzled %d valid %d\n",
                    s_gpu.texs[0].offset, s_gpu.texs[0].width, s_gpu.texs[0].height,
                    s_gpu.texs[0].pitch, s_gpu.texs[0].color,
                    d3d8_format_is_swizzled(s_gpu.texs[0].color), s_gpu.texs[0].valid);
            {
                uint32_t k;
                for (k = 0; k < s_gpu.idx_count && k < 3; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
            }
            /* An inline batch has no guest buffer to go and look at -- the
             * vertices are the payload -- so print the payload too. */
            if (s_gpu.inline_active) {
                uint32_t k;
                fprintf(stderr, "  [GPU]   inline %u dwords:", s_gpu.inline_count);
                for (k = 0; k < s_gpu.inline_count && k < 16; k++)
                    fprintf(stderr, " %08X", s_gpu.inline_buf[k]);
                fprintf(stderr, "\n");
                for (k = 0; k < s_gpu.idx_count && k < 4; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
                fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                                " colour 0x%02X valid %d\n",
                        s_gpu.texs[0].offset, s_gpu.texs[0].width, s_gpu.texs[0].height,
                        s_gpu.texs[0].pitch, s_gpu.texs[0].color, s_gpu.texs[0].valid);
            }
            {
                /* Every attribute the batch has, not just position. If the
                 * other streams carry data and position does not, the problem
                 * is one buffer rather than the whole vertex path. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t a, k;
                for (a = 0; a < NV_VERTEX_ATTRS; a++) {
                    const VertexAttr *at = &s_gpu.attr[a];
                    uint32_t nz = 0;
                    if (!at->offset || !at->size)
                        continue;
                    for (k = 0; k < 64; k++)
                        if (mem[at->offset + k]) nz++;
                    fprintf(stderr, "  [GPU]   attr%-2u off 0x%08X type %u"
                                    " size %u stride %-3u  %u/64 bytes set\n",
                            a, at->offset, at->type, at->size, at->stride, nz);
                }
            }
            {
                /* Raw bytes at the array, in case the values read as zero:
                 * that looks the same whether the offset is wrong or the
                 * buffer genuinely has not been filled yet. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t k;
                fprintf(stderr, "  [GPU]   bytes @0x%08X:", s_gpu.attr[0].offset);
                for (k = 0; k < 32; k++)
                    fprintf(stderr, " %02X", mem[s_gpu.attr[0].offset + k]);
                fprintf(stderr, "\n");
                fprintf(stderr, "  [GPU]   indices:");
                for (k = 0; k < s_gpu.idx_count && k < 8; k++)
                    fprintf(stderr, " %u", s_gpu.idx[k]);
                fprintf(stderr, "\n");
            }
            for (i = 0; i < s_gpu.idx_count && i < 3; i++) {
                if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], v))
                    fprintf(stderr, "  [GPU]   v[%u] = %.3f %.3f %.3f %.3f\n",
                            s_gpu.idx[i], v[0], v[1], v[2], v[3]);
            }
        }
    }
}

/* Draw the vertices the title wrote straight into the pushbuffer.
 *
 * INLINE_ARRAY carries no offsets and no indices: the dwords between BEGIN and
 * END *are* the vertex buffer, packed in attribute order using the same
 * SET_VERTEX_DATA_ARRAY_FORMAT registers an ordinary array would use. So the
 * whole batch is describable as a vertex array whose base happens to be that
 * payload, which means synthesising the layout and handing it to the existing
 * path -- rather than a second copy of the topology and rasterisation code.
 *
 * The title's own attribute table is saved and put back: these offsets and
 * strides are ours, and it has not stopped using its.
 *
 * ponytail: each attribute is padded to a whole dword. That is exact for the
 * float and D3DCOLOR formats every inline batch actually uses; a packed
 * sub-dword attribute would need the unpadded layout.
 */
static void draw_inline_array(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t off = 0, a, i, vsize, count;

    memcpy(saved, s_gpu.attr, sizeof saved);

    /* The packing xemu uses (pgraph_bind_inline_array): each attribute
     * starts aligned to its component size and takes components x count
     * bytes, with no rounding to dwords in between. Shorts (S1, S32K) are
     * two bytes a component; they used to be taken as four, so every
     * attribute after a short one was read from the wrong place -- texture
     * coordinates came out as colours, and MoH: European Assault's fire and
     * explosion effects drew as saturated red and green shards. */
    for (a = 0; a < NV_VERTEX_ATTRS; a++) {
        uint32_t cs;
        if (!s_gpu.attr[a].size)
            continue;
        switch (s_gpu.attr[a].type) {
        case 0: case 4: cs = 1; break;     /* D3DCOLOR, ubyte  */
        case 1: case 5: cs = 2; break;     /* shorts           */
        default:        cs = 4; break;     /* float, CMP       */
        }
        off = (off + cs - 1) / cs * cs;
        s_gpu.attr[a].offset = off;
        off += attr_elem_bytes(&s_gpu.attr[a]);
        off = (off + cs - 1) / cs * cs;
    }
    vsize = off;
    if (!vsize)
        goto out;

    count = (s_gpu.inline_count * 4) / vsize;
    if (count < 3 || count > NV_MAX_INDICES)
        goto out;
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].size)
            s_gpu.attr[a].stride = vsize;

    for (i = 0; i < count; i++)
        s_gpu.idx[i] = i;
    s_gpu.idx_count = count;

    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

out:
    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
}

/* Draw the vertices SET_VERTEX3F/4F completed.
 *
 * Same trick as draw_inline_array: rather than a second copy of the topology
 * and rasterisation code, describe what was accumulated as an ordinary vertex
 * array and hand it to the existing path. The layout is ours and fixed, so
 * the attribute table is written out here rather than derived from the
 * title's format registers.
 *
 * The title's own table is saved and put back -- it has not stopped using it.
 *
 * ponytail: position, diffuse and texcoord0 only. That is what a 2D quad
 * carries and what this rasteriser samples; a second texcoord set or a normal
 * would need the D3D11 translator, not more slots here.
 */
static void draw_immediate(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t i;

    if (s_gpu.imm_count < 3)
        return;

    memcpy(saved, s_gpu.attr, sizeof saved);
    memset(s_gpu.attr, 0, sizeof s_gpu.attr);
    /* Offsets are byte offsets into inline_buf here, not guest addresses --
     * fetch_attr reads them that way while inline_active is set, which is
     * also why 0 is a legal offset for position. Every attribute is a float4;
     * the ones the batch never set carry their standing values, as on the
     * GPU. */
    for (i = 0; i < NV_VERTEX_ATTRS; i++) {
        s_gpu.attr[i].type = 2;
        s_gpu.attr[i].size = 4;
        s_gpu.attr[i].offset = i * 16;
        s_gpu.attr[i].stride = IMM_VERTEX_DWORDS * 4;
    }

    for (i = 0; i < s_gpu.imm_count && i < NV_MAX_INDICES; i++)
        s_gpu.idx[i] = i;
    s_gpu.idx_count = i;

    /* fetch_attr bounds-checks against inline_count dwords. */
    s_gpu.inline_count = s_gpu.imm_count * IMM_VERTEX_DWORDS;
    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
    s_gpu.inline_count = 0;
}

/* A vertex is complete: append all 16 attributes in the layout
 * draw_immediate describes. */
static void imm_emit_vertex(void)
{
    uint32_t at = s_gpu.imm_count * IMM_VERTEX_DWORDS;

    if (!s_gpu.prim || at + IMM_VERTEX_DWORDS > NV_MAX_INLINE)
        return;
    memcpy(&s_gpu.inline_buf[at], s_gpu.imm_attr, sizeof s_gpu.imm_attr);
    s_gpu.imm_count++;
}

/* The immediate-mode writes. Returns 1 if `method` was one of them.
 *
 * Split out because it is a range test against five separate bases, and that
 * reads better than five more cases in an already long switch.
 */
/* The immediate-mode attribute methods (xemu pgraph.c SET_VERTEX_DATA*).
 * Each sets an attribute's current value; completing attribute 0 -- the
 * position -- emits a vertex carrying every attribute as it stands. This used
 * to keep position, diffuse and texcoord 0 only, which dropped any quad with
 * a second texture coordinate: Burnout 3 composites its whole 3D scene into
 * the frame with exactly such a quad, and the frame never got the scene. */
static int imm_vertex_method(uint32_t method, uint32_t param)
{
    union { uint32_t u; float f; } v;
    uint32_t attr, c;
    float *a;
    v.u = param;

    if (method >= NV097_SET_VERTEX4F && method < NV097_SET_VERTEX4F + 16) {
        c = (method - NV097_SET_VERTEX4F) / 4;
        s_gpu.imm_attr[0][c] = v.f;
        s_gpu.imm_used |= 1;
        if (c == 3)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX3F && method < NV097_SET_VERTEX3F + 12) {
        c = (method - NV097_SET_VERTEX3F) / 4;
        s_gpu.imm_attr[0][c] = v.f;
        s_gpu.imm_used |= 1;
        if (c == 2) {
            s_gpu.imm_attr[0][3] = 1.0f;
            imm_emit_vertex();
        }
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2F_M
            && method < NV097_SET_VERTEX_DATA2F_M + NV_VERTEX_ATTRS * 8) {
        attr = (method - NV097_SET_VERTEX_DATA2F_M) / 8;
        c = ((method - NV097_SET_VERTEX_DATA2F_M) % 8) / 4;
        a = s_gpu.imm_attr[attr];
        a[c] = v.f;
        if (c == 1) {
            a[2] = 0.0f; a[3] = 1.0f;
        }
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0 && c == 1)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4F_M
            && method < NV097_SET_VERTEX_DATA4F_M + NV_VERTEX_ATTRS * 16) {
        attr = (method - NV097_SET_VERTEX_DATA4F_M) / 16;
        c = ((method - NV097_SET_VERTEX_DATA4F_M) % 16) / 4;
        s_gpu.imm_attr[attr][c] = v.f;
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0 && c == 3)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2S
            && method < NV097_SET_VERTEX_DATA2S + NV_VERTEX_ATTRS * 4) {
        attr = (method - NV097_SET_VERTEX_DATA2S) / 4;
        a = s_gpu.imm_attr[attr];
        a[0] = (float)(int16_t)(param & 0xFFFF);
        a[1] = (float)(int16_t)(param >> 16);
        a[2] = 0.0f; a[3] = 1.0f;
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4UB
            && method < NV097_SET_VERTEX_DATA4UB + NV_VERTEX_ATTRS * 4) {
        /* Bytes in register order, x from the low byte (xemu). */
        attr = (method - NV097_SET_VERTEX_DATA4UB) / 4;
        a = s_gpu.imm_attr[attr];
        a[0] = (float)( param        & 0xFF) / 255.0f;
        a[1] = (float)((param >>  8) & 0xFF) / 255.0f;
        a[2] = (float)((param >> 16) & 0xFF) / 255.0f;
        a[3] = (float)( param >> 24        ) / 255.0f;
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4S_M
            && method < NV097_SET_VERTEX_DATA4S_M + NV_VERTEX_ATTRS * 8) {
        attr = (method - NV097_SET_VERTEX_DATA4S_M) / 8;
        c = ((method - NV097_SET_VERTEX_DATA4S_M) % 8) / 4;
        a = s_gpu.imm_attr[attr];
        a[c * 2]     = (float)(int16_t)(param & 0xFFFF);
        a[c * 2 + 1] = (float)(int16_t)(param >> 16);
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0 && c == 1)
            imm_emit_vertex();
        return 1;
    }
    return 0;
}
/* The texture stage registers, all four stages. Stage i's registers are
 * 0x1B00 + 0x40*i onwards; only stage 0 used to be decoded, which was
 * enough for menus drawn one texture at a time and not for a 3D frame that
 * composites its scene through a second stage. */
static void tex_stage_method(uint32_t method, uint32_t param)
{
    uint32_t stage = (method - NV_TEX_FIRST) / 0x40;
    uint32_t reg = NV_TEX_FIRST + ((method - NV_TEX_FIRST) & 0x3F);
    Texture *t = &s_gpu.texs[stage];

    switch (reg) {
    case NV097_SET_TEXTURE_OFFSET:
        /* A DMA-object offset like a surface's: physical, reached through
         * the contiguous window when it names contiguous memory. */
        t->offset = dma_resolve(param);
        break;
    case NV097_SET_TEXTURE_FORMAT:
        t->color = (param >> 8) & 0xFF;
        t->cube = (param >> 2) & 1;
        t->border_color = (param >> 3) & 1;    /* BORDER_SOURCE: colour */
        t->levels = (param >> 16) & 0xF;
        /* A swizzled texture carries its own dimensions here, as log2 in
         * BASE_SIZE_U/V. It has to: IMAGE_RECT describes a linear image, and
         * a title that only uses swizzled textures never sends one. */
        if (tex_size_from_format(t->color)) {
            t->width  = 1u << ((param >> 20) & 0xF);
            t->height = 1u << ((param >> 24) & 0xF);
        }
        break;
    case NV097_SET_TEXTURE_PALETTE:
        /* The low six bits carry the DMA context and the entry count. */
        t->palette = dma_resolve(param & ~0x3Fu);
        break;
    case NV097_SET_TEXTURE_ADDRESS:
        /* Four bits per axis: 1 wrap, 2 mirror, 3 clamp-to-edge, 4 border
         * (the border colour when FORMAT selects it, else clamped). */
        t->addr_u =  param        & 0xF;
        t->addr_v = (param >>  8) & 0xF;
        break;
    case NV097_SET_TEXTURE_CONTROL1:
        t->pitch = param >> 16;          /* linear formats only */
        break;
    case NV097_SET_TEXTURE_IMAGE_RECT:
        t->width  = param >> 16;
        t->height = param & 0xFFFF;
        break;
    case 0x1B14:                                  /* SET_TEXTURE_FILTER */
        t->filter = param;
        break;
    case 0x1B24:                                  /* SET_TEXTURE_BORDER_COLOR */
        t->border = param;
        break;
    default:
        break;
    }
    tex_update_valid(t);
    if (stage == 0)
        record_tex_reg(method, param);
}

/* The flip hold (nv2a_flip_hold.h). The executor arms it at FLIP_STALL; the
 * ack loop in xbox_memory_layout.c polls it each pass and, while it holds,
 * walks nothing, leaves DMA_GET behind PUT and the PFB flush unacknowledged.
 * Both run on the ack thread, so the state needs no lock. */
static XboxFlipHold s_flip_hold;
static uint32_t s_vbl_count;        /* the vblank count last seen to move */
static uint64_t s_vbl_moved_ns;
/* The vblank count when the walk that reaches a FLIP_STALL began, which is
 * close to when the title submitted the segment holding its Swap. Sampled
 * at the FLIP_STALL instead, the segment's own draw time (several ms) moved
 * a frame the title swapped just before a vblank past it; the title's next
 * frame then counted as a second flip in the same vblank and was held for
 * most of a frame. */
static uint32_t s_walk_vbl;

void nv2a_pb_exec_walk_begin(void)
{
    s_walk_vbl = xbox_VblankCount();
}

/* RECOMP_FLIP_PACING: unset or 0 off (flips complete at once and frame
 * counters are bumped on every flip, as before), edge (D3D's rule: a late
 * frame waits for the next vblank), anything else on. Opt-in: it holds the
 * title's GPU on the guest vblank clock, which only runs under RECOMP_VBLANK,
 * and a held flip is a stall a title's own pacing has never seen here.
 * The first caller can be the timer thread, a KeSetTimer caller (through
 * the vblank mode) or the ack thread. Two first callers read the same
 * variable and store the same values, the edge flag before the mode, so the
 * race costs at most a second log line. No Interlocked: tests link the
 * executor without the platform layer (tests/nv2a_ffp_backend). */
int nv2a_pb_exec_flip_pacing(void)
{
    static volatile int mode = -1;
    if (mode < 0) {
        const char *e = getenv("RECOMP_FLIP_PACING");
        int m = (!e || !*e || !strcmp(e, "0")) ? 0
                : !strcmp(e, "edge") ? 2 : 1;
        s_flip_hold.edge = m == 2;
        mode = m;
        if (e)
            fprintf(stderr, "  [GPU] flip pacing %s (RECOMP_FLIP_PACING=%s)\n",
                    m == 0 ? "off" : m == 2 ? "edge" : "on", e);
    }
    return mode;
}

/* The guest vblank count, and whether it is a running clock: vblanks are on
 * and the count moved within XBOX_FLIP_CLOCK_STALE_NS. Without it a hold
 * would only ever end on its timeout. */
static uint32_t flip_clock(uint64_t now_ns, int *ok)
{
    uint32_t c = xbox_VblankCount();
    if (c != s_vbl_count) {
        s_vbl_count = c;
        s_vbl_moved_ns = now_ns;
    }
    *ok = s_vbl_moved_ns && now_ns - s_vbl_moved_ns < XBOX_FLIP_CLOCK_STALE_NS;
    return c;
}

/* Once per pass of the ack loop: 1 while a flip is held. */
int nv2a_pb_exec_flip_poll(void)
{
    uint64_t now;
    uint32_t c;
    int ok;

    if (!s_flip_hold.held)
        return 0;
    now = xbox_HostNowNs();
    c = flip_clock(now, &ok);
    return xbox_FlipHoldPoll(&s_flip_hold, c, now, ok);
}

/* The hold's line in the periodic [GPU] report, then reset. */
static void flip_hold_report(void)
{
    XboxFlipHold *h = &s_flip_hold;
    if (nv2a_pb_exec_flip_pacing() == 0)
        return;
    fprintf(stderr, "[GPU] flip hold: holds %u held_ms %.1f hold_timeouts %u"
            " clock_stops %u iv0 %u iv1 %u iv2 %u iv3 %u nonop %u"
            " counters_owned %u\n", h->holds, h->held_ns / 1e6, h->timeouts,
            h->clock_stops, h->iv[0], h->iv[1], h->iv[2], h->iv[3], h->nonop,
            xbox_Nv2aFrameCountersOwned());
    h->holds = h->timeouts = h->clock_stops = h->nonop = 0;
    h->iv[0] = h->iv[1] = h->iv[2] = h->iv[3] = 0;
    h->held_ns = 0;
}

/* A run of count words of one method, from the walk: the methods that are
 * most of a frame's words, done together. Returns 0 (nothing done, the walk
 * goes word by word) for anything else, while tracing, or before the first
 * method has set the executor up. Same effect as count calls of
 * nv2a_pb_exec_method: the register file holds each word, the indices and
 * inline words are appended while a BEGIN is open and room is left, the
 * constants go to the vertex program unit one by one. */
uint32_t nv2a_pb_exec_bulk(uint32_t subch, uint32_t method, int noninc,
                           const uint32_t *w, uint32_t count)
{
    static int verbose = -1;
    uint32_t i;

    if (verbose < 0)
        verbose = getenv("RECOMP_PB_EXEC_VERBOSE") != NULL;
    if (subch != 0 || s_ftrace == 2 || verbose || !s_gpu.aa_sx)
        return 0;
    if (noninc && method == NV097_ARRAY_ELEMENT16) {
        if (s_gpu.prim)
            for (i = 0; i < count && s_gpu.idx_count + 2 <= NV_MAX_INDICES; i++) {
                s_gpu.idx[s_gpu.idx_count++] = w[i] & 0xFFFFu;
                s_gpu.idx[s_gpu.idx_count++] = w[i] >> 16;
            }
        s_reg[method / 4] = w[count - 1];
        return count;
    }
    if (noninc && method == NV097_INLINE_ARRAY) {
        if (s_gpu.prim) {
            uint32_t room = NV_MAX_INLINE - s_gpu.inline_count;
            uint32_t n = count < room ? count : room;
            memcpy(&s_gpu.inline_buf[s_gpu.inline_count], w, (size_t)n * 4);
            s_gpu.inline_count += n;
        }
        s_reg[method / 4] = w[count - 1];
        return count;
    }
    if (!noninc && method >= 0x0B80 && method + (count - 1) * 4 < 0x0C00) {
        for (i = 0; i < count; i++) {
            s_reg[(method + i * 4) / 4] = w[i];
            nv2a_vsh_constant_word(w[i]);
        }
        return count;
    }
    return 0;
}

static void exec_method_impl(uint32_t subch, uint32_t method, uint32_t param);

/* RECOMP_EXEC_PROF: cycles per (subchannel, method), reported by the
 * RECOMP_GPU_STATS line for windows whose walk is slow (nv2a_pb_exec_prof_report).
 * Nested calls count under the outer method only. */
static int s_xp_on = -1;
static uint64_t s_xp_cyc[8][2048];
static uint32_t s_xp_cnt[8][2048];
static int s_xp_depth;

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param)
{
    uint64_t t0;

    if (s_xp_on < 0)
        s_xp_on = getenv("RECOMP_EXEC_PROF") != NULL;
    if (!s_xp_on || s_xp_depth || subch > 7 || method >= 0x2000u) {
        exec_method_impl(subch, method, param);
        return;
    }
    s_xp_depth = 1;
    t0 = __rdtsc();
    exec_method_impl(subch, method, param);
    s_xp_cyc[subch][method >> 2] += __rdtsc() - t0;
    s_xp_cnt[subch][method >> 2]++;
    s_xp_depth = 0;
}

/* Called every 60 frames with the window's walk time per frame; prints the
 * costliest methods when that is slow, and clears the table either way. */
void nv2a_pb_exec_prof_report(double walk_ms_per_frame, double threshold_ms)
{
    static double cyc_per_ms;
    static uint64_t tsc0, ns0;
    int s, k, n;
    struct { uint64_t c; uint32_t cnt; int s, m; } top[8];
    uint64_t total = 0;

    if (s_xp_on <= 0)
        return;
    if (!tsc0) {
        tsc0 = __rdtsc();
        ns0 = xbox_HostNowNs();
    } else if (!cyc_per_ms) {
        uint64_t dn = xbox_HostNowNs() - ns0;
        if (dn > 200000000ull)
            cyc_per_ms = (double)(__rdtsc() - tsc0) / ((double)dn / 1e6);
    }
    memset(top, 0, sizeof top);
    for (s = 0; s < 8; s++)
        for (k = 0; k < 2048; k++) {
            uint64_t c = s_xp_cyc[s][k];
            if (!c)
                continue;
            total += c;
            for (n = 0; n < 8; n++)
                if (c > top[n].c) {
                    memmove(&top[n + 1], &top[n], (7 - n) * sizeof top[0]);
                    top[n].c = c; top[n].cnt = s_xp_cnt[s][k];
                    top[n].s = s; top[n].m = k << 2;
                    break;
                }
        }
    if (cyc_per_ms > 0 && walk_ms_per_frame >= threshold_ms) {
        fprintf(stderr, "[EXEC-PROF] SLOW window, walk %.1f ms/frame, methods total %.1f ms/frame:",
                walk_ms_per_frame, (double)total / cyc_per_ms / 60.0);
        for (n = 0; n < 8 && top[n].c; n++)
            fprintf(stderr, " | sc%d 0x%04X x%u %.1f ms/f", top[n].s, top[n].m, top[n].cnt,
                    (double)top[n].c / cyc_per_ms / 60.0);
        fprintf(stderr, "\n");
    }
    {
        static uint64_t d0, c0, r0;
        uint32_t used = 0;
        for (k = 0; k < TEXDEC_SLOTS; k++)
            used += s_texdec_tab[k].gen != 0;
        fprintf(stderr, "[TEXDEC] window: %llu decodes (%llu content changes), %llu hash rechecks, %u of %d slots in use\n",
                (unsigned long long)(s_texdec_decodes - d0),
                (unsigned long long)(s_texdec_changed - c0),
                (unsigned long long)(s_texdec_rechecks - r0), used, TEXDEC_SLOTS);
        d0 = s_texdec_decodes; c0 = s_texdec_changed; r0 = s_texdec_rechecks;
    }
    memset(s_xp_cyc, 0, sizeof s_xp_cyc);
    memset(s_xp_cnt, 0, sizeof s_xp_cnt);
}

static void exec_method_impl(uint32_t subch, uint32_t method, uint32_t param)
{
    static int inited;

    /* BACK_END_WRITE_SEMAPHORE_RELEASE. The title's pointer already names the
     * semaphore word; SET_SEMAPHORE_OFFSET is not added (in X-Men Legends it
     * held 0xFF000000 at times, which put the write outside guest memory). */
    if (subch == 0 && method == 0x1D70 && s_sem_va) {
        uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
        *(volatile uint32_t *)(mem + s_sem_va) = param;
        return;
    }
    if (!inited) {
        inited = 1;
        s_gpu.aa_sx = s_gpu.aa_sy = 1.0f;
        /* Stencil state as the hardware resets it: GL_ALWAYS, masks 0xFF,
         * GL_KEEP, until the title says otherwise. */
        s_reg[0x0364 / 4] = 0x207u;                            /* FUNC */
        s_reg[0x0360 / 4] = s_reg[0x036C / 4] = 0xFFu;         /* MASK, FUNC_MASK */
        s_reg[0x0370 / 4] = s_reg[0x0374 / 4] = s_reg[0x0378 / 4] = 0x1E00u;
        s_gpu.color_mask = 0x01010101u;           /* all channels, as reset */
        {
            int i;
            for (i = 0; i < NV_VERTEX_ATTRS; i++)
                s_gpu.imm_attr[i][3] = 1.0f;
        }
        s_gpu.min_x = s_gpu.min_y = 1e30f;
        s_gpu.max_x = s_gpu.max_y = -1e30f;
    }
    if (subch == 0)                        /* the 3D class's register file */
        s_reg[(method & 0x1FFCu) / 4] = param;
    /* Bring-up: the first parameters each surface method carries. A wrong
     * pitch or clip is indistinguishable from a method never arriving unless
     * the values are visible. Cached: this runs for every method, and an
     * uncached getenv here was a quarter of the executor's time. */
    static int verbose = -1;
    if (verbose < 0)
        verbose = getenv("RECOMP_PB_EXEC_VERBOSE") != NULL;
    if (verbose) {
        static int shown[8];
        int slot = -1;
        switch (method) {
        case NV097_SET_SURFACE_CLIP_HORIZONTAL: slot = 0; break;
        case NV097_SET_SURFACE_CLIP_VERTICAL:   slot = 1; break;
        case NV097_SET_SURFACE_FORMAT:          slot = 2; break;
        case NV097_SET_SURFACE_PITCH:           slot = 3; break;
        case NV097_SET_SURFACE_COLOR_OFFSET:    slot = 4; break;
        case NV097_SET_COLOR_CLEAR_VALUE:       slot = 5; break;
        case NV097_CLEAR_SURFACE:               slot = 6; break;
        default: break;
        }
        if (slot >= 0 && shown[slot]++ < 4)
            fprintf(stderr, "  [GPU] subch %u method 0x%04X param 0x%08X\n",
                    subch, method, param);
    }

    if (s_ftrace == 2) {
        /* RECOMP_FRAME_TRACE_METHODS: every method of the traced frame,
         * less the bulk (vertex data, program and constant uploads). */
        static int all = -1;
        if (all < 0)
            all = getenv("RECOMP_FRAME_TRACE_METHODS") != NULL;
        if (all && !(method >= 0x1800 && method < 0x1A00)
            && !(method >= 0x0B00 && method < 0x0C00))
            fprintf(stderr, "[FTRACE]   m %u:%04X = %08X%c", subch, method,
                    param, 10);
    }
    if (subch == 0 && method >= NV_TEX_FIRST && method <= NV_TEX_LAST) {
        tex_stage_method(method, param);
        return;
    }
    /* XDK D3D's KickOff (found in a title's statically linked D3D, which
     * reads it back; see d3d8ltcg-device-context.md) ends every kick with
     * method 0x0310 on subchannel 5:
     *
     *     ((pushbuffer_address * 8 | (fence & 0x1F)) << 2) | (wrap & 3)
     *
     * The GPU latches it into PGRAPH 0x400B10, and D3D waits there for the
     * kick's fence bits. Unmodelled, 0x400B10 read 0 and the wait ended only
     * when the semaphore happened to be a multiple of 32. (DMA_GET, which D3D
     * reads next, is published by the walk itself; see nv2a_pb_scan.c. The
     * marker's own address is behind the executor's read position, so it is
     * not used for that.)
     *
     * D3D compares the latch's fence bits with the semaphore, so the two have
     * to tell the same story. When a back end names the semaphore the
     * executor writes it from the title's own releases, and the marker agrees
     * with it. A project that mirrors the title's fence instead (the runtime
     * writes "everything submitted is consumed" into the word,
     * xbox_Nv2aMirrorFence) holds D3D's own submitted counter there, which
     * the marker's fence bits do not match, and D3D's wait then lasts for
     * ever: the title froze at the first screen whose walk was long enough to
     * enter it. So for a mirrored fence the latch carries the mirror's fence
     * bits and the marker's address, which is what a GPU that had consumed
     * everything would report.
     *
     * Latched under the segment scan too, not only the DMA walk: with the
     * semaphore named (nv2a_pb_set_semaphore_target) the marker agrees with
     * it in either mode. Left at 0 there, Medal of Honor: European Assault
     * spun in D3D's latch wait (sub_002DDD70) on the first heavy frame after
     * its campaign intro and never drew again. */
    if (method == 0x0310 && subch == 5 && (nv2a_pb_dma_walk() || s_sem_va)) {
        volatile uint32_t *r = xbox_Nv2aRegPtr(0x400B10);

        if (!r)
            return;
        if (!s_sem_va) {
            uint32_t va = xbox_Nv2aFenceWordVa();

            if (va) {
                uint32_t sem = *(volatile uint32_t *)
                               ((uint8_t *)xbox_GetMemoryOffset() + va);
                param = (param & ~0x7Cu) | ((sem & 0x1Fu) << 2);
            }
        }
        *r = param;
        return;
    }
    if (subch != 0) {                      /* 3D class lives on subchannel 0 */
        note_unhandled(method, param);
        return;
    }
    switch (method) {
    case NV097_SET_SURFACE_CLIP_HORIZONTAL:
        s_gpu.clip_raw_h = param;
        surface_apply_clip();
        break;
    case NV097_SET_SURFACE_CLIP_VERTICAL:
        s_gpu.clip_raw_v = param;
        surface_apply_clip();
        break;
    case NV097_SET_SURFACE_FORMAT:
        s_gpu.format = param;
        surface_apply_clip();
        break;
    case 0x1D98:                       /* SET_CLEAR_RECT_HORIZONTAL */
        s_gpu.clear_rect_h = param;
        s_gpu.clear_rect_set |= 1;
        break;
    case 0x1D9C:                       /* SET_CLEAR_RECT_VERTICAL */
        s_gpu.clear_rect_v = param;
        s_gpu.clear_rect_set |= 2;
        break;
    case NV097_SET_SURFACE_PITCH:
        s_gpu.pitch = param & 0xFFFF;      /* colour pitch; zeta is the top half */
        break;
    case NV097_SET_SURFACE_COLOR_OFFSET:
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] color offset -> %08X%c", param, 10);
        s_gpu.color_offset = param;
        break;
    case NV097_SET_COLOR_CLEAR_VALUE:
        s_gpu.clear_color = param;
        break;
    case NV097_SET_BLEND_ENABLE:
        s_gpu.blend_enable = param;
        break;
    case NV097_SET_BLEND_EQUATION:
        s_gpu.blend_equation = param;
        break;
    case 0x0358:                                  /* SET_COLOR_MASK */
        s_gpu.color_mask = param;
        break;

    /* Register combiners. */
    case 0x0288: s_gpu.rc.final0 = param; break;  /* SPECULAR_FOG_CW0 */
    case 0x028C: s_gpu.rc.final1 = param; break;  /* SPECULAR_FOG_CW1 */
    case 0x1E20: s_gpu.rc.final_c0 = param; break;/* SPECULAR_FOG_FACTOR */
    case 0x1E24: s_gpu.rc.final_c1 = param; break;
    case 0x1E60:                                  /* COMBINER_CONTROL */
        s_gpu.rc.control = param;
        s_gpu.rc_seen = 1;
        break;
    case 0x1E70: s_gpu.rc.stage_program = param; break;
    case 0x17F8: s_gpu.clip_plane_mode = param; break;

    /* Alpha test and fog. */
    case 0x0300: s_gpu.alpha_test = param; break;
    case 0x033C: s_gpu.alpha_func = param; break;
    case 0x0340: s_gpu.alpha_ref = param; break;
    case 0x02A4: s_gpu.fog_enable = param; break;
    case 0x02A8: s_gpu.fog_color = param; break;  /* R in bits 0-7 */
    case 0x029C: s_gpu.fog_mode = param; break;
    case 0x09C0: memcpy(&s_gpu.fog_param[0], &param, 4); break;
    case 0x09C4:
        memcpy(&s_gpu.fog_param[1], &param, 4);
        fog_note();
        break;
    case 0x17C8:                                  /* CLEAR_REPORT_VALUE */
        if (s_gpu_on > 0)
            (void)nv2a_gpu_zpass_collect();
        s_gpu.zpass_count = 0;
        break;
    case 0x17CC:                                  /* SET_ZPASS_PIXEL_COUNT_ENABLE */
        s_gpu.zpass_enable = param;
        break;
    case 0x17D0: {                                /* GET_REPORT */
        /* The GPU's answer to a visibility test: 16 bytes at the report
         * DMA offset -- a timestamp, the pixel count, and 0 for "done".
         * Never written, a title polling it (D3D's GetVisibilityTestResult
         * starts the slot at 0xFFFFFFFF) sees every test incomplete. Burnout
         * 3 culls its world with these, so the race's main view drew only
         * the sky while the cube-map passes, which do not test, drew it all.
         * The report DMA object starts at physical 0 here, as D3D sets it. */
        uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
        uint32_t at = dma_resolve(param & 0x00FFFFFFu);
        uint64_t stamp = (uint64_t)s_gpu.reports++ * 1000u;
        if (s_gpu_on > 0)
            s_gpu.zpass_count += nv2a_gpu_zpass_collect();
        memcpy(mem + at, &stamp, 8);
        memcpy(mem + at + 8, &s_gpu.zpass_count, 4);
        memset(mem + at + 12, 0, 4);
        break;
    }
    case NV097_SET_BLEND_COLOR:
        s_gpu.blend_color = param;
        break;
    case NV097_SET_BLEND_FUNC_SFACTOR:
        s_gpu.blend_sfactor = param;
        break;
    case NV097_SET_BLEND_FUNC_DFACTOR:
        s_gpu.blend_dfactor = param;
        break;
    case NV097_CLEAR_SURFACE:
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] clear %X surf %08X %ux%u colour %08X%c",
                    param, s_gpu.color_offset, s_gpu.clip_w, s_gpu.clip_h,
                    s_gpu.clear_color, 10);
        clear_surface(param);
        /* The software depth buffer is only read by the CPU rasteriser; with
         * the host GPU drawing it was a 5 MB fill for nothing, 20 times a
         * frame. */
        if ((param & 0x01) && !gpu_on())          /* Z */
            zbuf_clear();
        break;

    case NV097_SET_BEGIN_END:
        if (param) {
            s_gpu.prim = param;
            s_gpu.idx_count = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        } else {
            /* Three ways a batch can have arrived, and only one is in use at
             * a time: vertices completed by SET_VERTEX4F, a payload written
             * with INLINE_ARRAY, or indices into the title's own arrays. */
            if (s_gpu.imm_count)
                draw_immediate();
            else if (s_gpu.inline_count)
                draw_inline_array();
            else
                draw_primitive();
            s_gpu.prim = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        }
        break;

    case NV097_INLINE_ARRAY:
        /* Vertex data, not a pointer to it. Buffered rather than decoded here
         * because the format is only fully known at END. */
        if (s_gpu.prim && s_gpu.inline_count < NV_MAX_INLINE)
            s_gpu.inline_buf[s_gpu.inline_count++] = param;
        break;

    case NV097_DRAW_ARRAYS: {
        /* The method this title actually draws with, and the reason the
         * executor reported zero draws while geometry was being submitted the
         * whole time: BEGIN_END arrived, END arrived, and in between came a
         * run description rather than the index list the draw path wanted, so
         * every batch ended with idx_count == 0 and was dropped in silence.
         *
         * Expanded into indices because that is what the rasteriser consumes,
         * and an implicit run is just the indices start..start+count-1. */
        uint32_t start = param & 0x00FFFFFFu;
        uint32_t count = ((param >> 24) & 0xFFu) + 1u;
        uint32_t i;

        if (!s_gpu.prim)
            break;
        for (i = 0; i < count && s_gpu.idx_count < NV_MAX_INDICES; i++)
            s_gpu.idx[s_gpu.idx_count++] = start + i;
        break;
    }

    case NV097_ARRAY_ELEMENT16:
        /* Two 16-bit indices per parameter word. */
        if (s_gpu.prim && s_gpu.idx_count + 2 <= NV_MAX_INDICES) {
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param & 0xFFFF);
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param >> 16);
        }
        break;

    case 0x1808:                            /* ARRAY_ELEMENT32: one index */
        if (s_gpu.prim && s_gpu.idx_count < NV_MAX_INDICES)
            s_gpu.idx[s_gpu.idx_count++] = param;
        break;
    case NV097_NO_OPERATION:
        /* The weapon pass markers (recomp_manual.c wpn_mark): 0x57504C12 begin, 0x57504C10 end (the low five bits are never 1 or 5,
         * which D3D's own software methods use). Taken here, before the swap interval below would read them as one. */
        if ((param & 0xFFFFFF00u) == 0x57504C00u) {
            g_nv_wpn_pass = (int)((param >> 1) & 1u);
            if (g_nv_wpn_pass)
                g_wpn_marks++;
            return;
        }
        /* Non-zero, it is one of D3D's software methods, which the GPU traps
         * to D3D's interrupt handler on the console. The swap's interval
         * matters here (nv2a_flip_hold.h); the rest go to the project's
         * handler, if it registered one. */
        if (param && (param & 0x1Fu) != 1u && s_swm_handler)
            s_swm_handler(param);
        if (!nv2a_pb_exec_flip_pacing()) {
            if (!imm_vertex_method(method, param))
                note_unhandled(method, param);   /* as before the hold */
            break;
        }
        if (param)
            xbox_FlipHoldSwap(&s_flip_hold, param);
        return;

    case NV097_SET_FLIP_READ:
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] P_READ %u%c", param, 10);
        s_gpu.flip_read = param;
        return;

    case NV097_SET_FLIP_WRITE:
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] P_WRITE %u%c", param, 10);
        s_gpu.flip_write = param;
        return;

    case NV097_SET_FLIP_MODULO:
        s_gpu.flip_modulo = param;
        return;

    case NV097_FLIP_INCREMENT_WRITE:
        s_gpu.flip_write = s_gpu.flip_modulo
                         ? (s_gpu.flip_write + 1) % s_gpu.flip_modulo
                         : s_gpu.flip_write + 1;
        s_gpu.flips++;
        if (s_gpu_on > 0)
            nv2a_gpu_frame();
        {
            /* A new frame: textures decoded before it are checked again
             * against their bytes -- at most once per 1/60 s, though. Above
             * 60 fps (RECOMP_FPS) a check every flip re-hashed every texture
             * of every frame, 13% of the executor while the title waited on
             * it; a CPU-written texture now shows up within 1/60 s, as it
             * did at 60. Textures the GPU draws into are invalidated as they
             * are drawn (texdec_invalidate_surface), not by this. */
            static uint64_t last_ns;
            uint64_t now = xbox_HostNowNs();
            if (now - last_ns >= 16000000ull) {
                last_ns = now;
                if (++s_texdec_gen == 0)
                    s_texdec_gen = 1;
            }
        }
        frame_trace_flip();
        return;

    case NV097_FLIP_STALL: {
        /* The flip is measured from the vblank the title swapped in (the
         * walk's start, s_walk_vbl); the hold's clock starts here, before
         * the present below: a vsynced present can hold this thread for a
         * host frame, and that time counts against the hold. */
        uint64_t stall_ns = xbox_HostNowNs();
        int clock_ok;
        uint32_t stall_vbl;
        (void)flip_clock(stall_ns, &clock_ok);
        stall_vbl = s_walk_vbl;
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] FLIP_STALL presenting %08X (color now %08X)%c",
                    s_gpu.drawn_offset, s_gpu.color_offset, 10);
        /* The stall ends when the buffer being read is the one just finished.
         * There is no scanout here to wait for, so that is now; when the
         * title may go on is the flip hold's (below). */
        s_gpu.flip_read = s_gpu.flip_write;
        /* And this is a completed swap, which is what a title's own swap
         * counter counts -- see xbox_Nv2aFrameCounterFlip. */
        xbox_Nv2aFrameCounterFlip();
        /* Hand the window a copy of the frame just finished.
         *
         * The buffer the title has finished is the one the last batch drew
         * into, which is what drawn_offset holds and why it exists: by the
         * flip, color_offset has already moved to the next buffer. Copying
         * here, rather than letting the window read guest memory on its own
         * clock, is what stops it showing a surface the rasteriser is still
         * writing. */
        {
            extern void xbox_FramebufferWindowFrameStats(uint32_t);
            static uint32_t draws_at_flip;
            xbox_FramebufferWindowFrameStats(s_gpu.draws - draws_at_flip);
            draws_at_flip = s_gpu.draws;
        }
        if (s_gpu.pitch) {
            extern void xbox_FramebufferWindowPresent(uint32_t, uint32_t);
            uint32_t done = s_gpu.drawn_offset ? s_gpu.drawn_offset
                                               : s_gpu.color_offset;
            uint32_t pitch = s_gpu.drawn_offset ? s_gpu.drawn_pitch
                                                : s_gpu.pitch;
            /* Straight from the GPU when it can (nv2a_gpu_present): no
             * read-back, and the window thread draws nothing. */
            int shown = 0;
            if (done && s_gpu_on > 0) {
                extern void *xbox_FramebufferWindowHwnd(void);
                extern void xbox_FramebufferWindowLogicalSize(uint32_t *, uint32_t *);
                extern void xbox_FramebufferWindowGpuShown(void);
                extern int xbox_FramebufferWindowPvideoActive(void);
                void *hwnd = xbox_FramebufferWindowHwnd();
                if (hwnd && !xbox_FramebufferWindowPvideoActive()) {
                    uint32_t lw, lh;
                    xbox_FramebufferWindowLogicalSize(&lw, &lh);
                    shown = nv2a_gpu_present(dma_resolve(done), lw, lh,
                                             s_gpu.aa_sx, s_gpu.aa_sy, hwnd);
                    if (shown)
                        xbox_FramebufferWindowGpuShown();
                } else
                    nv2a_gpu_present_stop();
            }
            if (done && s_gpu_on > 0 && !shown)
                nv2a_gpu_sync_range(dma_resolve(done),
                                    pitch * (s_gpu.drawn_y + s_gpu.drawn_h));
            if (done && !shown) {
                xbox_FramebufferWindowSet(dma_resolve(done), pitch);
                xbox_FramebufferWindowSetAA(s_gpu.aa_sy > 1.5f ? 2 : 1);
                xbox_FramebufferWindowPresent(dma_resolve(done), pitch);
            }
        }
        {
            /* RECOMP_FB_DUMP_FLIPS: dump every presented frame, not one per
             * report -- a consecutive sequence, which is what a headless
             * recording (frames -> ffmpeg) needs. "1" dumps from boot; any
             * other value names a file, and frames are dumped while it
             * exists, so a capture can start mid-game without writing
             * gigabytes of menus first. */
            static const char *spec = (const char *)-1;
            if (spec == (const char *)-1)
                spec = getenv("RECOMP_FB_DUMP_FLIPS");
            if (spec) {
                int on = strcmp(spec, "1") == 0;
                if (!on) {
                    FILE *f = fopen(spec, "rb");
                    if (f) { fclose(f); on = 1; }
                }
                s_flip_dumping = on;
                if (on)
                    dump_surface_bmp();
            }
        }
        s_gpu.drawn_stale = 1;
        if (s_backend && s_backend->flip)
            s_backend->flip();

        if (verbose) {
            static unsigned n;
            if (n++ < 8) {
                fprintf(stderr, "  [GPU] flip %u: read=%u write=%u\n",
                        s_gpu.flips, s_gpu.flip_read, s_gpu.flip_write);
                fflush(stderr);
            }
        }
        /* Arm the hold. Not inside a pushbuffer CALL: the subroutine's
         * return lives in this walk alone, so the hold could not resume
         * there; that flip completes at once and still sets the count the
         * next one is measured from. The swap above (frame counter,
         * present) is counted now, when the hold is armed, not at its
         * release: what the title waits on is GET and the PFB flush, and
         * a title polling its swap counter sees the flip up to a vblank
         * early. */
        if (nv2a_pb_exec_flip_pacing()) {
            extern int nv2a_pb_scan_in_call(void);
            xbox_FlipHoldStall(&s_flip_hold, stall_vbl, stall_ns,
                               clock_ok && !nv2a_pb_scan_in_call());
            {
                /* Before the next kick can be answered (xbox_memory_layout.c's
                 * fast flush ack). */
                extern volatile LONG g_nv2a_flip_held;
                if (s_flip_hold.held)
                    InterlockedExchange(&g_nv2a_flip_held, 1);
            }
        }
        return;
    }

    /* Vertex programs and their constants: forwarded as they arrive. */
    case 0x1E94:                                  /* TRANSFORM_EXECUTION_MODE */
        s_gpu.xf_mode = param;
        break;
    case 0x1E98:                                  /* _PROGRAM_CXT_WRITE_EN */
        nv2a_vsh_set_cxt_write(param);
        break;
    case 0x1E9C:                                  /* _PROGRAM_LOAD */
        nv2a_vsh_set_load_slot(param);
        break;
    case 0x1EA0:                                  /* _PROGRAM_START */
        nv2a_vsh_set_start_slot(param);
        break;
    case 0x1EA4:                                  /* _CONSTANT_LOAD */
        nv2a_vsh_set_constant_load(param);
        break;

    /* Fixed-function transform: the composite matrix, 16 floats. The viewport
     * offset arrives in the constant file, above. */
    case 0x0680: case 0x0684: case 0x0688: case 0x068C:
    case 0x0690: case 0x0694: case 0x0698: case 0x069C:
    case 0x06A0: case 0x06A4: case 0x06A8: case 0x06AC:
    case 0x06B0: case 0x06B4: case 0x06B8: case 0x06BC:
        memcpy(&s_gpu.composite[(method - 0x0680) / 4], &param, 4);
        s_gpu.composite_set = 1;
        break;

    /* Depth. */
    case 0x030C: s_gpu.depth_test = param; break; /* DEPTH_TEST_ENABLE */
    case 0x0354: s_gpu.depth_func = param; break; /* DEPTH_FUNC */
    case 0x035C: s_gpu.depth_mask = param; break; /* DEPTH_MASK */
    case 0x0214: s_gpu.zeta_offset = param; break;/* SURFACE_ZETA_OFFSET */
    case 0x1D8C: s_gpu.zstencil_clear = param; break; /* ZSTENCIL_CLEAR_VALUE */

    default:
        if (method >= 0x0260 && method < 0x0280) {         /* ALPHA_ICW(i) */
            s_gpu.rc.alpha_icw[(method - 0x0260) / 4] = param;
            break;
        }
        if (method >= 0x0AC0 && method < 0x0AE0) {         /* COLOR_ICW(i) */
            s_gpu.rc.color_icw[(method - 0x0AC0) / 4] = param;
            break;
        }
        if (method >= 0x1E40 && method < 0x1E60) {         /* COLOR_OCW(i) */
            s_gpu.rc.color_ocw[(method - 0x1E40) / 4] = param;
            break;
        }
        if (method >= 0x0AA0 && method < 0x0AC0) {         /* ALPHA_OCW(i) */
            s_gpu.rc.alpha_ocw[(method - 0x0AA0) / 4] = param;
            break;
        }
        if (method >= 0x0A60 && method < 0x0A80) {         /* FACTOR0(i) */
            s_gpu.rc.factor0[(method - 0x0A60) / 4] = param;
            break;
        }
        if (method >= 0x0A80 && method < 0x0AA0) {         /* FACTOR1(i) */
            s_gpu.rc.factor1[(method - 0x0A80) / 4] = param;
            break;
        }
        /* SET_VIEWPORT_OFFSET / _SCALE. The GPU keeps these in the constant
         * file, at c[59] and c[58] -- exactly where the D3D epilogue reads
         * them -- so they are constants that happen to arrive by method.
         * Dropped, every vertex program put its whole batch at the origin:
         * no 3D anywhere, and a black car on the garage screen. */
        if (method >= 0x0A20 && method < 0x0A30) {
            nv2a_vsh_constant_component(59, (method - 0x0A20) / 4, param);
            break;
        }
        if (method >= 0x0AF0 && method < 0x0B00) {
            nv2a_vsh_constant_component(58, (method - 0x0AF0) / 4, param);
            break;
        }
        /* The rest of the transform context that shares the constant file:
         * SET_FOG_PLANE is c[57] and SET_EYE_POSITION c[56]. Vertex programs
         * read them like any constant -- SSX 3's shadow-caster program takes
         * its colour from c[57] -- and dropped, they read whatever an earlier
         * constant upload left there: half its shadow maps came out opaque. */
        if (method >= 0x09D0 && method < 0x09E0) {         /* SET_FOG_PLANE */
            nv2a_vsh_constant_component(57, (method - 0x09D0) / 4, param);
            break;
        }
        if (method >= 0x0A50 && method < 0x0A60) {         /* SET_EYE_POSITION */
            nv2a_vsh_constant_component(56, (method - 0x0A50) / 4, param);
            break;
        }
        if (method >= 0x0B00 && method < 0x0B80) {    /* TRANSFORM_PROGRAM(i) */
            nv2a_vsh_program_word(param);
            break;
        }
        if (method >= 0x0B80 && method < 0x0C00) {    /* TRANSFORM_CONSTANT(i) */
            nv2a_vsh_constant_word(param);
            break;
        }
        if (method >= NV_TEX_FIRST && method <= NV_TEX_LAST)
            record_tex_reg(method, param);
        if (method >= NV097_SET_VERTEX_DATA_ARRAY_OFFSET
                && method < NV097_SET_VERTEX_DATA_ARRAY_OFFSET + NV_VERTEX_ATTRS * 4) {
            /* Resolved here, once, so every consumer -- the rasteriser's
             * attribute reads and the diagnostics alike -- sees the same
             * address. A vertex array offset is a DMA-object offset exactly
             * like a surface offset: physical, and addressable only through
             * the window when it names contiguous memory. */
            s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_OFFSET) / 4].offset =
                dma_resolve(param);
        } else if (method >= NV097_SET_VERTEX_DATA_ARRAY_FORMAT
                && method < NV097_SET_VERTEX_DATA_ARRAY_FORMAT + NV_VERTEX_ATTRS * 4) {
            VertexAttr *a = &s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_FORMAT) / 4];
            a->type   =  param        & 0x0F;
            a->size   = (param >> 4)  & 0x0F;
            if (a->size == 7)                   /* SIZE_3W */
                a->size = 3;
            a->stride = (param >> 8)  & 0xFF;
        } else if (!imm_vertex_method(method, param)) {
            note_unhandled(method, param);
        }
        break;
    }
}

/* Find where the title actually wrote its quad.
 *
 * The GPU is pointed at a buffer that stays zero, which says the data went
 * somewhere else -- and the only way to find somewhere else is to look for the
 * data. A screen-space quad for a 640x480 target contains 640.0f and 480.0f as
 * floats, which is a distinctive enough pair to search guest RAM for. Whatever
 * address that turns up is where the title's writes are landing, and the
 * difference from the programmed offset is the bug. */
static void find_quad_vertices(void)
{
    const uint32_t W = 0x44200000u;   /* 640.0f */
    const uint32_t H = 0x43F00000u;   /* 480.0f */
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for 640.0f/480.0f pairs...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 8 && hits < 12; i++) {
        if (ram[i] != W && ram[i] != H)
            continue;
        /* Both values within a few words of each other: a lone 640.0f is
         * common, the pair much less so. */
        {
            int has_w = 0, has_h = 0;
            uint32_t k;
            for (k = 0; k < 8; k++) {
                if (ram[i + k] == W) has_w = 1;
                if (ram[i + k] == H) has_h = 1;
            }
            if (!has_w || !has_h)
                continue;
        }
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 8; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 8;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none found -- the quad is not in RAM in"
                        " that form\n");
    fflush(stderr);
}

/* Locate NaN-filled transform matrices in guest RAM.
 *
 * A matrix arriving as NaN says the maths went wrong somewhere upstream, and
 * the only way to find where is to find the matrix and watch who writes it.
 * Three consecutive real-indefinite values is a distinctive enough signature:
 * ordinary data does not contain runs of 0xFFC00000. */
static void find_nan_matrices(void)
{
    const uint32_t NAN_NEG = 0xFFC00000u;
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for NaN matrices...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 20 && hits < 10; i++) {
        if (ram[i] != NAN_NEG || ram[i + 1] != NAN_NEG || ram[i + 2] != NAN_NEG)
            continue;
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 16; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 16;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none in RAM -- the NaNs are computed into"
                        " registers, not stored\n");
    fflush(stderr);
}

/* Print guest dwords named by RECOMP_PEEK, as hex and as float.
 *
 * Chasing a value backwards means reading it, and a value that is only wrong
 * for one frame in a thousand cannot be caught by stopping. Both
 * interpretations are printed because the question is usually "is this a
 * pointer or a number", and guessing wrong costs a run. */
static void peek_addresses(void)
{
    const char *spec = getenv("RECOMP_PEEK");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256];
    char *tok, *ctx = NULL;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t va = (uint32_t)strtoul(tok, NULL, 0);
        uint32_t v;
        float f;
        if (va < 0x1000u || va >= 0x04000000u)
            continue;
        v = *(const uint32_t *)(mem + va);
        memcpy(&f, &v, 4);
        fprintf(stderr, "  [PEEK] 0x%08X = %08X  (%g)\n", va, v, f);
    }
    fflush(stderr);
}

/* Walk a pointer chain and print every step.
 *
 * RECOMP_PEEK_CHAIN="0x1315A8,8,0x10,0" starts at that address, and for each
 * offset dereferences the current pointer and adds it. Following a chain by
 * hand costs one run per level; this costs one run for the whole chain, and
 * prints where it goes wrong when a level is null.
 */
static void peek_chain(void)
{
    const char *spec = getenv("RECOMP_PEEK_CHAIN");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256], *tok, *ctx = NULL;
    uint32_t cur = 0;
    int step = 0;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;

    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t off = (uint32_t)strtoul(tok, NULL, 0);
        if (step == 0) {
            cur = off;
            fprintf(stderr, "  [CHAIN] start 0x%08X\n", cur);
        } else {
            if (cur < 0x1000u || cur + 4 >= 0x04000000u) {
                fprintf(stderr, "  [CHAIN] step %d: 0x%08X is not a guest"
                                " pointer -- chain ends\n", step, cur);
                return;
            }
            cur = *(const uint32_t *)(mem + cur) + off;
            fprintf(stderr, "  [CHAIN] step %d: deref +0x%X -> 0x%08X\n",
                    step, off, cur);
        }
        step++;
    }
    if (cur >= 0x1000u && cur + 4 < 0x04000000u)
        fprintf(stderr, "  [CHAIN] final value at 0x%08X = 0x%08X\n",
                cur, *(const uint32_t *)(mem + cur));
    fflush(stderr);
}

void nv2a_pb_exec_report(void)
{
    peek_addresses();
    peek_chain();
    if (getenv("RECOMP_FIND_NAN")) {
        /* Every report, not once: the matrix is fine early on and only turns
         * to NaN later, so a single scan at startup finds nothing and says
         * nothing. */
        find_nan_matrices();
    }
    if (getenv("RECOMP_FIND_QUAD")) {
        static int done;
        if (!done) { done = 1; find_quad_vertices(); }
    }
    int i, j;

    {
        /* Frames per second of guest time, from flips between reports. */
        static uint32_t last_flips;
        static unsigned long last_ms;
        unsigned long now = (unsigned long)(clock() * 1000.0 / CLOCKS_PER_SEC);
        if (last_ms && now > last_ms)
            fprintf(stderr, "[GPU] %.2f fps (%u flips)%c",
                    (s_gpu.flips - last_flips) * 1000.0 / (now - last_ms),
                    s_gpu.flips, 10);
        last_flips = s_gpu.flips;
        last_ms = now;
    }
    flip_hold_report();
    fprintf(stderr, "[GPU] surface 0x%08X pitch %u clip %ux%u+%u+%u"
                    " clears %u | %u unhandled methods (%d distinct)\n",
            s_gpu.color_offset, s_gpu.pitch, s_gpu.clip_w, s_gpu.clip_h,
            s_gpu.clip_x, s_gpu.clip_y, s_gpu.clears,
            s_gpu.unhandled_total, s_unhandled_count);
    fprintf(stderr, "[GPU] draws %u (%u with coordinates), %u indices;"
                    " x %.1f..%.1f  y %.1f..%.1f\n",
            s_gpu.draws, s_gpu.nonzero_draws, s_gpu.verts,
            s_gpu.min_x, s_gpu.max_x, s_gpu.min_y, s_gpu.max_y);
    /* One picture per report rather than per clear: a title clears hundreds of
     * times a second and nobody wants that many files. */
    if (!s_flip_dumping)
        dump_surface_bmp();

    /* Drawn and skipped separately: "nothing appeared" and "every batch needed
     * a vertex program we do not run" look identical on screen, and only one
     * of them means the rasteriser is broken. */
    fprintf(stderr, "[GPU] brightest pixel written 0x%08X\n", s_px_max);
    fprintf(stderr, "[GPU] texture cache: %llu decodes (%llu texels), %llu re-checks\n",
            (unsigned long long)s_texdec_decodes,
            (unsigned long long)s_texdec_texels,
            (unsigned long long)s_texdec_rechecks);
    fprintf(stderr, "[GPU] texture cache: %llu changed under the hash, %llu dropped by GPU writes\n",
            (unsigned long long)s_texdec_changed,
            (unsigned long long)s_texdec_invals);
    fprintf(stderr, "[GPU] %llu pixels written; draw surface 0x%08X"
                    " -> 0x%08X, clear surface 0x%08X -> 0x%08X\n",
            (unsigned long long)s_px_count, s_gpu.drawn_offset,
            dma_resolve(s_gpu.drawn_offset), s_gpu.color_offset,
            dma_resolve(s_gpu.color_offset));
    fprintf(stderr, "[GPU] rasterised %u triangles; %u batches skipped as not"
                    " screen-space, %u triangles fully off-surface\n",
            s_gpu.tris_drawn, s_gpu.batches_untransformed,
            s_gpu.tris_skipped_offscreen);
    fprintf(stderr, "[GPU] vertex programs: %u batches, %u vertices;"
                    " %u triangles dropped behind the eye\n",
            s_gpu.batches_program, s_gpu.verts_program, s_gpu.tris_behind);
    if (s_gpu.batches_ffp)
        fprintf(stderr, "[GPU] fixed-function transform: %u batches\n",
                s_gpu.batches_ffp);
    fprintf(stderr, "[GPU]   of the rest: %u degenerate/NaN, %u off-surface,"
                    " %u drawn; pixels %llu written, %llu depth-failed;"
                    " x %.0f..%.0f y %.0f..%.0f z %g..%g\n",
            s_gpu.xf_degenerate, s_gpu.xf_offscreen, s_gpu.xf_drawn,
            (unsigned long long)s_gpu.xf_pixels,
            (unsigned long long)s_gpu.xf_depth_fail,
            s_gpu.xf_min[0], s_gpu.xf_max[0], s_gpu.xf_min[1], s_gpu.xf_max[1],
            s_gpu.xf_min[2], s_gpu.xf_max[2]);
    {
        fprintf(stderr, "[GPU]   blend pairs (src/dst):");
        for (j = 0; j < s_gpu.blend_npairs; j++)
            fprintf(stderr, " %X/%X", s_gpu.blend_pairs[j] >> 16,
                    s_gpu.blend_pairs[j] & 0xFFFF);
        fputc(10, stderr);
        fprintf(stderr, "[GPU]   program attribute formats (slot:type/size):");
        for (j = 0; j < s_gpu.xf_nfmt; j++)
            fprintf(stderr, " v%u:%u/%u", s_gpu.xf_fmt[j] >> 8,
                    s_gpu.xf_fmt[j] & 15, (s_gpu.xf_fmt[j] >> 4) & 15);
        fprintf(stderr, "\n");
    }

    /* And of the batches that did rasterise, how many sampled anything. A menu
     * that draws its background from one texture and its text from another
     * shows both as flat colour if either half is missing, so the split is
     * what says which half. */
    fprintf(stderr, "[GPU] batches: %u textured, %u with no texcoords,"
                    " %u with texcoords but no usable stage\n",
            s_gpu.batches_textured, s_gpu.batches_no_uv, s_gpu.batches_no_tex);
    for (i = 0; i < s_tex_use_count; i++)
        fprintf(stderr, "  [TEXUSE] 0x%08X %ux%u fmt 0x%02X%s: %u batches\n",
                s_tex_use[i].offset, s_tex_use[i].width, s_tex_use[i].height,
                s_tex_use[i].color,
                d3d8_format_dxt_block_bytes(s_tex_use[i].color) ? " dxt"
                    : d3d8_format_is_swizzled(s_tex_use[i].color) ? " swz" : " lin",
                s_tex_use[i].batches);

    if (getenv("RECOMP_TEX_STATE")) {
        uint32_t k;
        for (k = 0; k < sizeof s_tex_set / sizeof s_tex_set[0]; k++)
            if (s_tex_set[k])
                fprintf(stderr, "  [TEX] 0x%04X = 0x%08X\n",
                        (unsigned)(NV_TEX_FIRST + k * 4), s_tex_reg[k]);
    }

    /* Top ten by frequency: selection sort over a small table, once every few
     * seconds, is not worth a better algorithm.
     *
     * RECOMP_PB_UNHANDLED_ALL lists every one instead. Ten is the right
     * default -- the tail is a long list of state registers nobody needs to
     * read -- but when a title stops and the question is which method it
     * stopped on, the answer is as likely to be the one seen twice as the
     * one seen a thousand times, and ten hides it. */
    {
        int shown = getenv("RECOMP_PB_UNHANDLED_ALL") ? s_unhandled_count : 10;
    for (i = 0; i < shown && i < s_unhandled_count; i++) {
        int best = i;
        for (j = i + 1; j < s_unhandled_count; j++)
            if (s_unhandled[j].count > s_unhandled[best].count)
                best = j;
        if (best != i) {
            PbUnhandled t = s_unhandled[i];
            s_unhandled[i] = s_unhandled[best];
            s_unhandled[best] = t;
        }
        {
            /* The value as well as the count. A method nobody decoded is
             * a guess until you see what it carried: screen coordinates,
             * a 0..1 texcoord and a packed colour are told apart at a
             * glance, and that is what says which vertex encoding a title
             * is using. */
            union { uint32_t u; float f; } v;
            v.u = s_unhandled[i].last_param;
            fprintf(stderr, "  [GPU]   0x%04X x%-8u last=0x%08X (%.4f)\n",
                    s_unhandled[i].method, s_unhandled[i].count,
                    v.u, v.f);
        }
    }
    }
    for (i = 0; i < s_unhandled_count; i++)       /* the sort moved them */
        s_unhandled_slot[(s_unhandled[i].method & 0x1FFC) / 4] = (uint16_t)(i + 1);
    fflush(stderr);
}

/* For the stall watchdog (xbox_memory_layout.c). */
uint32_t nv2a_pb_exec_flip_count(void)
{
    return s_gpu.flips;
}

/* One line of executor state, for the stall watchdog. */
void nv2a_pb_exec_debug_line(void)
{
    uint32_t sem = 0;
    if (s_sem_va)
        sem = *(volatile uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + s_sem_va);
    fprintf(stderr, "[STALL] flip hold %d, semaphore at %08X = %08X, flips %u, draws %u\n",
            s_flip_hold.held, s_sem_va, sem, s_gpu.flips, s_gpu.draws);
}
