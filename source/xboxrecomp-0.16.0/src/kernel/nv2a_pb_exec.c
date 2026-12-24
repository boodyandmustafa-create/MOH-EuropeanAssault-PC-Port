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
#include <xmmintrin.h>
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
volatile int g_pickup_glint = 1;
volatile int g_nv_coop_hud;                /* CO-OP split HUD: 1 = player 1's HUD (top half), 2 = player 2's (bottom), 0 = off (markers from mygame coop.c) */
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

static void note_texture_use(void)
{
    int i;

    if (!s_gpu.texs[0].valid)
        return;
    for (i = 0; i < s_tex_use_count; i++) {
        if (s_tex_use[i].offset == s_gpu.texs[0].offset
         && s_tex_use[i].color  == s_gpu.texs[0].color) {
            s_tex_use[i].batches++;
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

void texdec_texmod_refresh(void)
{
    s_texmod_ep++;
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

/* The game's red "do not shoot" sign over a friendly soldier (hud2.xml sprite dont_shoot = hud_dont_shoot, cell 191,224 - 223,256
 * of the same sheet). Hidden while Friendly fire is on (friendly_fire.c). */
static volatile int s_xh_dontshoot;
void texdec_dontshoot_hide_set(int on)
{
    on = on ? 1 : 0;
    if (on != s_xh_dontshoot) {
        s_xh_dontshoot = on;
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

/* CROSSHAIR "Game style" (mygame xh_style.c): the game's own arm piece (one 6 x 16 cell, drawn four times round the centre, its concave side to the
 * left = the centre) and its centre dot (9 x 9) are painted over with a shape of ours, in white (the game tints it red over an enemy and spreads the
 * pieces with movement as before). mode 2 (the free overlay) hides the game's own crosshair like the "Game crosshair" row does. */
static volatile int s_xh_mode, s_xh_shape, s_xh_gdot = 1, s_xh_gop = 100;

void texdec_crosshair_style_set(int mode, int shape, int dot, int opacity)
{
    if (mode != s_xh_mode || shape != s_xh_shape || dot != s_xh_gdot || opacity != s_xh_gop) {
        s_xh_mode = mode;
        s_xh_shape = shape;
        s_xh_gdot = dot;
        s_xh_gop = opacity;
        s_texmod_ep++;
    }
}

static float xh_shape_cov(int shape, float x, float y)    /* coverage 0..1 at (x, y) in the 6 x 16 cell, sheet pixels of the 256 sheet */
{
    float d, t, ay;
    switch (shape) {
    case 1: case 2: {                                     /* arc: a ring of radius 12 centred 9 px left of the cell */
        float dx = x + 9.0f, dy = y - 8.0f;
        t = shape == 2 ? 1.1f : 0.75f;                    /* half thickness */
        d = sqrtf(dx * dx + dy * dy) - 12.0f;
        d = fabsf(d) - t;
        if (y < 0.4f || y > 15.6f)
            return 0.0f;
        return d <= -0.5f ? 1.0f : d >= 0.5f ? 0.0f : 0.5f - d;
    }
    case 3: case 4: {                                     /* a short tick along the arm (4: with a serif across its outer end) */
        float a = (x >= 0.4f && x <= 5.6f && fabsf(y - 8.0f) <= 0.85f) ? 1.0f : 0.0f;
        if (shape == 4 && x >= 4.5f && x <= 5.6f && fabsf(y - 8.0f) <= 3.2f)
            a = 1.0f;
        return a;
    }
    case 5:                                               /* a triangle, tip to the centre */
        ay = fabsf(y - 8.0f);
        return (x >= 0.4f && x <= 5.6f && ay <= 3.6f * (x - 0.4f) / 5.2f) ? 1.0f : 0.0f;
    }
    return 0.0f;
}

static void texdec_crosshair_paint(TexDec *e)
{
    uint32_t lv;
    for (lv = 0; lv < e->nlv; lv++) {
        uint32_t w = e->lv_w[lv], h = e->lv_h[lv], x, y;
        float k = (float)w / 256.0f, kh = (float)h / 256.0f;
        uint32_t *px = e->argb + e->lv_off[lv];
        uint32_t ax0 = (uint32_t)(134.0f * k), ax1 = (uint32_t)(140.0f * k + 0.99f), ay0 = (uint32_t)(108.0f * kh), ay1 = (uint32_t)(124.0f * kh + 0.99f);
        uint32_t dx0 = (uint32_t)(132.0f * k), dx1 = (uint32_t)(141.0f * k + 0.99f), dy0 = (uint32_t)(95.0f * kh), dy1 = (uint32_t)(104.0f * kh + 0.99f);
        if (ax1 > w) ax1 = w;
        if (ay1 > h) ay1 = h;
        if (dx1 > w) dx1 = w;
        if (dy1 > h) dy1 = h;
        for (y = ay0; y < ay1; y++)
            for (x = ax0; x < ax1; x++) {
                float c = 0.0f;
                int sx, sy;
                for (sy = 0; sy < 3; sy++)
                    for (sx = 0; sx < 3; sx++)
                        c += xh_shape_cov(s_xh_shape, ((float)(x - ax0) + (sx + 0.5f) / 3.0f) * 6.0f / (float)(ax1 - ax0),
                                          ((float)(y - ay0) + (sy + 0.5f) / 3.0f) * 16.0f / (float)(ay1 - ay0));
                c = c / 9.0f * (float)s_xh_gop / 100.0f;
                px[(size_t)y * w + x] = ((uint32_t)(c * 255.0f + 0.5f) << 24) | 0x00FFFFFFu;
            }
        for (y = dy0; y < dy1; y++)
            for (x = dx0; x < dx1; x++) {
                float fx = ((float)(x - dx0) + 0.5f) * 9.0f / (float)(dx1 - dx0) - 4.5f, fy = ((float)(y - dy0) + 0.5f) * 9.0f / (float)(dy1 - dy0) - 4.5f;
                float d = sqrtf(fx * fx + fy * fy) - 1.5f, c = s_xh_gdot ? (d <= -0.4f ? 1.0f : d >= 0.4f ? 0.0f : 0.5f - d / 0.8f) : 0.0f;
                c *= (float)s_xh_gop / 100.0f;
                px[(size_t)y * w + x] = ((uint32_t)(c * 255.0f + 0.5f) << 24) | 0x00FFFFFFu;
            }
    }
}

/* SQUAD MARKER (mygame squad_marker.c): the circled star over squad mates, known by the hash of its palettised pixels. */
#define SQM_PHASH 0x236f9ebe49b33109ULL
extern volatile int g_sqm_on, g_sqm_shape, g_sqm_size, g_sqm_op, g_sqm_col;
extern int  sqm_cov(int shape, int px, int py, int side);
extern void sqm_rgb(float out[3]);
void texdec_sqm_changed(void) { s_texmod_ep++; }
static void sqm_edit_verts(Nv2aGpuState *st);

static void texdec_sqm_paint(TexDec *e)                  /* a chosen shape replaces the star's picture, at 128 for sharp edges */
{
    uint32_t lv, x, y;
    if (e->phash != SQM_PHASH || g_sqm_shape <= 0 || !texdec_relayout(e, 128, 128))
        return;
    for (y = 0; y < 128; y++)
        for (x = 0; x < 128; x++)
            e->argb[y * 128 + x] = ((uint32_t)sqm_cov(g_sqm_shape, x, y, 128) << 24) | 0x00FFFFFFu;
    for (lv = 1; lv < e->nlv; lv++)
        texmod_downsample(e->argb + e->lv_off[lv - 1], e->lv_w[lv - 1], e->lv_h[lv - 1], e->argb + e->lv_off[lv]);
}

static void texdec_crosshair_clear(TexDec *e)
{
    if (e->hash != XH_SHEET_HASH || e->width != 256 || e->height != 256)
        return;
    if (texdec_crosshair_hide_get() || s_xh_mode == 2)
        texdec_clear_rect(e, 131u, 94u, 143u, 126u);
    else if (s_xh_mode == 1 && s_xh_shape > 0)
        texdec_crosshair_paint(e);
    if (s_xh_dontshoot)
        texdec_clear_rect(e, 191u, 224u, 224u, 256u);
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
                    texdec_crosshair_clear(c), texdec_sqm_paint(c);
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
        texdec_sqm_paint(e);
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
    static uint32_t le = ~0u, lm = ~0u, lc = ~0u;
    static float l0 = 1e30f;
    if (on < 0) {
        const char *e = getenv("RECOMP_FOG_LOG");
        on = e && *e == '1';
    }
    if (!on || n >= 5000)
        return;
    /* the game sets 3 fog states per frame (scene, sky/other passes with colour 0, different slope); only the
     * scene's own base param[0] and non-zero colour mark a real area change, so the slope is ignored here */
    if (s_gpu.fog_color == 0)
        return;
    if (le == s_gpu.fog_enable && lm == s_gpu.fog_mode && l0 == s_gpu.fog_param[0] && lc == s_gpu.fog_color)
        return;
    le = s_gpu.fog_enable; lm = s_gpu.fog_mode; l0 = s_gpu.fog_param[0]; lc = s_gpu.fog_color;
    n++;
    fprintf(stderr, "[FOG] t=%lu enable %u mode 0x%X param %.6f %.6f color %08X\n", (unsigned long)GetTickCount(),
            le, lm, l0, s_gpu.fog_param[1], lc);
}

/* Inside some rooms (the hangar of the airfield level) the game sets a linear fog whose range is under a unit
 * (slope -8192 and beyond, start = end): taken as written, every vertex comes out fully fogged and the whole room is a flat
 * gray (scene diagnostic 2026-12-10); outdoors the slope is about -0.009. Such a range is treated as fog off. */
static int fog_degenerate(void)
{
    float p = s_gpu.fog_param[1];
    int deg = (s_gpu.fog_mode == 0x2601 || s_gpu.fog_mode == 0x804) && (p < -100.0f || p > 100.0f);
    static int last = -1;
    if (deg != last) {
        last = deg;
        fprintf(stderr, "[FOG] degenerate range %s (slope %.1f, mode 0x%X)\n", deg ? "ignored: fog off" : "gone: fog back", (double)p, s_gpu.fog_mode);
    }
    return deg;
}

/* AMBIENT PROBE of the models (soldiers, weapon, hands, props): vertex constants c172..c181 hold the 10 vec3 of the ambient light
 * (c172 = the flat term, the rest the directional terms) the game reads at the player's position. Inside the airfield hangar it is
 * flat and weak (c172 about 0.43, c175 about 0.03) and the weapon, the ally and the bodies come out gray and dark, outdoors it is
 * about 1.24 with a strong c175 (0.32): scene diagnostic 2026-12-10. The last outdoor probe is kept (flat term >= 0.9 and a
 * directional term present) and a weak one is blended toward it, so a room is lit like the yard outside (full under 0.50,
 * the game's own value from 0.80). */
static void sh_room_fix(void)
{
    static float out[10][3];
    static int have;
    int i;
    const float *c = nv2a_vsh_constant(172), *d = nv2a_vsh_constant(175);
    float dc = c[0], w;

    if (dc >= 0.9f && d[0] > 0.05f) {
        for (i = 0; i < 10; i++) {
            const float *s = nv2a_vsh_constant(172 + i);
            out[i][0] = s[0]; out[i][1] = s[1]; out[i][2] = s[2];
        }
        have = 1;
        return;
    }
    if (!have || dc <= 0.1f || dc >= 0.8f)
        return;
    w = (dc - 0.50f) / 0.30f;
    w = w < 0.0f ? 0.0f : w;
    w = w * w * (3.0f - 2.0f * w);
    for (i = 0; i < 10; i++) {
        float v[4];
        const float *s = nv2a_vsh_constant(172 + i);
        v[0] = out[i][0] + (s[0] - out[i][0]) * w;
        v[1] = out[i][1] + (s[1] - out[i][1]) * w;
        v[2] = out[i][2] + (s[2] - out[i][2]) * w;
        v[3] = s[3];
        nv2a_vsh_set_constant(172 + i, v);
    }
}

/* The fixed-function fog unit, per vertex, from the program's oFog.x
 * (xemu vsh.c). Fog disabled reads as factor 1: no fog. */
static float fog_factor(float d)
{
    float f, px = s_gpu.fog_param[0], py = s_gpu.fog_param[1] / fog_mult();
    if (!s_gpu.fog_enable || fog_degenerate())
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
static uint32_t *s_gi, *s_gi_own;  /* s_gi: the batch's list, its own buffer or one kept by the geometry memory (nv2a_geo.inc) */
static uint32_t s_gi_n, s_gi_cap;
static Nv2aGpuGeo *s_geo_card;     /* this batch comes from the geometry memory: its entry, for the card's copy (NULL = it does not) */
/* The GPU runs this batch's vertex program (nv2a_gpu_draw_program): its
 * distinct vertices' inputs are in s_vin, nused float4s each, and s_gi
 * holds the triangles as indices into them. */
static int s_gvs, s_gvs_check;
static float (*s_vin)[4], (*s_vin_own)[4];   /* as s_gi: never written through when it is not s_vin_own */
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

/* AIR STRIKE CAPTURE (2026-12-17, his tool): while an air strike is on (airstrike.c keeps g_texcap_until ahead of the clock) every texture any draw
 * binds is counted, split into before / after the first bomb burst (g_texcap_blast_ms). A picture first seen AFTER the burst is saved as a PNG into
 * explosion_capture\<n>\after_blast\ under its real mod name (the name to put in mods\textures), and when the window closes explosion_capture\<n>\report.txt
 * lists every texture with its draw counts before / after. Executor thread only; costs nothing while no strike is running. */
volatile unsigned g_texcap_until, g_texcap_blast_ms;
extern int icon_swap_save_png(const char *path, const uint32_t *argb, uint32_t w, uint32_t h);
#define TC_MAX 1024
typedef struct { uint64_t name; uint32_t w, h, fmt, before, after, first_after_ms; int saved; } TcRow;
static TcRow s_tc[TC_MAX];
static int s_tc_n, s_tc_on, s_tc_run;
static unsigned s_tc_t0;
static void texcap_finish(void)
{
    char p[MAX_PATH];
    FILE *f;
    int i;
    s_tc_on = 0;
    snprintf(p, sizeof p, "explosion_capture\\%d\\report.txt", s_tc_run);
    f = fopen(p, "w");
    if (!f)
        return;
    fprintf(f, "AIR STRIKE TEXTURE CAPTURE %d\r\nname (for mods\\textures) | size | format | draws before the first burst | draws after it | saved as PNG in after_blast\\\r\n", s_tc_run);
    fprintf(f, "Textures whose 'after' count is high and 'before' is 0 are the blast's own. 'before' > 0 means something else uses it too (the plane, the radio, the sky).\r\n\r\n");
    for (i = 0; i < s_tc_n; i++) {
        const TcRow *r = &s_tc[i];
        if (!r->after)
            continue;
        fprintf(f, "%016llx_%ux%u_f%02x  before %u  after %u  first %u ms after the burst%s\r\n", (unsigned long long)r->name, r->w, r->h, r->fmt,
                r->before, r->after, r->first_after_ms, r->saved ? "  [PNG]" : "");
    }
    fprintf(f, "\r\n-- seen only before the burst (not the blast) --\r\n");
    for (i = 0; i < s_tc_n; i++)
        if (!s_tc[i].after)
            fprintf(f, "%016llx_%ux%u_f%02x  before %u\r\n", (unsigned long long)s_tc[i].name, s_tc[i].w, s_tc[i].h, s_tc[i].fmt, s_tc[i].before);
    fclose(f);
    fprintf(stderr, "[TEXCAP] capture %d written: %d textures\n", s_tc_run, s_tc_n);
}
static void texcap_hook(const Nv2aGpuState *st)
{
    unsigned now = GetTickCount(), until = g_texcap_until, blast = g_texcap_blast_ms;
    int k, i;
    if (!until || (int)(until - now) <= 0) {
        if (s_tc_on)
            texcap_finish();
        return;
    }
    if (!s_tc_on) {                                    /* a strike began: a fresh capture */
        s_tc_on = 1; s_tc_n = 0; s_tc_run++; s_tc_t0 = now;
        memset(s_tc, 0, sizeof s_tc);
        CreateDirectoryA("explosion_capture", NULL);
        { char p[MAX_PATH]; snprintf(p, sizeof p, "explosion_capture\\%d", s_tc_run); CreateDirectoryA(p, NULL);
          snprintf(p, sizeof p, "explosion_capture\\%d\\after_blast", s_tc_run); CreateDirectoryA(p, NULL); }
    }
    for (k = 0; k < 4; k++) {
        const TexDec *e;
        uint64_t name;
        TcRow *r = NULL;
        if (!st->tex[k].valid || st->tex[k].slot >= TEXDEC_SLOTS)
            continue;
        e = &s_texdec_tab[st->tex[k].slot];
        name = e->phash ? e->phash : e->hash;
        if (!name)
            continue;
        for (i = 0; i < s_tc_n; i++)
            if (s_tc[i].name == name && s_tc[i].w == e->width && s_tc[i].h == e->height) { r = &s_tc[i]; break; }
        if (!r) {
            if (s_tc_n >= TC_MAX)
                continue;
            r = &s_tc[s_tc_n++];
            r->name = name; r->w = e->width; r->h = e->height; r->fmt = e->color;
        }
        if (!blast) {
            r->before++;
            continue;
        }
        if (!r->after++)
            r->first_after_ms = now - blast;
        if (!r->saved && !r->before && e->argb) {         /* new since the burst: keep its picture */
            char p[MAX_PATH];
            snprintf(p, sizeof p, "explosion_capture\\%d\\after_blast\\%016llx_%ux%u_f%02x.png", s_tc_run, (unsigned long long)name, e->width, e->height, e->color);
            r->saved = icon_swap_save_png(p, e->argb, e->width, e->height) ? 1 : 0;
            if (!r->saved)
                r->saved = -1;
        }
    }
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
/* CO-OP split HUD (g_nv_coop_hud from the stream markers): the same batches are also squeezed to half size, x around the centre with
 * the edge anchoring below and y into the player's half (*ys, *yo for the shader's hud.y / hud.z), so each player's HUD sits in his
 * own half with the game's proportions. */
static float hud_batch_k(const Nv2aGpuState *st, Nv2aGpuProgram *pg, float *shift, float *ys, float *yo)
{
    uint64_t h = 0xCBF29CE484222325ull;
    uint32_t j, ph;
    float k;
    int coop = g_nv_coop_hud;
    *shift = 0.0f;
    pg->hud_anchor_x=0;
    pg->scope_mask=0;
    if ((pg->nins != 9 && pg->nins != 3) || !pg->prog || !s_vin_n)
        return 0.0f;
    k = recomp_wide_hud_k();
    if (k == 0.0f && coop) k = 1.0f;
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
    if (coop) {
        k *= 0.5f;
        *ys = 0.5f;
        *yo = coop == 2 ? 0.5f : 0.0f;
        /* P2's native reticle already includes the lower viewport origin.
         * Remove its 120 logical pixels before the second half-height transform.
         * Work per vertex because the sheet also carries unrelated HUD icons. */
        if (coop == 2 && st->tex[0].valid && st->tex[0].slot < TEXDEC_SLOTS &&
            s_texdec_tab[st->tex[0].slot].hash == XH_SHEET_HASH) {
            for (j = 0; j < s_vin_n; ++j) {
                float *xy = s_vin[(size_t)j * s_vin_nused + s_vin_slot[0]];
                if (fabsf(xy[0]-320.f) < 80.f && fabsf(xy[1]-360.f) < 80.f)
                    xy[1] -= 120.f;
            }
        }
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
    if (!nv2a_gpu_weapon_active()) {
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

/* The bracket holds the gun AND the player's arms, drawn by the same skinned program: the only per-draw label is the stage-0 texture
 * hash (a4b8... hands, 6b01... arm / sleeve). They switch OFF the weapon light and reflection; blood, dust and rain stay on both.
 * RECOMP_WPN_HAND_HASHES=hex,hex adds more without a rebuild. */
static int wpn_is_hand(uint64_t th)
{
    static uint64_t extra[8];
    static int n = -1;
    int i;
    if (th == 0xa4b822166fde094fULL || th == 0x6b010f1728d99aa8ULL)
        return 1;
    if (n < 0) {
        const char *e = getenv("RECOMP_WPN_HAND_HASHES");
        char buf[256], *p, *end;
        size_t k = 0;
        n = 0;
        if (e) {
            while (*e && k < sizeof(buf) - 1) {
                buf[k++] = (*e == ',' || *e == ' ' || *e == '\t') ? ' ' : *e;
                e++;
            }
            buf[k] = 0;
            p = buf;
            while (*p && n < 8) {
                while (*p == ' ') p++;
                if (!*p) break;
                extra[n] = strtoull(p, &end, 16);
                if (end == p) break;
                n++;
                p = end;
            }
        }
    }
    for (i = 0; i < n; i++)
        if (extra[i] == th)
            return 1;
    return 0;
}

static int wpn_batch(const Nv2aGpuState *st, Nv2aGpuProgram *pg)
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
    el = g_nv_wpn_pass && nv2a_gpu_weapon_active() && pg->nins == 34 && s_u_used == 0x1Fu && st->rs.depth_test_enable
         && st->rs.depth_write && st->tex[0].valid && !st->tex[0].from_surface && pg->hud_k <= 0.0f;
    pg->hand = el && st->tex[0].slot < TEXDEC_SLOTS && wpn_is_hand(s_texdec_tab[st->tex[0].slot].hash);
    /* The same skinned program outside the weapon pass is the soldiers (and the dead, the first-person body): wet ones get the lean rain variant.
     * Only while it is wet and the setting is on (nv2a_gpu_chrain_on), so a dry level never touches these draws. */
    pg->chrain = nv2a_gpu_chrain_on() && !g_nv_wpn_pass && pg->nins == 34 && s_u_used == 0x1Fu && st->rs.depth_test_enable
                 && st->rs.depth_write && st->tex[0].valid && !st->tex[0].from_surface && pg->hud_k <= 0.0f;
    if (nv2a_gpu_weapon_active()) {
        wf_calls++;
        if (!g_nv_wpn_pass && pg->nins == 34 && s_u_used == 0x1Fu && st->rs.depth_write)
            wf_out_cand++;
    }
    if (g_nv_wpn_pass && nv2a_gpu_weapon_active()) {         /* per-frame counts for the blink detector (nv2a_gpu_weapon_frame_end) */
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

/* HEAL HAND (2026-12-02, heal_anim.c): while a heal plays, the player's LEFT arm is moved by rewriting its bone matrices.
 * The first-person arms are the game's own skinned meshes (34-op program, attributes 0x1F): the bone matrix of bone i is the three constant rows
 * i*4 .. i*4+2 (bind pose -> object), c[164..167] is K = object -> clip. A bone matrix M becomes X * M, X a rigid motion of the object space built
 * from a camera frame that K itself gives (rows 0, 1, 3 = right, up, forward), so nothing is guessed about the arms' own axes.
 * In camera metres (x right, y up, z forward): c0 = A^T c (A = g_heal_erel, undoes the gun-lowering rotation the weapon pass added),
 * c' = R (c0 - p) + p + d, p = the left hand's centre when the heal started, R / d from the choreography (mods\recomp\heal\morphine_hand.txt).
 * Nothing at all happens while no heal plays. Log lines [HEALHAND]. */
volatile float g_heal_erel[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
volatile float g_wpn_E[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };   /* recomp_manual gun_sway_view: the weapon pass's extra camera turn (E) this frame */
volatile float g_tp_view[4][17];        /* recomp_manual third_view: the third-person camera matrix it wrote (16) + the game's FOV (deg), a ring of 4 */
volatile long g_tp_seq;                 /* ... the newest slot is g_tp_view[g_tp_seq & 3] */
static struct {
    volatile int active;
    float d[3], align, tgt[3], roll;                    /* the choreography now: offset of the hand (m), how far the syringe is turned to tgt (0..1), tgt = wanted syringe direction (camera axes), roll = the palm turned to the right (degrees, at full align) */
    float pn0[3];                                       /* the palm's normal (the side the fingers curl to) in the camera at the start */
    float f0[3], ftgt[3];                               /* the forearm's direction (hand -> elbow = bind +x) in the camera at the start, and where it should point at full align (0 = not used) */
    int have_f0, pn_logged;
    int syr_on, syr_drawn, syr_why;
    float roll_sign;
    float syr[4];                                      /* the syringe: offset from the palm in the hand's bind pose (m) x3, size factor */
    float n0[3];                                        /* the syringe's axis (bind +z) in the camera at the start, the lowering undone */
    int have_n0, palm_row;
    float palm_bind[3];
    Nv2aGpuTexture donor;                               /* the sleeve's texture: the syringe is painted with two plain texels of it */
    int have_donor, uvs_ok;
    float uv_a[2], uv_b[2];
    int side_known, side, have_p;                       /* side = the sign of the bind-pose x of the LEFT arm's vertices */
    float p[3];
    float hc[2][3];
    int hseen[2];
    float org[3], cur[3], raw[3];                       /* the left hand's centre: as the game draws it (undone lowering), as it is drawn now, and with no undo at all */
    int have_cur;
    uint32_t nlog, edits;
    int bad;
    int emode, elocked, clamp_logged;                   /* the lowering undo: 1 = A^T c (as published), 2 = A c, 3 = none; picked by the data once the gun is lowered */
    int tm_ok, tm_miss;                                 /* mods\recomp\heal\hand_pose.txt loaded; bones of this draw that the template does not have */
    int syr_pending;
    int bd_on, bd_pending, bd_why, bd_drawn;           /* the bandage prop: on, to be drawn after this batch, diagnostics */
    float bd_prog;                                     /* how much of the strip is wound round the forearm (0..1) */
    int rh_on, have_pr, have_roll, rh_logged;           /* the RIGHT hand follows the roll (bandage): on, its start centre known, the roll's camera position known */
    float rh_off[3], rh_ang[3];                        /* where the right hand's centre sits relative to the roll's centre (camera axes, m) and its turn (yaw, pitch, roll in degrees) */
    float pr[3], roll_cam[3];                          /* the right hand's centre at the start (lowering undone), the roll's centre in the camera now */
    uint32_t argb_a, argb_b;                          /* the two texels that paint the syringe */
    int dumped, ncap;                                 /* this heal's pose written; bones captured so far */
    int radio, rad_pending, rad_antenna, have_radio, rad_why, rad_drawn;   /* the radio call (nv2a_radio.inc): the same hand, another pose file */
    float rad_press, rad_R[9];                         /* the thumb on the button (0..1), the hand's turn about the pose's pivot */
    float syr_rot[3];                                  /* the syringe's own turn in the palm's bind axes (degrees about x, y, z), set by nv2a_heal_syr_rot */
} s_hh;

/* HAND POSE TEMPLATE: the game's grip changes the hand's shape with every weapon (fist, flat hand, bent wrist). While the hand is off screen at the start of
 * the animation it is swapped for one fixed pose, recorded here from a real heal: every left bone of the three batches in camera metres (the lowering undone),
 * keyed by (vertex count, bone row). The same file gives the pivot and the axes (needle = bind +z, forearm = bind +x, palm normal = bind -y) of that pose. */
#define HH_TM_MAX 200
typedef struct { uint32_t nv; int row; float m[12]; } HhBone;      /* m = 3x4, camera = M * (bind, 1) */
static HhBone s_tm[HH_TM_MAX], s_cap[HH_TM_MAX];
static int s_tm_n;
static float s_tm_p[3], s_tm_n0[3], s_tm_f0[3], s_tm_pn0[3];       /* n0 here is bind +z (not flipped by the syringe's sign) */
static float s_tm_radio[12];                                        /* radio pose file only: the radio's origin and axes in camera metres */
static HhBone s_tm_pr[24];                                          /* radio pose file only: the bones that move when the thumb presses */
static int s_tm_npr;

static void hh_mods_path(char *out, size_t cap, const char *name)
{
    const char *d = getenv("RECOMP_MODS_DIR");
    snprintf(out, cap, "%s\\recomp\\heal\\%s", d && d[0] ? d : "mods", name);
}

static void hh_tmpl_load(void)
{
    char path[512], line[512];
    FILE *f;
    s_hh.tm_ok = 0;
    s_tm_n = 0;
    s_tm_npr = 0;
    s_hh.have_radio = 0;
    hh_mods_path(path, sizeof path, "hand_pose.txt");
    f = NULL;
    if (s_hh.radio) {
        const char *d = getenv("RECOMP_MODS_DIR");
        snprintf(path, sizeof path, "%s\\recomp\\radio\\radio_hand.txt", d && d[0] ? d : "mods");
    }
    else {
        /* each heal has its own hand (tools\heal\preview writes them); without it the shared hand_pose.txt is used */
        hh_mods_path(path, sizeof path, s_hh.syr_on ? "morphine_pose.txt" : "bandage_pose.txt");
        f = fopen(path, "r");
        if (!f)
            hh_mods_path(path, sizeof path, "hand_pose.txt");
    }
    if (!f)
        f = fopen(path, "r");
    if (!f)
        return;
    {
        int got = 0;
        while (fgets(line, sizeof line, f)) {
            unsigned nv;
            int row;
            float v[12];
            if (!strncmp(line, "PIVOT", 5) && sscanf(line + 5, "%f %f %f", &s_tm_p[0], &s_tm_p[1], &s_tm_p[2]) == 3)
                got |= 1;
            else if (!strncmp(line, "NEEDLE", 6) && sscanf(line + 6, "%f %f %f", &s_tm_n0[0], &s_tm_n0[1], &s_tm_n0[2]) == 3)
                got |= 2;
            else if (!strncmp(line, "FOREARM", 7) && sscanf(line + 7, "%f %f %f", &s_tm_f0[0], &s_tm_f0[1], &s_tm_f0[2]) == 3)
                got |= 4;
            else if (!strncmp(line, "PALMN", 5) && sscanf(line + 5, "%f %f %f", &s_tm_pn0[0], &s_tm_pn0[1], &s_tm_pn0[2]) == 3)
                got |= 8;
            else if (!strncmp(line, "RADIO", 5) && sscanf(line + 5, "%f %f %f %f %f %f %f %f %f %f %f %f", &s_tm_radio[0], &s_tm_radio[1], &s_tm_radio[2], &s_tm_radio[3], &s_tm_radio[4],
                     &s_tm_radio[5], &s_tm_radio[6], &s_tm_radio[7], &s_tm_radio[8], &s_tm_radio[9], &s_tm_radio[10], &s_tm_radio[11]) == 12)
                s_hh.have_radio = 1;
            else if (!strncmp(line, "P ", 2) && s_tm_npr < 24 &&
                     sscanf(line + 1, "%u %d %f %f %f %f %f %f %f %f %f %f %f %f", &nv, &row, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]) == 14) {
                s_tm_pr[s_tm_npr].nv = nv;
                s_tm_pr[s_tm_npr].row = row;
                memcpy(s_tm_pr[s_tm_npr].m, v, sizeof v);
                s_tm_npr++;
            }
            else if (line[0] == 'B' && s_tm_n < HH_TM_MAX &&
                     sscanf(line + 1, "%u %d %f %f %f %f %f %f %f %f %f %f %f %f", &nv, &row, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]) == 14) {
                s_tm[s_tm_n].nv = nv;
                s_tm[s_tm_n].row = row;
                memcpy(s_tm[s_tm_n].m, v, sizeof v);
                s_tm_n++;
            }
        }
        fclose(f);
        s_hh.tm_ok = got == 15 && s_tm_n > 20;
        fprintf(stderr, "[HEALHAND] hand pose template %s: %d bones%s\n", path, s_tm_n, s_hh.tm_ok ? "" : " (incomplete, not used)");
    }
}

static void hh_tmpl_write(const char *name, int stamp, const float p[3], const float n0[3], const float f0[3], const float pn0[3], int side)
{
    char path[512], nm[128];
    FILE *f;
    int i;
    if (stamp)
        snprintf(nm, sizeof nm, "pose_dump_%u.txt", (unsigned)time(NULL));
    else
        snprintf(nm, sizeof nm, "%s", name);
    hh_mods_path(path, sizeof path, nm);
    f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "[HEALHAND] cannot write %s\n", path);
        return;
    }
    fprintf(f, "# heal hand pose: every left bone in camera metres (lowering undone). B <vertices> <bone row> <3x4: camera = M * (bind, 1)>\n");
    fprintf(f, "SIDE %d\nPIVOT %.5f %.5f %.5f\nNEEDLE %.5f %.5f %.5f\nFOREARM %.5f %.5f %.5f\nPALMN %.5f %.5f %.5f\n", side, (double)p[0], (double)p[1], (double)p[2], (double)n0[0],
            (double)n0[1], (double)n0[2], (double)f0[0], (double)f0[1], (double)f0[2], (double)pn0[0], (double)pn0[1], (double)pn0[2]);
    for (i = 0; i < s_hh.ncap; i++) {
        int k;
        fprintf(f, "B %u %d", (unsigned)s_cap[i].nv, s_cap[i].row);
        for (k = 0; k < 12; k++)
            fprintf(f, " %.6f", (double)s_cap[i].m[k]);
        fputc('\n', f);
    }
    fclose(f);
    fprintf(stderr, "[HEALHAND] wrote %s (%d bones)\n", path, s_hh.ncap);
}

void nv2a_heal_hand_set(int active, const float d[3], float align, const float tgt[3], int syr_on, const float syr[4], float roll)
{
    if (active && !s_hh.active) {
        s_hh.side_known = s_hh.have_p = s_hh.hseen[0] = s_hh.hseen[1] = s_hh.have_cur = s_hh.bad = 0;
        s_hh.have_n0 = s_hh.have_donor = s_hh.uvs_ok = s_hh.syr_drawn = s_hh.syr_why = 0;
        s_hh.have_f0 = s_hh.pn_logged = 0;
        s_hh.dumped = s_hh.ncap = s_hh.tm_miss = 0;
        s_hh.syr_on = syr_on;                           /* the template file depends on the kind of heal */
        hh_tmpl_load();
        s_hh.roll_sign = 0.0f;
        s_hh.nlog = 0;
        s_hh.edits = 0;
        s_hh.emode = 1;
        s_hh.elocked = s_hh.clamp_logged = 0;
        s_hh.bd_on = s_hh.bd_pending = s_hh.bd_why = s_hh.bd_drawn = 0;
        s_hh.rh_on = s_hh.have_pr = s_hh.have_roll = s_hh.rh_logged = 0;
        s_hh.rad_pending = s_hh.rad_why = s_hh.rad_drawn = 0;
        if (s_hh.radio)
            s_hh.dumped = 1;                            /* a radio call records no pose */
    }
    if (!active)
        s_hh.bd_on = s_hh.rh_on = s_hh.radio = s_hh.rad_pending = 0;
    if (d)
        memcpy(s_hh.d, d, sizeof s_hh.d);
    if (tgt)
        memcpy(s_hh.tgt, tgt, sizeof s_hh.tgt);
    if (syr)
        memcpy(s_hh.syr, syr, sizeof s_hh.syr);
    s_hh.align = align;
    s_hh.roll = roll;
    s_hh.syr_on = syr_on;
    s_hh.active = active;
}

/* The syringe's free turn inside the palm: degrees about the palm's bind x, y, z (applied about the syringe's centre, z last). Zero = as before. */
void nv2a_heal_syr_rot(const float r[3])
{
    int i;
    for (i = 0; i < 3; i++)
        s_hh.syr_rot[i] = r ? r[i] : 0.0f;
}

/* Radio call: call before nv2a_heal_hand_set, every poll. press = the thumb on the button (0..1), R = the hand's turn about the recorded pivot (camera axes, row major),
 * antenna = the long one. The pose and the radio's place come from mods\recomp\radio\radio_hand.txt (tools\radio), read again at every call. */
void nv2a_heal_radio_set(float press, const float R[9], int antenna)
{
    s_hh.rad_press = press < 0.0f ? 0.0f : press > 1.0f ? 1.0f : press;
    memcpy(s_hh.rad_R, R, sizeof s_hh.rad_R);
    s_hh.rad_antenna = antenna;
    s_hh.radio = 1;
}

/* The bandage prop (a gauze strip wound round the left forearm + the roll): prog 0..1 = how much is wound; called after nv2a_heal_hand_set, every poll, while a bandage plays. */
void nv2a_heal_bandage_set(float prog)
{
    s_hh.bd_prog = prog < 0.0f ? 0.0f : prog > 1.0f ? 1.0f : prog;
    s_hh.bd_on = 1;
}

/* The right hand takes the roll (bandage only): its centre goes to the roll's centre + off (camera axes, m), turned by ang (yaw about up, pitch about right, roll
 * about forward; degrees) from the way it holds the gun; how far it has come is the choreography's align. on = 0 leaves the right arm to the game. */
void nv2a_heal_rhand_set(int on, const float off[3], const float ang[3])
{
    if (off)
        memcpy(s_hh.rh_off, off, sizeof s_hh.rh_off);
    if (ang)
        memcpy(s_hh.rh_ang, ang, sizeof s_hh.rh_ang);
    s_hh.rh_on = on;
}

/* Where the forearm should point at full align (camera axes, from the hand towards the elbow); a zero vector = the game's own roll about the needle. */
void nv2a_heal_hand_elbow(const float f[3])
{
    if (f)
        memcpy(s_hh.ftgt, f, sizeof s_hh.ftgt);
}

/* Where the left hand's centre is now: org = as the game draws it, cur = with the animation (camera metres); returns 0 until known. */
int nv2a_heal_hand_probe(float org[3], float cur[3], float raw[3], uint32_t *edits)
{
    memcpy(org, s_hh.org, sizeof s_hh.org);
    memcpy(cur, s_hh.cur, sizeof s_hh.cur);
    memcpy(raw, s_hh.raw, sizeof s_hh.raw);
    *edits = s_hh.edits;
    return s_hh.have_cur;
}

#define HH_LOG(...) do { if (s_hh.nlog < 160u) { s_hh.nlog++; fprintf(stderr, "[HEALHAND] " __VA_ARGS__); } } while (0)

/* The rotation (row-major 3x3, column vectors) that turns the unit vector a towards b by the fraction f of the whole turn. */
static void hh_rot_between(const float a[3], const float b[3], float f, float R[9])
{
    float ax[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
    float sn = sqrtf(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]), cs = a[0] * b[0] + a[1] * b[1] + a[2] * b[2], th, c1, s1, x, y, z;
    int i;
    for (i = 0; i < 9; i++)
        R[i] = (i % 4 == 0) ? 1.0f : 0.0f;
    if (f <= 0.0f)
        return;
    if (sn < 1e-5f) {
        if (cs > 0.0f)
            return;
        ax[0] = fabsf(a[0]) < 0.9f ? 1.0f : 0.0f;       /* opposite: any axis across a */
        ax[1] = ax[0] > 0.5f ? 0.0f : 1.0f;
        ax[2] = 0.0f;
        {
            float d = ax[0] * a[0] + ax[1] * a[1] + ax[2] * a[2];
            float px = ax[0] - d * a[0], py = ax[1] - d * a[1], pz = ax[2] - d * a[2], l = sqrtf(px * px + py * py + pz * pz);
            if (!(l > 1e-6f))
                return;
            ax[0] = px / l; ax[1] = py / l; ax[2] = pz / l;
        }
        sn = 1.0f;
    } else {
        ax[0] /= sn; ax[1] /= sn; ax[2] /= sn;
    }
    th = atan2f(sn, cs) * f;
    c1 = 1.0f - cosf(th);
    s1 = sinf(th);
    x = ax[0]; y = ax[1]; z = ax[2];
    R[0] = 1.0f - c1 * (y * y + z * z);  R[1] = c1 * x * y - s1 * z;  R[2] = c1 * x * z + s1 * y;
    R[3] = c1 * x * y + s1 * z;  R[4] = 1.0f - c1 * (x * x + z * z);  R[5] = c1 * y * z - s1 * x;
    R[6] = c1 * x * z - s1 * y;  R[7] = c1 * y * z + s1 * x;  R[8] = 1.0f - c1 * (x * x + y * y);
}

/* The rotation by ang (radians) about the unit axis ax, as R (row-major, column vectors); out = Ra * in. */
static void hh_rot_axis(const float ax[3], float ang, float R[9])
{
    float c1 = 1.0f - cosf(ang), s1 = sinf(ang), x = ax[0], y = ax[1], z = ax[2];
    R[0] = 1.0f - c1 * (y * y + z * z);  R[1] = c1 * x * y - s1 * z;  R[2] = c1 * x * z + s1 * y;
    R[3] = c1 * x * y + s1 * z;  R[4] = 1.0f - c1 * (x * x + z * z);  R[5] = c1 * y * z - s1 * x;
    R[6] = c1 * x * z - s1 * y;  R[7] = c1 * y * z + s1 * x;  R[8] = 1.0f - c1 * (x * x + y * y);
}

/* Two plain texels of the sleeve's texture for the syringe: a mid-dark unsaturated one (the tube) and the brightest unsaturated one (needle, cap). */
static void hh_pick_uv(const Nv2aGpuState *st)
{
    const TexDec *td = &s_texdec_tab[st->tex[0].slot];
    uint32_t w = td->lv_w[0], h = td->lv_h[0], j, nuse = s_vin_nused;
    float ba = 1e9f, bb = -1e9f;
    if (!td->argb || !w || !h || s_hh.uvs_ok)
        return;
    s_hh.uv_a[0] = s_hh.uv_a[1] = s_hh.uv_b[0] = s_hh.uv_b[1] = 0.5f;
    for (j = 0; j < s_vin_n; j++) {
        const float *uv = s_vin[(size_t)j * nuse + s_vin_slot[1]];
        float fu = uv[0] - floorf(uv[0]), fv = uv[1] - floorf(uv[1]), lum, sat, sa, sb;
        uint32_t x = (uint32_t)(fu * (float)w), y = (uint32_t)(fv * (float)h), px;
        int r, g, b, mx, mn;
        if (x >= w) x = w - 1;
        if (y >= h) y = h - 1;
        px = td->argb[(size_t)y * w + x];
        if ((px >> 24) < 250u)
            continue;                                   /* a see-through texel would paint nothing */
        r = (int)((px >> 16) & 255u); g = (int)((px >> 8) & 255u); b = (int)(px & 255u);
        mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
        mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        lum = (float)(r * 30 + g * 59 + b * 11) / 100.0f;
        sat = (float)(mx - mn) / 255.0f;
        sa = fabsf(lum - 105.0f) + sat * 600.0f;
        sb = lum - sat * 600.0f;
        /* the fraction of the coordinate only (the draw's own coordinates can lie outside 0..1, and the sampler may clamp instead of wrap) */
        if (sa < ba) { ba = sa; s_hh.uv_a[0] = (fu * (float)w + 0.5f) / (float)w; s_hh.uv_a[1] = (fv * (float)h + 0.5f) / (float)h; s_hh.argb_a = px; }
        if (sb > bb) { bb = sb; s_hh.uv_b[0] = (fu * (float)w + 0.5f) / (float)w; s_hh.uv_b[1] = (fv * (float)h + 0.5f) / (float)h; s_hh.argb_b = px; }
    }
    s_hh.uvs_ok = 1;
    HH_LOG("SYRINGE paint: tube texel uv %.3f %.3f argb %08X, needle texel uv %.3f %.3f argb %08X (donor texture %ux%u)\n", (double)s_hh.uv_a[0], (double)s_hh.uv_a[1],
           (unsigned)s_hh.argb_a, (double)s_hh.uv_b[0], (double)s_hh.uv_b[1], (unsigned)s_hh.argb_b, w, h);
}

/* The syringe: four pieces along the bind pose's z axis (tube, cap, collar, needle), double sided, drawn with the palm bone's matrix.
 * Built once (the arrays stay put while a heal plays). */
#define HH_SYR_MAXV 256
#define HH_SYR_MAXI 2400
static float s_syr_vin[HH_SYR_MAXV * 8][4];
static uint32_t s_syr_gi[HH_SYR_MAXI];
static uint32_t s_syr_nv, s_syr_ni, s_syr_nuse;
static float s_syr_key[11];
static float s_syr_R[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };               /* the syringe's turn in the palm's bind axes: R = Rz * Ry * Rx (hh_syr_build) */

static void hh_syr_turn(const float a[3], float o[3])
{
    o[0] = s_syr_R[0] * a[0] + s_syr_R[1] * a[1] + s_syr_R[2] * a[2];
    o[1] = s_syr_R[3] * a[0] + s_syr_R[4] * a[1] + s_syr_R[5] * a[2];
    o[2] = s_syr_R[6] * a[0] + s_syr_R[7] * a[1] + s_syr_R[8] * a[2];
}

static void hh_syr_add(uint32_t nuse, const uint32_t slot[16], const float c[3], float k, float z0, float z1, float r0, float r1, const float uv[2], float bone, int caps)
{
    enum { SEG = 10 };
    uint32_t base = s_syr_nv, i, side;
    for (side = 0; side < 2; side++) {                  /* ring at z0, ring at z1 */
        float z = side ? z1 : z0, r = side ? r1 : r0;
        for (i = 0; i < SEG; i++) {
            float an = (float)i * 6.2831853f / (float)SEG, cx = cosf(an), cy = sinf(an);
            float (*v)[4] = &s_syr_vin[(size_t)(base + side * SEG + i) * nuse];
            uint32_t q;
            for (q = 0; q < nuse; q++)
                v[q][0] = v[q][1] = v[q][2] = 0.0f, v[q][3] = 1.0f;
            float lp[3] = { cx * r * k, cy * r * k, z * k }, ln[3] = { cx, cy, 0.0f }, tp[3], tn[3];
            hh_syr_turn(lp, tp);
            hh_syr_turn(ln, tn);
            v[slot[0]][0] = c[0] + tp[0]; v[slot[0]][1] = c[1] + tp[1]; v[slot[0]][2] = c[2] + tp[2];
            v[slot[1]][0] = uv[0]; v[slot[1]][1] = uv[1];
            v[slot[2]][0] = v[slot[2]][1] = v[slot[2]][2] = 0.498f;
            v[slot[3]][0] = tn[0]; v[slot[3]][1] = tn[1]; v[slot[3]][2] = tn[2];
            v[slot[4]][0] = bone; v[slot[4]][1] = 0.0f; v[slot[4]][2] = 0.0f;
        }
    }
    for (i = 0; i < SEG; i++) {
        uint32_t a = base + i, b = base + (i + 1) % SEG, c2 = base + SEG + i, d = base + SEG + (i + 1) % SEG;
        uint32_t t[6] = { a, b, c2, b, d, c2 };
        uint32_t m;
        for (m = 0; m < 6; m++)
            s_syr_gi[s_syr_ni++] = t[m];
        for (m = 6; m-- > 0;)
            s_syr_gi[s_syr_ni++] = t[m];                /* the same triangles backwards */
    }
    s_syr_nv += 2 * SEG;
    if (caps) {                                         /* flat ends: a centre vertex + the ring, normal along -z / +z */
        for (side = 0; side < 2; side++) {
            float z = side ? z1 : z0, r = side ? r1 : r0, nz = side ? 1.0f : -1.0f;
            uint32_t cb = s_syr_nv;
            for (i = 0; i <= SEG; i++) {
                float an = (float)i * 6.2831853f / (float)SEG, cx = i == SEG ? 0.0f : cosf(an), cy = i == SEG ? 0.0f : sinf(an), rr = i == SEG ? 0.0f : r;
                float (*v)[4] = &s_syr_vin[(size_t)(cb + i) * nuse];
                uint32_t q;
                for (q = 0; q < nuse; q++)
                    v[q][0] = v[q][1] = v[q][2] = 0.0f, v[q][3] = 1.0f;
                float lp[3] = { cx * rr * k, cy * rr * k, z * k }, ln[3] = { 0.0f, 0.0f, nz }, tp[3], tn[3];
                hh_syr_turn(lp, tp);
                hh_syr_turn(ln, tn);
                v[slot[0]][0] = c[0] + tp[0]; v[slot[0]][1] = c[1] + tp[1]; v[slot[0]][2] = c[2] + tp[2];
                v[slot[1]][0] = uv[0]; v[slot[1]][1] = uv[1];
                v[slot[2]][0] = v[slot[2]][1] = v[slot[2]][2] = 0.498f;
                v[slot[3]][0] = tn[0]; v[slot[3]][1] = tn[1]; v[slot[3]][2] = tn[2];
                v[slot[4]][0] = bone;
            }
            for (i = 0; i < SEG; i++) {
                uint32_t t[3] = { cb + SEG, cb + i, cb + (i + 1) % SEG }, m;
                for (m = 0; m < 3; m++)
                    s_syr_gi[s_syr_ni++] = t[m];
                for (m = 3; m-- > 0;)
                    s_syr_gi[s_syr_ni++] = t[m];
            }
            s_syr_nv += SEG + 1;
        }
    }
}

/* THE SYRINGE'S OWN PICTURE: mods\recomp\heal\syringe.png (tools\heal\make_syringe.py), a dirty side view. The mesh is a lathe along the syringe's axis and the
 * picture is mapped like an orthographic side view: u = 0.5 + x / SYR_TEX_W, v = (SYR_TEX_Z1 - z) / SYR_TEX_H (x = distance from the axis, z along it,
 * metres in the syringe's own axes, needle tip up). SYR_TEX_* and the profile below must match make_syringe.py. Without the file the old mesh painted
 * with two texels of the sleeve texture is used. */
#define HH_SYR_SLOT 1029u                       /* the GPU texture slot after the co-op body's (GPU_TEX_SLOTS is one larger) */
#define SYR_TEX_W 0.024f
#define SYR_TEX_Z0 -0.062f                      /* v = (z - Z0) / H: the needle tip (biggest z) is the bottom of the picture, on screen it points down */
#define SYR_TEX_H 0.168f
extern uint32_t *heal_syringe_load(uint32_t *w, uint32_t *h);
static uint32_t *s_syr_px;
static uint32_t s_syr_toff[12], s_syr_tw[12], s_syr_th[12], s_syr_tn;
static int s_syr_tstate;                        /* 0 not tried, 1 ready, -1 no picture */

static int hh_syr_tex_get(void)
{
    uint32_t w = 0, h = 0, *px, total = 0, l, x, y, i;
    if (s_syr_tstate)
        return s_syr_tstate > 0;
    s_syr_tstate = -1;
    px = heal_syringe_load(&w, &h);
    if (px && (w < 16 || h < 16 || w > 1024 || h > 2048)) {
        free(px);
        px = NULL;
    }
    if (!px) {
        HH_LOG("SYRINGE picture mods\\recomp\\heal\\syringe.png not found: the old mesh is used\n");
        return 0;
    }
    for (i = 0; i < w * h; i++)
        px[i] |= 0xFF000000u;
    s_syr_tn = 0;
    {
        uint32_t cw = w, ch = h;
        for (l = 0; l < 12; l++) {
            s_syr_toff[l] = total; s_syr_tw[l] = cw; s_syr_th[l] = ch;
            total += cw * ch;
            s_syr_tn++;
            if (cw == 1 && ch == 1)
                break;
            cw = cw > 1 ? cw / 2 : 1;
            ch = ch > 1 ? ch / 2 : 1;
        }
    }
    s_syr_px = (uint32_t *)malloc((size_t)total * 4);
    if (!s_syr_px) {
        free(px);
        return 0;
    }
    memcpy(s_syr_px, px, (size_t)w * h * 4);
    free(px);
    for (l = 1; l < s_syr_tn; l++) {
        const uint32_t *s = s_syr_px + s_syr_toff[l - 1];
        uint32_t *d = s_syr_px + s_syr_toff[l], sw = s_syr_tw[l - 1], sh = s_syr_th[l - 1];
        for (y = 0; y < s_syr_th[l]; y++)
            for (x = 0; x < s_syr_tw[l]; x++) {
                uint32_t x0 = x * 2 < sw ? x * 2 : sw - 1, x1 = x * 2 + 1 < sw ? x * 2 + 1 : sw - 1;
                uint32_t y0 = y * 2 < sh ? y * 2 : sh - 1, y1 = y * 2 + 1 < sh ? y * 2 + 1 : sh - 1;
                uint32_t p[4] = { s[y0 * sw + x0], s[y0 * sw + x1], s[y1 * sw + x0], s[y1 * sw + x1] }, ch2, o = 0xFF000000u;
                for (ch2 = 0; ch2 < 24; ch2 += 8)
                    o |= (((p[0] >> ch2 & 255u) + (p[1] >> ch2 & 255u) + (p[2] >> ch2 & 255u) + (p[3] >> ch2 & 255u) + 2u) / 4u) << ch2;
                d[y * s_syr_tw[l] + x] = o;
            }
    }
    s_syr_tstate = 1;
    HH_LOG("SYRINGE picture mods\\recomp\\heal\\syringe.png: %ux%u, %u levels\n", s_syr_tw[0], s_syr_th[0], s_syr_tn);
    return 1;
}

/* the profile of the morphine SYRETTE (the WWII aluminium tube with the needle), needle tip first: z along it, half width in x, half width in y (metres,
 * the syrette's own axes). Equal z twice = a flat step. The crimped end is flat: wide in x, thin in y. Same numbers as PROF in make_syringe.py. */
static const float s_syr_prof[][3] = {
    { 0.098f, 0.0002f, 0.0002f },               /* needle tip */
    { 0.050f, 0.0009f, 0.0009f },               /* needle base */
    { 0.050f, 0.0042f, 0.0042f },               /* ferrule */
    { 0.044f, 0.0046f, 0.0046f },
    { 0.036f, 0.0040f, 0.0040f },               /* neck */
    { 0.027f, 0.0078f, 0.0078f },               /* shoulder */
    { 0.024f, 0.0080f, 0.0080f },               /* the tube with its label */
    { -0.030f, 0.0086f, 0.0086f },
    { -0.046f, 0.0105f, 0.0016f },              /* squeezed flat */
    { -0.056f, 0.0105f, 0.0011f },              /* crimped end */
};

static void hh_syr_lathe(uint32_t nuse, const uint32_t slot[16], const float c[3], float k, float bone)
{
    enum { SEG = 12 };
    const uint32_t nr = (uint32_t)(sizeof s_syr_prof / sizeof s_syr_prof[0]);
    uint32_t i, j, m;
    for (i = 0; i <= nr; i++) {                         /* the rings, then the centre of the bottom disc */
        float z = s_syr_prof[i < nr ? i : nr - 1][0], rx = i < nr ? s_syr_prof[i][1] : 0.0f, ry = i < nr ? s_syr_prof[i][2] : 0.0f;
        for (j = 0; j < (i < nr ? SEG : 1u); j++) {
            float an = (float)j * 6.2831853f / (float)SEG, cx = i < nr ? cosf(an) : 0.0f, cy = i < nr ? sinf(an) : 0.0f;
            float (*v)[4] = &s_syr_vin[(size_t)(s_syr_nv++) * nuse];
            float nx = cx, ny = cy, nl;
            uint32_t q;
            for (q = 0; q < nuse; q++)
                v[q][0] = v[q][1] = v[q][2] = 0.0f, v[q][3] = 1.0f;
            if (i < nr && rx > 1e-5f && ry > 1e-5f) {   /* the normal of an ellipse */
                nx = cx / rx; ny = cy / ry;
                nl = sqrtf(nx * nx + ny * ny);
                if (nl > 1e-6f) { nx /= nl; ny /= nl; }
            }
            float lp[3] = { cx * rx * k, cy * ry * k, z * k }, ln[3] = { nx, ny, i < nr ? 0.0f : -1.0f }, tp[3], tn[3];
            hh_syr_turn(lp, tp);
            hh_syr_turn(ln, tn);
            v[slot[0]][0] = c[0] + tp[0]; v[slot[0]][1] = c[1] + tp[1]; v[slot[0]][2] = c[2] + tp[2];
            v[slot[1]][0] = 0.5f + cx * rx / SYR_TEX_W; v[slot[1]][1] = (z - SYR_TEX_Z0) / SYR_TEX_H;
            v[slot[2]][0] = v[slot[2]][1] = v[slot[2]][2] = 0.498f;
            v[slot[3]][0] = tn[0]; v[slot[3]][1] = tn[1]; v[slot[3]][2] = tn[2];
            v[slot[4]][0] = bone; v[slot[4]][1] = 0.0f; v[slot[4]][2] = 0.0f;
        }
    }
    for (i = 0; i + 1 < nr; i++)
        for (j = 0; j < SEG; j++) {
            uint32_t a = i * SEG + j, b = i * SEG + (j + 1) % SEG, c2 = (i + 1) * SEG + j, d = (i + 1) * SEG + (j + 1) % SEG;
            uint32_t t[6] = { a, b, c2, b, d, c2 };
            for (m = 0; m < 6; m++)
                s_syr_gi[s_syr_ni++] = t[m];
            for (m = 6; m-- > 0;)
                s_syr_gi[s_syr_ni++] = t[m];            /* the same triangles backwards */
        }
    for (j = 0; j < SEG; j++) {                         /* the bottom disc */
        uint32_t t[3] = { nr * SEG, (nr - 1) * SEG + j, (nr - 1) * SEG + (j + 1) % SEG };
        for (m = 0; m < 3; m++)
            s_syr_gi[s_syr_ni++] = t[m];
        for (m = 3; m-- > 0;)
            s_syr_gi[s_syr_ni++] = t[m];
    }
}

static int hh_syr_build(const Nv2aGpuProgram *pg, float bone)
{
    int own = hh_syr_tex_get();
    float key[11] = { s_hh.palm_bind[0], s_hh.palm_bind[1], s_hh.palm_bind[2], s_hh.syr[0], s_hh.syr[1], s_hh.syr[2], s_hh.syr[3],
                      bone + (own ? 5555.0f : 1000.0f * s_hh.uv_a[0] + 77.0f * s_hh.uv_b[1]), s_hh.syr_rot[0], s_hh.syr_rot[1], s_hh.syr_rot[2] };
    uint32_t nuse = pg->nused, sl[16];
    float c[3], k = fabsf(s_hh.syr[3]) > 0.1f ? s_hh.syr[3] : 1.0f;      /* a negative size = the syringe the other way round along the grip (needle towards bind -z) */
    int i;
    if (nuse < 5 || nuse > 8)
        return 0;
    for (i = 0; i < 16; i++)
        sl[i] = pg->slot[i];
    if (s_syr_nv && s_syr_nuse == nuse && !memcmp(key, s_syr_key, sizeof key))
        return 1;
    memcpy(s_syr_key, key, sizeof key);
    s_syr_nuse = nuse;
    s_syr_nv = s_syr_ni = 0;
    {                                                   /* R = Rz * Ry * Rx, degrees about the palm's bind axes */
        float ax = s_hh.syr_rot[0] * 0.0174532925f, ay = s_hh.syr_rot[1] * 0.0174532925f, az = s_hh.syr_rot[2] * 0.0174532925f;
        float cxr = cosf(ax), sxr = sinf(ax), cyr = cosf(ay), syr_ = sinf(ay), czr = cosf(az), szr = sinf(az);
        s_syr_R[0] = czr * cyr; s_syr_R[1] = czr * syr_ * sxr - szr * cxr; s_syr_R[2] = czr * syr_ * cxr + szr * sxr;
        s_syr_R[3] = szr * cyr; s_syr_R[4] = szr * syr_ * sxr + czr * cxr; s_syr_R[5] = szr * syr_ * cxr - czr * sxr;
        s_syr_R[6] = -syr_;     s_syr_R[7] = cyr * sxr;                     s_syr_R[8] = cyr * cxr;
    }
    c[0] = s_hh.palm_bind[0] + s_hh.syr[0];
    c[1] = s_hh.palm_bind[1] + s_hh.syr[1];
    c[2] = s_hh.palm_bind[2] + s_hh.syr[2];
    if (own) {
        hh_syr_lathe(nuse, sl, c, k, bone);
        HH_LOG("SYRINGE built (own picture): %u vertices, %u indices, centre in the palm's bind pose %.3f %.3f %.3f, bone value %.0f\n", s_syr_nv, s_syr_ni, (double)c[0],
               (double)c[1], (double)c[2], (double)bone);
        return s_syr_nv <= HH_SYR_MAXV && s_syr_ni <= HH_SYR_MAXI;
    }
    hh_syr_add(nuse, sl, c, k, -0.050f, 0.020f, 0.0105f, 0.0105f, s_hh.uv_a, bone, 1);     /* tube */
    hh_syr_add(nuse, sl, c, k, -0.064f, -0.050f, 0.0140f, 0.0140f, s_hh.uv_b, bone, 1);    /* cap / plunger end */
    hh_syr_add(nuse, sl, c, k, 0.020f, 0.034f, 0.0070f, 0.0040f, s_hh.uv_b, bone, 0);      /* collar */
    hh_syr_add(nuse, sl, c, k, 0.034f, 0.100f, 0.0024f, 0.0004f, s_hh.uv_b, bone, 0);      /* needle */
    HH_LOG("SYRINGE built: %u vertices, %u indices, centre in the palm's bind pose %.3f %.3f %.3f, bone value %.0f\n", s_syr_nv, s_syr_ni, (double)c[0], (double)c[1], (double)c[2],
           (double)bone);
    return s_syr_nv <= HH_SYR_MAXV && s_syr_ni <= HH_SYR_MAXI;
}

/* THE BANDAGE (mods\recomp\heal\bandage.png, tools\heal\make_bandage.py; the geometry is mirrored in tools\heal\bnd_mesh.py): a gauze strip wound in a helix round the left
 * forearm, then a short loose tail and the roll in the other hand. Everything is built in the bind space of the forearm batch (343 vertices, bone row 12, the wrist
 * end of the sleeve: axis along bind x through y BD_CY / z BD_CZ, sleeve radius measured from its vertices) and drawn with that bone's matrix after the batch,
 * so it follows the arm. The mesh is rebuilt on every draw (about 300 vertices), so the end of the strip moves smoothly. The picture has one 128-row band per
 * turn of the wrap (u along the turn, v across the strip) and the roll's end spiral in the last band's left square. */
#define HH_BND_SLOT 1030u
#define BND_TW 1024.0f
#define BND_TH 768.0f
#define BND_BH 128.0f
#define BD_MAXV 640
#define BD_MAXI 4800
#define BD_NT 5
#define BD_CY (-0.005f)
#define BD_CZ 1.376f
#define BD_X0 (-0.660f)
#define BD_X1 (-0.482f)
#define BD_W 0.040f
#define BD_STEP 0.31415927f
#define BD_LAYER 0.0012f
#define BD_TAIL 0.055f
#define BD_BONE_ROW 12
#define BD_NV 343u
extern uint32_t *heal_bandage_load(uint32_t *w, uint32_t *h);
static float s_bd_vin[BD_MAXV * 8][4];
static uint32_t s_bd_gi[BD_MAXI];
static uint32_t s_bd_nv, s_bd_ni;
static int s_bd_over;
static uint32_t *s_bd_px;
static uint32_t s_bd_toff[12], s_bd_tw[12], s_bd_th[12], s_bd_tn;
static int s_bd_tstate;                         /* 0 not tried, 1 ready, -1 no picture */

static int hh_bnd_tex_get(void)
{
    uint32_t w = 0, h = 0, *px, total = 0, l, x, y, i;
    if (s_bd_tstate)
        return s_bd_tstate > 0;
    s_bd_tstate = -1;
    px = heal_bandage_load(&w, &h);
    if (px && (w != 1024u || h != 768u)) {
        free(px);
        px = NULL;
    }
    if (!px) {
        HH_LOG("BANDAGE picture mods\\recomp\\heal\\bandage.png not found (1024 x 768 needed): no bandage prop\n");
        return 0;
    }
    for (i = 0; i < w * h; i++)
        px[i] |= 0xFF000000u;
    s_bd_tn = 0;
    {
        uint32_t cw = w, ch = h;
        for (l = 0; l < 12; l++) {
            s_bd_toff[l] = total; s_bd_tw[l] = cw; s_bd_th[l] = ch;
            total += cw * ch;
            s_bd_tn++;
            if (cw == 1 && ch == 1)
                break;
            cw = cw > 1 ? cw / 2 : 1;
            ch = ch > 1 ? ch / 2 : 1;
        }
    }
    s_bd_px = (uint32_t *)malloc((size_t)total * 4);
    if (!s_bd_px) {
        free(px);
        return 0;
    }
    memcpy(s_bd_px, px, (size_t)w * h * 4);
    free(px);
    for (l = 1; l < s_bd_tn; l++) {
        const uint32_t *s = s_bd_px + s_bd_toff[l - 1];
        uint32_t *d = s_bd_px + s_bd_toff[l], sw = s_bd_tw[l - 1], sh = s_bd_th[l - 1];
        for (y = 0; y < s_bd_th[l]; y++)
            for (x = 0; x < s_bd_tw[l]; x++) {
                uint32_t x0 = x * 2 < sw ? x * 2 : sw - 1, x1 = x * 2 + 1 < sw ? x * 2 + 1 : sw - 1;
                uint32_t y0 = y * 2 < sh ? y * 2 : sh - 1, y1 = y * 2 + 1 < sh ? y * 2 + 1 : sh - 1;
                uint32_t p[4] = { s[y0 * sw + x0], s[y0 * sw + x1], s[y1 * sw + x0], s[y1 * sw + x1] }, ch2, o = 0xFF000000u;
                for (ch2 = 0; ch2 < 24; ch2 += 8)
                    o |= (((p[0] >> ch2 & 255u) + (p[1] >> ch2 & 255u) + (p[2] >> ch2 & 255u) + (p[3] >> ch2 & 255u) + 2u) / 4u) << ch2;
                d[y * s_bd_tw[l] + x] = o;
            }
    }
    s_bd_tstate = 1;
    HH_LOG("BANDAGE picture mods\\recomp\\heal\\bandage.png: %ux%u, %u levels\n", s_bd_tw[0], s_bd_th[0], s_bd_tn);
    return 1;
}

static uint32_t hh_bd_vtx(uint32_t nuse, const uint32_t slot[16], float x, float y, float z, float u, float v, float nx, float ny, float nz, float bone)
{
    uint32_t i = s_bd_nv, q;
    float (*vv)[4];
    if (i >= BD_MAXV) {
        s_bd_over = 1;
        return 0;
    }
    vv = &s_bd_vin[(size_t)i * nuse];
    for (q = 0; q < nuse; q++)
        vv[q][0] = vv[q][1] = vv[q][2] = 0.0f, vv[q][3] = 1.0f;
    vv[slot[0]][0] = x; vv[slot[0]][1] = y; vv[slot[0]][2] = z;
    vv[slot[1]][0] = u; vv[slot[1]][1] = v;
    vv[slot[2]][0] = vv[slot[2]][1] = vv[slot[2]][2] = 0.498f;
    vv[slot[3]][0] = nx; vv[slot[3]][1] = ny; vv[slot[3]][2] = nz;
    vv[slot[4]][0] = bone;
    s_bd_nv++;
    return i;
}

static void hh_bd_tri(uint32_t a, uint32_t b, uint32_t c)      /* double sided: the triangle and its back */
{
    if (s_bd_ni + 6 > BD_MAXI) {
        s_bd_over = 1;
        return;
    }
    s_bd_gi[s_bd_ni++] = a; s_bd_gi[s_bd_ni++] = b; s_bd_gi[s_bd_ni++] = c;
    s_bd_gi[s_bd_ni++] = c; s_bd_gi[s_bd_ni++] = b; s_bd_gi[s_bd_ni++] = a;
}

static float hh_bd_rg(float x) { return 0.062f + 0.08f * (x + 0.665f); }      /* the gauze's radius: the sleeve's (measured) plus 3..8 mm */

/* the roll's centre in the forearm bone's bind space (the same numbers as in hh_bd_build below): where the right hand has to go */
static void hh_bd_roll_centre(float prog, float C[3])
{
    const float TP = 6.2831853f;
    float pitch = (BD_X1 - BD_X0 - BD_W) / (float)BD_NT, the = prog * (float)BD_NT * TP, xe = BD_X0 + BD_W * 0.5f + pitch * the / TP, cs = cosf(the), sn = sinf(the);
    float r = hh_bd_rg(xe) + BD_LAYER * the / TP, rr = 0.016f + 0.010f * (1.0f - prog);
    float by = BD_CY + r * cs + (-sn) * BD_TAIL + cs * 0.004f, bz = BD_CZ + r * sn + cs * BD_TAIL + sn * 0.004f;
    C[0] = xe;
    C[1] = by + cs * rr * 0.9f;
    C[2] = bz + sn * rr * 0.9f;
}

static int hh_bd_build(const Nv2aGpuProgram *pg, float prog, float bone)
{
    const float TP = 6.2831853f;
    float pitch = (BD_X1 - BD_X0 - BD_W) / (float)BD_NT, the = prog * (float)BD_NT * TP;
    uint32_t nuse = pg->nused, sl[16], k, i, j, base;
    float xe, ex[3], cs, sn, tg[2], B[3], rr, C[3], uf, vb0, vb1;
    int kb;
    enum { SEG = 14 };
    if (nuse < 5 || nuse > 8)
        return 0;
    for (i = 0; i < 16; i++)
        sl[i] = pg->slot[i];
    s_bd_nv = s_bd_ni = 0;
    s_bd_over = 0;
    for (k = 0; k < (uint32_t)BD_NT && TP * (float)k < the - 1e-5f; k++) {          /* one strip per turn (its own band of the picture) */
        float a = TP * (float)k, b = the < TP * (float)(k + 1) ? the : TP * (float)(k + 1), v0 = (BND_BH * (float)k + 4.0f) / BND_TH, v1 = (BND_BH * (float)(k + 1) - 4.0f) / BND_TH;
        uint32_t n = (uint32_t)ceilf((b - a) / BD_STEP) + 1u;
        if (n < 2)
            n = 2;
        base = s_bd_nv;
        for (i = 0; i < n; i++) {
            float th = a + (b - a) * (float)i / (float)(n - 1), xc = BD_X0 + BD_W * 0.5f + pitch * th / TP, r = hh_bd_rg(xc) + BD_LAYER * th / TP;
            float c1 = cosf(th), s1 = sinf(th), u = ((th - a) / TP * (BND_TW - 8.0f) + 4.0f) / BND_TW;
            hh_bd_vtx(nuse, sl, xc - BD_W * 0.5f, BD_CY + r * c1, BD_CZ + r * s1, u, v0, 0.0f, c1, s1, bone);
            hh_bd_vtx(nuse, sl, xc + BD_W * 0.5f, BD_CY + r * c1, BD_CZ + r * s1, u, v1, 0.0f, c1, s1, bone);
        }
        for (i = 0; i + 1 < n; i++) {
            uint32_t q = base + 2 * i;
            hh_bd_tri(q, q + 2, q + 1);
            hh_bd_tri(q + 1, q + 2, q + 3);
        }
    }
    /* the loose tail and the roll, at the end of the strip */
    xe = BD_X0 + BD_W * 0.5f + pitch * the / TP;
    cs = cosf(the);
    sn = sinf(the);
    {
        float r = hh_bd_rg(xe) + BD_LAYER * the / TP;
        ex[0] = xe; ex[1] = BD_CY + r * cs; ex[2] = BD_CZ + r * sn;
    }
    tg[0] = -sn; tg[1] = cs;
    B[0] = xe; B[1] = ex[1] + tg[0] * BD_TAIL + cs * 0.004f; B[2] = ex[2] + tg[1] * BD_TAIL + sn * 0.004f;
    kb = (int)(the / TP);
    if (kb > BD_NT - 1)
        kb = BD_NT - 1;
    uf = the / TP - (float)kb;
    if (uf > 0.86f)
        uf = 0.86f;
    vb0 = (BND_BH * (float)kb + 4.0f) / BND_TH;
    vb1 = (BND_BH * (float)(kb + 1) - 4.0f) / BND_TH;
    base = s_bd_nv;
    hh_bd_vtx(nuse, sl, xe - BD_W * 0.5f, ex[1], ex[2], (uf * (BND_TW - 8.0f) + 4.0f) / BND_TW, vb0, 0.0f, cs, sn, bone);
    hh_bd_vtx(nuse, sl, xe + BD_W * 0.5f, ex[1], ex[2], (uf * (BND_TW - 8.0f) + 4.0f) / BND_TW, vb1, 0.0f, cs, sn, bone);
    hh_bd_vtx(nuse, sl, xe - BD_W * 0.5f, B[1], B[2], ((uf + 0.13f) * (BND_TW - 8.0f) + 4.0f) / BND_TW, vb0, 0.0f, cs, sn, bone);
    hh_bd_vtx(nuse, sl, xe + BD_W * 0.5f, B[1], B[2], ((uf + 0.13f) * (BND_TW - 8.0f) + 4.0f) / BND_TW, vb1, 0.0f, cs, sn, bone);
    hh_bd_tri(base, base + 2, base + 1);
    hh_bd_tri(base + 1, base + 2, base + 3);
    rr = 0.016f + 0.010f * (1.0f - prog);                                              /* the roll shrinks as it is used up */
    C[0] = xe; C[1] = B[1] + cs * rr * 0.9f; C[2] = B[2] + sn * rr * 0.9f;
    {
        float rv0 = (BND_BH * 5.0f + 4.0f) / BND_TH, rv1 = (BND_BH * 6.0f - 4.0f) / BND_TH;
        uint32_t rb = s_bd_nv, cb;
        for (j = 0; j <= SEG; j++) {                                                   /* the roll's side: two rings, a seam vertex at the end so the picture does not wrap */
            float an = TP * (float)j / (float)SEG, c1 = cosf(an), s1 = sinf(an), u = ((float)j / (float)SEG * 0.32f * (BND_TW - 8.0f) + 4.0f) / BND_TW;
            hh_bd_vtx(nuse, sl, xe - BD_W * 0.5f, C[1] + rr * c1, C[2] + rr * s1, u, rv0, 0.0f, c1, s1, bone);
            hh_bd_vtx(nuse, sl, xe + BD_W * 0.5f, C[1] + rr * c1, C[2] + rr * s1, u, rv1, 0.0f, c1, s1, bone);
        }
        for (j = 0; j < (uint32_t)SEG; j++) {
            uint32_t q = rb + 2 * j;
            hh_bd_tri(q, q + 2, q + 1);
            hh_bd_tri(q + 1, q + 2, q + 3);
        }
        for (j = 0; j < 2; j++) {                                                      /* the two flat ends: the spiral of layers */
            float sx = j ? 1.0f : -1.0f;
            cb = s_bd_nv;
            hh_bd_vtx(nuse, sl, xe + sx * BD_W * 0.5f, C[1], C[2], 64.0f / BND_TW, (BND_BH * 5.0f + 64.0f) / BND_TH, sx, 0.0f, 0.0f, bone);
            for (i = 0; i < (uint32_t)SEG; i++) {
                float an = TP * (float)i / (float)SEG, c1 = cosf(an), s1 = sinf(an);
                hh_bd_vtx(nuse, sl, xe + sx * BD_W * 0.5f, C[1] + rr * c1, C[2] + rr * s1, (64.0f + 60.0f * c1) / BND_TW, (BND_BH * 5.0f + 64.0f + 60.0f * s1) / BND_TH, sx, 0.0f, 0.0f, bone);
            }
            for (i = 0; i < (uint32_t)SEG; i++)
                hh_bd_tri(cb, cb + 1 + i, cb + 1 + (i + 1) % (uint32_t)SEG);
        }
    }
    return !s_bd_over;
}

static void heal_bandage_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    s_hh.bd_pending = 0;
    if (!s_hh.bd_on || !hh_bnd_tex_get())
        return;
    if (hh_bd_build(pg, s_hh.bd_prog, (float)(BD_BONE_ROW - 96))) {
        Nv2aGpuState s2 = *st;
        Nv2aGpuProgram g2 = *pg;
        s2.tex[0].valid = 1;
        s2.tex[0].slot = HH_BND_SLOT;
        s2.tex[0].version = 1;
        s2.tex[0].argb = s_bd_px;
        s2.tex[0].levels = s_bd_tn;
        s2.tex[0].lv_off = s_bd_toff;
        s2.tex[0].lv_w = s_bd_tw;
        s2.tex[0].lv_h = s_bd_th;
        s2.tex[0].from_surface = 0;
        s2.tex[0].force_alpha = 0;
        s2.rs.blend_enable = 0;
        s2.alpha_test = 0;
        g2.vin = (const float (*)[4])s_bd_vin;
        g2.nused = pg->nused;
        nv2a_gpu_draw_program(&s2, &g2, s_bd_nv, s_bd_gi, s_bd_ni);
        if (!s_hh.bd_drawn) {
            s_hh.bd_drawn = 1;
            HH_LOG("BANDAGE drawn (first): %u vertices, %u indices, progress %.2f\n", s_bd_nv, s_bd_ni, (double)s_hh.bd_prog);
        }
    } else if (!s_hh.bd_why) {
        s_hh.bd_why = 1;
        HH_LOG("BANDAGE not drawn: build failed (too many vertices / indices or an unusual vertex layout)\n");
    }
}

#include "nv2a_radio.inc"

static void heal_hand_edit(const Nv2aGpuState *st, Nv2aGpuProgram *pg)
{
    static float gc[192][4];
    static uint32_t ver;
    struct { uint32_t n; double sum[3]; int row; } bs[48];
    const float (*c)[4] = pg->consts;
    uint64_t th;
    float dir[3][3], len[3], w[3], F[9], e[3], s, det, Ae[3], Q[9], L[9], tc[3], t[3], Rp[3], R[9];
    float erel[9], Am[3][9], mx_all = 0.0f;
    double cen[3] = { 0, 0, 0 };
    uint32_t j, nb = 0, cn = 0;
    int i, k, r, a, b, left_sign = 0, hand;
    float bsign[48];
    uint32_t nuse = s_vin_nused;
    int tm = 0, rh_use = 0;
    float sv_p[3], sv_n0[3], sv_f0[3], sv_pn0[3];
    float Lr[9], rtc[3], rt[3];                          /* the right hand's transform (bandage) */

    if (!s_hh.active || !g_nv_wpn_pass || !c || pg->nins != 34 || s_u_used != 0x1Fu || !st->tex[0].valid || st->tex[0].slot >= TEXDEC_SLOTS
        || !s_vin_n || !nuse || s_hh.bad > 6)
        return;
    th = s_texdec_tab[st->tex[0].slot].hash;
    if (th != 0xa4b822166fde094fULL && th != 0x6b010f1728d99aa8ULL)
        return;
    /* the camera frame, from K = c[164..167] (rows 0, 1, 3: clip x, clip y, clip w) */
    for (i = 0; i < 3; i++) {
        const float *kr = c[164 + (i == 2 ? 3 : i)];
        len[i] = sqrtf(kr[0] * kr[0] + kr[1] * kr[1] + kr[2] * kr[2]);
        if (!(len[i] > 1e-6f)) {
            s_hh.bad++;
            HH_LOG("K row %d has no direction (%g %g %g %g)\n", i, (double)kr[0], (double)kr[1], (double)kr[2], (double)kr[3]);
            return;
        }
        for (k = 0; k < 3; k++)
            dir[i][k] = kr[k] / len[i];
        w[i] = kr[3];
    }
    {
        float d01 = dir[0][0] * dir[1][0] + dir[0][1] * dir[1][1] + dir[0][2] * dir[1][2];
        float d02 = dir[0][0] * dir[2][0] + dir[0][1] * dir[2][1] + dir[0][2] * dir[2][2];
        float d12 = dir[1][0] * dir[2][0] + dir[1][1] * dir[2][1] + dir[1][2] * dir[2][2];
        int off = fabsf(d01) > 0.03f || fabsf(d02) > 0.03f || fabsf(d12) > 0.03f;
        if (s_hh.nlog < 12 || (off && s_hh.nlog < 40))
            HH_LOG("frame: tex %016llx row lengths %.4f %.4f %.4f, dots %.4f %.4f %.4f, w %.4f %.4f %.4f%s\n", (unsigned long long)th, (double)len[0],
                   (double)len[1], (double)len[2], (double)d01, (double)d02, (double)d12, (double)w[0], (double)w[1], (double)w[2],
                   off ? "  NOT ORTHOGONAL (an off-centre projection?): the rows are made orthogonal to the forward row" : "");
        if (off) {                                      /* forward stays, right and up lose their forward part (Gram-Schmidt) */
            for (i = 0; i < 2; i++) {
                float dd = dir[i][0] * dir[2][0] + dir[i][1] * dir[2][1] + dir[i][2] * dir[2][2], l2 = 0.0f;
                if (i == 1) {
                    float d0 = dir[1][0] * dir[0][0] + dir[1][1] * dir[0][1] + dir[1][2] * dir[0][2];
                    for (k = 0; k < 3; k++)
                        dir[1][k] -= d0 * dir[0][k];
                }
                for (k = 0; k < 3; k++) {
                    dir[i][k] -= dd * dir[2][k];
                    l2 += dir[i][k] * dir[i][k];
                }
                l2 = sqrtf(l2);
                if (!(l2 > 1e-4f)) {
                    s_hh.bad++;
                    return;
                }
                for (k = 0; k < 3; k++)
                    dir[i][k] /= l2;
            }
        }
    }
    /* the eye: the point where clip x = clip y = clip w = 0 (3x3 solve of n_i . e = -w_i) */
    {
        float n[3][3], inv[9];
        for (i = 0; i < 3; i++) {
            const float *kr = c[164 + (i == 2 ? 3 : i)];
            n[i][0] = kr[0]; n[i][1] = kr[1]; n[i][2] = kr[2];
        }
        det = n[0][0] * (n[1][1] * n[2][2] - n[1][2] * n[2][1]) - n[0][1] * (n[1][0] * n[2][2] - n[1][2] * n[2][0]) + n[0][2] * (n[1][0] * n[2][1] - n[1][1] * n[2][0]);
        if (!(fabsf(det) > 1e-12f)) {
            s_hh.bad++;
            return;
        }
        inv[0] = (n[1][1] * n[2][2] - n[1][2] * n[2][1]) / det;  inv[1] = (n[0][2] * n[2][1] - n[0][1] * n[2][2]) / det;  inv[2] = (n[0][1] * n[1][2] - n[0][2] * n[1][1]) / det;
        inv[3] = (n[1][2] * n[2][0] - n[1][0] * n[2][2]) / det;  inv[4] = (n[0][0] * n[2][2] - n[0][2] * n[2][0]) / det;  inv[5] = (n[0][2] * n[1][0] - n[0][0] * n[1][2]) / det;
        inv[6] = (n[1][0] * n[2][1] - n[1][1] * n[2][0]) / det;  inv[7] = (n[0][1] * n[2][0] - n[0][0] * n[2][1]) / det;  inv[8] = (n[0][0] * n[1][1] - n[0][1] * n[1][0]) / det;
        for (i = 0; i < 3; i++)
            e[i] = -(inv[i * 3 + 0] * w[0] + inv[i * 3 + 1] * w[1] + inv[i * 3 + 2] * w[2]);
    }
    s = len[2];                                         /* view metres per object unit */
    for (i = 0; i < 3; i++)
        for (k = 0; k < 3; k++)
            F[i * 3 + k] = dir[k][i];                   /* columns: right, up, forward (in object space) */
    for (i = 0; i < 9; i++)
        erel[i] = g_heal_erel[i];
    for (r = 0; r < 3; r++)                             /* the three candidates for "undo the lowering": c0 = Am[v] * c */
        for (k = 0; k < 3; k++) {
            Am[0][r * 3 + k] = erel[k * 3 + r];         /* A^T (the weapon pass's rotation as published) */
            Am[1][r * 3 + k] = erel[r * 3 + k];         /* A   (in case the sense is the other one) */
            Am[2][r * 3 + k] = r == k ? 1.0f : 0.0f;    /* no undo */
        }
    /* per bone: vertex count, sum of the bind position, matrix row */
    memset(bs, 0, sizeof bs);
    for (j = 0; j < s_vin_n; j++) {
        const float *pv = s_vin[(size_t)j * nuse + s_vin_slot[0]];
        float a4 = s_vin[(size_t)j * nuse + s_vin_slot[4]][0];
        int row = (int)(a4 + 96.5f), bi;
        if (row < 0 || (row & 3) != 0 || row + 2 >= 192)
            continue;
        bi = row >> 2;
        if (bi >= 48)
            continue;
        bs[bi].n++;
        bs[bi].row = row;
        bs[bi].sum[0] += pv[0]; bs[bi].sum[1] += pv[1]; bs[bi].sum[2] += pv[2];
        mx_all += pv[0];
        cn++;
    }
    if (!cn)
        return;
    mx_all /= (float)cn;
    hand = th == 0xa4b822166fde094fULL && s_vin_n >= 500u;
    if (th == 0x6b010f1728d99aa8ULL || (th == 0xa4b822166fde094fULL && !hand)) {   /* the sleeve / forearm: its texels paint the syringe (the first log showed no 6b01 batch in the level) */
        if (!s_hh.uvs_ok) {                             /* the texels are picked from THIS texture, so it stays the donor (an earlier build kept swapping it) */
            s_hh.donor = st->tex[0];
            s_hh.have_donor = 1;
            hh_pick_uv(st);
        }
    }
    {   /* which bones are on the left: a4b8 batches are one arm each (the batch's mean x); the sleeve batch by bone, when its bones lie on both sides */
        int strong[2] = { 0, 0 };
        for (i = 0; i < 48; i++) {
            bsign[i] = 0.0f;
            if (bs[i].n) {
                float mx = (float)(bs[i].sum[0] / bs[i].n);
                if (fabsf(mx) > 0.17f) {
                    bsign[i] = mx < 0.0f ? -1.0f : 1.0f;
                    strong[mx < 0.0f ? 0 : 1] = 1;
                }
                nb++;
            }
        }
        if (th == 0xa4b822166fde094fULL || !(strong[0] && strong[1]))
            for (i = 0; i < 48; i++)
                bsign[i] = bs[i].n && fabsf(mx_all) > 0.02f ? (mx_all < 0.0f ? -1.0f : 1.0f) : 0.0f;
    }
    /* the centre of what the game draws (the lowering undone), per sign of x */
    {
        double sum_n[3] = { 0, 0, 0 }, tot = 0;
        double csg[2][3] = { { 0, 0, 0 }, { 0, 0, 0 } }, nsg[2] = { 0, 0 };
        double cv[3][2][3];                              /* the same sums for each candidate undo */
        memset(cv, 0, sizeof cv);
        for (i = 0; i < 48; i++) {
            float mxs, mys, mzs, o[3], v[3], cam[3], c0[3];
            if (!bs[i].n || bsign[i] == 0.0f)
                continue;
            mxs = (float)(bs[i].sum[0] / bs[i].n); mys = (float)(bs[i].sum[1] / bs[i].n); mzs = (float)(bs[i].sum[2] / bs[i].n);
            for (a = 0; a < 3; a++)
                o[a] = c[bs[i].row + a][0] * mxs + c[bs[i].row + a][1] * mys + c[bs[i].row + a][2] * mzs + c[bs[i].row + a][3];
            for (a = 0; a < 3; a++)
                v[a] = o[a] - e[a];
            for (a = 0; a < 3; a++)
                cam[a] = s * (dir[a][0] * v[0] + dir[a][1] * v[1] + dir[a][2] * v[2]);
            for (a = 0; a < 3; a++)
                c0[a] = Am[s_hh.emode - 1][a * 3 + 0] * cam[0] + Am[s_hh.emode - 1][a * 3 + 1] * cam[1] + Am[s_hh.emode - 1][a * 3 + 2] * cam[2];
            for (a = 0; a < 3; a++) {
                int v3;
                csg[bsign[i] < 0.0f ? 0 : 1][a] += (double)c0[a] * bs[i].n;
                sum_n[a] += (double)c0[a] * bs[i].n;
                for (v3 = 0; v3 < 3; v3++)
                    cv[v3][bsign[i] < 0.0f ? 0 : 1][a] += (double)(Am[v3][a * 3 + 0] * cam[0] + Am[v3][a * 3 + 1] * cam[1] + Am[v3][a * 3 + 2] * cam[2]) * bs[i].n;
            }
            nsg[bsign[i] < 0.0f ? 0 : 1] += bs[i].n;
            tot += bs[i].n;
            if (s_hh.nlog < 100u && !s_hh.have_p)
                HH_LOG("  %016llx %uv bone %2d rows %3d n %3u side %+d bind %.3f %.3f %.3f -> object %.3f %.3f %.3f -> camera %.3f %.3f %.3f (m)\n", (unsigned long long)th,
                       s_vin_n, i, bs[i].row, bs[i].n, (int)bsign[i], (double)mxs, (double)mys, (double)mzs, (double)o[0], (double)o[1], (double)o[2], (double)c0[0],
                       (double)c0[1], (double)c0[2]);
        }
        (void)sum_n; (void)tot;
        if (hand) {                                      /* one arm's hand: side and pivot */
            int sg = mx_all < 0.0f ? 0 : 1;
            if (nsg[sg] > 0.0) {
                for (a = 0; a < 3; a++)
                    s_hh.hc[sg][a] = (float)(csg[sg][a] / nsg[sg]);
                s_hh.hseen[sg] = 1;
                if (!s_hh.have_p)
                    HH_LOG("hand batch %uv tex %016llx: bind x mean %.3f, centre in the camera %.3f %.3f %.3f m (right, up, forward)\n", s_vin_n, (unsigned long long)th,
                           (double)mx_all, (double)s_hh.hc[sg][0], (double)s_hh.hc[sg][1], (double)s_hh.hc[sg][2]);
            }
            if (!s_hh.side_known && s_hh.hseen[0] && s_hh.hseen[1]) {
                /* both hands lie close together in the picture (x 0.064 vs 0.068 in the first log), so the screen decides only when the gap is clear;
                 * otherwise the model's own side counts (bind x < 0 = the left arm, and its hand is the forward one that holds the fore-end) */
                s_hh.side = fabsf(s_hh.hc[0][0] - s_hh.hc[1][0]) < 0.05f ? -1 : (s_hh.hc[0][0] < s_hh.hc[1][0] ? -1 : 1);
                s_hh.side_known = 1;
                HH_LOG("SIDE: the hand with bind x %s is on the screen's left (camera x %.3f vs %.3f)\n", s_hh.side < 0 ? "<0" : ">0", (double)s_hh.hc[0][0],
                       (double)s_hh.hc[1][0]);
            }
            if (s_hh.side_known && s_hh.have_p && nsg[sg] > 0.0 && sg == (s_hh.side < 0 ? 0 : 1)) {
                for (a = 0; a < 3; a++)
                    s_hh.raw[a] = (float)(cv[2][sg][a] / nsg[sg]);
                if (!s_hh.elocked && fabsf(erel[4] - 1.0f) > 0.1f) {   /* the gun is down: the right undo keeps the hand where it was (near the pivot) */
                    float dist[3], best = 1e30f;
                    int v3;
                    for (v3 = 0; v3 < 3; v3++) {
                        float dx = (float)(cv[v3][sg][0] / nsg[sg]) - s_hh.p[0], dy = (float)(cv[v3][sg][1] / nsg[sg]) - s_hh.p[1], dz = (float)(cv[v3][sg][2] / nsg[sg]) - s_hh.p[2];
                        dist[v3] = sqrtf(dx * dx + dy * dy + dz * dz);
                        if (dist[v3] < best) {
                            best = dist[v3];
                            s_hh.emode = v3 + 1;
                        }
                    }
                    s_hh.elocked = 1;
                    HH_LOG("UNDO: distance of the left hand from its pivot with A^T %.3f m, with A %.3f m, with none %.3f m -> mode %d (%s)\n", (double)dist[0], (double)dist[1],
                           (double)dist[2], s_hh.emode, s_hh.emode == 1 ? "A^T" : s_hh.emode == 2 ? "A" : "none");
                }
            }
            if (s_hh.side_known && !s_hh.have_p && sg == (s_hh.side < 0 ? 0 : 1)) {
                for (a = 0; a < 3; a++)
                    s_hh.p[a] = s_hh.hc[sg][a];
                s_hh.have_p = 1;
                {   /* the palm = the left hand's biggest bone; the syringe's axis (bind +z) in the camera */
                    int best = -1;
                    float od[3], cam[3], ln;
                    for (i = 0; i < 48; i++)
                        if (bs[i].n && bsign[i] == (float)s_hh.side && (best < 0 || bs[i].n > bs[best].n))
                            best = i;
                    if (best >= 0) {
                        s_hh.palm_row = bs[best].row;
                        for (a = 0; a < 3; a++)
                            s_hh.palm_bind[a] = (float)(bs[best].sum[a] / bs[best].n);
                        for (a = 0; a < 3; a++)
                            od[a] = c[bs[best].row + a][2];
                        for (a = 0; a < 3; a++)
                            cam[a] = dir[a][0] * od[0] + dir[a][1] * od[1] + dir[a][2] * od[2];
                        for (a = 0; a < 3; a++)
                            s_hh.n0[a] = Am[s_hh.emode - 1][a * 3 + 0] * cam[0] + Am[s_hh.emode - 1][a * 3 + 1] * cam[1] + Am[s_hh.emode - 1][a * 3 + 2] * cam[2];
                        ln = sqrtf(s_hh.n0[0] * s_hh.n0[0] + s_hh.n0[1] * s_hh.n0[1] + s_hh.n0[2] * s_hh.n0[2]);
                        if (ln > 1e-6f) {
                            if (s_hh.syr[3] < 0.0f)
                                ln = -ln;                       /* the needle points to bind -z */
                            for (a = 0; a < 3; a++)
                                s_hh.n0[a] /= ln;
                            s_hh.have_n0 = 1;
                        }
                        {   /* the forearm: bind +x points from the hand to the elbow (checked on the dump: dot 0.96) */
                            float fo[3], fc[3], fl;
                            for (a = 0; a < 3; a++)
                                fo[a] = c[bs[best].row + a][0];
                            for (a = 0; a < 3; a++)
                                fc[a] = dir[a][0] * fo[0] + dir[a][1] * fo[1] + dir[a][2] * fo[2];
                            for (a = 0; a < 3; a++)
                                s_hh.f0[a] = Am[s_hh.emode - 1][a * 3 + 0] * fc[0] + Am[s_hh.emode - 1][a * 3 + 1] * fc[1] + Am[s_hh.emode - 1][a * 3 + 2] * fc[2];
                            fl = sqrtf(s_hh.f0[0] * s_hh.f0[0] + s_hh.f0[1] * s_hh.f0[1] + s_hh.f0[2] * s_hh.f0[2]);
                            if (fl > 1e-6f) {
                                for (a = 0; a < 3; a++)
                                    s_hh.f0[a] /= fl;
                                s_hh.have_f0 = 1;
                                HH_LOG("FOREARM direction (hand -> elbow) in the camera at the start: %.3f %.3f %.3f\n", (double)s_hh.f0[0], (double)s_hh.f0[1], (double)s_hh.f0[2]);
                            }
                        }
                        {   /* the palm's normal: bind -y (the fingers curl to -y in the bind pose) */
                            float py[3], pc[3], pl;
                            for (a = 0; a < 3; a++)
                                py[a] = -c[bs[best].row + a][1];
                            for (a = 0; a < 3; a++)
                                pc[a] = dir[a][0] * py[0] + dir[a][1] * py[1] + dir[a][2] * py[2];
                            for (a = 0; a < 3; a++)
                                s_hh.pn0[a] = Am[s_hh.emode - 1][a * 3 + 0] * pc[0] + Am[s_hh.emode - 1][a * 3 + 1] * pc[1] + Am[s_hh.emode - 1][a * 3 + 2] * pc[2];
                            pl = sqrtf(s_hh.pn0[0] * s_hh.pn0[0] + s_hh.pn0[1] * s_hh.pn0[1] + s_hh.pn0[2] * s_hh.pn0[2]);
                            if (pl > 1e-6f)
                                for (a = 0; a < 3; a++)
                                    s_hh.pn0[a] /= pl;
                            HH_LOG("PALM normal in the camera at the start: %.3f %.3f %.3f\n", (double)s_hh.pn0[0], (double)s_hh.pn0[1], (double)s_hh.pn0[2]);
                        }
                        HH_LOG("PALM: bone %d (rows %d, %u vertices), bind centre %.3f %.3f %.3f, the syringe axis (bind +z) in the camera at the start: %.3f %.3f %.3f (right, up, forward)\n",
                               best, s_hh.palm_row, bs[best].n, (double)s_hh.palm_bind[0], (double)s_hh.palm_bind[1], (double)s_hh.palm_bind[2], (double)s_hh.n0[0], (double)s_hh.n0[1],
                               (double)s_hh.n0[2]);
                    }
                }
                HH_LOG("PIVOT: the left hand centre %.3f %.3f %.3f m (right, up, forward), eye in the object %.3f %.3f %.3f, view m per unit %.4f, lowering undo [%.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f]\n",
                       (double)s_hh.p[0], (double)s_hh.p[1], (double)s_hh.p[2], (double)e[0], (double)e[1], (double)e[2], (double)s, (double)erel[0], (double)erel[1],
                       (double)erel[2], (double)erel[3], (double)erel[4], (double)erel[5], (double)erel[6], (double)erel[7], (double)erel[8]);
            }
        }
    }
    if (!s_hh.side_known || !s_hh.have_p)
        return;
    left_sign = s_hh.side;
    if (s_hh.rh_on && !s_hh.have_pr && s_hh.hseen[left_sign < 0 ? 1 : 0] && fabsf(erel[4] - 1.0f) < 0.02f) {      /* the right hand's centre while the gun is still up */
        for (a = 0; a < 3; a++)
            s_hh.pr[a] = s_hh.hc[left_sign < 0 ? 1 : 0][a];
        s_hh.have_pr = 1;
        HH_LOG("RIGHT HAND start centre %.3f %.3f %.3f m (right, up, forward)\n", (double)s_hh.pr[0], (double)s_hh.pr[1], (double)s_hh.pr[2]);
    }
    /* RECORD the pose: while the gun is not yet lowered, every left bone of this draw in camera metres (the lowering undone), once per (vertices, row) */
    if (!s_hh.dumped && fabsf(erel[4] - 1.0f) < 0.02f) {
        for (i = 0; i < 48; i++) {
            int q, dup = 0;
            float cm[12];
            if (!bs[i].n || bsign[i] != (float)left_sign)
                continue;
            for (q = 0; q < s_hh.ncap; q++)
                if (s_cap[q].nv == s_vin_n && s_cap[q].row == bs[i].row) {
                    dup = 1;
                    break;
                }
            if (dup || s_hh.ncap >= HH_TM_MAX)
                continue;
            for (a = 0; a < 3; a++)
                for (k = 0; k < 4; k++) {
                    float sum = 0.0f;
                    for (r = 0; r < 3; r++)
                        sum += F[r * 3 + a] * (k < 3 ? c[bs[i].row + r][k] : c[bs[i].row + r][3] - e[r]);
                    cm[a * 4 + k] = s * sum;
                }
            for (a = 0; a < 3; a++)
                for (k = 0; k < 4; k++)
                    s_cap[s_hh.ncap].m[a * 4 + k] = Am[s_hh.emode - 1][a * 3 + 0] * cm[0 * 4 + k] + Am[s_hh.emode - 1][a * 3 + 1] * cm[1 * 4 + k] + Am[s_hh.emode - 1][a * 3 + 2] * cm[2 * 4 + k];
            s_cap[s_hh.ncap].nv = s_vin_n;
            s_cap[s_hh.ncap].row = bs[i].row;
            s_hh.ncap++;
        }
    } else if (!s_hh.dumped && s_hh.ncap > 0) {          /* the gun starts to go down: write what was recorded (a numbered dump; the template file too if there is none and the pivot is the usual one) */
        float nn[3], pbz = s_hh.syr[3] < 0.0f ? -1.0f : 1.0f;
        for (a = 0; a < 3; a++)
            nn[a] = s_hh.n0[a] * pbz;
        s_hh.dumped = 1;
        hh_tmpl_write(NULL, 1, s_hh.p, nn, s_hh.f0, s_hh.pn0, left_sign);
        if (!s_hh.tm_ok && fabsf(s_hh.p[0] - 0.064f) < 0.02f && fabsf(s_hh.p[1] + 0.115f) < 0.02f && fabsf(s_hh.p[2] - 0.619f) < 0.02f)
            hh_tmpl_write("hand_pose.txt", 0, s_hh.p, nn, s_hh.f0, s_hh.pn0, left_sign);
    }
    /* the fixed pose takes over while the hand is off screen (align above 0.05 = it has started to come up, the drop keys are far below the picture) */
    {
        float al0 = s_hh.align < 0.0f ? 0.0f : s_hh.align > 1.0f ? 1.0f : s_hh.align, pbz = s_hh.syr[3] < 0.0f ? -1.0f : 1.0f;
        tm = s_hh.tm_ok && al0 > 0.05f;
        if (tm) {
            memcpy(sv_p, s_hh.p, sizeof sv_p); memcpy(sv_n0, s_hh.n0, sizeof sv_n0); memcpy(sv_f0, s_hh.f0, sizeof sv_f0); memcpy(sv_pn0, s_hh.pn0, sizeof sv_pn0);
            memcpy(s_hh.p, s_tm_p, sizeof s_hh.p);
            memcpy(s_hh.f0, s_tm_f0, sizeof s_hh.f0);
            memcpy(s_hh.pn0, s_tm_pn0, sizeof s_hh.pn0);
            for (a = 0; a < 3; a++)
                s_hh.n0[a] = s_tm_n0[a] * pbz;
        }
    }
    /* X: camera metres -> object space */
    {   /* the syringe's turn: its axis n0 (at the start) towards the wanted direction, by the fraction align; about the hand's centre */
        float tg[3] = { s_hh.tgt[0], s_hh.tgt[1], s_hh.tgt[2] }, tl = sqrtf(tg[0] * tg[0] + tg[1] * tg[1] + tg[2] * tg[2]);
        if (tl > 1e-6f && s_hh.have_n0) {
            tg[0] /= tl; tg[1] /= tl; tg[2] /= tl;
            float al = s_hh.align < 0.0f ? 0.0f : s_hh.align > 1.0f ? 1.0f : s_hh.align;
            hh_rot_between(s_hh.n0, tg, al, R);
            if (s_hh.have_f0 && (s_hh.ftgt[0] != 0.0f || s_hh.ftgt[1] != 0.0f || s_hh.ftgt[2] != 0.0f) && al > 0.0f) {
                /* a twist about the (turned) needle: the forearm goes from where the one-vector turn leaves it to the wanted direction (blended with the start one by align) */
                float N[3], F1[3], Fb[3], Fd[3], ft[3], fl, cr2[3], ang, Rt[9], R3[9];
                int m, n;
                for (m = 0; m < 3; m++) {
                    N[m] = R[m * 3 + 0] * s_hh.n0[0] + R[m * 3 + 1] * s_hh.n0[1] + R[m * 3 + 2] * s_hh.n0[2];
                    F1[m] = R[m * 3 + 0] * s_hh.f0[0] + R[m * 3 + 1] * s_hh.f0[1] + R[m * 3 + 2] * s_hh.f0[2];
                }
                fl = sqrtf(s_hh.ftgt[0] * s_hh.ftgt[0] + s_hh.ftgt[1] * s_hh.ftgt[1] + s_hh.ftgt[2] * s_hh.ftgt[2]);
                for (m = 0; m < 3; m++) {
                    ft[m] = s_hh.ftgt[m] / fl;
                    Fb[m] = s_hh.f0[m] * (1.0f - al) + ft[m] * al;
                }
                fl = Fb[0] * N[0] + Fb[1] * N[1] + Fb[2] * N[2];
                for (m = 0; m < 3; m++)
                    Fd[m] = Fb[m] - N[m] * fl;
                {
                    float l2 = sqrtf(Fd[0] * Fd[0] + Fd[1] * Fd[1] + Fd[2] * Fd[2]);
                    if (l2 > 1e-4f) {
                        float f1l;
                        for (m = 0; m < 3; m++)
                            Fd[m] /= l2;
                        f1l = F1[0] * N[0] + F1[1] * N[1] + F1[2] * N[2];
                        for (m = 0; m < 3; m++)
                            F1[m] -= N[m] * f1l;
                        f1l = sqrtf(F1[0] * F1[0] + F1[1] * F1[1] + F1[2] * F1[2]);
                        if (f1l > 1e-4f) {
                            for (m = 0; m < 3; m++)
                                F1[m] /= f1l;
                            cr2[0] = F1[1] * Fd[2] - F1[2] * Fd[1];
                            cr2[1] = F1[2] * Fd[0] - F1[0] * Fd[2];
                            cr2[2] = F1[0] * Fd[1] - F1[1] * Fd[0];
                            ang = atan2f(N[0] * cr2[0] + N[1] * cr2[1] + N[2] * cr2[2], F1[0] * Fd[0] + F1[1] * Fd[1] + F1[2] * Fd[2]);
                            hh_rot_axis(N, ang, Rt);
                            for (m = 0; m < 3; m++)
                                for (n = 0; n < 3; n++)
                                    R3[m * 3 + n] = Rt[m * 3 + 0] * R[0 * 3 + n] + Rt[m * 3 + 1] * R[1 * 3 + n] + Rt[m * 3 + 2] * R[2 * 3 + n];
                            memcpy(R, R3, sizeof R);
                            if (!s_hh.pn_logged && al > 0.95f) {
                                float pf[3];
                                s_hh.pn_logged = 1;
                                for (m = 0; m < 3; m++)
                                    pf[m] = R[m * 3 + 0] * s_hh.pn0[0] + R[m * 3 + 1] * s_hh.pn0[1] + R[m * 3 + 2] * s_hh.pn0[2];
                                HH_LOG("FOREARM twist %.1f deg; at full align: needle %.2f %.2f %.2f, forearm %.2f %.2f %.2f, palm normal %.2f %.2f %.2f\n", (double)(ang * 57.2957795f), (double)N[0],
                                       (double)N[1], (double)N[2], (double)Fd[0], (double)Fd[1], (double)Fd[2], (double)pf[0], (double)pf[1], (double)pf[2]);
                            }
                        }
                    }
                }
            }
            if (s_hh.roll != 0.0f && al > 0.0f) {      /* the palm turned to the right: a roll about the needle's current direction, the way that moves the palm's normal towards +x */
                float an[3], pn[3], cr[3], Rr[9], R2[9], sgn;
                int m, n;
                for (m = 0; m < 3; m++) {
                    an[m] = R[m * 3 + 0] * s_hh.n0[0] + R[m * 3 + 1] * s_hh.n0[1] + R[m * 3 + 2] * s_hh.n0[2];
                    pn[m] = R[m * 3 + 0] * s_hh.pn0[0] + R[m * 3 + 1] * s_hh.pn0[1] + R[m * 3 + 2] * s_hh.pn0[2];
                }
                cr[0] = an[1] * pn[2] - an[2] * pn[1];          /* d(pn)/d(angle) = an x pn: its x part says which way is "right" */
                if (s_hh.roll_sign == 0.0f && al > 0.6f) {      /* decided once, when the syringe is mostly turned (the sign would flicker near zero) */
                    s_hh.roll_sign = cr[0] >= 0.0f ? 1.0f : -1.0f;
                    HH_LOG("ROLL: needle %.3f %.3f %.3f, palm normal %.3f %.3f %.3f, roll direction %+.0f\n", (double)an[0], (double)an[1], (double)an[2], (double)pn[0], (double)pn[1],
                           (double)pn[2], (double)s_hh.roll_sign);
                }
                sgn = s_hh.roll_sign != 0.0f ? s_hh.roll_sign : (cr[0] >= 0.0f ? 1.0f : -1.0f);
                hh_rot_axis(an, sgn * s_hh.roll * 0.0174532925f * al, Rr);
                for (m = 0; m < 3; m++)
                    for (n = 0; n < 3; n++)
                        R2[m * 3 + n] = Rr[m * 3 + 0] * R[0 * 3 + n] + Rr[m * 3 + 1] * R[1 * 3 + n] + Rr[m * 3 + 2] * R[2 * 3 + n];
                memcpy(R, R2, sizeof R);
            }
        } else
            for (i = 0; i < 9; i++)
                R[i] = (i % 4 == 0) ? 1.0f : 0.0f;
    }
    if (s_hh.radio && tm)
        memcpy(R, s_hh.rad_R, sizeof R);
    {
        const float *Aq = Am[s_hh.emode - 1];
        for (r = 0; r < 3; r++)
            for (k = 0; k < 3; k++)
                Q[r * 3 + k] = R[r * 3 + 0] * Aq[0 * 3 + k] + R[r * 3 + 1] * Aq[1 * 3 + k] + R[r * 3 + 2] * Aq[2 * 3 + k];
    }
    for (r = 0; r < 3; r++)
        Rp[r] = R[r * 3 + 0] * s_hh.p[0] + R[r * 3 + 1] * s_hh.p[1] + R[r * 3 + 2] * s_hh.p[2];
    {   /* the hand's centre goes to p + d (the hand may leave the picture: the gun and the hand drop out of it); never behind the eye */
        /* the raised poses are measured from a fixed reference point, not from where the hand happens to be (it sits much lower with some weapons / stances:
         * log 2026-12-04 had it at y -0.37, below the picture, so every key stayed off screen); the drop keys (align 0) stay relative to the hand */
        static const float aref[3] = { 0.064f, -0.115f, 0.619f };
        float al2 = s_hh.align < 0.0f ? 0.0f : s_hh.align > 1.0f ? 1.0f : s_hh.align;
        float cx = (1.0f - al2) * (s_hh.p[0] + s_hh.d[0]) + al2 * (aref[0] + s_hh.d[0]);
        float cy = (1.0f - al2) * (s_hh.p[1] + s_hh.d[1]) + al2 * (aref[1] + s_hh.d[1]);
        float cz = (1.0f - al2) * (s_hh.p[2] + s_hh.d[2]) + al2 * (aref[2] + s_hh.d[2]);
        if (cz < 0.12f)
            cz = 0.12f;
        tc[0] = cx - Rp[0];
        tc[1] = cy - Rp[1];
        tc[2] = cz - Rp[2];
    }
    for (r = 0; r < 3; r++)
        for (k = 0; k < 3; k++) {
            float sum = 0.0f;
            for (a = 0; a < 3; a++)
                for (b = 0; b < 3; b++)
                    sum += F[r * 3 + a] * Q[a * 3 + b] * F[k * 3 + b];
            L[r * 3 + k] = sum;
        }
    for (r = 0; r < 3; r++) {
        Ae[r] = L[r * 3 + 0] * e[0] + L[r * 3 + 1] * e[1] + L[r * 3 + 2] * e[2];
        t[r] = e[r] - Ae[r] + (F[r * 3 + 0] * tc[0] + F[r * 3 + 1] * tc[1] + F[r * 3 + 2] * tc[2]) / s;
    }
    /* THE RIGHT HAND (bandage): its bones move rigidly (no template, the gun grip stays) about its start centre pr, to the roll's centre + offset, turned by the
     * wanted angles; how far it has come = align (0 = it drops with the left hand's offset d, 1 = at the roll). Same maths as the left hand's non-template path. */
    {
        int ri = left_sign < 0 ? 1 : 0;
        rh_use = s_hh.rh_on && s_hh.hseen[ri];
        if (rh_use && s_hh.have_pr && !(s_hh.rh_logged & 2) && s_vin_n >= 500u) {   /* once: the right hand's biggest bone, its three axes in the camera (to aim the roll grip) */
            int best = -1;
            for (i = 0; i < 48; i++)
                if (bs[i].n && bsign[i] == -(float)left_sign && (best < 0 || bs[i].n > bs[best].n))
                    best = i;
            if (best >= 0) {
                float ax[3][3];
                int q;
                for (q = 0; q < 3; q++)
                    for (a = 0; a < 3; a++)
                        ax[q][a] = dir[a][0] * c[bs[best].row + 0][q] + dir[a][1] * c[bs[best].row + 1][q] + dir[a][2] * c[bs[best].row + 2][q];
                HH_LOG("RIGHT HAND bone %d (%u vertices, row %d): bind x in the camera %.2f %.2f %.2f, bind y %.2f %.2f %.2f, bind z %.2f %.2f %.2f\n", best, s_vin_n, bs[best].row, (double)ax[0][0],
                       (double)ax[0][1], (double)ax[0][2], (double)ax[1][0], (double)ax[1][1], (double)ax[1][2], (double)ax[2][0], (double)ax[2][1], (double)ax[2][2]);
                s_hh.rh_logged |= 2;
            }
        }
        if (rh_use) {
            float pR[3], base[3], T[3], wgt = s_hh.align < 0.0f ? 0.0f : s_hh.align > 1.0f ? 1.0f : s_hh.align, Rr[9], Rx[9], Ry[9], Rz[9], Rt[9], Qr[9];
            const float *Aq = Am[s_hh.emode - 1];
            static const float ux[3] = { 1, 0, 0 }, uy[3] = { 0, 1, 0 }, uz[3] = { 0, 0, 1 };
            wgt = wgt * wgt * (3.0f - 2.0f * wgt);
            for (a = 0; a < 3; a++) {
                pR[a] = s_hh.have_pr ? s_hh.pr[a] : s_hh.hc[ri][a];
                base[a] = pR[a] + s_hh.d[a];
                T[a] = s_hh.have_roll ? s_hh.roll_cam[a] + s_hh.rh_off[a] : base[a];
                T[a] = base[a] * (1.0f - wgt) + T[a] * wgt;
            }
            hh_rot_axis(uy, s_hh.rh_ang[0] * 0.0174532925f * wgt, Ry);
            hh_rot_axis(ux, s_hh.rh_ang[1] * 0.0174532925f * wgt, Rx);
            hh_rot_axis(uz, s_hh.rh_ang[2] * 0.0174532925f * wgt, Rz);
            for (r = 0; r < 3; r++)
                for (k = 0; k < 3; k++)
                    Rt[r * 3 + k] = Rx[r * 3 + 0] * Ry[0 * 3 + k] + Rx[r * 3 + 1] * Ry[1 * 3 + k] + Rx[r * 3 + 2] * Ry[2 * 3 + k];
            for (r = 0; r < 3; r++)
                for (k = 0; k < 3; k++)
                    Rr[r * 3 + k] = Rz[r * 3 + 0] * Rt[0 * 3 + k] + Rz[r * 3 + 1] * Rt[1 * 3 + k] + Rz[r * 3 + 2] * Rt[2 * 3 + k];
            for (r = 0; r < 3; r++)
                for (k = 0; k < 3; k++)
                    Qr[r * 3 + k] = Rr[r * 3 + 0] * Aq[0 * 3 + k] + Rr[r * 3 + 1] * Aq[1 * 3 + k] + Rr[r * 3 + 2] * Aq[2 * 3 + k];
            for (r = 0; r < 3; r++)
                rtc[r] = T[r] - (Rr[r * 3 + 0] * pR[0] + Rr[r * 3 + 1] * pR[1] + Rr[r * 3 + 2] * pR[2]);
            for (r = 0; r < 3; r++)
                for (k = 0; k < 3; k++) {
                    float sum = 0.0f;
                    for (a = 0; a < 3; a++)
                        for (b = 0; b < 3; b++)
                            sum += F[r * 3 + a] * Qr[a * 3 + b] * F[k * 3 + b];
                    Lr[r * 3 + k] = sum;
                }
            for (r = 0; r < 3; r++)
                rt[r] = e[r] - (Lr[r * 3 + 0] * e[0] + Lr[r * 3 + 1] * e[1] + Lr[r * 3 + 2] * e[2]) + (F[r * 3 + 0] * rtc[0] + F[r * 3 + 1] * rtc[1] + F[r * 3 + 2] * rtc[2]) / s;
            if (!(s_hh.rh_logged & 1) && wgt > 0.95f) {
                s_hh.rh_logged |= 1;
                HH_LOG("RIGHT HAND at full: start centre %.3f %.3f %.3f -> target %.3f %.3f %.3f (roll %.3f %.3f %.3f, have %d), angles %.0f %.0f %.0f\n", (double)pR[0], (double)pR[1],
                       (double)pR[2], (double)T[0], (double)T[1], (double)T[2], (double)s_hh.roll_cam[0], (double)s_hh.roll_cam[1], (double)s_hh.roll_cam[2], s_hh.have_roll,
                       (double)s_hh.rh_ang[0], (double)s_hh.rh_ang[1], (double)s_hh.rh_ang[2]);
            }
        }
    }
    memcpy(gc, c, sizeof gc);
    for (i = 0; i < 48; i++) {
        float old[3][4];
        const HhBone *tb = NULL;
        if (rh_use && bs[i].n && bsign[i] == -(float)left_sign) {            /* the right arm: rigid, about the right hand's centre */
            for (a = 0; a < 3; a++)
                for (k = 0; k < 4; k++)
                    old[a][k] = c[bs[i].row + a][k];
            for (a = 0; a < 3; a++) {
                for (k = 0; k < 4; k++)
                    gc[bs[i].row + a][k] = Lr[a * 3 + 0] * old[0][k] + Lr[a * 3 + 1] * old[1][k] + Lr[a * 3 + 2] * old[2][k];
                gc[bs[i].row + a][3] += rt[a];
            }
            continue;
        }
        if (!bs[i].n || bsign[i] != (float)left_sign)
            continue;
        if (tm) {
            int q;
            for (q = 0; q < s_tm_n; q++)
                if (s_tm[q].nv == s_vin_n && s_tm[q].row == bs[i].row) {
                    tb = &s_tm[q];
                    break;
                }
            if (!tb && !s_hh.tm_miss++)
                HH_LOG("template has no bone for %u vertices, row %d (the game's own matrix is used for it)\n", (unsigned)s_vin_n, bs[i].row);
        }
        if (tb) {                                       /* the template bone, in camera metres: camera' = R camera + tc, back to the object space */
            float pm[12];
            const float *tbm = tb->m;
            if (s_hh.radio && s_hh.rad_press > 0.0f) {  /* the thumb goes down on the button */
                int q;
                for (q = 0; q < s_tm_npr; q++)
                    if (s_tm_pr[q].nv == tb->nv && s_tm_pr[q].row == tb->row) {
                        for (k = 0; k < 12; k++)
                            pm[k] = tb->m[k] + (s_tm_pr[q].m[k] - tb->m[k]) * s_hh.rad_press;
                        tbm = pm;
                        break;
                    }
            }
            for (a = 0; a < 3; a++) {
                float rc[4];
                for (k = 0; k < 4; k++)
                    rc[k] = R[a * 3 + 0] * tbm[0 * 4 + k] + R[a * 3 + 1] * tbm[1 * 4 + k] + R[a * 3 + 2] * tbm[2 * 4 + k];
                rc[3] += tc[a];
                for (k = 0; k < 4; k++)
                    old[a][k] = rc[k];
            }
            for (a = 0; a < 3; a++) {
                for (k = 0; k < 3; k++)
                    gc[bs[i].row + a][k] = (F[a * 3 + 0] * old[0][k] + F[a * 3 + 1] * old[1][k] + F[a * 3 + 2] * old[2][k]) / s;
                gc[bs[i].row + a][3] = e[a] + (F[a * 3 + 0] * old[0][3] + F[a * 3 + 1] * old[1][3] + F[a * 3 + 2] * old[2][3]) / s;
            }
            continue;
        }
        for (a = 0; a < 3; a++)
            for (k = 0; k < 4; k++)
                old[a][k] = c[bs[i].row + a][k];
        for (a = 0; a < 3; a++) {
            for (k = 0; k < 4; k++)
                gc[bs[i].row + a][k] = L[a * 3 + 0] * old[0][k] + L[a * 3 + 1] * old[1][k] + L[a * 3 + 2] * old[2][k];
            gc[bs[i].row + a][3] += t[a];
        }
    }
    if (tm) {
        memcpy(s_hh.p, sv_p, sizeof sv_p); memcpy(s_hh.n0, sv_n0, sizeof sv_n0); memcpy(s_hh.f0, sv_f0, sizeof sv_f0); memcpy(s_hh.pn0, sv_pn0, sizeof sv_pn0);
    }
    (void)cen;
    if (hand && mx_all * (float)left_sign > 0.0f) {      /* the animated centre of the left hand (for the log): c' = R c0 + tc */
        for (a = 0; a < 3; a++)
            s_hh.org[a] = s_hh.hc[left_sign < 0 ? 0 : 1][a];
        for (a = 0; a < 3; a++)
            s_hh.cur[a] = R[a * 3 + 0] * s_hh.org[0] + R[a * 3 + 1] * s_hh.org[1] + R[a * 3 + 2] * s_hh.org[2] + tc[a];
        s_hh.have_cur = 1;
    }
    if (s_hh.bd_on && tm && th == 0xa4b822166fde094fULL && !hand && s_vin_n == BD_NV && mx_all * (float)left_sign > 0.0f && bs[BD_BONE_ROW >> 2].n) {
        float Cb[3], o[3], v3[3];                       /* the roll's centre in the camera as drawn now (for the right hand, next batch / frame) */
        hh_bd_roll_centre(s_hh.bd_prog, Cb);
        for (a = 0; a < 3; a++)
            o[a] = gc[BD_BONE_ROW + a][0] * Cb[0] + gc[BD_BONE_ROW + a][1] * Cb[1] + gc[BD_BONE_ROW + a][2] * Cb[2] + gc[BD_BONE_ROW + a][3];
        for (a = 0; a < 3; a++)
            v3[a] = o[a] - e[a];
        for (a = 0; a < 3; a++)
            s_hh.roll_cam[a] = s * (dir[a][0] * v3[0] + dir[a][1] * v3[1] + dir[a][2] * v3[2]);
        s_hh.have_roll = 1;
    }
    s_hh.edits++;
    pg->consts = (const float (*)[4])gc;
    pg->const_version = 0xE1000000u + (++ver & 0x00FFFFFFu);
    (void)nb;
    if (hand && mx_all * (float)left_sign > 0.0f && !s_hh.radio)
        s_hh.syr_pending = 1;                           /* the syringe is drawn right after this batch's own draw (heal_syringe_draw), when the draw's other fields are set */
    if (hand && mx_all * (float)left_sign > 0.0f && s_hh.radio && tm)
        s_hh.rad_pending = 1;                           /* the radio, the same way (heal_radio_draw) */
    if (s_hh.bd_on && tm && th == 0xa4b822166fde094fULL && !hand && s_vin_n == BD_NV && mx_all * (float)left_sign > 0.0f && bs[BD_BONE_ROW >> 2].n)
        s_hh.bd_pending = 1;                            /* the bandage: after the left forearm's batch, with its bone 12 (the template pose is in use) */
}

/* The syringe, in the left hand: drawn with the palm bone's (edited) matrix, painted with the sleeve's texture, after the hand's own draw (depth tested against
 * it). It needs the finished program struct (aa_sx / aa_sy, near_z, fog ...: the first versions copied it before those were set, so every vertex collapsed). */
static void heal_syringe_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    s_hh.syr_pending = 0;
    {
        int own = s_hh.syr_on && s_hh.have_n0 && s_hh.palm_row >= 0 && hh_syr_tex_get();     /* the syringe's own picture needs no donor texture */
        if (s_hh.syr_on && s_hh.have_n0 && (own || (s_hh.have_donor && s_hh.uvs_ok)) && s_hh.palm_row >= 0) {
            const TexDec *td = &s_texdec_tab[own || s_hh.donor.slot >= TEXDEC_SLOTS ? 0 : s_hh.donor.slot];
            if ((own || (s_hh.donor.slot < TEXDEC_SLOTS && td->version == s_hh.donor.version && td->argb == s_hh.donor.argb)) && hh_syr_build(pg, (float)(s_hh.palm_row - 96))) {
                Nv2aGpuState s2 = *st;
                Nv2aGpuProgram g2 = *pg;
                if (own) {
                    s2.tex[0].valid = 1;
                    s2.tex[0].slot = HH_SYR_SLOT;
                    s2.tex[0].version = 1;
                    s2.tex[0].argb = s_syr_px;
                    s2.tex[0].levels = s_syr_tn;
                    s2.tex[0].lv_off = s_syr_toff;
                    s2.tex[0].lv_w = s_syr_tw;
                    s2.tex[0].lv_h = s_syr_th;
                    s2.tex[0].from_surface = 0;
                    s2.tex[0].force_alpha = 0;
                } else
                    s2.tex[0] = s_hh.donor;
                s2.rs.blend_enable = 0;                 /* opaque: the hand batch's blend must not make the syringe see-through */
                s2.alpha_test = 0;
                g2.vin = (const float (*)[4])s_syr_vin;
                g2.nused = s_syr_nuse;
                nv2a_gpu_draw_program(&s2, &g2, s_syr_nv, s_syr_gi, s_syr_ni);
                if (!s_hh.syr_drawn) {
                    s_hh.syr_drawn = 1;
                    HH_LOG("SYRINGE drawn (first): %u vertices, %u indices, tex slot %u, program %u ops, nused %u, blend %d depth test %d write %d\n", s_syr_nv, s_syr_ni, s_hh.donor.slot,
                           g2.nins, g2.nused, (int)s2.rs.blend_enable, (int)s2.rs.depth_test_enable, (int)s2.rs.depth_write);
                }
            } else if (!s_hh.syr_why) {
                s_hh.syr_why = 1;
                HH_LOG("SYRINGE not drawn: donor slot %u version ok %d, build ok\n", s_hh.donor.slot, s_hh.donor.slot < TEXDEC_SLOTS && td->version == s_hh.donor.version);
            }
        } else if (!s_hh.syr_why && s_hh.edits > 40) {
            s_hh.syr_why = 1;
            HH_LOG("SYRINGE not drawn: on %d, n0 %d, donor %d, uvs %d, palm row %d\n", s_hh.syr_on, s_hh.have_n0, s_hh.have_donor, s_hh.uvs_ok, s_hh.palm_row);
        }
    }
}

/* PARALLAX: is this program draw an opaque piece of the world (wall, floor, ground)? Opaque (no blend, no alpha test), depth tested and
 * written, a decoded stage-0 texture of at least 64 x 64 (no render-to-texture, no tiny sprites), the scene's own surface (not a
 * 256x256 bloom or reflection target), not a HUD batch, not the weapon pass and not a skinned mesh (soldiers and the weapon use the
 * 34-op program with attributes 0x1F). Only a flag: the level and the view are read in nv2a_gpu.c, the shader does the rest. */
extern volatile int g_gpu_parallax;
extern volatile int g_gpu_spec;
extern int nv2a_gpu_pbr_need(void);
extern uint32_t nv2a_gpu_world_view_age(void);
static uint32_t plx_cnt[12];           /* [PLX] diagnostics: calls, level 0, wpn/hud, skinned, depth, blend, alpha test, width, texture, small, ok */
static struct { uint64_t key; uint32_t n; } plx_rej[16];   /* refused textured draws by render state */
static int plx_batch(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    uint32_t w, h;
    int r = -1;
    if (g_gpu_parallax > 0) {
        static time_t last;
        time_t now = time(NULL);
        plx_cnt[0]++;
        if (now - last >= 5) {
            if (last)
                fprintf(stderr, "[PLX] setting %d view age %u frames | draws %u level0 %u wpn/hud %u skinned %u nodepth %u blend %u alphatest %u narrow %u notex %u small %u ok %u\n",
                        g_gpu_parallax, nv2a_gpu_world_view_age(), plx_cnt[0], plx_cnt[1], plx_cnt[2], plx_cnt[3], plx_cnt[4], plx_cnt[5], plx_cnt[6],
                        plx_cnt[7], plx_cnt[8], plx_cnt[9], plx_cnt[10]);
            if (last) {
                int k;
                for (k = 0; k < 16 && plx_rej[k].n; k++)
                    fprintf(stderr, "[PLXREJ] %u draws: ztest %d zwrite %d blend %d src %04x dst %04x zfunc %03x atest %d\n", plx_rej[k].n,
                            (int)(plx_rej[k].key & 1), (int)((plx_rej[k].key >> 1) & 1), (int)((plx_rej[k].key >> 2) & 1), (unsigned)((plx_rej[k].key >> 8) & 0xFFFF),
                            (unsigned)((plx_rej[k].key >> 24) & 0xFFFF), (unsigned)((plx_rej[k].key >> 40) & 0xFFF), (int)((plx_rej[k].key >> 56) & 1));
            }
            memset(plx_rej, 0, sizeof plx_rej);
            memset(plx_cnt, 0, sizeof plx_cnt);
            last = now;
        }
    }
    if (!nv2a_gpu_parallax_level() && !g_gpu_spec && !nv2a_gpu_pbr_need())    /* Surface shine's gloss maps and the PBR emissive / normal maps ride the same selection */
        r = 1;
    else if (g_nv_wpn_pass || pg->weapon || pg->hud_k > 0.0f)
        r = 2;
    else if (pg->nins == 34 && s_u_used == 0x1Fu)
        r = 3;
    else if (!st->rs.depth_test_enable || !st->rs.depth_write || st->rs.depth_func == 0x207 || st->rs.depth_func == 0x200)   /* ALWAYS / NEVER: HUD sprites, full-screen quads */
        r = 4;
    else if (st->rs.blend_enable && !(st->rs.blend_src == 1 && st->rs.blend_dst == 0)    /* ONE / ZERO is no blend at all (the draw code skips it too) */
             && !(st->rs.blend_src == 0x302 && st->rs.blend_dst == 0x303))                /* the game draws nearly everything with SRC_ALPHA / ONE_MINUS_SRC_ALPHA and an alpha test on: the shader skips the pixels that really are see-through */
        r = 5;
    else if (0)
        r = 6;
    else if (st->color.width < 512)
        r = 7;
    else if (!st->tex[0].valid || st->tex[0].from_surface || !st->tex[0].lv_w || !st->tex[0].lv_h)
        r = 8;
    else {
        w = st->tex[0].lv_w[0];
        h = st->tex[0].lv_h[0];
        r = (w >= 64 && h >= 64) ? 10 : 9;
    }
    if (g_gpu_parallax > 0) {
        plx_cnt[r]++;
        if ((r == 4 || r == 5 || r == 6) && st->color.width >= 512 && st->tex[0].valid && !st->tex[0].from_surface) {   /* textured world-like draws that were refused: which states do they carry? */
            uint64_t key = (uint64_t)(st->rs.depth_test_enable != 0) | ((uint64_t)(st->rs.depth_write != 0) << 1) | ((uint64_t)(st->rs.blend_enable != 0) << 2)
                           | ((uint64_t)(st->rs.blend_src & 0xFFFF) << 8) | ((uint64_t)(st->rs.blend_dst & 0xFFFF) << 24) | ((uint64_t)(st->rs.depth_func & 0xFFF) << 40)
                           | ((uint64_t)(st->alpha_test != 0) << 56);
            int k;
            for (k = 0; k < 16 && plx_rej[k].n; k++)
                if (plx_rej[k].key == key)
                    break;
            if (k < 16) {
                plx_rej[k].key = key;
                plx_rej[k].n++;
            }
        }
    }
    return r == 10;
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
    int nfr;                    /* first-person body: living squad mates (the right uniform), their roots */
    float fr[8][3];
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
    double rej_t;               /* when rej was set: first-person mode forgets it after a few seconds (a squad mate who was crouched stands up) */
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

/* First-person body: is the soldier at (x, y, z) one of the living squad mates the game named (g_nv_ghost.fr)? His A translation is his root. */
static int gh_cache_friend, gh_upgrading, gh_upg_n;
static uint32_t gh_main_w, gh_main_h;                           /* first-person body: the biggest colour target seen with a valid view = the main pass */
static double gh_nb_t0;
static int gh_isfriend(float x, float y, float z)
{
    int i;
    for (i = 0; i < g_nv_ghost.nfr && i < 8; i++) {
        float dx = x - g_nv_ghost.fr[i][0], dy = y - g_nv_ghost.fr[i][1], dz = z - g_nv_ghost.fr[i][2];
        if (dx * dx + dy * dy < 0.6f * 0.6f && fabsf(dz) < 1.5f)
            return 1;
    }
    return 0;
}

static void gh_finalize(void)
{
    float h = gh_bn >= 4 ? gh_height() : 0.0f;
    gh_capturing = 0;
    if (gh_bn >= 4 && h >= 1.35f) {
        gh_cache_ok = 1;
        gh_cache_friend = g_nv_ghost.fp && gh_isfriend(gh_cap_pos[0], gh_cap_pos[1], gh_cap_pos[2]);
        gh_nb_t0 = 0.0;
        gh_upgrading = 0;
        fprintf(stderr, "[GHOST4] body from a %s (squad mates known: %d)\n", gh_cache_friend ? "squad mate" : "soldier of any team", g_nv_ghost.nfr);
        fprintf(stderr, "[GHOST4] captured soldier %d: %d batches, height %.2f m, pass %ux%u\n", gh_cap_ei, gh_bn, (double)h, gh_cw, gh_ch);
        {
            int i;
            for (i = 0; i < gh_bn; i++)
                fprintf(stderr, "[GHOST4] batch %d: hash %016llX, %u verts, %u tris\n", i, (unsigned long long)gh_b[i].hash, gh_b[i].vin_n, gh_b[i].gi_n / 3);
        }
        gh_analyse();
    } else {
        fprintf(stderr, "[GHOST4] capture rejected (soldier %d): %d batches, height %.2f m\n", gh_cap_ei, gh_bn, (double)h);
        if (gh_cap_ei >= 0) {
            gh_npc[gh_cap_ei].rej = 1;
            gh_npc[gh_cap_ei].rej_t = gh_ft;
        }
        if (gh_upgrading)                                       /* the squad mate was no good and the old body is gone: anyone at once */
            gh_nb_t0 = gh_ft - 100.0;
        gh_upgrading = 0;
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
static void gh_do_draw_i(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const float V[16]);
/* RECOMP_FP_DEBUG=1: the body of the first-person mode is drawn WHOLE, 2 m in front of the camera facing it, whatever the stance; any soldier is copied.
 * Shows at once whether the draw path puts pixels on the screen at all. */
static int gh_dbg_mode(void)
{
    static int d = -1;
    if (d < 0) {
        const char *e = getenv("RECOMP_FP_DEBUG");
        d = e && e[0] == '1';
    }
    return d;
}
static double gh_cost_sum, gh_cost_max;                         /* CPU time of the body draw (submission), shown in the status line */
static unsigned gh_cost_n;
static void gh_do_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const float V[16])
{
    double t0 = gh_now(), dt;
    gh_do_draw_i(st, pg, V);
    dt = gh_now() - t0;
    gh_cost_sum += dt;
    if (dt > gh_cost_max) gh_cost_max = dt;
    gh_cost_n++;
}
static void gh_do_draw_i(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const float V[16])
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
    if (g_nv_ghost.fp && g_nv_ghost.eyeh < 1.25f && !gh_dbg_mode())   /* crouched or prone: a standing body would fill the view */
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
            gh_upg_n = 0;                                       /* a new level most likely: the squad-mate retake counts again */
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
    if (g_nv_ghost.fp && gh_dbg_mode()) {                       /* debug: 2 m ahead, turned to face the camera */
        Ap[3] += 2.0f * cosf(g_nv_ghost.yaw);
        Ap[7] += 2.0f * sinf(g_nv_ghost.yaw);
        cs = cosf(th + 3.14159265f); sn = sinf(th + 3.14159265f);
        Ap[0] = cs;  Ap[1] = -sn; Ap[4] = sn; Ap[5] = cs;
    } else if (g_nv_ghost.fp) {                                 /* the camera is at the neck: the body stands a little behind it */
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
        if (g_nv_ghost.fp && !gh_dbg_mode())
            for (k = 0; k < 14; k++)
                if (gh_cut[i2][k])                            /* a bone with all-zero matrix rows: its vertices collapse to a point, nothing is drawn */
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
    if (g_nv_ghost.fp && gh_main_w && (st->color.width != gh_main_w || st->color.height != gh_main_h))
        return;                                                 /* a shadow or reflection pass has other matrices: SP only from the main pass */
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

    if (e->rej && g_nv_ghost.fp && gh_ft - e->rej_t > 5.0)      /* a squad mate who was crouched in cover, or half hidden, may be tried again */
        e->rej = 0;
    if (gh_cache_ok && g_nv_ghost.fp && !gh_cache_friend && !gh_capturing && g_nv_ghost.nfr > 0 && gh_upg_n < 2 && !e->rej && e->still_t != 0.0
        && gh_ft - e->still_t >= 0.5 && gh_isfriend(A[3], A[7], A[11])) {   /* the body came from an enemy and a squad mate stands still in view: take his */
        float dx = A[3] - g_nv_ghost.pos[0], dy = A[7] - g_nv_ghost.pos[1], d = sqrtf(dx * dx + dy * dy);
        if (d >= 1.0f && d <= 15.0f && fabsf(A[11] - g_nv_ghost.pos[2]) < 3.0f) {
            fprintf(stderr, "[GHOST4] a squad mate is in view: the body is taken again from him (try %d of 2)\n", gh_upg_n + 1);
            gh_upg_n++;
            gh_upgrading = 1;
            gh_free_cache();
        }
    }
    if (!gh_cache_ok) {                                         /* no body yet: wait for a good soldier, then copy him in one frame */
        n_seen++;
        if (g_nv_ghost.fp && gh_nb_t0 == 0.0)
            gh_nb_t0 = gh_ft;
        if (gh_capturing) {
            if (gh_cap_frame == g_nv_ghost.frame && A[3] == gh_cap_pos[0] && A[7] == gh_cap_pos[1] && A[11] == gh_cap_pos[2])
                gh_cap_add(st, pg, vin_n, gi, gi_n, hh);
        } else if (!e->rej && e->still_t != 0.0 && gh_ft - e->still_t >= 0.5) {
            float dx = A[3] - g_nv_ghost.pos[0], dy = A[7] - g_nv_ghost.pos[1], d = sqrtf(dx * dx + dy * dy);
            int banned = 0;
            for (i2 = 0; i2 < gh_ban_n; i2++)
                if (gh_ban[i2] == hh)
                    banned = 1;
            if (g_nv_ghost.fp && !gh_dbg_mode() && !gh_isfriend(A[3], A[7], A[11]) && gh_ft - gh_nb_t0 < (g_nv_ghost.nfr > 0 ? 20.0 : 12.0))
                banned = 1;                                     /* the player's uniform: a squad mate; no body for 12 s (20 s with squad mates about): anyone */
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

/* First-person body: is this draw in the main pass? A valid view in c[160..163] (unit rotation rows, bottom row 0 0 0 1) and the biggest colour
 * target seen so far (the screen; shadow maps and the like are smaller). The camera eye the game feeds does not match the draws' view (the log
 * showed "eye-matching draws 0"), so this is the same test the corpse ghosts use. The first-person hands have a scaled C and fail the rows test. */
static int gh_main_match(const Nv2aGpuState *st, const float (*c)[4])
{
    int i;
    if (c[163][0] != 0.0f || c[163][1] != 0.0f || c[163][2] != 0.0f || c[163][3] != 1.0f)
        return 0;
    for (i = 0; i < 3; i++) {
        float l = c[160 + i][0] * c[160 + i][0] + c[160 + i][1] * c[160 + i][1] + c[160 + i][2] * c[160 + i][2];
        if (!(l > 0.96f && l < 1.04f))
            return 0;
    }
    if ((uint64_t)st->color.width * st->color.height > (uint64_t)gh_main_w * gh_main_h) {
        gh_main_w = st->color.width;
        gh_main_h = st->color.height;
        gh_sp_ok = 0;                                           /* learned from a smaller pass until now */
        fprintf(stderr, "[GHOST4] main colour target is now %ux%u\n", (unsigned)gh_main_w, (unsigned)gh_main_h);
    }
    return st->color.width == gh_main_w && st->color.height == gh_main_h;
}

/* BODY PROBE (Dead Eye). The game's soldier object (+0x60) is the collision capsule's root, not where the visible body is (crouch, lean,
 * rolls, strafe animations). While g_nv_body_probe is set, every skinned soldier batch is skinned on the CPU (every 2nd vertex, the same
 * bone rows the ghost code reads: c[0..55] bind pose -> object space, A = object -> world) into a height histogram per soldier, keyed by
 * his root (A's translation). A pass of one soldier ends when one of his batches repeats or 20 ms pass; then it is published. The game
 * side asks with the root it knows and gets the visible body relative to that root: lowest / highest point and the torso's centre. */
volatile int g_nv_body_probe;
#define BP_N 32
#define BP_BINS 32
typedef struct { unsigned n[BP_BINS]; float sx[BP_BINS], sy[BP_BINS]; } BpAcc;
typedef struct {
    volatile unsigned seq;
    int used, nsig;
    uint64_t sig[12];
    float root[3], proot[3];
    double t_last, t_pub;
    BpAcc cur, pub;
} BpEnt;
static BpEnt bp_ent[BP_N];

static void body_probe(const Nv2aGpuProgram *pg, uint32_t vin_n, uint32_t gi_n)
{
    const float (*c)[4] = pg->consts;
    float A[12], l1, bd = 1.2f;
    uint32_t r, b, v;
    uint64_t hh;
    double now;
    int i, k, ei = -1, same = 0;
    BpEnt *e;
    if (pg->nins != 34 || s_u_used != 0x1Fu || !c || !gi_n || !pg->vin || pg->nused > 16 || !vin_n)
        return;
    if (c[171][0] != 0.0f || c[171][1] != 0.0f || c[171][2] != 0.0f || c[171][3] != 1.0f)
        return;
    for (r = 0; r < 3; r++)
        for (b = 0; b < 4; b++)
            A[r * 4 + b] = c[168 + r][b];
    l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
    if (l1 < 0.96f || l1 > 1.04f || fabsf(A[2]) > 1e-3f || fabsf(A[6]) > 1e-3f || fabsf(A[8]) > 1e-3f || fabsf(A[9]) > 1e-3f || fabsf(A[10] - 1.0f) > 1e-3f)
        return;
    now = gh_now();
    hh = gh_hash(pg, vin_n, gi_n);
    for (i = 0; i < BP_N; i++) {
        e = &bp_ent[i];
        if (e->used && now - e->t_last < 0.02 && fabsf(A[3] - e->root[0]) < 0.02f && fabsf(A[7] - e->root[1]) < 0.02f && fabsf(A[11] - e->root[2]) < 0.02f) {
            ei = i;
            same = 1;
            for (k = 0; k < e->nsig; k++)
                if (e->sig[k] == hh)
                    same = 0;                                   /* one of his batches again: a new pass */
            break;
        }
    }
    if (ei < 0) {                                               /* the same man a little later (he moved), or a new one */
        for (i = 0; i < BP_N; i++) {
            float dx, dy, d;
            e = &bp_ent[i];
            if (!e->used || now - e->t_last < 0.02 || now - e->t_last > 0.5)
                continue;
            dx = A[3] - e->root[0]; dy = A[7] - e->root[1];
            d = sqrtf(dx * dx + dy * dy);
            if (d < bd) { bd = d; ei = i; }
        }
        if (ei < 0) {
            double oldest = 1e30;
            for (i = 0; i < BP_N; i++)
                if (!bp_ent[i].used) { ei = i; break; }
            if (ei < 0)
                for (i = 0; i < BP_N; i++)
                    if (bp_ent[i].t_last < oldest) { oldest = bp_ent[i].t_last; ei = i; }
            memset(&bp_ent[ei], 0, sizeof bp_ent[ei]);
            bp_ent[ei].used = 1;
            same = 1;
        }
    }
    e = &bp_ent[ei];
    if (!same) {                                                /* the pass ended: publish it, start the next */
        if (e->nsig > 0) {
            e->seq++;
            e->pub = e->cur;
            e->proot[0] = e->root[0]; e->proot[1] = e->root[1]; e->proot[2] = e->root[2];
            e->t_pub = e->t_last;
            e->seq++;
        }
        memset(&e->cur, 0, sizeof e->cur);
        e->nsig = 0;
    }
    e->root[0] = A[3]; e->root[1] = A[7]; e->root[2] = A[11];
    e->t_last = now;
    if (e->nsig < 12)
        e->sig[e->nsig++] = hh;
    for (v = 0; v < vin_n; v += 2) {
        const float *p = pg->vin[(size_t)v * pg->nused + pg->slot[0]];
        const float *bi = pg->vin[(size_t)v * pg->nused + pg->slot[4]];
        const float *m;
        float o0, o1, o2, zz;
        int row = (int)(bi[0] + 96.5f), bin;
        if (row < 0 || row > 53)
            continue;
        m = &c[0][0] + row * 4;
        o0 = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
        o1 = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
        o2 = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
        zz = o2 + 0.6f;
        if (zz < 0.0f)
            continue;
        bin = (int)(zz * 10.0f);
        if (bin >= BP_BINS)
            continue;
        e->cur.n[bin]++;
        e->cur.sx[bin] += A[0] * o0 + A[1] * o1 + A[2] * o2;
        e->cur.sy[bin] += A[4] * o0 + A[5] * o1 + A[6] * o2;
    }
}

/* The visible body of the soldier whose root the game knows: out = lowest z, highest z (relative to that root), torso centre x, y
 * (relative), the published root's distance, the vertex count. 0 when no fresh data. */
int nv2a_body_query(float rx, float ry, float rz, float *out)
{
    int i, ei = -1, tries;
    float bd = 1.5f;
    BpAcc a;
    float pr[3];
    double now = gh_now();
    for (i = 0; i < BP_N; i++) {
        const BpEnt *e = &bp_ent[i];
        float dx, dy, d;
        if (!e->used || e->t_pub <= 0.0 || now - e->t_pub > 0.4 || fabsf(e->proot[2] - rz) > 2.0f)
            continue;
        dx = e->proot[0] - rx; dy = e->proot[1] - ry;
        d = sqrtf(dx * dx + dy * dy);
        if (d < bd) { bd = d; ei = i; }
    }
    if (ei < 0)
        return 0;
    for (tries = 0; tries < 3; tries++) {
        unsigned s0 = bp_ent[ei].seq;
        if (s0 & 1u)
            continue;
        a = bp_ent[ei].pub;
        pr[0] = bp_ent[ei].proot[0]; pr[1] = bp_ent[ei].proot[1]; pr[2] = bp_ent[ei].proot[2];
        if (bp_ent[ei].seq == s0)
            break;
    }
    if (tries >= 3)
        return 0;
    {
        int lo = -1, hi = -1, j;
        unsigned tot = 0, nb = 0;
        float sx = 0.0f, sy = 0.0f, zmin, zmax, h;
        for (j = 0; j < BP_BINS; j++) {
            tot += a.n[j];
            if (a.n[j] >= 3) {
                if (lo < 0) lo = j;
                hi = j;
            }
        }
        if (lo < 0 || tot < 60)
            return 0;
        zmin = (float)lo * 0.1f - 0.6f;
        zmax = (float)(hi + 1) * 0.1f - 0.6f;
        h = zmax - zmin;
        for (j = 0; j < BP_BINS; j++) {
            float zc = (float)j * 0.1f - 0.6f + 0.05f;
            if (a.n[j] && zc >= zmin + 0.3f * h && zc <= zmin + 0.8f * h) {
                sx += a.sx[j]; sy += a.sy[j]; nb += a.n[j];
            }
        }
        if (!nb)
            return 0;
        out[0] = zmin; out[1] = zmax;
        out[2] = sx / (float)nb; out[3] = sy / (float)nb;
        out[4] = bd; out[5] = (float)tot;
    }
    return 1;
}

/* CORPSE GHOST (2026-12-04, "Keep corpses"). Keeping the game's own dead soldier alive broke everything that expects it gone after ~2 s (pools,
 * AI, spawner, sound), so the game now deletes him as always and this renders a frozen copy instead.
 *   Track    The game says which soldiers just died and where their root is (nv2a_cg_track, each frame). Every 4th frame, in the main pass
 *            (the draw's view has the camera's eye: nv2a_cg_view), the skinned batches whose object matrix A sits at that root are copied into
 *            the soldier's "current" snapshot (vertices, indices, program, state, ALL constants); at the next frame it becomes the "good" one.
 *   Commit   The game's delete command for that soldier calls nv2a_cg_commit just before the delete: the good snapshot becomes a ghost.
 *   Draw     At the 2nd main-pass draw of every frame the ghosts near the camera are drawn: the program reads K = SP * V * A (c[164..167]) with
 *            SP learned from any live soldier batch (SP = K * A^-1 * V^-1, as for the first-person body), V the current view, A the body's own.
 * Everything is cached in host memory; the game keeps no object, so pools, AI, spawner and sound stay vanilla. */
typedef struct { volatile int on; volatile uint32_t frame; float eye[3]; } NvCg;
static NvCg g_nv_cg;
#define CG_TRK 48
#define CG_GH 128
#define CG_MAXB 8
typedef struct {
    int nb;
    GhBatch b[CG_MAXB];
    float cst[CG_MAXB][192][4];
    float A[12];                                                /* object -> world, rows of c[168..170] */
} CgSnap;
typedef struct {
    int used; uint32_t id; float root[3]; CgSnap *cur, *good; uint32_t cur_frame;
    float near_d, near_a[3], eye_min;                           /* DIAG for the delete line: nearest skinned A to his root, best eye match seen near him */
    unsigned skin_near, eye_near, matched, frames_gated;
    int maxpass;
} CgTrk;
static CgTrk cg_trk[CG_TRK];
static CgSnap *cg_gh[CG_GH];
static int cg_ngh, cg_gh_max = 30, cg_ntrk;
static float cg_sp[16];
static int cg_sp_ok;
static uint32_t cg_sp_frame = 0xFFFFFFFFu, cg_last_frame = 0xFFFFFFFFu, cg_drawn_frame = 0xFFFFFFFFu, cg_n_eye;
static uint32_t cg_stat_cap, cg_stat_commit, cg_stat_nogood, cg_stat_draw, cg_stat_texbad;
static float cg_dbg_eye = 1e30f, cg_dbg_near = 1e30f, cg_dbg_a[3], cg_dbg_r[3], cg_last_e2 = 1e30f;
static unsigned cg_dbg_skin, cg_dbg_skin_eye, cg_dbg_views;
/* SOLDIER MONITOR (RECOMP_SOLDIER_MON=1, game_patches.c cg_mon_*): frozen-pose alarm per body root, timings, which trigger drew the ghosts */
static volatile int cg_mon, cg_skip;
static volatile int cg_close_last;
static uint32_t cg_skin_frame = 0xFFFFFFFFu, cg_prev_ngh_frame = 0xFFFFFFFFu;
static unsigned cg_path_skin, cg_path_fallback, cg_path_none, cg_replays;
static double cg_rep_sum, cg_rep_max, cg_cap_sum, cg_cap_max;
static unsigned cg_cap_n;
#define CG_FZ 48
typedef struct { int used; float root[3]; uint64_t cur, last; double t_change, t_seen; uint32_t cur_frame; } CgFz;
static CgFz cg_fz[CG_FZ];
static CRITICAL_SECTION cg_cs;
static volatile LONG cg_cs_state;

static void cg_lock(void)
{
    if (InterlockedCompareExchange(&cg_cs_state, 1, 0) == 0) {
        InitializeCriticalSection(&cg_cs);
        InterlockedExchange(&cg_cs_state, 2);
    } else
        while (cg_cs_state != 2)
            Sleep(0);
    EnterCriticalSection(&cg_cs);
}
static void cg_unlock(void) { LeaveCriticalSection(&cg_cs); }

static void cg_snap_clear(CgSnap *s)
{
    int i;
    for (i = 0; i < s->nb; i++) {
        free(s->b[i].vin);
        free(s->b[i].gi);
        s->b[i].vin = NULL;
        s->b[i].gi = NULL;
    }
    s->nb = 0;
}
static void cg_snap_free(CgSnap *s)
{
    if (s) {
        cg_snap_clear(s);
        free(s);
    }
}
static void cg_trk_drop(CgTrk *t)
{
    cg_snap_free(t->cur);
    cg_snap_free(t->good);
    memset(t, 0, sizeof *t);
}

void nv2a_cg_set_enabled(int on)
{
    g_nv_cg.on = on;
}
void nv2a_cg_view(const float *eye)
{
    memcpy(g_nv_cg.eye, eye, sizeof g_nv_cg.eye);
    g_nv_cg.frame++;
}
void nv2a_cg_track(uint32_t id, const float *root)
{
    int i, fr = -1;
    cg_lock();
    for (i = 0; i < CG_TRK; i++) {
        if (cg_trk[i].used && cg_trk[i].id == id) {
            memcpy(cg_trk[i].root, root, sizeof cg_trk[i].root);
            cg_unlock();
            return;
        }
        if (!cg_trk[i].used && fr < 0)
            fr = i;
    }
    if (fr >= 0) {
        memset(&cg_trk[fr], 0, sizeof cg_trk[fr]);
        cg_trk[fr].used = 1;
        cg_trk[fr].near_d = 1e30f;
        cg_trk[fr].eye_min = 1e30f;
        cg_trk[fr].id = id;
        memcpy(cg_trk[fr].root, root, sizeof cg_trk[fr].root);
        cg_ntrk++;
    }
    cg_unlock();
}
void nv2a_cg_untrack(uint32_t id)
{
    int i;
    cg_lock();
    for (i = 0; i < CG_TRK; i++)
        if (cg_trk[i].used && cg_trk[i].id == id) {
            cg_trk_drop(&cg_trk[i]);
            cg_ntrk--;
            break;
        }
    cg_unlock();
}
/* The soldier is about to be deleted: his last good snapshot becomes a ghost. 1 = a ghost was made. */
int nv2a_cg_commit(uint32_t id, char *info, int infosz)
{
    int i, r = 0;
    cg_lock();
    for (i = 0; i < CG_TRK; i++)
        if (cg_trk[i].used && cg_trk[i].id == id) {
            CgTrk *t = &cg_trk[i];
            if (info && infosz > 0)
                snprintf(info, (size_t)infosz, "nearest skinned A %.2f m (A %.1f %.1f %.1f, root %.1f %.1f %.1f) | skinned near %u, in main pass %u, best eye^2 %.3f | matched %u, largest pass %d, snapshots %s",
                         (double)t->near_d, (double)t->near_a[0], (double)t->near_a[1], (double)t->near_a[2], (double)t->root[0], (double)t->root[1],
                         (double)t->root[2], t->skin_near, t->eye_near, (double)t->eye_min, t->matched, t->maxpass, t->good ? "yes" : "none");
            if (t->good && t->good->nb >= 1) {
                if (cg_ngh >= cg_gh_max && cg_ngh > 0) {
                    cg_snap_free(cg_gh[0]);
                    memmove(cg_gh, cg_gh + 1, (size_t)(cg_ngh - 1) * sizeof cg_gh[0]);
                    cg_ngh--;
                }
                if (cg_ngh < CG_GH) {
                    cg_gh[cg_ngh++] = t->good;
                    t->good = NULL;
                    r = 1;
                    cg_stat_commit++;
                }
            } else
                cg_stat_nogood++;
            cg_trk_drop(t);
            cg_ntrk--;
            break;
        }
    cg_unlock();
    return r;
}
void nv2a_cg_clear(void)
{
    int i;
    cg_lock();
    for (i = 0; i < CG_TRK; i++)
        if (cg_trk[i].used)
            cg_trk_drop(&cg_trk[i]);
    cg_ntrk = 0;
    for (i = 0; i < cg_ngh; i++)
        cg_snap_free(cg_gh[i]);
    cg_ngh = 0;
    cg_unlock();
}
void nv2a_cg_limit(int n)
{
    cg_lock();
    cg_gh_max = n < 1 ? 1 : n > CG_GH ? CG_GH : n;
    while (cg_ngh > cg_gh_max) {
        cg_snap_free(cg_gh[0]);
        memmove(cg_gh, cg_gh + 1, (size_t)(cg_ngh - 1) * sizeof cg_gh[0]);
        cg_ngh--;
    }
    cg_unlock();
}
void nv2a_cg_stats(int *ghosts, int *tracked, unsigned *cap, unsigned *commit, unsigned *nogood, unsigned *draw, unsigned *texbad)
{
    *ghosts = cg_ngh; *tracked = cg_ntrk; *cap = cg_stat_cap; *commit = cg_stat_commit; *nogood = cg_stat_nogood; *draw = cg_stat_draw;
    *texbad = cg_stat_texbad;
}

/* The main pass: a draw with a valid view in c[160..163] (unit rotation rows, bottom row 0 0 0 1) whose colour target is the biggest seen (the screen;
 * shadow maps and the like are smaller). The camera eye fed by the game was NOT usable (it read as the world origin in the log). */
static uint32_t cg_main_w, cg_main_h;
static int cg_eye_match(const Nv2aGpuState *st, const float (*c)[4])
{
    int i;
    if (c[163][0] != 0.0f || c[163][1] != 0.0f || c[163][2] != 0.0f || c[163][3] != 1.0f)
        return 0;
    for (i = 0; i < 3; i++) {
        float l = c[160 + i][0] * c[160 + i][0] + c[160 + i][1] * c[160 + i][1] + c[160 + i][2] * c[160 + i][2];
        if (!(l > 0.96f && l < 1.04f))
            return 0;
    }
    if ((uint64_t)st->color.width * st->color.height > (uint64_t)cg_main_w * cg_main_h) {
        cg_main_w = st->color.width;
        cg_main_h = st->color.height;
        fprintf(stderr, "[CGHOST] main colour target is now %ux%u\n", (unsigned)cg_main_w, (unsigned)cg_main_h);
    }
    cg_last_e2 = 0.0f;
    return st->color.width == cg_main_w && st->color.height == cg_main_h;
}

/* DIAG for the log line: how close the draws' views came to the fed eye (squared metres), skinned batches seen, in the main pass, and the nearest
 * tracked soldier to any skinned batch (xy metres) with both positions */
void nv2a_cg_diag(float *eye2, unsigned *skin, unsigned *skin_eye, float *near_xy, float *a3, float *r3, unsigned *views)
{
    int i;
    *eye2 = cg_dbg_eye; *skin = cg_dbg_skin; *skin_eye = cg_dbg_skin_eye; *near_xy = cg_dbg_near; *views = cg_dbg_views;
    for (i = 0; i < 3; i++) { a3[i] = cg_dbg_a[i]; r3[i] = cg_dbg_r[i]; }
    cg_dbg_eye = 1e30f; cg_dbg_skin = cg_dbg_skin_eye = 0; cg_dbg_near = 1e30f; cg_dbg_views = 0;
}

void nv2a_cg_mon_set(int on) { cg_mon = on; }
void nv2a_cg_skip_set(int on) { cg_skip = on; }
int nv2a_cg_close(void) { return cg_close_last; }
/* out: x y z seconds-unchanged per body that was drawn in the last 0.3 s with the same pose for >= minsec seconds */
int nv2a_cg_frozen(float *out, int max, double minsec)
{
    int i, n = 0;
    double now = gh_now();
    cg_lock();
    for (i = 0; i < CG_FZ && n < max; i++) {
        const CgFz *e = &cg_fz[i];
        if (e->used && now - e->t_seen < 0.3 && now - e->t_change >= minsec) {
            out[n * 4 + 0] = e->root[0]; out[n * 4 + 1] = e->root[1]; out[n * 4 + 2] = e->root[2];
            out[n * 4 + 3] = (float)(now - e->t_change);
            n++;
        }
    }
    cg_unlock();
    return n;
}
void nv2a_cg_timing(double *rep_avg, double *rep_max, double *cap_avg, double *cap_max, unsigned *path_skin, unsigned *path_fb, unsigned *path_none, unsigned *replays)
{
    *rep_avg = cg_replays ? cg_rep_sum / cg_replays * 1000.0 : 0.0;
    *rep_max = cg_rep_max * 1000.0;
    *cap_avg = cg_cap_n ? cg_cap_sum / cg_cap_n * 1000.0 : 0.0;
    *cap_max = cg_cap_max * 1000.0;
    *path_skin = cg_path_skin; *path_fb = cg_path_fallback; *path_none = cg_path_none; *replays = cg_replays;
    cg_rep_max = cg_cap_max = 0.0;
}
/* a skinned body drawn in the main pass: remember whether its pose (the bone palette c[0..55], batches summed over the frame) changed */
static void cg_fz_note(const float (*c)[4], uint32_t frame)
{
    int i, k, ei = -1;
    float bd = 0.5f;
    uint64_t h = 1469598103934665603ull;
    double now = gh_now();
    CgFz *e;
    for (i = 0; i < 56; i++)
        for (k = 0; k < 4; k++) {
            uint32_t q = (uint32_t)(int32_t)(c[i][k] * 4096.0f);
            h = (h ^ q) * 1099511628211ull;
        }
    cg_lock();
    for (i = 0; i < CG_FZ; i++) {
        float dx, dy;
        e = &cg_fz[i];
        if (!e->used || now - e->t_seen > 1.0)
            continue;
        dx = c[168][3] - e->root[0]; dy = c[169][3] - e->root[1];
        if (sqrtf(dx * dx + dy * dy) < bd && fabsf(c[170][3] - e->root[2]) < 1.0f) {
            bd = sqrtf(dx * dx + dy * dy);
            ei = i;
        }
    }
    if (ei < 0) {
        for (i = 0; i < CG_FZ; i++)
            if (!cg_fz[i].used || now - cg_fz[i].t_seen > 1.0) { ei = i; break; }
        if (ei < 0) {
            cg_unlock();
            return;
        }
        memset(&cg_fz[ei], 0, sizeof cg_fz[ei]);
        cg_fz[ei].used = 1;
        cg_fz[ei].t_change = now;
        cg_fz[ei].cur_frame = frame;
    }
    e = &cg_fz[ei];
    if (e->cur_frame != frame) {                                /* a new frame for this body: was the last one different from the one before? */
        if (e->cur != e->last)
            e->t_change = now;
        e->last = e->cur;
        e->cur = 0;
        e->cur_frame = frame;
    }
    e->cur += h;
    e->t_seen = now;
    e->root[0] = c[168][3]; e->root[1] = c[169][3]; e->root[2] = c[170][3];
    cg_unlock();
}

static void cg_frame_begin(void)
{
    int i;
    cg_n_eye = 0;
    if (cg_ngh && cg_prev_ngh_frame != 0xFFFFFFFFu && cg_drawn_frame != cg_prev_ngh_frame)
        cg_path_none++;                                         /* ghosts existed last frame and no trigger drew them */
    cg_prev_ngh_frame = cg_ngh ? cg_last_frame : 0xFFFFFFFFu;
    cg_lock();
    for (i = 0; i < CG_TRK; i++) {
        CgTrk *t = &cg_trk[i];
        if (!t->used || !t->cur || !t->cur->nb)
            continue;
        if (t->cur->nb >= t->maxpass) {                         /* a pass with as many batches as the most ever seen is a complete body (some models draw only 2) */
            CgSnap *tmp = t->good;
            t->good = t->cur;
            t->cur = tmp;
            cg_stat_cap++;
        }
        if (t->cur)
            cg_snap_clear(t->cur);
    }
    cg_unlock();
}

static void cg_add_batch(CgSnap *s, const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n, uint64_t hh)
{
    GhBatch *b;
    int i, k;
    if (s->nb >= CG_MAXB || pg->nins > 40 || !st->prog || vin_n > 40000 || pg->nused > 16)
        return;
    for (i = 0; i < s->nb; i++)
        if (s->b[i].hash == hh)
            return;
    for (k = 0; k < 4; k++)
        if (st->tex[k].valid && st->tex[k].from_surface)
            return;
    b = &s->b[s->nb];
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
    memcpy(s->cst[s->nb], pg->consts, sizeof s->cst[0]);
    s->nb++;
}

/* Draw every ghost near the camera. V = the main pass's view. */
static void cg_replay(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const float V[16])
{
    static uint32_t ver;
    static float gc[192][4];
    int n, drawn = 0, closen = 0;
    double t0 = cg_mon ? gh_now() : 0.0;
    cg_drawn_frame = s_gpu.flips;
    cg_replays++;
    if (cg_skip) {                                              /* the monitor takes a picture without the ghosts */
        cg_close_last = 0;
        return;
    }
    cg_lock();
    for (n = cg_ngh - 1; n >= 0 && drawn < 32; n--) {
        CgSnap *s = cg_gh[n];
        float Ap[16], T[16], Cp[16], w;
        int i2, k, bad = 0;
        uint32_t r, b;
        for (i2 = 0; i2 < s->nb && !bad; i2++)                  /* the textures of the copy must still be what they were */
            for (k = 0; k < 4; k++) {
                const Nv2aGpuTexture *g = &s->b[i2].st.tex[k];
                if (g->valid && !g->from_surface) {
                    const TexDec *td = &s_texdec_tab[g->slot];
                    if (td->version != g->version || td->argb != g->argb)
                        bad = 1;
                }
            }
        if (bad) {                                              /* a texture slot was reused: this copy is useless */
            cg_stat_texbad++;
            cg_snap_free(s);
            memmove(cg_gh + n, cg_gh + n + 1, (size_t)(cg_ngh - n - 1) * sizeof cg_gh[0]);
            cg_ngh--;
            continue;
        }
        memset(Ap, 0, sizeof Ap);
        memcpy(Ap, s->A, sizeof s->A);
        Ap[15] = 1.0f;
        gh_m4mul(T, V, Ap);
        gh_m4mul(Cp, cg_sp, T);                                 /* K' = SP * V * A */
        w = Cp[14] * 0.9f + Cp[15];
        if (w < -1.0f || w > 90.0f)                             /* behind the camera, or too far */
            continue;
        if (w > 2.0f && w < 20.0f)
            closen++;
        for (i2 = 0; i2 < s->nb; i2++)                          /* keep the decodes from being evicted */
            for (k = 0; k < 4; k++) {
                const Nv2aGpuTexture *g = &s->b[i2].st.tex[k];
                if (g->valid && !g->from_surface)
                    s_texdec_tab[g->slot].used = s_texdec_tick;
            }
        for (i2 = 0; i2 < s->nb; i2++) {
            const GhBatch *gb = &s->b[i2];
            Nv2aGpuState s2 = gb->st;
            Nv2aGpuProgram g2 = *pg;
            memcpy(gc, s->cst[i2], sizeof gc);
            for (r = 0; r < 4; r++)
                for (b = 0; b < 4; b++) {
                    gc[160 + r][b] = V[r * 4 + b];
                    gc[164 + r][b] = Cp[r * 4 + b];
                }
            s2.prog = &s->b[i2].rcp;
            s2.color = st->color;
            s2.zeta_va = st->zeta_va;
            s2.zscale = st->zscale;
            s2.clip_x = st->clip_x; s2.clip_y = st->clip_y; s2.clip_w = st->clip_w; s2.clip_h = st->clip_h;
            s2.trace = 0;
            g2.prog = (const uint32_t (*)[4])gb->prog;
            g2.nins = gb->nins;
            g2.prog_version = gb->prog_ver;
            g2.vin = (const float (*)[4])gb->vin;
            g2.nused = gb->nused;
            memcpy(g2.slot, gb->slot, sizeof g2.slot);
            g2.consts = (const float (*)[4])gc;
            g2.const_version = 0xE0000000u + (++ver & 0x0FFFFFFFu);
            nv2a_gpu_draw_program(&s2, &g2, gb->vin_n, gb->gi, gb->gi_n);
        }
        drawn++;
        cg_stat_draw++;
    }
    cg_unlock();
    cg_close_last = closen;
    if (cg_mon) {
        double dt = gh_now() - t0;
        cg_rep_sum += dt;
        if (dt > cg_rep_max)
            cg_rep_max = dt;
    }
}

static void cg_hook(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    const float (*c)[4] = pg->consts;
    float C[16], A[16], K[16];
    int em;
    uint32_t r, b, frame = s_gpu.flips;                       /* the renderer's own frame (the game's counter can run ahead of what is drawn) */
    if (!c)
        return;
    if (frame != cg_last_frame) {
        cg_last_frame = frame;
        cg_frame_begin();
    }
    cg_dbg_views++;
    cg_last_e2 = 1e30f;
    em = cg_eye_match(st, c);
    if (pg->nins == 34 && s_u_used == 0x1Fu && gi_n && vin_n && cg_ntrk) {   /* DIAG: any skinned body, nearest tracked soldier */
        int i;
        cg_dbg_skin++;
        cg_lock();
        for (i = 0; i < CG_TRK; i++)
            if (cg_trk[i].used) {
                CgTrk *t = &cg_trk[i];
                float dx = c[168][3] - t->root[0], dy = c[169][3] - t->root[1], d = sqrtf(dx * dx + dy * dy);
                if (d < cg_dbg_near) {
                    cg_dbg_near = d;
                    cg_dbg_a[0] = c[168][3]; cg_dbg_a[1] = c[169][3]; cg_dbg_a[2] = c[170][3];
                    cg_dbg_r[0] = t->root[0]; cg_dbg_r[1] = t->root[1]; cg_dbg_r[2] = t->root[2];
                }
                if (d < t->near_d) {
                    t->near_d = d;
                    t->near_a[0] = c[168][3]; t->near_a[1] = c[169][3]; t->near_a[2] = c[170][3];
                }
                if (d < 4.0f) {
                    t->skin_near++;
                    if (em)
                        t->eye_near++;
                    if (cg_last_e2 < t->eye_min)
                        t->eye_min = cg_last_e2;
                }
            }
        cg_unlock();
    }
    if (!em)
        return;
    cg_n_eye++;
    if (pg->nins == 34 && s_u_used == 0x1Fu && gi_n && vin_n)
        cg_dbg_skin_eye++;
    if (pg->nins == 34 && s_u_used == 0x1Fu && gi_n && vin_n) {          /* a skinned body */
        for (r = 0; r < 4; r++)
            for (b = 0; b < 4; b++) {
                C[r * 4 + b] = c[160 + r][b];
                A[r * 4 + b] = c[168 + r][b];
                K[r * 4 + b] = c[164 + r][b];
            }
        if (A[12] == 0.0f && A[13] == 0.0f && A[14] == 0.0f && A[15] == 1.0f) {
            float l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
            if (l1 > 0.96f && l1 < 1.04f) {
                if (cg_sp_frame != frame) {                     /* SP = K * A^-1 * V^-1, once a frame */
                    float Ai[16], Ci[16], T[16];
                    if (gh_m4inv(Ai, A) && gh_m4inv(Ci, C)) {
                        gh_m4mul(T, K, Ai);
                        gh_m4mul(T, T, Ci);
                        memcpy(cg_sp, T, sizeof cg_sp);
                        cg_sp_ok = 1;
                        cg_sp_frame = frame;
                    }
                }
                cg_skin_frame = frame;
                if (cg_mon)
                    cg_fz_note(c, frame);
                if (cg_ngh && cg_sp_ok && cg_drawn_frame != frame) {   /* the ghosts go right after the first body of the main pass: the weapon pass, sky and shadows come elsewhere */
                    cg_path_skin++;
                    cg_replay(st, pg, C);
                }
                if (cg_ntrk && (frame & 3u) == 0u) {
                    int i;
                    CgTrk *bt = NULL;
                    float bd = 1.2f;
                    double tc0 = cg_mon ? gh_now() : 0.0;
                    cg_lock();
                    for (i = 0; i < CG_TRK; i++) {
                        CgTrk *t = &cg_trk[i];
                        float dx, dy;
                        if (!t->used)
                            continue;
                        if (t->cur && t->cur->nb && t->cur_frame == frame) {   /* his pass is running: only his own batches (same object matrix) */
                            if (fabsf(A[3] - t->cur->A[3]) < 1e-3f && fabsf(A[7] - t->cur->A[7]) < 1e-3f && fabsf(A[11] - t->cur->A[11]) < 1e-3f) {
                                bt = t;
                                break;
                            }
                            continue;
                        }
                        dx = A[3] - t->root[0]; dy = A[7] - t->root[1];
                        if (sqrtf(dx * dx + dy * dy) < bd && fabsf(A[11] - t->root[2]) < 3.0f) {
                            bd = sqrtf(dx * dx + dy * dy);
                            bt = t;
                        }
                    }
                    if (bt) {
                        if (!bt->cur)
                            bt->cur = (CgSnap *)calloc(1, sizeof(CgSnap));
                        if (bt->cur) {
                            if (!bt->cur->nb) {
                                bt->cur_frame = frame;
                                for (r = 0; r < 12; r++)
                                    bt->cur->A[r] = A[r];
                            }
                            cg_add_batch(bt->cur, st, pg, vin_n, gi, gi_n, gh_hash(pg, vin_n, gi_n));
                            bt->matched++;
                            if (bt->cur->nb > bt->maxpass)
                                bt->maxpass = bt->cur->nb;
                        }
                    }
                    cg_unlock();
                    if (cg_mon && bt) {
                        double dt = gh_now() - tc0;
                        cg_cap_sum += dt;
                        cg_cap_n++;
                        if (dt > cg_cap_max)
                            cg_cap_max = dt;
                    }
                }
            }
        }
    }
    /* fallback: when the previous frame had no body in the main pass either, the ghosts are drawn at the 40th draw of the main pass */
    if (cg_n_eye == 40 && cg_ngh && cg_sp_ok && cg_drawn_frame != frame && cg_skin_frame != frame && cg_skin_frame + 1u != frame) {
        float V[16];
        for (r = 0; r < 4; r++)
            for (b = 0; b < 4; b++)
                V[r * 4 + b] = c[160 + r][b];
        cg_path_fallback++;
        cg_replay(st, pg, V);
    }
}

/* MULTIPLAYER BODY RECORDER (RECOMP_MPBODY_REC=<folder>): every skinned world body draw (34-op skin program, attribute mask 0x1F,
 * unit object and view rotations: not the first-person hands, not the weapon pass) is written to <folder>\mpbody_rec.bin, so the
 * multiplayer soldier (Body_MAinfantry and the rest, which the campaign levels do not load) can be drawn later from files as the co-op
 * players' body. Chunks: [tag u32][size u32][payload]:
 *   'MESH' once per batch hash: hash u64, vin_n, nused, slot[16], gi_n, nins, 0, tex hash[4] u64, prog[nins][4], c[0..191]
 *   'DATA' right after it: hash u64, vin (vin_n * nused * 4 floats), gi (gi_n u32)
 *   'STAT' once per batch hash: hash u64, sizeof state, sizeof combiner, raw Nv2aGpuState, raw Nv2aRcProg (pointers in it are junk)
 *   'TEXR' once per texture hash: hash u64, w, h, level-0 ARGB
 *   'GIDX' when a batch's index list differs from its last one (max 64 per hash): hash u64, gi_n, gi
 *   'POSE' every draw: time f64, renderer frame u32, pad u32, hash u64, A[12] (object -> world), C[12] (view), K[16] (clip = SP * C * A), pal c[0..71] (18 bones: rows 0..52 and 60..68; 56..59 = viewport)
 * The bone palette rows 0..55 are in object space (the ghost body re-roots them with A), so a pose is reusable anywhere.
 * RECOMP_MPBODY_MAX = file cap in MB (default 600). Log lines [MPBODY]. */
static FILE *s_mpb_f;
static int s_mpb_state;                     /* 0 not tried, 1 recording, -1 off / done */
static uint64_t s_mpb_bytes, s_mpb_cap;
static struct { uint64_t hash; uint32_t gi_n, gi_sum, ngi; } s_mpb_h[256];
static int s_mpb_hn;
static uint64_t s_mpb_tex[64];
static int s_mpb_texn;
static uint32_t s_mpb_npose, s_mpb_nmesh;

static void mpb_chunk(uint32_t tag, const void *a, uint32_t na, const void *b, uint32_t nb, const void *c, uint32_t nc, const void *d, uint32_t nd)
{
    uint32_t hd[2];
    hd[0] = tag;
    hd[1] = na + nb + nc + nd;
    fwrite(hd, 4, 2, s_mpb_f);
    if (na) fwrite(a, 1, na, s_mpb_f);
    if (nb) fwrite(b, 1, nb, s_mpb_f);
    if (nc) fwrite(c, 1, nc, s_mpb_f);
    if (nd) fwrite(d, 1, nd, s_mpb_f);
    s_mpb_bytes += 8 + (uint64_t)hd[1];
}

static void mpb_rec(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    static double t0, last_log;
    const float (*c)[4] = pg->consts;
    uint64_t hh, th[4];
    uint32_t r, b, sum, k;
    int i, hi = -1;
    double now;
    float AC[40];                         /* A rows 0..2, C rows 0..2, K rows 0..3 */
    if (s_mpb_state < 0)
        return;
    if (s_mpb_state == 0) {
        const char *dir = getenv("RECOMP_MPBODY_REC"), *mx = getenv("RECOMP_MPBODY_MAX");
        char path[600];
        s_mpb_state = -1;
        if (!dir || !dir[0])
            return;
        CreateDirectoryA(dir, NULL);
        snprintf(path, sizeof path, "%s\\mpbody_rec.bin", dir);
        s_mpb_f = fopen(path, "wb");
        if (!s_mpb_f) {
            fprintf(stderr, "[MPBODY] cannot write %s\n", path);
            return;
        }
        setvbuf(s_mpb_f, NULL, _IOFBF, 8u << 20);
        s_mpb_cap = (uint64_t)(mx && atoi(mx) > 0 ? atoi(mx) : 600) << 20;
        t0 = gh_now();
        s_mpb_state = 1;
        fprintf(stderr, "[MPBODY] recording skinned bodies to %s (cap %llu MB)\n", path, (unsigned long long)(s_mpb_cap >> 20));
    }
    if (pg->nins != 34 || s_u_used != 0x1Fu || !c || !gi_n || !vin_n || !pg->vin || pg->nused > 16 || g_nv_wpn_pass)
        return;
    if (c[171][0] != 0.0f || c[171][1] != 0.0f || c[171][2] != 0.0f || c[171][3] != 1.0f
        || c[163][0] != 0.0f || c[163][1] != 0.0f || c[163][2] != 0.0f || c[163][3] != 1.0f)
        return;
    {
        float l0 = c[160][0] * c[160][0] + c[160][1] * c[160][1] + c[160][2] * c[160][2];
        float l1 = c[168][0] * c[168][0] + c[168][1] * c[168][1] + c[168][2] * c[168][2];
        if (l0 < 0.96f || l0 > 1.04f || l1 < 0.96f || l1 > 1.04f)
            return;
    }
    now = gh_now();
    hh = gh_hash(pg, vin_n, gi_n);
    for (i = 0; i < s_mpb_hn; i++)
        if (s_mpb_h[i].hash == hh) {
            hi = i;
            break;
        }
    for (k = 0; k < 4; k++) {
        th[k] = 0;
        if (st->tex[k].valid && !st->tex[k].from_surface && st->tex[k].slot < TEXDEC_SLOTS) {
            const TexDec *td = &s_texdec_tab[st->tex[k].slot];
            th[k] = td->hash;
            if (td->argb && td->nlv) {
                int seen = 0;
                for (i = 0; i < s_mpb_texn; i++)
                    if (s_mpb_tex[i] == td->hash)
                        seen = 1;
                if (!seen && s_mpb_texn < 64) {
                    uint32_t wh[2];
                    s_mpb_tex[s_mpb_texn++] = td->hash;
                    wh[0] = td->lv_w[0];
                    wh[1] = td->lv_h[0];
                    mpb_chunk(0x52584554u, &td->hash, 8, wh, 8, td->argb + td->lv_off[0], wh[0] * wh[1] * 4, NULL, 0);   /* 'TEXR' */
                }
            }
        }
    }
    for (sum = 0, r = 0; r < gi_n; r++)
        sum = sum * 31u + gi[r];
    if (hi < 0 && s_mpb_hn < 256) {
        uint32_t hd[21];
        hi = s_mpb_hn++;
        s_mpb_h[hi].hash = hh;
        s_mpb_h[hi].gi_n = gi_n;
        s_mpb_h[hi].gi_sum = sum;
        s_mpb_h[hi].ngi = 0;
        hd[0] = vin_n;
        hd[1] = pg->nused;
        memcpy(hd + 2, pg->slot, 64);
        hd[18] = gi_n;
        hd[19] = pg->nins;
        hd[20] = 0;
        {
            uint8_t head[8 + 84 + 32];
            memcpy(head, &hh, 8);
            memcpy(head + 8, hd, 84);
            memcpy(head + 92, th, 32);
            mpb_chunk(0x4853454Du, head, sizeof head, pg->prog, pg->nins * 16, c, 192 * 16, NULL, 0);          /* 'MESH' head */
            mpb_chunk(0x41544144u, &hh, 8, pg->vin, vin_n * pg->nused * 16, gi, gi_n * 4, NULL, 0);            /* 'DATA' vin + gi */
        }
        {
            uint32_t sz[2] = { (uint32_t)sizeof(Nv2aGpuState), st->prog ? (uint32_t)sizeof(Nv2aRcProg) : 0u };
            mpb_chunk(0x54415453u, &hh, 8, sz, 8, st, sz[0], st->prog, sz[1]);                                   /* 'STAT' */
        }
        s_mpb_nmesh++;
        fprintf(stderr, "[MPBODY] new batch %016llX: %u verts, %u tris, tex %016llX %ux%u\n", (unsigned long long)hh, vin_n, gi_n / 3,
                (unsigned long long)th[0], st->tex[0].valid ? st->tex[0].lv_w[0] : 0, st->tex[0].valid ? st->tex[0].lv_h[0] : 0);
    } else if (hi >= 0 && (s_mpb_h[hi].gi_n != gi_n || s_mpb_h[hi].gi_sum != sum) && s_mpb_h[hi].ngi < 64) {
        s_mpb_h[hi].gi_n = gi_n;
        s_mpb_h[hi].gi_sum = sum;
        s_mpb_h[hi].ngi++;
        mpb_chunk(0x58444947u, &hh, 8, &gi_n, 4, gi, gi_n * 4, NULL, 0);                                          /* 'GIDX' */
    }
    {
        struct { double t; uint32_t frame, pad; uint64_t hash; } ph;
        ph.t = now - t0;
        ph.frame = s_gpu.flips;
        ph.pad = 0;
        ph.hash = hh;
        for (r = 0; r < 3; r++)
            for (b = 0; b < 4; b++) {
                AC[r * 4 + b] = c[168 + r][b];
                AC[12 + r * 4 + b] = c[160 + r][b];
            }
        for (r = 0; r < 4; r++)
            for (b = 0; b < 4; b++)
                AC[24 + r * 4 + b] = c[164 + r][b];
        mpb_chunk(0x45534F50u, &ph, sizeof ph, AC, sizeof AC, c, 72 * 16, NULL, 0);                               /* POSE: rows 0..71 (the multiplayer body uses 60..71, c[56..59] are the viewport) */
        s_mpb_npose++;
    }
    if (now - last_log > 5.0) {
        last_log = now;
        fflush(s_mpb_f);                    /* the game is closed by the window: what is written stays */
        fprintf(stderr, "[MPBODY] %u poses, %d batch kinds, %d textures, %.1f MB\n", s_mpb_npose, s_mpb_hn, s_mpb_texn, (double)s_mpb_bytes / 1048576.0);
    }
    if (s_mpb_bytes >= s_mpb_cap) {
        fclose(s_mpb_f);
        s_mpb_f = NULL;
        s_mpb_state = -1;
        fprintf(stderr, "[MPBODY] cap reached: recording stopped (%u poses, %d batch kinds)\n", s_mpb_npose, s_mpb_hn);
    }
}

/* CO-OP PLAYER BODY. Each co-op player is drawn in the OTHER player's view with the multiplayer soldier, from mods\recomp\coopbody\body.bin
 * (tools\mpbody\build_body.py, made from a RECOMP_MPBODY_REC recording): the batches (vertices, indices, the 34-op skin program), their
 * textures (GPU slots CPB_SLOT0.., after the game's TEXDEC_SLOTS and the neck stump's) and a pose database (30 a second, features:
 * forward / side speed in the body's frame, head top height, turn rate; bone palette rows 0..71 per batch, object space).
 * The game side (coop.c) sends both players' feet (+0x90) and yaw (+0x110, model +Y = forward) every frame: nv2a_coopbody_player.
 * Motion matching: playback runs on through the recorded stretch; every 0.1 s the sample whose features fit the player best is looked
 * for and, when clearly better (or the stretch ends), the pose cross-fades to it in 0.2 s.
 * Co-op, per half of the screen: see cpb_co below. Single player (his own body): the view's projection x view matrix PV = K * A^-1 of a draw of
 * the main pass (K c[164..167], A c[168..171]; only a skinned draw writes them, every other one shows what the last skinned draw left: the arms or
 * a soldier, in single player the same camera); its eye (where clip x = y = w = 0) tells whose view it is. The body is drawn there, K' = PV * A',
 * with the render state and lighting constants of the last soldier batch of the main pass, the
 * viewport rows c[56..59] and c[160..163] of the draw being looked at. Visual only. RECOMP_COOP_BODY=0 off. Log [CPB]. */
#define CPB_SLOT0 1025u
#define CPB_MAXB 4
#define CPB_MAXT 4
#define CPB_ROWS 72
#define CPB_FADE 0.2
typedef struct { uint64_t hash; uint32_t vin_n, nused, gi_n, slot[16], tex, nins; uint32_t prog[64][4]; float consts[192][4]; float *vin; uint32_t *gi; } CpbBatch;
typedef struct { uint32_t *argb; uint32_t nlv, lv_off[16], lv_w[16], lv_h[16]; } CpbTex;
static CpbBatch cpb_b[CPB_MAXB];
static CpbTex cpb_t[CPB_MAXT];
static int cpb_nb, cpb_nt, cpb_state;               /* state: 0 not loaded, 1 ready, -1 off */
static float *cpb_feat, *cpb_pal, cpb_rate = 30.0f;
static uint32_t cpb_ns;
static SRWLOCK cpb_lock = SRWLOCK_INIT;
static struct { int on; float pos[3], yaw; double t; } cpb_in[2];
typedef struct {
    int on;
    float pos[3], yaw, ppos[3], pyaw, vel[2], yawr, eyeh;
    double t_in, pt_in, eyeh_t, last;
    double cur, from, fade, next_search;
    int have_prev, started;
    int idle;                                     /* 1 + stance while holding a still pose, 0 = moving */
    int stance;                                   /* 0 standing, 1 crouched, 2 prone (from the eye height) */
    int mclip, mfrom;                             /* MP clips: playing clip, clip faded from (-1 none) */
    float mph, mfph, mfade, myaw;                 /* their phase (0..1), fade left (s), leg yaw now (rad) */
    float pose[CPB_MAXB][CPB_ROWS][4];
} CpbPl;
static CpbPl cpb_pl[2];
static float cpb_base_c[192][4];
/* HI_ARMLIGHT: the arms' own constants (lights) of the weapon pass, kept each frame: his body is lit like his sleeves (his test 2026-12-16: the
 * body's colour changed from place to place, yellow in one, purple in another, while the sleeves stayed olive; the soldiers' lighting is not the arms') */
static float hib_arm_c[2][192][4];
static uint32_t hib_arm_frame[2];
static int hib_arm_ok[2], hib_armlight = 1;
static unsigned hib_n_armlit;
static int hib_fx = 1;                         /* RECOMP_HI_FX=0: the body without the hands' effects */
static Nv2aGpuState cpb_base_st;
static Nv2aRcProg cpb_base_rcp;
static uint32_t cpb_base_frame, cpb_base_ver;
static int cpb_base_ok, cpb_prog_same = -1;
static const uint32_t (*cpb_base_prog)[4];
static float cpb_vp[2][4][4], cpb_cand[16];   /* single player: his view's viewport rows c[56..59] (co-op: cpb_co_vp) */
static int cpb_vp_ok[2];
static uint32_t cpb_owner_frame[2];             /* renderer frame + 1 his view was drawn in */
static uint32_t cpb_idle[3] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };   /* held still pose per stance (body.bin IDL1) */
static uint32_t cpb_tva[2], cpb_th[2];           /* the colour target of cpb_vp (log) */
static uint32_t cpb_n_othertgt;
/* CO-OP: THE OTHER PLAYER'S BODY (his videos 2026-12-24: it vanished whenever no soldier was in the picture; a first repair failed in his game).
 * The view used to be read from c[164..171] of every draw. Only the skinned soldiers' program loads those: in every other draw they hold what the
 * last skinned draw left, and in a half without a soldier that is the arms of the OTHER player's weapon pass. Measured on 497 recorded world draws
 * of a split screen (mesh_dump_mp): the right view in 28, another one in 369. What every world draw does carry is its own: c[0..3] = the
 * world -> clip matrix it is drawn with (equal to the soldiers' to 1e-5), and c[58..59] = D3D's viewport, which names the half.
 * So: a half's solid draws give its view (a soldier's c[164..171] too), and the body has ONE way into the picture, soldier or not: before the
 * first blended draw that leaves the depth alone (smoke, glass, grass sprites), else before the main depth is cleared, else at the weapon marker,
 * else when the other half begins or the HUD follows. Always while the world's depth is in the plane, always cut to the half's own rectangle. */
typedef struct {
    uint32_t frame;                              /* the renderer frame + 1 all of this is about */
    int ok, cand_ok, sk;                         /* a view is known; one was seen once; a soldier's view was compared with it */
    int n, nb, drawn, ndrawn;                    /* draws with a view since the last depth clear, and before it; the body is in since then; times it was put in */
    unsigned seen, refused;                      /* solid draws of this half; views whose eye was not at this player */
    float pv[16], cand[16], eyed;                /* the view, the last draw's, how far the refused eye was */
    Nv2aGpuState st;                             /* colour, depth and their format of the half's world (only those are used) */
} CpbCo;
static CpbCo cpb_co[2];                          /* 0 = the top half (player 1 looks), 1 = the bottom one (player 2) */
static uint32_t cpb_co_flip = 0xFFFFFFFFu;
static int cpb_co_h = -1;                        /* the half that is being drawn */
static float cpb_co_vp[2][4][4];                 /* c[56..59] of the half */
static struct {
    unsigned frames, where[5], out, miss, nview, nsold;   /* where: before the first blended draw, at the clear, at the marker, at the half's end, again after a clear */
    float maxd, hdist;
} cpb_co_lg[2];
static unsigned cpb_co_nohalf;
static int cpb_culled;                           /* the last cpb_draw_player: the body is outside the picture */
static uint32_t cpb_frame = 0xFFFFFFFFu, cpb_main_w, cpb_main_h;
static unsigned cpb_n_draw, cpb_n_pvskin, cpb_n_pvobj, cpb_n_noowner, cpb_n_cull, cpb_n_nobase, cpb_n_views;
static double cpb_cost_sum, cpb_cost_max;
/* FIRST-PERSON OWN BODY (single player, "Player body" On): player 1's own multiplayer soldier, drawn a little behind his eye without head, arms
 * and hands (batch/bone cut made once from the bind pose, see cpb_fp_build), so looking down shows chest and legs that move with him. Fed by
 * nv2a_fpbody_feed (recomp_manual.c fp_body). Not used while a second player is on (the split screen draws only the other player's body). */
static uint32_t *cpb_fpgi[CPB_MAXB];
static uint32_t cpb_fpgi_n[CPB_MAXB];
static uint32_t *cpb_lowgi[CPB_MAXB];             /* crouched / prone: the legs only (the torso lies at his camera there and filled the view) */
static uint32_t cpb_lowgi_n[CPB_MAXB];
static uint32_t *cpb_neargi[CPB_MAXB];            /* per frame: the kept list minus the triangles too near the camera (cpb_near_filter) */
static float *cpb_nearw[CPB_MAXB];
static float cpb_fp_wmin = 0.28f;                 /* RECOMP_FP_WMIN: triangles with a vertex nearer than this to his camera (along the view) are not drawn */
static float cpb_fp_crouchback = 0.10f;           /* RECOMP_FP_CROUCHBACK: the body goes this much further back while crouched */
static unsigned cpb_near_in, cpb_near_out;
static double cpb_srch_max;                       /* worst motion search of the last 5 s (log) */
static float cpb_dbg_near;                       /* the view's near plane as the PV gives it: where clip z is 0 along the view axis */
static int cpb_fp_low = 1;                       /* RECOMP_FP_LOWBODY=0: no body at all while crouched or prone */
static int cpb_fp_ready;
static volatile LONG cpb_once;
static float cpb_fp_back = 0.2f;
static float cpb_fp_scale = 0.91f;                /* RECOMP_FP_SCALE: his body drawn smaller about the feet so the game's eye height (1.48 m) sits at the model's (1.62 m) */
static float cpb_fp_cutz = 0.90f;                 /* RECOMP_FP_CUTZ: bones whose mean height is above this fraction of the body are left out (0.90 = chest kept, only neck and head gone; 0.70 = pelvis and legs only) */
static double cpb_fp_t = -1e9;
static unsigned cpb_n_fpdraw;
/* The own body is drawn either at the first object draw of the frame (cpb_fp_pos 0: very early, before the world; ghost bodies were only ever seen
 * drawn beside a soldier, in the middle of the main pass) or at the weapon pass's BEGIN marker (1: the world is drawn, the weapon clear and the
 * HUD are still to come; the target, depth and clip are the ones the executor has right then). Mode 1 = first person (cut, scaled), 2 = the
 * third-person test (whole body, scaled, at his feet). The camera's eye comes from the game side: in third person the PV's eye is the pulled-back one. */
static int cpb_fp_mode, cpb_fp_pos = 1, cpb_fp_yawk;
static float cpb_fp_eyeh = 1.48f, cpb_fp_cam[3];
static double cpb_fp_cam_t = -1e9;
static int cpb_pend_ok, cpb_pend_mode, cpb_nomark;
static uint32_t cpb_pend_frame, cpb_last_marks;
static float cpb_pend_pv[16], cpb_pend_vp[4][4], cpb_pend_cc[192][4];
static Nv2aGpuProgram cpb_pend_pg;
static Nv2aGpuState cpb_pend_st;
static unsigned cpb_n_late, cpb_n_early, cpb_n_lost, cpb_n_tpown;
/* THIRD PERSON with no soldier on screen (his test 2026-12-18: the body still needed soldiers; object views never matched the pulled-back
 * camera): the camera is our own matrix (g_tp_view), so the body's view is made from it: pv = P . V, with the projection P learned from any
 * true view of his (P = pv . inv(V), the ring slot that fits a projection best = the render thread's lag) and scaled with the FOV */
static float cpb_tp_P[16], cpb_tp_fov, cpb_tp_err = -1.0f, cpb_tp_cc[192][4];
static int cpb_tp_lag = -1, cpb_tpsyn = 1;
static uint32_t cpb_tp_sf = 0xFFFFFFFFu, cpb_tp_done = 0xFFFFFFFFu;
static Nv2aGpuState cpb_tp_st;
static Nv2aGpuProgram cpb_base_pg;
static int cpb_base_pg_ok;
static unsigned cpb_n_tpcal, cpb_n_tpsyn, cpb_n_tptrue;
/* WHERE THE BODY IS DRAWN (his test 2026-12-18: the third-person body showed through everything). The weapon marker comes AFTER the game's
 * depth clear (found by the limbs work, dcr_border): drawn there it met an empty depth. Now it goes where the limbs and gibs go: at the border
 * between the solid world (20+ depth-writing draws) and the first blended draw, into the live depth; else just before the depth clear; the
 * marker only as the last fallback. RECOMP_HI_BORDER=0 = the old place. */
static int cpb_border_on = 1, cpb_in_flush;
static uint32_t cpb_bd_flip = 0xFFFFFFFFu, cpb_bd_wd_flip = 0xFFFFFFFFu, cpb_bd_wd_n;
static unsigned cpb_n_where[3];
static float cpb_dbg[4][3];                       /* the own body's projection: feet, belt, chest, and the view's pitch (x/w, y/w, w) */
static int cpb_wpnskip = 1;                      /* RECOMP_HI_WPNVIEW=1 lets the weapon pass give the own body its view again (old behaviour) */
static unsigned cpb_n_wpnview, cpb_n_viewok, cpb_n_vfix[4];
static float cpb_viewtol = 0.26f, cpb_dbg_vd;   /* rad: a view turned further than this from the game camera is not his (RECOMP_HI_VIEWTOL degrees) */
static int cpb_base_src;                          /* the render state came from: 0 nothing yet, 1 a soldier of the main pass, 2 the arms of the weapon pass */

void nv2a_coopbody_player(int i, int on, float x, float y, float z, float yaw)
{
    if (i < 0 || i > 1)
        return;
    AcquireSRWLockExclusive(&cpb_lock);
    cpb_in[i].on = on;
    cpb_in[i].pos[0] = x; cpb_in[i].pos[1] = y; cpb_in[i].pos[2] = z;
    cpb_in[i].yaw = yaw;
    cpb_in[i].t = gh_now();
    ReleaseSRWLockExclusive(&cpb_lock);
}

static int cpb_read(FILE *f, void *p, size_t n)
{
    return fread(p, 1, n, f) == n;
}

/* First-person own body: which bones to leave out, from the bind pose (vertices in model space, z up, bone = palette row / 4):
 * the head and helmet (a bone whose vertices sit above 88% of the body's height) and the arms and hands (a bone at least 0.17 m from the
 * body's vertical axis and above 45% of its height). His own sleeves and hands are drawn by the game. Every triangle that has a vertex on
 * such a bone is dropped from the index list (no stretched spikes). Log [CPB] FP bone ... */
static void cpb_fp_build(void)
{
    float zmin = 1e30f, zmax = -1e30f, h, cx = 0.0f, cy = 0.0f;
    const char *ev;
    double bs[CPB_MAXB][CPB_ROWS / 4][4];
    int cnt[CPB_MAXB][CPB_ROWS / 4], b, r, nl = 0, cut[CPB_MAXB][CPB_ROWS / 4], lowcut[CPB_MAXB][CPB_ROWS / 4];
    uint32_t v, t;
    memset(bs, 0, sizeof bs);
    memset(cnt, 0, sizeof cnt);
    memset(cut, 0, sizeof cut);
    memset(lowcut, 0, sizeof lowcut);
    ev = getenv("RECOMP_FP_LOWBODY");
    if (ev && ev[0] == '0')
        cpb_fp_low = 0;
    ev = getenv("RECOMP_FP_SCALE");
    if (ev && ev[0] && atof(ev) > 0.3 && atof(ev) < 2.0)
        cpb_fp_scale = (float)atof(ev);
    ev = getenv("RECOMP_FP_CUTZ");
    if (ev && ev[0] && atof(ev) > 0.2 && atof(ev) < 1.5)
        cpb_fp_cutz = (float)atof(ev);
    ev = getenv("RECOMP_FP_WMIN");
    if (ev && ev[0] && atof(ev) >= 0.0 && atof(ev) < 2.0)
        cpb_fp_wmin = (float)atof(ev);
    ev = getenv("RECOMP_FP_CROUCHBACK");
    if (ev && ev[0] && atof(ev) > -1.0 && atof(ev) < 1.0)
        cpb_fp_crouchback = (float)atof(ev);
    fprintf(stderr, "[CPB] FP: triangles nearer than %.2f m to his camera are not drawn, crouched the body goes %.2f m further back, prone no body\n",
            (double)cpb_fp_wmin, (double)cpb_fp_crouchback);
    ev = getenv("RECOMP_FP_DRAWPOS");
    if (ev && ev[0])
        cpb_fp_pos = ev[0] != '0';
    fprintf(stderr, "[CPB] FP body scale %.2f, bones above %.0f%% of the height left out, drawn at %s\n", (double)cpb_fp_scale,
            100.0 * (double)cpb_fp_cutz, cpb_fp_pos ? "the weapon pass begin marker" : "the first object draw");
    for (b = 0; b < cpb_nb; b++)
        for (v = 0; v < cpb_b[b].vin_n; v++) {
            const float *p = cpb_b[b].vin + ((size_t)v * cpb_b[b].nused + cpb_b[b].slot[0]) * 4;
            if (p[2] < zmin) zmin = p[2];
            if (p[2] > zmax) zmax = p[2];
        }
    h = zmax - zmin;
    if (h < 1.0f)
        return;
    for (b = 0; b < cpb_nb; b++)
        for (v = 0; v < cpb_b[b].vin_n; v++) {
            const float *p = cpb_b[b].vin + ((size_t)v * cpb_b[b].nused + cpb_b[b].slot[0]) * 4;
            if (p[2] - zmin >= 0.12f * h && p[2] - zmin <= 0.42f * h) {      /* the legs give the body's axis */
                cx += p[0]; cy += p[1]; nl++;
            }
        }
    if (nl < 10)
        return;
    cx /= (float)nl; cy /= (float)nl;
    for (b = 0; b < cpb_nb; b++)
        for (v = 0; v < cpb_b[b].vin_n; v++) {
            const float *p = cpb_b[b].vin + ((size_t)v * cpb_b[b].nused + cpb_b[b].slot[0]) * 4;
            const float *bi = cpb_b[b].vin + ((size_t)v * cpb_b[b].nused + cpb_b[b].slot[4]) * 4;
            int row = (int)(bi[0] + 96.5f) >> 2;
            if (row < 0 || row >= CPB_ROWS / 4)
                continue;
            bs[b][row][0] += p[0]; bs[b][row][1] += p[1]; bs[b][row][2] += p[2] - zmin;
            cnt[b][row]++;
        }
    for (b = 0; b < cpb_nb; b++)
        for (r = 0; r < CPB_ROWS / 4; r++) {
            double n = cnt[b][r], mx, my, mz, rr;
            if (n <= 0)
                continue;
            mx = bs[b][r][0] / n; my = bs[b][r][1] / n; mz = bs[b][r][2] / n;
            rr = sqrt((mx - cx) * (mx - cx) + (my - cy) * (my - cy));
            cut[b][r] = mz > (double)cpb_fp_cutz * h || (mz > 0.45 * h && rr > 0.17);
            lowcut[b][r] = mz > 0.45 * h;                                  /* crouched / prone: legs only (thigh bones sit at 41-42%) */
            fprintf(stderr, "[CPB] FP bone batch %d row %d: %d verts, mean %.2f %.2f z %.2f (%.0f%% of %.2f m), r %.2f -> %s\n", b, r * 4, cnt[b][r], mx, my,
                    mz, 100.0 * mz / h, (double)h, rr, cut[b][r] ? "HIDE" : "keep");
        }
    for (b = 0; b < cpb_nb; b++) {
        const CpbBatch *bt = &cpb_b[b];
        uint32_t n = 0, nlo = 0;
        cpb_fpgi[b] = (uint32_t *)malloc((size_t)bt->gi_n * 4);
        cpb_lowgi[b] = (uint32_t *)malloc((size_t)bt->gi_n * 4);
        cpb_neargi[b] = (uint32_t *)malloc((size_t)bt->gi_n * 4);
        cpb_nearw[b] = (float *)malloc((size_t)bt->vin_n * 4);
        if (!cpb_fpgi[b] || !cpb_lowgi[b] || !cpb_neargi[b] || !cpb_nearw[b])
            return;
        for (t = 0; t + 2 < bt->gi_n; t += 3) {
            int hid = 0, lohid = 0, k;
            for (k = 0; k < 3; k++) {
                uint32_t vi = bt->gi[t + (uint32_t)k];
                const float *bi;
                int row;
                if (vi >= bt->vin_n) { hid = lohid = 1; break; }
                bi = bt->vin + ((size_t)vi * bt->nused + bt->slot[4]) * 4;
                row = (int)(bi[0] + 96.5f) >> 2;
                if (row < 0 || row >= CPB_ROWS / 4) {
                    hid = lohid = 1;
                    continue;
                }
                if (cut[b][row])
                    hid = 1;
                if (lowcut[b][row])
                    lohid = 1;
            }
            if (!hid) {
                cpb_fpgi[b][n++] = bt->gi[t]; cpb_fpgi[b][n++] = bt->gi[t + 1]; cpb_fpgi[b][n++] = bt->gi[t + 2];
            }
            if (!lohid) {
                cpb_lowgi[b][nlo++] = bt->gi[t]; cpb_lowgi[b][nlo++] = bt->gi[t + 1]; cpb_lowgi[b][nlo++] = bt->gi[t + 2];
            }
        }
        cpb_fpgi_n[b] = n;
        cpb_lowgi_n[b] = nlo;
        fprintf(stderr, "[CPB] FP batch %d: %u of %u indices kept standing, %u crouched / prone (legs)\n", b, (unsigned)n, (unsigned)bt->gi_n, (unsigned)nlo);
    }
    cpb_fp_ready = 1;
}

/* POSE CONTINUITY for the motion search. The search used to score only speed, stance and turning, so at the end of a stretch (or on a switch)
 * it landed on any stretch with the right speed, at any phase of the stride: the legs jumped and a 0.2 s fade could not hide it ("the walk
 * plays like a video that ends and restarts"). Per sample the legs' bones are posed here once: where the centroid of each bone's bind vertices
 * (thigh, shin, foot of both legs) stands relative to the pelvis. A candidate is scored by how far these positions and their speeds are from the
 * pose that plays now, so the search picks the same phase of the stride. */
#define CPB_PFB 6
static const int cpb_pf_rows[CPB_PFB] = { 36, 40, 44, 52, 60, 64 };
static float *cpb_pf;                              /* cpb_ns x CPB_PFB x 3 */
static unsigned char *cpb_leftn;
static void cpb_pf_build(void)
{
    double sum[CPB_PFB + 1][3], n[CPB_PFB + 1];
    float cen[CPB_PFB + 1][3];
    uint32_t v, s;
    int i, j, ok = 1;
    const CpbBatch *bt = &cpb_b[0];
    cpb_leftn = (unsigned char *)malloc(cpb_ns);        /* samples a stretch still has after each one (capped at 255), so a search does not walk them */
    if (cpb_leftn) {
        for (s = cpb_ns; s-- > 0; )
            cpb_leftn[s] = s + 1 < cpb_ns && cpb_feat[(size_t)(s + 1) * 5 + 4] == 0.0f ? (unsigned char)(cpb_leftn[s + 1] < 255 ? cpb_leftn[s + 1] + 1 : 255) : 0;
    }
    memset(sum, 0, sizeof sum);
    memset(n, 0, sizeof n);
    for (v = 0; v < bt->vin_n; v++) {
        const float *pp = bt->vin + ((size_t)v * bt->nused + bt->slot[0]) * 4;
        const float *bi = bt->vin + ((size_t)v * bt->nused + bt->slot[4]) * 4;
        int row = (int)(bi[0] + 96.5f);
        for (i = 0; i <= CPB_PFB; i++)
            if (row == (i == CPB_PFB ? 0 : cpb_pf_rows[i])) {
                sum[i][0] += pp[0]; sum[i][1] += pp[1]; sum[i][2] += pp[2];
                n[i] += 1.0;
            }
    }
    for (i = 0; i <= CPB_PFB; i++) {
        if (n[i] < 1.0)
            ok = 0;
        else
            for (j = 0; j < 3; j++)
                cen[i][j] = (float)(sum[i][j] / n[i]);
    }
    cpb_pf = ok ? (float *)malloc((size_t)cpb_ns * CPB_PFB * 12) : NULL;
    if (!cpb_pf) {
        fprintf(stderr, "[CPB] pose continuity: leg bones not found, the motion search stays without it\n");
        return;
    }
    for (s = 0; s < cpb_ns; s++) {
        const float *P = cpb_pal + ((size_t)s * (size_t)cpb_nb) * CPB_ROWS * 4;
        float root[3];
        for (i = CPB_PFB; i >= 0; i--) {
            int row = i == CPB_PFB ? 0 : cpb_pf_rows[i];
            float o[3];
            for (j = 0; j < 3; j++) {
                const float *m = P + (size_t)(row + j) * 4;
                o[j] = m[0] * cen[i][0] + m[1] * cen[i][1] + m[2] * cen[i][2] + m[3];
            }
            if (i == CPB_PFB)
                memcpy(root, o, sizeof root);
            else
                for (j = 0; j < 3; j++)
                    cpb_pf[((size_t)s * CPB_PFB + (size_t)i) * 3 + (size_t)j] = o[j] - root[j];
        }
    }
    fprintf(stderr, "[CPB] pose continuity: %d leg bones per sample for %u samples\n", CPB_PFB, (unsigned)cpb_ns);
}

static void hib_load(void);
static void hib_log(void);
static void mpa_load(void);
static float g_hib_camyaw;                       /* own body: the camera's heading at the last draw (rad, model convention) */
static double g_hib_camyaw_t = -10.0;
static void cpb_load(void)
{
    const char *e = getenv("RECOMP_COOP_BODY");
    FILE *f;
    char magic[4];
    uint32_t hd[5], i, k;
    cpb_state = -1;
    if (e && e[0] == '0')
        return;
    f = fopen("mods\\recomp\\coopbody\\body.bin", "rb");
    if (!f) {
        fprintf(stderr, "[CPB] no mods\\recomp\\coopbody\\body.bin: the co-op players have no body\n");
        return;
    }
    if (!cpb_read(f, magic, 4) || memcmp(magic, "CPB1", 4) || !cpb_read(f, hd, 20)) goto bad;
    memcpy(&cpb_rate, &hd[3], 4);
    cpb_nb = (int)hd[0];
    cpb_nt = (int)hd[1];
    cpb_ns = hd[2];
    if (cpb_nb < 1 || cpb_nb > CPB_MAXB || cpb_nt < 1 || cpb_nt > CPB_MAXT || cpb_ns < 2 || hd[4] != CPB_ROWS || cpb_rate <= 0.0f) goto bad;
    for (i = 0; i < (uint32_t)cpb_nt; i++) {
        CpbTex *t = &cpb_t[i];
        uint64_t th;
        uint32_t nz[2], total = 0, dims[16][2];
        if (!cpb_read(f, &th, 8) || !cpb_read(f, nz, 8) || nz[0] < 1 || nz[0] > 16) goto bad;
        t->nlv = nz[0];
        if (!cpb_read(f, dims, 8 * t->nlv)) goto bad;
        for (k = 0; k < t->nlv; k++) {
            t->lv_off[k] = total;
            t->lv_w[k] = dims[k][0];
            t->lv_h[k] = dims[k][1];
            total += dims[k][0] * dims[k][1];
        }
        t->argb = (uint32_t *)malloc((size_t)total * 4);
        if (!t->argb || !cpb_read(f, t->argb, (size_t)total * 4)) goto bad;
    }
    for (i = 0; i < (uint32_t)cpb_nb; i++) {
        CpbBatch *b = &cpb_b[i];
        uint32_t w4[3], w2[2];
        if (!cpb_read(f, &b->hash, 8) || !cpb_read(f, w4, 12) || !cpb_read(f, b->slot, 64) || !cpb_read(f, w2, 8)) goto bad;
        b->vin_n = w4[0]; b->nused = w4[1]; b->gi_n = w4[2]; b->tex = w2[0]; b->nins = w2[1];
        if (b->nused < 1 || b->nused > 16 || b->nins < 1 || b->nins > 64 || b->tex >= (uint32_t)cpb_nt || !b->vin_n || !b->gi_n) goto bad;
        b->vin = (float *)malloc((size_t)b->vin_n * b->nused * 16);
        b->gi = (uint32_t *)malloc((size_t)b->gi_n * 4);
        if (!b->vin || !b->gi || !cpb_read(f, b->prog, (size_t)b->nins * 16) || !cpb_read(f, b->consts, sizeof b->consts)
            || !cpb_read(f, b->vin, (size_t)b->vin_n * b->nused * 16) || !cpb_read(f, b->gi, (size_t)b->gi_n * 4)) goto bad;
    }
    cpb_feat = (float *)malloc((size_t)cpb_ns * 5 * 4);
    cpb_pal = (float *)malloc((size_t)cpb_ns * cpb_nb * CPB_ROWS * 16);
    if (!cpb_feat || !cpb_pal || !cpb_read(f, cpb_feat, (size_t)cpb_ns * 5 * 4) || !cpb_read(f, cpb_pal, (size_t)cpb_ns * cpb_nb * CPB_ROWS * 16)) goto bad;
    {   /* optional: the poses a still player holds (stand, crouch, prone) */
        char tg[4];
        uint32_t id[3];
        cpb_idle[0] = cpb_idle[1] = cpb_idle[2] = 0xFFFFFFFFu;
        if (cpb_read(f, tg, 4) && !memcmp(tg, "IDL1", 4) && cpb_read(f, id, 12))
            for (k = 0; k < 3; k++)
                cpb_idle[k] = id[k] < cpb_ns ? id[k] : 0xFFFFFFFFu;
    }
    fclose(f);
    cpb_fp_build();
    cpb_pf_build();
    hib_load();
    mpa_load();
    cpb_state = 1;
    fprintf(stderr, "[CPB] co-op body loaded: %d batches, %d textures, %u poses (%.0f s at %.0f a second), held still poses %d %d %d\n", cpb_nb,
            cpb_nt, cpb_ns, cpb_ns / (double)cpb_rate, (double)cpb_rate, (int)cpb_idle[0], (int)cpb_idle[1], (int)cpb_idle[2]);
    return;
bad:
    fclose(f);
    fprintf(stderr, "[CPB] mods\\recomp\\coopbody\\body.bin is damaged or of another version: the co-op players have no body\n");
}

/* the body file is read once, by whichever thread asks first (the game thread feeds, the render thread draws) */
static void cpb_ensure(void)
{
    if (cpb_state == 0 && !InterlockedExchange(&cpb_once, 1))
        cpb_load();
}

/* First-person own body, called by the game every frame of the gameplay camera with the player's feet, heading (+0x110) and the shift back
 * from the eye. Returns 0 when this body cannot be used (no body file / RECOMP_COOP_BODY=0): the caller then keeps the old borrowed-soldier body. */
int nv2a_fpbody_feed(float x, float y, float z, float yaw, float back, int mode, float eyeh, const float *cam)
{
    cpb_ensure();
    if (cpb_state < 0)
        return 0;
    nv2a_coopbody_player(0, 1, x, y, z, yaw + (float)cpb_fp_yawk * 1.5707963f);
    cpb_fp_back = back;
    cpb_fp_mode = mode;
    cpb_fp_eyeh = eyeh;
    if (cam) {
        cpb_fp_cam[0] = cam[0]; cpb_fp_cam[1] = cam[1]; cpb_fp_cam[2] = cam[2];
        cpb_fp_cam_t = gh_now();
    }
    cpb_fp_t = gh_now();
    return 1;
}

/* dev keys (Numpad 0: where the body is drawn, Numpad /: turn it by 90 degrees if the model's forward axis was guessed wrong) */
int nv2a_fpbody_pos_toggle(void)
{
    cpb_fp_pos = !cpb_fp_pos;
    fprintf(stderr, "[CPB] own body drawn at %s\n", cpb_fp_pos ? "the weapon pass begin marker (after the world)" : "the first object draw of the frame (early)");
    return cpb_fp_pos;
}

void nv2a_fpbody_yawk_next(void)
{
    cpb_fp_yawk = (cpb_fp_yawk + 1) & 3;
    fprintf(stderr, "[CPB] own body turned by %d x 90 degrees\n", cpb_fp_yawk);
}

static const float *cpb_smp(uint32_t s, int b)
{
    return cpb_pal + ((size_t)s * cpb_nb + b) * CPB_ROWS * 4;
}

static int cpb_segstart(uint32_t s)
{
    return cpb_feat[(size_t)s * 5 + 4] != 0.0f;
}

/* the pose of fractional sample x (between x and x+1 unless the next one starts another stretch) into out[b] */
static void cpb_pose_at(double x, float out[CPB_MAXB][CPB_ROWS][4])
{
    uint32_t s = (uint32_t)x, s1;
    float w;
    int b, r;
    if (s >= cpb_ns) s = cpb_ns - 1;
    s1 = s + 1 < cpb_ns && !cpb_segstart(s + 1) ? s + 1 : s;
    w = (float)(x - (double)s);
    for (b = 0; b < cpb_nb; b++) {
        const float *p0 = cpb_smp(s, b), *p1 = cpb_smp(s1, b);
        for (r = 0; r < CPB_ROWS * 4; r++)
            (&out[b][0][0])[r] = p0[r] + (p1[r] - p0[r]) * w;
    }
}

static float cpb_cost(uint32_t s, const float q[4])
{
    const float *f = cpb_feat + (size_t)s * 5;
    float a = f[0] - q[0], b = f[1] - q[1], c = f[2] - q[2], d = f[3] - q[3];
    return a * a + b * b + 6.0f * c * c + 0.04f * d * d;
}

/* the legs' bone speeds at sample s (metres a second, relative to the pelvis; zero at a stretch's last sample) */
static void cpb_pf_vel(uint32_t s, float v[CPB_PFB * 3])
{
    const float *a = cpb_pf + (size_t)s * CPB_PFB * 3;
    int i;
    if (s + 1 < cpb_ns && !cpb_segstart(s + 1)) {
        const float *b = a + CPB_PFB * 3;
        for (i = 0; i < CPB_PFB * 3; i++)
            v[i] = (b[i] - a[i]) * cpb_rate;
    } else
        for (i = 0; i < CPB_PFB * 3; i++)
            v[i] = 0.0f;
}

/* how far the legs of sample s are from the legs now (cp = their positions, cv = their speeds): a stride phase mismatch costs about as much as 1-2 m/s of speed */
static float cpb_pcost(uint32_t s, const float cp[CPB_PFB * 3], const float cv[CPB_PFB * 3])
{
    const float *a = cpb_pf + (size_t)s * CPB_PFB * 3;
    float v[CPB_PFB * 3], dp = 0.0f, dv = 0.0f;
    int i;
    cpb_pf_vel(s, v);
    for (i = 0; i < CPB_PFB * 3; i++) {
        float d = a[i] - cp[i], e = v[i] - cv[i];
        dp += d * d;
        dv += e * e;
    }
    return 100.0f * dp + 1.0f * dv;                 /* tuned offline on the recorded poses: a steady walk then loops at the same stride phase (leg jump ~1 mm) */
}

/* how many samples the stretch of s still has after it (capped) */
static int cpb_left(uint32_t s, int cap)
{
    int n = 0;
    while (n < cap && s + 1 < cpb_ns && !cpb_segstart(s + 1)) {
        s++;
        n++;
    }
    return n;
}

/* ---- the multiplayer avatar's own locomotion clips (mods\recomp\fpbody\mpanim.bin, tools\mpbody\export_mpanim.py), 2026-12-16 ----
 * The recorded body.bin has few, short walks (his test: walk right slides, walk left crouches, the walk does not loop, crouch and
 * prone slide). The MP soldier's own clips loop: stance x idle / forward / back (prone also left / right), playback speed from the
 * player's speed; a sideways walk plays forward or back with the legs turned towards the move (as the MP avatar does).
 * Each clip frame = the 19 bones' 3x4 rows (S * G * invBind, the same object space as body.bin). RECOMP_MP_ANIM=0 off. */
#define MPA_MAXC 32
#define MPA_NB 19
static const unsigned char mpa_row[MPA_NB][2] = { {0,0},{0,4},{0,8},{0,12},{0,16},{0,20},{1,0},{0,24},{0,28},{0,32},{1,4},
    {0,36},{0,40},{0,44},{0,48},{0,52},{0,60},{0,64},{0,68} };
static int mpa_n, mpa_on, mpa_upper = 1;
static float mpa_upyaw = 0.0f, mpa_maxyaw = 1.4f;
static struct { uint32_t stance, dir, n; float speed, rate; float *f; } mpa_c[MPA_MAXC];

static int mpa_face = 1, mpa_idleface = 1;

/* turn bone row m (3x4, row-major) by a radians about the vertical through (cx, cy) */
static void mpa_rot(float *m, float a, float cx, float cy)
{
    float cs = cosf(a), sn = sinf(a);
    int j;
    for (j = 0; j < 4; j++) {
        float x = m[j], y = m[4 + j];
        if (j == 3) { x -= cx; y -= cy; }
        m[j] = cs * x - sn * y + (j == 3 ? cx : 0.0f);
        m[4 + j] = sn * x + cs * y + (j == 3 ? cy : 0.0f);
    }
}

/* The MP clips carry the rifle stance in the hips: the pelvis is turned right (walk -23, jog -38, stand idle -70, kneel -45 deg),
 * so a right walk (legs turned a further -80) twisted the hips past -100 and into the camera, a left walk only to +57 (his test
 * 2026-12-16), and the jog (sprint) showed the hips sideways. Bake it out at load: the pelvis and the legs each turned back by their
 * own mean heading, so they point where he walks; the chest is the recorded rifle hold and is not touched. */
static void mpa_face_clip(int c)
{
    int n = (int)mpa_c[c].n, i, k;
    double sp = 0.0, sl = 0.0;
    float ap, al;
    static const unsigned char legs[] = { 11, 12, 13, 14, 15, 16, 17, 18 };
    for (i = 0; i < n; i++) {
        const float *f = mpa_c[c].f + (size_t)i * MPA_NB * 12;
        sp += atan2f(f[4], f[0]);
        sl += 0.5 * (atan2f(f[11 * 12 + 4], f[11 * 12]) + atan2f(f[15 * 12 + 4], f[15 * 12]));
    }
    ap = -(float)(sp / n);
    al = -(float)(sl / n);
    for (i = 0; i < n; i++) {
        float *f = mpa_c[c].f + (size_t)i * MPA_NB * 12;
        float cx = f[2] * 0.96f + f[3], cy = f[6] * 0.96f + f[7];
        mpa_rot(f, ap, cx, cy);
        for (k = 0; k < (int)sizeof legs; k++)
            mpa_rot(f + legs[k] * 12, al, cx, cy);
    }
    fprintf(stderr, "[MPA] clip %d (stance %u dir %u): pelvis turned %+.1f deg, legs %+.1f deg to face the walk\n", c, mpa_c[c].stance, mpa_c[c].dir,
            (double)ap * 57.29578, (double)al * 57.29578);
}

static void mpa_load(void)
{
    const char *e = getenv("RECOMP_MP_ANIM");
    FILE *f;
    char magic[4];
    uint32_t hd[2], i;
    mpa_on = 0;
    if (e && e[0] == '0')
        return;
    if ((e = getenv("RECOMP_MP_UPPER")) && e[0] == '0') mpa_upper = 0;
    if ((e = getenv("RECOMP_MP_FACE")) && e[0] == '0') mpa_face = 0;
    if ((e = getenv("RECOMP_MP_IDLEFACE")) && e[0] == '0') mpa_idleface = 0;
    if ((e = getenv("RECOMP_MP_UPYAW")) && e[0] && atof(e) >= 0.0 && atof(e) <= 1.0) mpa_upyaw = (float)atof(e);
    if ((e = getenv("RECOMP_MP_MAXYAW")) && e[0] && atof(e) >= 0.0 && atof(e) <= 120.0) mpa_maxyaw = (float)(atof(e) * 3.14159265 / 180.0);
    f = fopen("mods\\recomp\\fpbody\\mpanim.bin", "rb");
    if (!f)
        return;
    if (!cpb_read(f, magic, 4) || memcmp(magic, "MPA1", 4) || !cpb_read(f, hd, 8) || hd[0] > MPA_MAXC || hd[1] != MPA_NB) goto bad;
    for (i = 0; i < hd[0]; i++) {
        uint32_t h[5];
        if (!cpb_read(f, h, 20) || h[3] == 0 || h[3] > 4096) goto bad;
        mpa_c[i].stance = h[0]; mpa_c[i].dir = h[1]; memcpy(&mpa_c[i].speed, &h[2], 4); mpa_c[i].n = h[3]; memcpy(&mpa_c[i].rate, &h[4], 4);
        mpa_c[i].f = (float *)malloc((size_t)h[3] * MPA_NB * 12 * 4);
        if (!mpa_c[i].f || !cpb_read(f, mpa_c[i].f, h[3] * MPA_NB * 12 * 4)) goto bad;
        mpa_n = (int)i + 1;
        if (mpa_c[i].dir == 0 ? mpa_idleface : mpa_face)
            mpa_face_clip((int)i);
    }
    fclose(f);
    mpa_on = mpa_n > 0;
    fprintf(stderr, "[MPA] multiplayer clips loaded: %d (own body walks, crouch-walks and crawls by them)\n", mpa_n);
    return;
bad:
    fclose(f);
    mpa_n = 0;
    fprintf(stderr, "[MPA] mods\\recomp\\fpbody\\mpanim.bin is damaged: the recorded poses are used\n");
}

/* the clip for stance st, direction dir (1 fwd 2 back 3 right 4 left, 0 idle) nearest in speed to v; -1 none */
static int mpa_pick(int st, int dir, float v)
{
    int i, best = -1;
    float bd = 1e30f;
    for (i = 0; i < mpa_n; i++) {
        float d;
        if ((int)mpa_c[i].stance != st || (int)mpa_c[i].dir != dir)
            continue;
        d = fabsf(logf((v > 0.05f ? v : 0.05f) / (mpa_c[i].speed > 0.05f ? mpa_c[i].speed : 0.05f)));
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

/* clip c at phase ph (0..1, loops), w = weight: add into the 19 bones' rows o (MPA_NB x 12) */
static void mpa_sample(int c, float ph, float w, float *o)
{
    float x = ph * (float)mpa_c[c].n, u;
    int a, b, k;
    a = (int)x;
    u = x - (float)a;
    a %= (int)mpa_c[c].n;
    if (a < 0) a += (int)mpa_c[c].n;
    b = (a + 1) % (int)mpa_c[c].n;
    {
        const float *p0 = mpa_c[c].f + (size_t)a * MPA_NB * 12, *p1 = mpa_c[c].f + (size_t)b * MPA_NB * 12;
        for (k = 0; k < MPA_NB * 12; k++)
            o[k] += w * (p0[k] + (p1[k] - p0[k]) * u);
    }
}

/* ---- THIRD PERSON, the weapon hold (2026-12-18): bones 1..10 and the weapon socket from the multiplayer soldier's own holds (mods\recomp\fpbody\
 * holds.bin, tools\mpbody\export_holds.py): type 0 rifle / SMG, 1 side magazine (Sten, MP28), 2 bazooka, 3 pistol (one hand); relaxed and on the sights.
 * The barrel is +y in every one; the upper body is then turned about the lower spine so the barrel looks where the camera looks. The game side says
 * which type, if he aims and the camera's pitch. RECOMP_THIRD_HOLD=0 = the old recorded rifle hold (no weapon in the hand). */
volatile int g_tp_wtype, g_tp_aimpose;
volatile float g_tp_pitch;
static struct { uint32_t type, st, aim, n; float rate; float *f; } tph_c[32];
static int tph_n = -1;
#include "tp_hold.h"
volatile float g_tp_hold[TPH_NV];                    /* his own hold of this weapon (recomp_manual.c, holds_edit.txt of the hold editor), and whether there is one */
volatile int g_tp_hold_on;
static float tph_joint[30 * 12];
static int tph_fingers;
typedef struct {
    int type, aim, edited;
    float hold[TPH_NV], adj[6];
} CoopHold;
static CoopHold coop_hold_in[2], coop_hold[2];
static float coop_pitch[2];
static int coop_pose;
void nv2a_coop_hold(int slot, int type, int aim, const float *hold, const float *adj)
{
    CoopHold *h = &coop_hold_in[slot == 1];
    AcquireSRWLockExclusive(&cpb_lock);
    h->type = type;
    h->aim = aim;
    h->edited = hold != NULL;
    if (hold) memcpy(h->hold, hold, sizeof h->hold);
    memcpy(h->adj, adj, sizeof h->adj);
    ReleaseSRWLockExclusive(&cpb_lock);
}
/* Render thread selects the actor before updating or drawing his pose. */
static struct {
    int have;
    float cur[144], sock[12], fr[360];
    double t, sock_t, fr_t;
} tp_pose[2];
#define tph_have tp_pose[tp_slot].have
#define tph_cur tp_pose[tp_slot].cur
#define tph_sock tp_pose[tp_slot].sock
#define tph_fr tp_pose[tp_slot].fr
#define tph_t tp_pose[tp_slot].t
#define tph_sock_t tp_pose[tp_slot].sock_t
#define tph_fr_t tp_pose[tp_slot].fr_t
#define TP_TYPE (coop_pose ? coop_hold[tp_slot].type : g_tp_wtype)
#define TP_AIM (coop_pose ? coop_hold[tp_slot].aim : g_tp_aimpose)
#define TP_EDITED (coop_pose ? coop_hold[tp_slot].edited : g_tp_hold_on)
#include "tp_action.h"

static void tph_load(void)
{
    const char *e = getenv("RECOMP_THIRD_HOLD");
    char magic[4];
    uint32_t n, i;
    FILE *f;
    tph_n = 0;
    if (e && e[0] == '0')
        return;
    f = fopen("mods\\recomp\\fpbody\\holds.bin", "rb");
    if (!f) {
        fprintf(stderr, "[TPGUN] mods\\recomp\\fpbody\\holds.bin not found: the old hold, no weapon in the hand\n");
        return;
    }
    if (cpb_read(f, magic, 4) && !memcmp(magic, "MPH1", 4) && cpb_read(f, &n, 4) && n <= 32)
        for (i = 0; i < n; i++) {
            uint32_t h[4];
            float rate;
            if (!cpb_read(f, h, 16) || !cpb_read(f, &rate, 4) || !h[3] || h[3] > 4096 || !(tph_c[i].f = (float *)malloc((size_t)h[3] * 576)))
                break;
            if (!cpb_read(f, tph_c[i].f, h[3] * 576))
                break;
            tph_c[i].type = h[0]; tph_c[i].st = h[1]; tph_c[i].aim = h[2]; tph_c[i].n = h[3]; tph_c[i].rate = rate;
            tph_n = (int)i + 1;
        }
    fclose(f);
    fprintf(stderr, "[TPGUN] %d multiplayer weapon holds loaded\n", tph_n);
}

static int tph_on(void)
{
    if (tph_n < 0)
        tph_load();
    return tph_n > 0 && (coop_pose || (cpb_fp_mode == 2 && gh_now() - cpb_fp_t < 1.0));
}

/* put the hold on rows (19 bones x 12, the pelvis and the legs are there already) */
static void tph_apply(float *rows, int stance)
{
    static const float th[3] = { 0.0f, -0.02591f, 1.15477f };
    double now = gh_now();
    float dt = (float)(now - tph_t), k, pel[3], tgt[12 * 12], piv[3], b[3], d[3], v[3], c, R[9], p;
    int i, j, a, best = -1, bs = 1 << 30, type = TP_TYPE, aim = TP_AIM != 0;
    for (i = 0; i < tph_n; i++) {
        int s = ((int)tph_c[i].st != stance) * 100 + ((int)tph_c[i].type != type) * 10 + ((int)tph_c[i].aim != aim);
        if (s < bs) { bs = s; best = i; }
    }
    if (best < 0)
        return;
    {
        double x = now * tph_c[best].rate;
        uint32_t n = tph_c[best].n, i0 = (uint32_t)fmod(x, (double)n), i1 = (i0 + 1) % n;
        float u = (float)(x - floor(x));
        const float *f0 = tph_c[best].f + (size_t)i0 * 144, *f1 = tph_c[best].f + (size_t)i1 * 144;
        for (i = 0; i < 144; i++)
            tgt[i] = f0[i] + (f1[i] - f0[i]) * u;
    }
    for (a = 0; a < 3; a++)
        pel[a] = tgt[a * 4 + 2] * 0.96f + tgt[a * 4 + 3];
    for (i = 1; i < 12; i++)
        for (a = 0; a < 3; a++)
            tgt[i * 12 + a * 4 + 3] -= pel[a];
    k = !tph_have || dt > 0.5f ? 1.0f : 1.0f - expf(-dt / 0.07f);
    for (i = 12; i < 144; i++)
        tph_cur[i] = k >= 1.0f ? tgt[i] : tph_cur[i] + (tgt[i] - tph_cur[i]) * k;
    tph_have = 1;
    tph_t = now;
    memcpy(tgt + 12, tph_cur + 12, 132 * 4);
    for (a = 0; a < 3; a++) {
        b[a] = tgt[11 * 12 + a * 4 + 1];                 /* the hold's barrel: the turn below stays the same while an action moves the gun */
        pel[a] = rows[a * 4 + 2] * 0.96f + rows[a * 4 + 3];
    }
    tpa_upper(tgt, now);                                 /* fire, reload, melee ... over the hold */
    for (i = 1; i < 12; i++)
        for (a = 0; a < 3; a++)
            tgt[i * 12 + a * 4 + 3] += pel[a];
    /* the turn barrel -> look direction, about the spine joint */
    p = coop_pose ? coop_pitch[tp_slot] : g_tp_pitch;
    if (p > (stance == 2 ? 0.35f : 0.95f)) p = stance == 2 ? 0.35f : 0.95f;
    if (p < (stance == 2 ? -0.20f : -0.95f)) p = stance == 2 ? -0.20f : -0.95f;
    for (a = 0; a < 3; a++) {
        piv[a] = tgt[12 + a * 4] * th[0] + tgt[12 + a * 4 + 1] * th[1] + tgt[12 + a * 4 + 2] * th[2] + tgt[12 + a * 4 + 3];
    }
    c = sqrtf(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    if (!(c > 0.1f))
        return;
    b[0] /= c; b[1] /= c; b[2] /= c;
    d[0] = 0.0f; d[1] = cosf(p); d[2] = sinf(p);
    v[0] = b[1] * d[2] - b[2] * d[1]; v[1] = b[2] * d[0] - b[0] * d[2]; v[2] = b[0] * d[1] - b[1] * d[0];
    c = b[0] * d[0] + b[1] * d[1] + b[2] * d[2];
    if (c > -0.5f) {
        float q = 1.0f / (1.0f + c);
        R[0] = c + q * v[0] * v[0];    R[1] = q * v[0] * v[1] - v[2]; R[2] = q * v[0] * v[2] + v[1];
        R[3] = q * v[0] * v[1] + v[2]; R[4] = c + q * v[1] * v[1];    R[5] = q * v[1] * v[2] - v[0];
        R[6] = q * v[0] * v[2] - v[1]; R[7] = q * v[1] * v[2] + v[0]; R[8] = c + q * v[2] * v[2];
        for (i = 1; i < 12; i++) {
            float m[12];
            memcpy(m, tgt + i * 12, 48);
            for (a = 0; a < 3; a++)
                m[a * 4 + 3] -= piv[a];
            for (a = 0; a < 3; a++)
                for (j = 0; j < 4; j++)
                    tgt[i * 12 + a * 4 + j] = R[a * 3] * m[j] + R[a * 3 + 1] * m[4 + j] + R[a * 3 + 2] * m[8 + j] + (j == 3 ? piv[a] : 0.0f);
        }
    }
    if (TP_EDITED || tpa_low > 0.0f) {                /* hands, elbows, fingers and the gun as he set them for this weapon */
        float hv[TPH_NV];
        for (i = 0; i < TPH_NV; i++)
            hv[i] = TP_EDITED ? (coop_pose ? coop_hold[tp_slot].hold[i] : g_tp_hold[i]) : 0.0f;
        hv[1] -= 6.0f * tpa_low;                         /* changing the weapon: the old one goes down, the new one comes up */
        hv[2] -= 12.0f * tpa_low;
        hv[4] -= 50.0f * tpa_low;
        tp_hold_apply(tgt, hv, tph_fingers && TP_EDITED ? tph_joint : NULL, tph_fr);
        if (tph_fingers && TP_EDITED)
            tph_fr_t = now;
    }
    memcpy(rows + 12, tgt + 12, 10 * 48);
    memcpy(tph_sock, tgt + 11 * 12, 48);
    tph_sock_t = now;
}

/* the pose of p by the MP clips; q = forward / right speed in the body's frame */
static void mpa_update(CpbPl *p, const float q[4], double dt, int stance)
{
    float v = sqrtf(q[0] * q[0] + q[1] * q[1]), yaw_t = 0.0f, rows[MPA_NB * 12], rate;
    float chest = atan2f(p->pose[0][5][0], p->pose[0][4][0]);       /* the held rifle pose turns the chest right (stand -69, crouch -57 deg) */
    int dir = 0, c, k, b, tp = tph_on();        /* third person: the weapon's own hold */
    if (tp && tph_have)
        chest = atan2f(tph_cur[12 + 4], tph_cur[12]);
    if (v >= 0.35f) {
        float a = atan2f(q[1], q[0]);                       /* 0 forward, +pi/2 right */
        if (stance == 2) {
            dir = fabsf(a) <= 0.785f ? 1 : fabsf(a) >= 2.356f ? 2 : a > 0.0f ? 3 : 4;
        } else if (a <= 1.75f && a >= (p->mclip >= 0 && p->mclip < mpa_n && mpa_c[p->mclip].dir == 2 ? -1.03f : -1.31f)) {
            /* forward clip, the legs turned to the move. To the LEFT only up to ~67 deg (+-8 against flicker): the chest is turned right, so legs
             * turned 80 left twisted the waist by 149 deg (his video 2026-12-18). A left walk = the backward clip with the legs turned right. */
            dir = 1;
            yaw_t = -a;
        } else {                                             /* backward clip, the legs turned the other way */
            dir = 2;
            yaw_t = -(a > 0.0f ? a - 3.14159265f : a + 3.14159265f);
        }
    }
    c = mpa_pick(stance, dir, v);
    if (c < 0) c = mpa_pick(stance, 0, 0.0f);
    if (c < 0) return;
    if (p->mclip < 0 || p->mclip >= mpa_n) { p->mclip = c; p->mph = 0.0f; p->mfrom = -1; p->mfade = 0.0f; }
    if (c != p->mclip) {                                     /* cross-fade 0.2 s; the stride phase carries over */
        p->mfrom = p->mclip;
        p->mfph = p->mph;
        p->mfade = 0.2f;
        p->mclip = c;
    }
    if (tp)
        tpa_tick(gh_now(), stance, v);
    /* the leg turn follows the move direction smoothly (~4 rad/s) */
    if (tp && dir == 0 && tpa_n > 0)
        tpa_turn(coop_pose ? p->yaw : g_hib_camyaw, &p->myaw, 1, stance, (float)dt);     /* standing: the feet stay, then step round */
    else {
        float d, mx = (float)dt * 4.0f;
        if (yaw_t > mpa_maxyaw) yaw_t = mpa_maxyaw;
        if (yaw_t < -mpa_maxyaw) yaw_t = -mpa_maxyaw;
        d = yaw_t - p->myaw;
        p->myaw += d > mx ? mx : d < -mx ? -mx : d;
        if (tp)
            tpa_turn(coop_pose ? p->yaw : g_hib_camyaw, &p->myaw, 0, stance, (float)dt);
    }
    rate = 1.0f;
    if (mpa_c[c].dir != 0 && mpa_c[c].speed > 0.05f) {
        rate = v / mpa_c[c].speed;
        if (rate < 0.5f) rate = 0.5f;
        if (rate > 2.0f) rate = 2.0f;
    }
    p->mph += (float)dt * rate * mpa_c[c].rate / (float)mpa_c[c].n;
    p->mph -= floorf(p->mph);
    memset(rows, 0, sizeof rows);
    if (p->mfade > 0.0f && p->mfrom >= 0) {
        float w = p->mfade / 0.2f;
        p->mfph += (float)dt * rate * mpa_c[p->mfrom].rate / (float)mpa_c[p->mfrom].n;
        p->mfph -= floorf(p->mfph);
        mpa_sample(p->mfrom, p->mfph, w, rows);
        mpa_sample(c, p->mph, 1.0f - w, rows);
        p->mfade -= (float)dt;
    } else
        mpa_sample(c, p->mph, 1.0f, rows);
    if (tp)
        tpa_legs(rows, gh_now());                        /* jump, stance change, turning step, melee */
    /* legs + pelvis turned about the vertical through the pelvis. The pelvis stays within ~70 deg of the chest; what is left of the turn is
     * taken by each leg at its own hip joint, so the twist is shared by the waist and the hips. */
    if (fabsf(p->myaw) > 1e-3f) {
        static const float hipx[2] = { -0.0998f, 0.0998f };  /* hip joints in bind space (MP skeleton JO_hip_L / _R): y 0.0458, z 0.9099 */
        float cx = rows[2] * 0.96f + rows[3], cy = rows[6] * 0.96f + rows[7], yp = p->myaw, rest;   /* pelvis joint: bind (0, 0, 0.96) */
        if (mpa_upper && stance != 2) {
            if (yp > chest + 1.22f) yp = chest + 1.22f;
            if (yp < chest - 1.22f) yp = chest - 1.22f;
        }
        rest = p->myaw - yp;
        mpa_rot(rows, yp, cx, cy);
        for (k = 11; k < MPA_NB; k++)
            mpa_rot(rows + k * 12, yp, cx, cy);
        if (fabsf(rest) > 1e-3f)
            for (b = 0; b < 2; b++) {
                const float *t = rows + (11 + b * 4) * 12;
                float hx = t[0] * hipx[b] + t[1] * 0.0458f + t[2] * 0.9099f + t[3], hy = t[4] * hipx[b] + t[5] * 0.0458f + t[6] * 0.9099f + t[7];
                for (k = 0; k < 4; k++)
                    mpa_rot(rows + (11 + b * 4 + k) * 12, rest, hx, hy);
            }
    }
    /* upper body (spine, head, arms, hands: bones 1..10) = the game's own recorded rifle hold of this stance (p->pose holds it
     * here, from cpb_pose_at), carried along by the clip's pelvis position: the MP clips' arms belong to other weapons (his test:
     * "upper body broken"). RECOMP_MP_UPPER=0: the clips' own upper body. */
    if (mpa_upper && tp) {
        tph_apply(rows, stance);
    } else if (mpa_upper) {
        const float *ip = p->pose[0][0];
        float dx = (rows[2] * 0.96f + rows[3]) - (ip[2] * 0.96f + ip[3]);
        float dy = (rows[6] * 0.96f + rows[7]) - (ip[6] * 0.96f + ip[7]);
        float dz = (rows[10] * 0.96f + rows[11]) - (ip[10] * 0.96f + ip[11]);
        for (b = 1; b <= 10; b++) {
            const float *src = p->pose[mpa_row[b][0] < cpb_nb ? mpa_row[b][0] : 0][mpa_row[b][1]];
            float *m = rows + b * 12;
            memcpy(m, src, 48);
            m[3] += dx; m[7] += dy; m[11] += dz;
        }
        /* a sideways walk: the chest turns half as far as the legs (his test: the full twist at the waist looked broken) */
        if (fabsf(p->myaw) > 1e-3f) {
            float cx = rows[2] * 0.96f + rows[3], cy = rows[6] * 0.96f + rows[7];
            float a = p->myaw * mpa_upyaw, cs = cosf(a), sn = sinf(a);
            for (b = 1; b <= 10; b++) {
                float *m = rows + b * 12;
                int j;
                for (j = 0; j < 4; j++) {
                    float x = m[j], y = m[4 + j];
                    if (j == 3) { x -= cx; y -= cy; }
                    m[j] = cs * x - sn * y + (j == 3 ? cx : 0.0f);
                    m[4 + j] = sn * x + cs * y + (j == 3 ? cy : 0.0f);
                }
            }
        }
    }
    for (b = 0; b < MPA_NB; b++) {
        int bt = mpa_row[b][0], r = mpa_row[b][1];
        if (bt < cpb_nb)
            memcpy(p->pose[bt][r], rows + b * 12, 48);
        if (b == 2 && cpb_nb > 2)                            /* the head batch carries the head bone in its row 0 */
            memcpy(p->pose[2][0], rows + b * 12, 48);
    }
}

static void cpb_player_update(CpbPl *p, double now)
{
    float q[4], fx, fy, rx, ry, cur_c;
    double dt = p->last > 0.0 ? now - p->last : 0.0;
    uint32_t s, best = 0, bestp = 0;
    float bc = 1e30f, bplain = 1e30f;
    int force = 0, stance, ending = 0, fresh = 0;
    if (dt > 0.1) dt = 0.1;
    p->last = now;
    /* features of the player now */
    {
        float yw = !coop_pose && p == &cpb_pl[0] && now - g_hib_camyaw_t < 0.5 ? g_hib_camyaw : p->yaw;   /* his own body: the camera's heading (sprint turns the game's body yaw) */
        fx = -sinf(yw); fy = cosf(yw);
        rx = cosf(yw); ry = sinf(yw);
    }
    q[0] = p->vel[0] * fx + p->vel[1] * fy;
    q[1] = p->vel[0] * rx + p->vel[1] * ry;
    {
        /* campaign eye above the feet (his 2nd test 2026-12-07): standing 1.48, crouched ~0.73, prone ~0.31 */
        float eh = now - p->eyeh_t < 1.0 ? p->eyeh : 1.6f;
        stance = eh > 1.15f ? 0 : eh > 0.52f ? 1 : 2;
        p->stance = stance;
        q[2] = stance == 0 ? 1.66f : stance == 1 ? 1.15f : 0.5f;
    }
    q[3] = p->yawr;
    if (mpa_on) {                                   /* the MP clips: the other rows (unused by the skin) from the held pose */
        if (!p->started) { p->started = 1; p->mclip = -1; p->myaw = 0.0f; }
        cpb_pose_at(cpb_idle[stance] != 0xFFFFFFFFu ? cpb_idle[stance] : 0, p->pose);
        mpa_update(p, q, dt, stance);
        return;
    }
    /* a still player HOLDS his stance's pose (the recorded still stretches carry P2's aim sweeps, scope and reloads) */
    if (p->started && q[0] * q[0] + q[1] * q[1] < 0.35f * 0.35f && fabsf(q[3]) < 0.8f && cpb_idle[stance] != 0xFFFFFFFFu) {
        if (p->idle != 1 + stance) {
            p->from = p->cur < cpb_ns ? p->cur : cpb_ns - 1;
            p->fade = CPB_FADE;
            p->cur = cpb_idle[stance];
            p->idle = 1 + stance;
        } else if (p->fade > 0.0) {
            p->fade -= dt;
            p->from += dt * cpb_rate;
        }
        goto pose;
    }
    if (p->idle) {                      /* moving again: a fresh search, faded from the held pose */
        p->idle = 0;
        p->from = p->cur;
        p->fade = CPB_FADE;
        p->next_search = 0.0;
    }
    if (!p->started) {
        p->started = 1;
        force = 1;
        fresh = 1;
    } else {
        p->cur += dt * cpb_rate;
        if (p->fade > 0.0) {
            p->fade -= dt;
            p->from += dt * cpb_rate;
        }
        s = (uint32_t)p->cur;
        if (s + 1 >= cpb_ns || cpb_segstart(s + 1))
            force = 1;
        else if (cpb_pf && cpb_left(s, 6) < 6)         /* the stretch is about to end: leave it for the same stride phase of another one, while it still plays */
            ending = 1;
    }
    if (force || ending || now >= p->next_search) {
        float cp[CPB_PFB * 3], cv[CPB_PFB * 3];
        int need = cpb_pf ? 16 : 8;
        double ts = gh_now();
        p->next_search = now + 0.1;
        if (cpb_pf) {
            uint32_t sc = p->cur < (double)cpb_ns ? (uint32_t)p->cur : cpb_ns - 1;
            memcpy(cp, cpb_pf + (size_t)sc * CPB_PFB * 3, sizeof cp);
            cpb_pf_vel(sc, cv);
        }
        for (s = 0; s < cpb_ns; s += 1) {
            float c;
            if (cpb_leftn ? cpb_leftn[s] < need : cpb_left(s, need) < need)
                continue;
            c = cpb_cost(s, q);
            if (c < bplain) {
                bplain = c;
                bestp = s;
            }
            if (cpb_pf && !fresh)
                c += cpb_pcost(s, cp, cv);
            if (c < bc) {
                bc = c;
                best = s;
            }
        }
        ts = gh_now() - ts;
        if (ts > cpb_srch_max)
            cpb_srch_max = ts;
        cur_c = force || ending ? 1e30f : cpb_cost((uint32_t)p->cur, q);
        if (cpb_pf && !fresh && !(bc < cur_c - 0.15f) && cur_c > 3.0f && bplain < cur_c - 0.15f) {   /* the playing stretch is far off (another direction) and no candidate is near its stride phase: go anyway, the fade covers it */
            bc = bplain;
            best = bestp;
        }
        if (bc < 1e29f && (force || ending || (bc < cur_c - 0.15f && fabs((double)best - p->cur) > 10.0))) {
            if (p->started && !force) {
                p->from = p->cur;
                p->fade = CPB_FADE;
            } else if (force && dt > 0.0) {             /* the stretch ended: fade from its last pose */
                p->from = p->cur < cpb_ns ? p->cur : cpb_ns - 1;
                p->fade = CPB_FADE;
            }
            p->cur = best;
        }
    }
pose:
    if (p->cur >= cpb_ns) p->cur = cpb_ns - 1;
    cpb_pose_at(p->cur, p->pose);
    if (p->fade > 0.0) {
        static float fp[CPB_MAXB][CPB_ROWS][4];
        float w = (float)(p->fade / CPB_FADE);
        int b, r;
        if (p->from >= cpb_ns) p->from = cpb_ns - 1;
        cpb_pose_at(p->from, fp);
        for (b = 0; b < cpb_nb; b++)
            for (r = 0; r < CPB_ROWS * 4; r++)
                (&p->pose[b][0][0])[r] += ((&fp[b][0][0])[r] - (&p->pose[b][0][0])[r]) * w;
    }
}

static void cpb_frame_begin(void)
{
    static double last_log;
    double now = gh_now();
    int i;
    for (i = 0; i < 2; i++) {
        CpbPl *p = &cpb_pl[i];
        int on;
        float pos[3], yaw;
        double t;
        AcquireSRWLockShared(&cpb_lock);
        /* the feed comes from player 1's look update, which can pause while nobody touches anything (his test: a still
         * soldier vanished after a while and came back on the first move): 3 s grace, then off */
        on = cpb_in[i].on && now - cpb_in[i].t < 3.0;
        coop_pose = cpb_in[1].on && now - cpb_in[1].t < 3.0;
        coop_hold[i] = coop_hold_in[i];
        memcpy(pos, cpb_in[i].pos, sizeof pos);
        yaw = cpb_in[i].yaw;
        t = cpb_in[i].t;
        ReleaseSRWLockShared(&cpb_lock);
        if (on != p->on) {
            static unsigned nlog;
            if (nlog < 40) {
                nlog++;
                fprintf(stderr, "[CPB] player %d body %s (last feed %.2f s ago)\n", i + 1, on ? "on" : "OFF", now - t);
            }
        }
        p->on = on;
        if (!on) {
            p->have_prev = 0;
            continue;
        }
        if (t != p->t_in) {                          /* a new game frame: velocity and turn rate */
            if (p->have_prev && t - p->t_in > 1e-4) {
                double dtn = t - p->t_in;
                float vx = (pos[0] - p->pos[0]) / (float)dtn, vy = (pos[1] - p->pos[1]) / (float)dtn;
                float dy = yaw - p->yaw, k = (float)(dtn / 0.15);
                while (dy > 3.14159265f) dy -= 6.2831853f;
                while (dy < -3.14159265f) dy += 6.2831853f;
                if (k > 1.0f) k = 1.0f;
                if (vx * vx + vy * vy > 100.0f)       /* a teleport */
                    vx = vy = 0.0f;
                p->vel[0] += (vx - p->vel[0]) * k;
                p->vel[1] += (vy - p->vel[1]) * k;
                p->yawr += (dy / (float)dtn - p->yawr) * k;
            } else {
                p->vel[0] = p->vel[1] = p->yawr = 0.0f;
            }
            p->have_prev = 1;
            p->t_in = t;
            memcpy(p->pos, pos, sizeof pos);
            p->yaw = yaw;
        }
        if (i == 0 && cpb_fp_mode && now - cpb_fp_t < 1.0)   /* his own body turns with the camera as a whole: no turning steps for a mouse swing */
            p->yawr = 0.0f;
        tp_slot = i;
        cpb_player_update(p, now);
    }
    if (now - last_log > 5.0 && (cpb_pl[0].on || cpb_pl[1].on)) {
        last_log = now;
        fprintf(stderr, "[CPB] drawn %u | views %u, PV from a body %u / from objects %u, no owner %u, culled %u, no soldier state yet %u | same program as the game's soldiers %d | "
                "p1 pose %.0f eye h %.2f | p2 pose %.0f eye h %.2f speed %.2f | "
                "eye in another target %u | own body draws %u | p1 held pose %d p2 %d | CPU %.3f ms avg %.3f worst\n",
                cpb_n_draw, cpb_n_views, cpb_n_pvskin, cpb_n_pvobj, cpb_n_noowner, cpb_n_cull, cpb_n_nobase, cpb_prog_same,
                cpb_pl[0].cur, (double)cpb_pl[0].eyeh, cpb_pl[1].cur, (double)cpb_pl[1].eyeh,
                (double)sqrtf(cpb_pl[1].vel[0] * cpb_pl[1].vel[0] + cpb_pl[1].vel[1] * cpb_pl[1].vel[1]),
                cpb_n_othertgt, cpb_n_fpdraw, cpb_pl[0].idle - 1, cpb_pl[1].idle - 1,
                cpb_n_draw ? cpb_cost_sum * 1000.0 / cpb_n_draw : 0.0, cpb_cost_max * 1000.0);
        if (cpb_fp_mode && now - cpb_fp_t < 1.0)
            fprintf(stderr, "[CPB] OWN BODY mode %s, drawn %s | at the weapon marker %u, at the first object %u, lost (no marker) %u, markers so far %u | render state from %s | "
                    "eye h %.2f | projection x/w y/w w: feet %.2f %.2f %.2f, belt %.2f %.2f %.2f, chest %.2f %.2f %.2f | view pitch %.0f deg down\n",
                    cpb_fp_mode == 2 ? "THIRD-PERSON TEST (whole body)" : "first person (no head, arms, chest)", cpb_fp_pos ? "late" : "early", cpb_n_late, cpb_n_early,
                    cpb_n_lost, (unsigned)g_wpn_marks, cpb_base_src == 1 ? "a soldier" : cpb_base_src == 2 ? "the arms" : "NOTHING YET",
                    (double)cpb_fp_eyeh, (double)cpb_dbg[0][0], (double)cpb_dbg[0][1], (double)cpb_dbg[0][2], (double)cpb_dbg[1][0], (double)cpb_dbg[1][1],
                    (double)cpb_dbg[1][2], (double)cpb_dbg[2][0], (double)cpb_dbg[2][1], (double)cpb_dbg[2][2], (double)cpb_dbg[3][0]);
        if (cpb_fp_mode == 1 && now - cpb_fp_t < 1.0)
            fprintf(stderr, "[CPB] FP near filter: %u of %u triangles drawn over 5 s (wmin %.2f), view near plane about %.3f m, stance %d\n", cpb_near_out, cpb_near_in,
                    (double)cpb_fp_wmin, (double)cpb_dbg_near, cpb_pl[0].stance);
        fprintf(stderr, "[CPB] motion search worst %.3f ms (5 s)\n", cpb_srch_max * 1000.0);
        hib_log();
        cpb_srch_max = 0.0;
        cpb_near_in = cpb_near_out = 0;
        cpb_n_late = cpb_n_early = cpb_n_lost = 0;
        cpb_n_draw = cpb_n_pvskin = cpb_n_pvobj = cpb_n_noowner = cpb_n_cull = cpb_n_nobase = cpb_n_views = 0;
        cpb_n_othertgt = cpb_n_fpdraw = 0;
        cpb_cost_sum = cpb_cost_max = 0.0;
    }
}

/* the eye of a projection x view matrix: the point where clip x, y and w are 0 */
static float cpb_det3(const float m[9])
{
    return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
}

static int cpb_eye(const float pv[16], float e[3])
{
    static const int rows[3] = { 0, 1, 3 };
    float m[9], r[3], det;
    int i, j, k;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++)
            m[i * 3 + j] = pv[rows[i] * 4 + j];
        r[i] = -pv[rows[i] * 4 + 3];
    }
    det = cpb_det3(m);
    if (fabsf(det) < 1e-9f)
        return 0;
    for (k = 0; k < 3; k++) {                                       /* Cramer: column k replaced by r */
        float mk[9];
        memcpy(mk, m, sizeof mk);
        for (i = 0; i < 3; i++)
            mk[i * 3 + k] = r[i];
        e[k] = cpb_det3(mk) / det;
    }
    return 1;
}

/* His own body in first person: the triangles with a vertex nearer to the camera than cpb_fp_wmin (clip w = distance along the view) are dropped,
 * so the chest or belt that lies at the eye never reaches the near plane (stretched spikes, a huge polygon). The skinning is rigid (one bone's
 * 3 rows per vertex), so the vertex is posed here as the vertex program does it. Returns the kept index count (into cpb_neargi[b]). */
static uint32_t cpb_near_filter(int b, const float pose[CPB_ROWS][4], const float K[16], const uint32_t *gi, uint32_t gi_n)
{
    const CpbBatch *bt = &cpb_b[b];
    uint32_t v, t, n = 0;
    if (!cpb_neargi[b] || !cpb_nearw[b] || gi_n > bt->gi_n)
        return 0;
    for (v = 0; v < bt->vin_n; v++) {
        const float *pp = bt->vin + ((size_t)v * bt->nused + bt->slot[0]) * 4;
        const float *bi = bt->vin + ((size_t)v * bt->nused + bt->slot[4]) * 4;
        int row = (int)(bi[0] + 96.5f);
        float mx, my, mz;
        if (row < 0 || row + 2 >= CPB_ROWS) {
            cpb_nearw[b][v] = -1.0f;
            continue;
        }
        mx = pose[row][0] * pp[0] + pose[row][1] * pp[1] + pose[row][2] * pp[2] + pose[row][3];
        my = pose[row + 1][0] * pp[0] + pose[row + 1][1] * pp[1] + pose[row + 1][2] * pp[2] + pose[row + 1][3];
        mz = pose[row + 2][0] * pp[0] + pose[row + 2][1] * pp[1] + pose[row + 2][2] * pp[2] + pose[row + 2][3];
        cpb_nearw[b][v] = K[12] * mx + K[13] * my + K[14] * mz + K[15];
    }
    for (t = 0; t + 2 < gi_n; t += 3) {
        uint32_t a = gi[t], b1 = gi[t + 1], c1 = gi[t + 2];
        if (a >= bt->vin_n || b1 >= bt->vin_n || c1 >= bt->vin_n)
            continue;
        if (cpb_nearw[b][a] < cpb_fp_wmin || cpb_nearw[b][b1] < cpb_fp_wmin || cpb_nearw[b][c1] < cpb_fp_wmin)
            continue;
        cpb_neargi[b][n++] = a; cpb_neargi[b][n++] = b1; cpb_neargi[b][n++] = c1;
    }
    cpb_near_in += gi_n / 3;
    cpb_near_out += n / 3;
    return n;
}

/* HIGH-POLY OWN BODY (first person / the third-person test): mods\recomp\fpbody\soldier.hib (tools\mpbody\export_hib.py, from his Blender
 * file: the high-detail soldier bound to the American's 19 bones). Played by the SAME pose as the multiplayer body (p->pose: each bone is a
 * (body.bin batch, palette row) of it), skinned here on the CPU with up to 3 bones per vertex into object space, then drawn through batch 0's
 * recorded vertex program with bone row 0 set to the identity (so the program adds nothing). In first person the head/helmet and the arms
 * (the game draws its own) are left out, the body is placed so its eyes stay HIB_BACK behind the camera (the recorded aim pose leans the
 * head 0.3 m ahead of the pelvis: anchored at the feet the camera sat inside the chest), and triangles facing away from the camera are dropped
 * here (the renderer culls nothing: the inside of the shirt and the neck hole showed). RECOMP_HI_BODY=0: the multiplayer body as before.
 * RECOMP_HI_BACK (0.10), RECOMP_HI_ARMS=1 keeps the arms, RECOMP_HI_CULL=0 no back-face drop, RECOMP_HI_WMIN (0.12). Log [HIB]. */
#define HIB_SLOT0 1034u
#define HIB_MAXT 8
#define HIB_MAXBONE 24
static int hib_state;                               /* 0 not loaded, 1 ready, -1 none */
static uint32_t hib_nv, hib_ni, hib_nt, hib_nbone, hib_eyebone;
static float hib_eye[3];
static uint32_t hib_bone[HIB_MAXBONE][2];
static CpbTex hib_t[HIB_MAXT];
static uint32_t hib_grp[HIB_MAXT][4];               /* first index, index count, first vertex, vertex count (indices relative to it) */
static float hib_dbg_eyez, hib_dbg_feetz;
static float *hib_v;                                /* nv x 11: pos 3, nrm 3, uv 2, w 3 */
static unsigned char *hib_vb, *hib_part;            /* nv x 4 bones, ni/3 parts */
static signed char *hib_wind;                       /* per triangle: +1 / -1 so that the cross product points out of the body */
static uint32_t *hib_gi, *hib_out;
static float *hib_vin, *hib_pw;                     /* the posed vertices in batch 0's layout (5 slots), their clip w */
static float hib_back = 0.10f, hib_wmin = 0.12f;
static int hib_arms, hib_cull = 1, hib_center = 1;
static float hib_side = 0.0f, hib_up = 0.0f, hib_tint[3] = { 0.68f, 0.72f, 0.70f };
static int hib_camyaw = 1;
static float hib_pitchskip = 3.0f;                  /* degrees of view pitch change between two draws above which the body is not drawn (0 = never skip) */
static unsigned hib_n_pskip;
static int hib_anchor = 1;                          /* 1: sideways under the camera eye (not the feet) */
static float hib_dbg_lat;
static float hib_back0 = 0.10f, hib_side0, hib_up0;   /* the launcher's values: Ctrl+End goes back to them */
/* F1 "Body forward / sideways / height" rows (recomp_settings.c, shown while Player body is on): centimetres, live; saved in the ini */
int hib_off_get(int axis)
{
    float v = axis == 0 ? hib_back : axis == 1 ? hib_side : hib_up;
    return (int)floorf(v * 100.0f + 0.5f);
}
void hib_off_set(int axis, int cm)
{
    float v = (float)cm * 0.01f;
    if (axis == 0) { if (cm < -50) cm = -50; if (cm > 50) cm = 50; hib_back = hib_back0 = (float)cm * 0.01f; }
    else if (axis == 1) { if (cm < -30) cm = -30; if (cm > 30) cm = 30; hib_side = hib_side0 = (float)cm * 0.01f; }
    else { if (cm < -30) cm = -30; if (cm > 30) cm = 30; hib_up = hib_up0 = (float)cm * 0.01f; }
    (void)v;
}
static float hib_dbg_yawd;                          /* largest |body yaw - camera yaw| since the last log (rad) */
extern void recomp_osd_show(const char *msg);

/* Keypad keys: move the own body against the first-person camera live (his request 2026-12-16: find the place,
 * then it becomes the default). 9/7 = forward/back (HI_BACK), 3/1 = side (HI_SIDE), +/- = height (HI_UP), 5 = reset. */
static void hib_keys(void)
{
#ifdef RECOMP_DEV_BUILD                             /* the settings rows Body back / sideways / height do this for the player */
    static double next;
    double now = gh_now();
    int k = 0;
    char msg[160];
    if (now < next)
        return;
    if (GetAsyncKeyState(VK_NUMPAD9) & 0x8000) { hib_back -= 0.01f; k = 1; }          /* keypad (NumLock on): 9 forward, 7 back, 3 right, 1 left, + up, - down, 5 reset */
    else if (GetAsyncKeyState(VK_NUMPAD7) & 0x8000) { hib_back += 0.01f; k = 1; }
    else if (GetAsyncKeyState(VK_NUMPAD3) & 0x8000) { hib_side += 0.01f; k = 1; }
    else if (GetAsyncKeyState(VK_NUMPAD1) & 0x8000) { hib_side -= 0.01f; k = 1; }
    else if (GetAsyncKeyState(VK_ADD) & 0x8000) { hib_up += 0.01f; k = 1; }
    else if (GetAsyncKeyState(VK_SUBTRACT) & 0x8000) { hib_up -= 0.01f; k = 1; }
    else if (GetAsyncKeyState(VK_NUMPAD5) & 0x8000) { hib_back = hib_back0; hib_side = hib_side0; hib_up = hib_up0; k = 1; }
    if (!k)
        return;
    next = now + 0.08;
    snprintf(msg, sizeof msg, "FP body: back %.2f  side %+.2f  height %+.2f m   (keypad 9/7 fwd/back, 3/1 side, +/- height, 5 reset)",
             (double)hib_back, (double)hib_side, (double)hib_up);
    recomp_osd_show(msg);
    fprintf(stderr, "[HIB] %s -> launcher: RECOMP_HI_BACK=%.2f RECOMP_HI_SIDE=%.2f RECOMP_HI_UP=%.2f\n", msg, (double)hib_back, (double)hib_side, (double)hib_up);
#endif
}
static unsigned hib_n_tri_in, hib_n_tri_out, hib_n_draw;
static double hib_cost_sum, hib_cost_max;

static void hib_load_fingers(void);
static void hib_load(void)
{
    const char *e = getenv("RECOMP_HI_BODY");
    FILE *f;
    char magic[4];
    uint32_t hd[4], i, k, t;
    hib_state = -1;
    if (e && e[0] == '0')
        return;
    if ((e = getenv("RECOMP_HI_BACK")) && e[0] && atof(e) > -1.0 && atof(e) < 1.0) hib_back = (float)atof(e);
    if ((e = getenv("RECOMP_HI_WMIN")) && e[0] && atof(e) >= 0.0 && atof(e) < 2.0) hib_wmin = (float)atof(e);
    if ((e = getenv("RECOMP_HI_ARMS")) && e[0] == '1') hib_arms = 1;
    if ((e = getenv("RECOMP_HI_CULL")) && e[0] == '0') hib_cull = 0;
    if ((e = getenv("RECOMP_HI_CENTER")) && e[0] == '0') hib_center = 0;
    if ((e = getenv("RECOMP_HI_SIDE")) && e[0] && fabs(atof(e)) < 0.5) hib_side = (float)atof(e);
    if ((e = getenv("RECOMP_HI_UP")) && e[0] && fabs(atof(e)) < 0.5) hib_up = (float)atof(e);
    if ((e = getenv("RECOMP_HI_CAMYAW")) && e[0] == '0') hib_camyaw = 0;
    if ((e = getenv("RECOMP_HI_ANCHOR")) && e[0] == '0') hib_anchor = 0;
    if ((e = getenv("RECOMP_HI_WPNVIEW")) && e[0] == '1') cpb_wpnskip = 0;
    if ((e = getenv("RECOMP_HI_ARMLIGHT")) && e[0] == '0') hib_armlight = 0;
    if ((e = getenv("RECOMP_HI_FX")) && e[0] == '0') hib_fx = 0;
    if ((e = getenv("RECOMP_HI_TPSYN")) && e[0] == '0') cpb_tpsyn = 0;
    if ((e = getenv("RECOMP_HI_BORDER")) && e[0] == '0') cpb_border_on = 0;
    if ((e = getenv("RECOMP_HI_VIEWTOL")) && e[0] && atof(e) > 1.0 && atof(e) < 180.0) cpb_viewtol = (float)(atof(e) * 3.14159265 / 180.0);
    if ((e = getenv("RECOMP_HI_PITCHSKIP")) && e[0] && atof(e) >= 0.0 && atof(e) < 90.0) hib_pitchskip = (float)atof(e);
    hib_back0 = hib_back; hib_side0 = hib_side; hib_up0 = hib_up;
    if ((e = getenv("RECOMP_HI_TINT")) && e[0]) {
        float t[3];
        if (sscanf(e, "%f,%f,%f", &t[0], &t[1], &t[2]) == 3 && t[0] >= 0.0f && t[1] >= 0.0f && t[2] >= 0.0f && t[0] < 4.0f && t[1] < 4.0f && t[2] < 4.0f)
            memcpy(hib_tint, t, sizeof t);
    }
    f = fopen("mods\\recomp\\fpbody\\soldier.hib", "rb");
    if (!f) {
        fprintf(stderr, "[HIB] no mods\\recomp\\fpbody\\soldier.hib: the own body is the multiplayer soldier\n");
        return;
    }
    if (!cpb_read(f, magic, 4) || memcmp(magic, "HIB2", 4) || !cpb_read(f, hd, 16) || !cpb_read(f, hib_eye, 12) || !cpb_read(f, &hib_eyebone, 4)) goto bad;
    hib_nv = hd[0]; hib_ni = hd[1]; hib_nt = hd[2]; hib_nbone = hd[3];
    if (!hib_nv || hib_nv > 200000 || !hib_ni || hib_ni % 3 || hib_ni > 1500000 || !hib_nt || hib_nt > HIB_MAXT || !hib_nbone || hib_nbone > HIB_MAXBONE
        || hib_eyebone >= hib_nbone) goto bad;
    for (i = 0; i < hib_nbone; i++)
        if (!cpb_read(f, hib_bone[i], 8) || (int)hib_bone[i][0] >= cpb_nb || hib_bone[i][1] + 2 >= CPB_ROWS) goto bad;
    for (i = 0; i < hib_nt; i++) {
        CpbTex *tx = &hib_t[i];
        uint32_t total = 0, dims[16][2];
        if (!cpb_read(f, &tx->nlv, 4) || tx->nlv < 1 || tx->nlv > 16 || !cpb_read(f, dims, 8 * tx->nlv)) goto bad;
        for (k = 0; k < tx->nlv; k++) {
            if (dims[k][0] < 1 || dims[k][0] > 4096 || dims[k][1] < 1 || dims[k][1] > 4096) goto bad;
            tx->lv_off[k] = total; tx->lv_w[k] = dims[k][0]; tx->lv_h[k] = dims[k][1];
            total += dims[k][0] * dims[k][1];
        }
        tx->argb = (uint32_t *)malloc((size_t)total * 4);
        if (!tx->argb || !cpb_read(f, tx->argb, (size_t)total * 4)) goto bad;
        {   /* cloth tint (his test: the uniform came out bright yellow next to the game's own sleeve): olive / green textures only,
             * told by their average colour (green near red, blue below): skin, face and mouth stay as they are. RECOMP_HI_TINT=r,g,b */
            double sr = 0, sg = 0, sb = 0;
            uint32_t q, n0 = tx->lv_w[0] * tx->lv_h[0];
            for (q = 0; q < n0; q += 7) { uint32_t c = tx->argb[q]; sb += c & 255; sg += (c >> 8) & 255; sr += (c >> 16) & 255; }
            if (sr > 0 && sg / sr > 0.85 && sb < sg && (hib_tint[0] != 1.0f || hib_tint[1] != 1.0f || hib_tint[2] != 1.0f)) {
                for (q = 0; q < total; q++) {
                    uint32_t c = tx->argb[q];
                    int bb = (int)((c & 255) * hib_tint[2] + 0.5f), gg = (int)(((c >> 8) & 255) * hib_tint[1] + 0.5f), rr = (int)(((c >> 16) & 255) * hib_tint[0] + 0.5f);
                    if (bb > 255) bb = 255;
                    if (gg > 255) gg = 255;
                    if (rr > 255) rr = 255;
                    tx->argb[q] = (c & 0xFF000000u) | ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | (uint32_t)bb;
                }
                fprintf(stderr, "[HIB] texture %u tinted %.2f %.2f %.2f (cloth)\n", i, hib_tint[0], hib_tint[1], hib_tint[2]);
            }
        }
    }
    hib_v = (float *)malloc((size_t)hib_nv * 44);
    hib_vb = (unsigned char *)malloc((size_t)hib_nv * 4);
    hib_part = (unsigned char *)malloc(hib_ni / 3);
    hib_wind = (signed char *)malloc(hib_ni / 3);
    hib_gi = (uint32_t *)malloc((size_t)hib_ni * 4);
    hib_out = (uint32_t *)malloc((size_t)hib_ni * 4);
    hib_vin = (float *)malloc((size_t)hib_nv * 5 * 16);
    hib_pw = (float *)malloc((size_t)hib_nv * 4);
    if (!hib_v || !hib_vb || !hib_part || !hib_wind || !hib_gi || !hib_out || !hib_vin || !hib_pw) goto bad;
    for (i = 0; i < hib_nv; i++) {
        unsigned char rec[48];
        if (!cpb_read(f, rec, 48)) goto bad;
        memcpy(hib_v + (size_t)i * 11, rec, 44);
        memcpy(hib_vb + (size_t)i * 4, rec + 44, 4);
        for (k = 0; k < 3; k++)
            if (hib_vb[i * 4 + k] >= hib_nbone) goto bad;
    }
    for (i = 0; i < hib_nt; i++)
        if (!cpb_read(f, hib_grp[i], 16) || hib_grp[i][0] + hib_grp[i][1] > hib_ni || hib_grp[i][0] % 3 || hib_grp[i][1] % 3
            || hib_grp[i][2] + hib_grp[i][3] > hib_nv) goto bad;
    if (!cpb_read(f, hib_part, hib_ni / 3) || !cpb_read(f, hib_gi, (size_t)hib_ni * 4)) goto bad;
    fclose(f);
    for (i = 0; i < hib_nt; i++)                    /* indices are relative to their group's first vertex */
        for (t = hib_grp[i][0]; t < hib_grp[i][0] + hib_grp[i][1]; t++)
            if (hib_gi[t] >= hib_grp[i][3]) { hib_state = -1; fprintf(stderr, "[HIB] bad index\n"); return; }
    for (i = 0; i < hib_nt; i++)
    for (t = hib_grp[i][0] / 3; t < (hib_grp[i][0] + hib_grp[i][1]) / 3; t++) {   /* which way the triangle's corner order winds, against its vertex normals (bind pose) */
        const float *a, *b, *c;
        float u[3], v[3], n[3], s;
        uint32_t vf = hib_grp[i][2];
        a = hib_v + (size_t)(vf + hib_gi[t * 3]) * 11; b = hib_v + (size_t)(vf + hib_gi[t * 3 + 1]) * 11; c = hib_v + (size_t)(vf + hib_gi[t * 3 + 2]) * 11;
        for (k = 0; k < 3; k++) { u[k] = b[k] - a[k]; v[k] = c[k] - a[k]; }
        n[0] = u[1] * v[2] - u[2] * v[1]; n[1] = u[2] * v[0] - u[0] * v[2]; n[2] = u[0] * v[1] - u[1] * v[0];
        s = n[0] * (a[3] + b[3] + c[3]) + n[1] * (a[4] + b[4] + c[4]) + n[2] * (a[5] + b[5] + c[5]);
        hib_wind[t] = s >= 0.0f ? 1 : -1;
    }
    for (i = 0; i < hib_nv; i++) {                  /* the constant slots of batch 0's layout: uv, colour, bone index -96 = row 0 */
        float *o = hib_vin + (size_t)i * 20;
        const float *s = hib_v + (size_t)i * 11;
        o[3] = 1.0f;
        o[4] = s[6]; o[5] = s[7]; o[6] = 0.0f; o[7] = 1.0f;
        o[8] = o[9] = o[10] = 0.498f; o[11] = 1.0f;
        o[15] = 1.0f;
        o[16] = -96.0f; o[17] = 0.0f; o[18] = 0.0f; o[19] = 1.0f;
    }
    hib_load_fingers();
    hib_state = 1;
    fprintf(stderr, "[HIB] high-poly own body loaded: %u vertices, %u triangles, %u textures, %u bones; eyes kept %.2f m behind the camera, arms %s, back faces %s, near %.2f m\n",
            hib_nv, hib_ni / 3, hib_nt, hib_nbone, (double)hib_back, hib_arms ? "kept" : "left out", hib_cull ? "dropped" : "drawn", (double)hib_wmin);
    return;
bad:
    fclose(f);
    hib_state = -1;
    fprintf(stderr, "[HIB] mods\\recomp\\fpbody\\soldier.hib is damaged or of another version: the own body is the multiplayer soldier\n");
}

/* fingers.bin (tools\mpbody\hold_editor\build.py): new weights for soldier.hib's vertices with 30 finger bones (19..48), and the finger joints */
static void hib_load_fingers(void)
{
    FILE *f = fopen("mods\\recomp\\fpbody\\fingers.bin", "rb");
    char magic[4];
    uint32_t n, i, k;
    unsigned char *r;
    tph_fingers = 0;
    if (!f) {
        fprintf(stderr, "[HIB] no mods\\recomp\\fpbody\\fingers.bin: the fingers stay still\n");
        return;
    }
    if (hib_nbone == 19 && cpb_read(f, magic, 4) && !memcmp(magic, "FNG1", 4) && cpb_read(f, &n, 4) && n == hib_nv && (r = (unsigned char *)malloc((size_t)n * 16)) != NULL) {
        int ok = cpb_read(f, r, (size_t)n * 16) && cpb_read(f, tph_joint, sizeof tph_joint);
        for (i = 0; ok && i < n; i++)
            for (k = 0; k < 3; k++)
                if (r[i * 16 + k] >= 49)
                    ok = 0;
        for (i = 0; ok && i < n; i++) {
            memcpy(hib_vb + (size_t)i * 4, r + (size_t)i * 16, 4);
            memcpy(hib_v + (size_t)i * 11 + 8, r + (size_t)i * 16 + 4, 12);
        }
        free(r);
        tph_fingers = ok;
    }
    fclose(f);
    fprintf(stderr, tph_fingers ? "[HIB] finger bones loaded\n" : "[HIB] mods\\recomp\\fpbody\\fingers.bin does not fit soldier.hib: the fingers stay still\n");
}

/* bone i's 3x4 rows in the pose p (object space, bind -> pose) */
static const float (*hib_rows(const CpbPl *p, uint32_t i))[4]
{
    return (const float (*)[4])p->pose[hib_bone[i][0]][hib_bone[i][1]];
}

/* where the body's eyes are in object space in this pose */
static void hib_eye_posed(const CpbPl *p, float e[3])
{
    const float (*m)[4] = hib_rows(p, hib_eyebone);
    int k;
    for (k = 0; k < 3; k++)
        e[k] = m[k][0] * hib_eye[0] + m[k][1] * hib_eye[1] + m[k][2] * hib_eye[2] + m[k][3];
}

/* skin all vertices into hib_vin (pos slot 0, normal slot 3) and their clip w (K row 3) */
static void hib_skin(const CpbPl *p, const float K[16])
{
    uint32_t i;
    const float (*bone[49])[4];
    int fing = tph_fingers && tph_fr_t > 0.0 && gh_now() - tph_fr_t < 0.2;     /* no hold for this weapon, or first person: a finger follows its hand */
    for (i = 0; i < 49; i++)
        bone[i] = i < 19 ? hib_rows(p, i < hib_nbone ? i : 0) : fing ? (const float (*)[4])(tph_fr + (i - 19) * 12) : hib_rows(p, i < 34 ? 6 : 10);
    for (i = 0; i < hib_nv; i++) {
        const float *s = hib_v + (size_t)i * 11;
        const unsigned char *bb = hib_vb + (size_t)i * 4;
        float *o = hib_vin + (size_t)i * 20;
        float x = 0.0f, y = 0.0f, z = 0.0f, nx = 0.0f, ny = 0.0f, nz = 0.0f, l;
        int j;
        for (j = 0; j < 3; j++) {
            float w = s[8 + j];
            const float (*m)[4];
            if (w <= 0.0f)
                continue;
            m = bone[bb[j]];
            x += w * (m[0][0] * s[0] + m[0][1] * s[1] + m[0][2] * s[2] + m[0][3]);
            y += w * (m[1][0] * s[0] + m[1][1] * s[1] + m[1][2] * s[2] + m[1][3]);
            z += w * (m[2][0] * s[0] + m[2][1] * s[1] + m[2][2] * s[2] + m[2][3]);
            nx += w * (m[0][0] * s[3] + m[0][1] * s[4] + m[0][2] * s[5]);
            ny += w * (m[1][0] * s[3] + m[1][1] * s[4] + m[1][2] * s[5]);
            nz += w * (m[2][0] * s[3] + m[2][1] * s[4] + m[2][2] * s[5]);
        }
        l = sqrtf(nx * nx + ny * ny + nz * nz);
        if (l > 1e-8f) { nx /= l; ny /= l; nz /= l; }
        o[0] = x; o[1] = y; o[2] = z;
        o[12] = nx; o[13] = ny; o[14] = nz;
        hib_pw[i] = K[12] * x + K[13] * y + K[14] * z + K[15];
    }
}

/* draw the skinned body: per texture, the triangles kept (part, near, facing the camera) */
static void hib_draw(const float K[16], float gc[192][4], const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const CpbPl *p, int fp)
{
    static uint32_t ver;
    const CpbBatch *bt = &cpb_b[0];
    float eye[3];
    int have_eye = hib_cull && fp == 1 && cpb_eye(K, eye);     /* Keep both faces for complete bodies, including the partner's open shoulder seam. */
    uint32_t g, t;
    double t0 = gh_now(), dt;
    hib_skin(p, K);
    memcpy(gc[0], p->pose[0][0], 56 * 16);
    memcpy(gc[60], p->pose[0][60], 12 * 16);
    gc[0][0] = 1.0f; gc[0][1] = 0.0f; gc[0][2] = 0.0f; gc[0][3] = 0.0f;   /* bone row 0 = identity: the vertices are posed already */
    gc[1][0] = 0.0f; gc[1][1] = 1.0f; gc[1][2] = 0.0f; gc[1][3] = 0.0f;
    gc[2][0] = 0.0f; gc[2][1] = 0.0f; gc[2][2] = 1.0f; gc[2][3] = 0.0f;
    for (g = 0; g < hib_nt; g++) {
        Nv2aGpuState s2 = cpb_base_st;
        Nv2aGpuProgram g2 = *pg;
        uint32_t n = 0, vf = hib_grp[g][2];
        int k;
        /* Complete bodies use the original local indices without rebuilding them. */
        if (fp != 1) {
            n = hib_grp[g][1];
            hib_n_tri_in += n / 3;
        } else for (t = hib_grp[g][0] / 3; t < (hib_grp[g][0] + hib_grp[g][1]) / 3; t++) {
            uint32_t a = vf + hib_gi[t * 3], b = vf + hib_gi[t * 3 + 1], c = vf + hib_gi[t * 3 + 2];
            unsigned pt = hib_part[t];
            hib_n_tri_in++;
            if (fp == 1 && (pt == 1 || (pt == 2 && !hib_arms)))
                continue;
            if (fp == 1 && (hib_pw[a] < hib_wmin || hib_pw[b] < hib_wmin || hib_pw[c] < hib_wmin))
                continue;
            if (have_eye) {
                const float *A = hib_vin + (size_t)a * 20, *B = hib_vin + (size_t)b * 20, *C = hib_vin + (size_t)c * 20;
                float u0 = B[0] - A[0], u1 = B[1] - A[1], u2 = B[2] - A[2], v0 = C[0] - A[0], v1 = C[1] - A[1], v2 = C[2] - A[2];
                float n0 = u1 * v2 - u2 * v1, n1 = u2 * v0 - u0 * v2, n2 = u0 * v1 - u1 * v0;
                if ((n0 * (eye[0] - A[0]) + n1 * (eye[1] - A[1]) + n2 * (eye[2] - A[2])) * (float)hib_wind[t] <= 0.0f)
                    continue;
            }
            hib_out[n++] = a - vf; hib_out[n++] = b - vf; hib_out[n++] = c - vf;
        }
        hib_n_tri_out += n / 3;
        if (!n)
            continue;
        s2.prog = &cpb_base_rcp;
        s2.color = st->color;
        s2.zeta_va = st->zeta_va;
        s2.zscale = st->zscale;
        s2.clip_x = st->clip_x; s2.clip_y = st->clip_y; s2.clip_w = st->clip_w; s2.clip_h = st->clip_h;
        s2.trace = 0;
        s2.zpass = 0;
        s2.tex[0].valid = 1;
        s2.tex[0].from_surface = 0;
        s2.tex[0].slot = HIB_SLOT0 + g;
        s2.tex[0].version = 1;
        s2.tex[0].argb = hib_t[g].argb;
        s2.tex[0].levels = hib_t[g].nlv;
        s2.tex[0].lv_off = hib_t[g].lv_off;
        s2.tex[0].lv_w = hib_t[g].lv_w;
        s2.tex[0].lv_h = hib_t[g].lv_h;
        for (k = 1; k < 4; k++) {
            Nv2aGpuTexture *gt = &s2.tex[k];
            if (gt->valid && !gt->from_surface && (gt->slot >= TEXDEC_SLOTS || s_texdec_tab[gt->slot].version != gt->version
                                                   || s_texdec_tab[gt->slot].argb != gt->argb))
                gt->valid = 0;
        }
        g2.prog = (const uint32_t (*)[4])bt->prog;
        g2.prog_version = 0x7F00C0B0u;              /* the same program as batch 0 */
        g2.nins = bt->nins;
        g2.vin = (const float (*)[4])(hib_vin + (size_t)vf * 20);
        g2.nused = 5;
        memset(g2.slot, 0, sizeof g2.slot);
        for (k = 0; k < 5; k++)
            g2.slot[k] = (uint32_t)k;
        g2.consts = (const float (*)[4])gc;
        g2.const_version = 0xD8000000u + (++ver & 0x07FFFFFFu);
        g2.hud_k = 0.0f; g2.hud_ys = 0.0f; g2.hud_yo = 0.0f;
        g2.hand = 0; g2.weapon = 0; g2.chrain = 0; g2.parallax = 0;
        if (fp >= 1 && hib_fx) {                    /* his body takes what his hands take: rain wetness, blood, dust, snow and frost (the hands' own amounts) */
            g2.weapon = 1;
            g2.hand = 1;
        }
        nv2a_gpu_draw_program(&s2, &g2, hib_grp[g][3], fp == 1 ? hib_out : hib_gi + hib_grp[g][0], n);
    }
    hib_n_draw++;
    dt = gh_now() - t0;
    hib_cost_sum += dt;
    if (dt > hib_cost_max) hib_cost_max = dt;
}

static void hib_log(void)
{
    if (hib_state == 1 && hib_n_draw)
        fprintf(stderr, "[HIB] high-poly body drawn %u times in 5 s, %u of %u triangles kept (head/arms/near/back faces dropped), CPU %.3f ms avg %.3f worst | "
                "body eyes at z %.2f (feet %.2f, body eye height %.2f m) vs game camera eye height %.2f m, stance %d\n",
                hib_n_draw, hib_n_tri_out, hib_n_tri_in, hib_cost_sum * 1000.0 / hib_n_draw, hib_cost_max * 1000.0,
                (double)hib_dbg_eyez, (double)hib_dbg_feetz, (double)(hib_dbg_eyez - hib_dbg_feetz), (double)cpb_fp_eyeh, cpb_pl[0].stance);
    if (hib_state == 1 && (hib_n_draw || cpb_n_wpnview))
        fprintf(stderr, "[HIB] facing the camera %s: worst game body yaw vs camera %.1f deg (5 s) | offsets back %.2f side %+.2f up %+.2f | fast-look frames skipped %u | camera sideways from the feet up to %.2f m (anchor %s) | turned views ignored %u (worst %.1f deg), kept %u, turned back %u/%u/%u/%u | lit like the arms %u\n",
                hib_camyaw ? "on" : "off", (double)hib_dbg_yawd * 57.29578, (double)hib_back, (double)hib_side, (double)hib_up, hib_n_pskip, (double)hib_dbg_lat, hib_anchor ? "camera" : "feet", cpb_n_wpnview, (double)cpb_dbg_vd * 57.29578, cpb_n_viewok, cpb_n_vfix[0], cpb_n_vfix[1], cpb_n_vfix[2], cpb_n_vfix[3], hib_n_armlit);
    if (hib_state == 1 && cpb_fp_mode == 2)
        fprintf(stderr, "[HIB] third person: true views %u, made from the camera %u | projection learned %u times (fit %.4f, lag %d, fov %.1f, game fov now %.1f)\n",
                cpb_n_tptrue, cpb_n_tpsyn, cpb_n_tpcal, (double)cpb_tp_err, cpb_tp_lag, (double)cpb_tp_fov, (double)g_tp_view[g_tp_seq & 3][16]);
    if (hib_state == 1 && (hib_n_draw || cpb_n_where[2]))
        fprintf(stderr, "[HIB] drawn at the border of the solid world %u, at the depth clear %u, at the weapon marker %u (after the clear = over walls)\n",
                cpb_n_where[0], cpb_n_where[1], cpb_n_where[2]);
    memset(cpb_n_where, 0, sizeof cpb_n_where);
    cpb_n_tptrue = cpb_n_tpsyn = cpb_n_tpcal = 0;
    memset(cpb_n_vfix, 0, sizeof cpb_n_vfix);
    cpb_n_wpnview = cpb_n_viewok = 0;
    hib_n_armlit = 0;
    cpb_dbg_vd = 0.0f;
    hib_dbg_yawd = 0.0f;
    hib_dbg_lat = 0.0f;
    hib_n_pskip = 0;
    hib_n_draw = hib_n_tri_in = hib_n_tri_out = 0;
    hib_cost_sum = hib_cost_max = 0.0;
}

/* ---- THIRD PERSON, the weapon in his hand (2026-12-18): the very weapon he holds. The weapon pass still issues the first-person gun (pushed 1000 m behind
 * the camera, so nothing of it shows); its skinned batches that are not hands or sleeves are kept here each frame, and the next frame's body draws them again
 * at the hold's weapon socket. The bone with the most vertices carries the gun's body: undoing its matrix brings every batch to the gun's own space (grip at
 * the origin, barrel +y, up z) whatever the first-person animation does, and the moving parts (bolt, magazine) keep moving against it. */
#define TPG_MAX 16
typedef struct {
    Nv2aGpuState st;
    Nv2aRcProg rcp;
    float c[192][4], *vin;
    uint32_t *gi, vin_cap, gi_cap, vin_n, nused, gi_n, nins, slot[16], prog[64][4], prog_hash;
    uint64_t hash;
} TpgBatch;
typedef struct {
    TpgBatch b[TPG_MAX];
    int n, over, hands;
    uint32_t frame, signature;
    float muzzle[3];
} TpgWeapon;
static TpgWeapon tp_guns[2];
#define tpg_b tp_guns[tp_slot].b
#define tpg_n tp_guns[tp_slot].n
#define tpg_over tp_guns[tp_slot].over
#define tpg_hands tp_guns[tp_slot].hands
#define tpg_frame tp_guns[tp_slot].frame
static unsigned tpg_drawn[2], tpg_frames[2];
volatile float g_tp_muzzle[3];                   /* the muzzle in the body's axes (x right, y forward, z up from the feet, metres) */
volatile unsigned long long g_tp_muzzle_t;       /* GetTickCount64 of the last time it was worked out */
volatile float g_tp_fpw[3];                      /* the first-person gun's muzzle in the world, as the weapon pass drew it, and that pass's number (the marker's bits 5..7) */
volatile int g_tp_fpw_seq = -1;
volatile long g_tp_fpw_ver;
static int g_nv_wpn_seq, tpg_seq;
volatile float g_coop_muzzle[2][3];              /* CO-OP: the muzzle of the gun in each player's hand, same axes as g_tp_muzzle (read by game_coop_streak) */
volatile unsigned long long g_coop_muzzle_t[2];  /* 0 = never drawn yet */
volatile float g_tp_barrel[3];                   /* the barrel's direction, same axes */
volatile float g_tp_hadj[6];                     /* his own correction for the weapon in hand (recomp_manual.c, gun_hold.txt): right, forward, up (m), yaw right, muzzle up, roll clockwise (rad) */

#include "nv2a_mp28.inc"
static void tpg_capture(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    TpgBatch *t;
    uint64_t h;
    uint32_t i, ph = 2166136261u;
    size_t need;
    if (!g_nv_wpn_pass || (!coop_pose && (cpb_fp_mode != 2 || gh_now() - cpb_fp_t > 1.0))
        || tph_n <= 0 || !pg->consts || pg->nins != 34 || s_u_used != 0x1Fu || !vin_n || !gi_n || !st->prog
        || !st->rs.depth_write || !st->rs.depth_test_enable || pg->hud_k > 0.0f || st->color.width < 600)
        return;
    tp_slot = coop_pose ? (g_nv_wpn_seq & 1) : 0;
    if (tpg_frame != s_gpu.flips) {
        tpg_frame = s_gpu.flips;
        tpg_n = tpg_hands = 0;
        tpg_seq = g_nv_wpn_seq;
    }
    h = st->tex[0].valid && st->tex[0].slot < TEXDEC_SLOTS ? s_texdec_tab[st->tex[0].slot].hash : 0;
    if (wpn_is_hand(h)) {
        tpg_hands++;
        return;
    }
    if (tpg_n >= TPG_MAX) {
        tpg_over++;
        return;
    }
    t = &tpg_b[tpg_n];
    need = (size_t)vin_n * pg->nused;
    if (need > t->vin_cap) {
        free(t->vin);
        t->vin = (float *)malloc(need * 16 * 2);
        t->vin_cap = t->vin ? (uint32_t)need * 2 : 0;
    }
    if (gi_n > t->gi_cap) {
        free(t->gi);
        t->gi = (uint32_t *)malloc((size_t)gi_n * 8);
        t->gi_cap = t->gi ? gi_n * 2 : 0;
    }
    if (!t->vin || !t->gi)
        return;
    t->st = *st;
    t->rcp = *st->prog;
    memcpy(t->c, pg->consts, sizeof t->c);
    memcpy(t->vin, pg->vin, need * 16);
    memcpy(t->gi, gi, (size_t)gi_n * 4);
    memcpy(t->slot, pg->slot, sizeof t->slot);
    memcpy(t->prog, pg->prog, (size_t)pg->nins * 16);
    for (i = 0; i < pg->nins * 4u; i++)
        ph = (ph ^ ((const uint32_t *)t->prog)[i]) * 16777619u;
    t->prog_hash = ph;
    t->vin_n = vin_n; t->nused = pg->nused; t->gi_n = gi_n; t->nins = pg->nins; t->hash = h;
    tpg_n++;
}

static int tpg_row(const TpgBatch *t, uint32_t j)
{
    int r = (int)(t->vin[((size_t)j * t->nused + t->slot[4]) * 4] + 96.5f);
    return r >= 0 && !(r & 3) && r + 2 < 160 && !(r >= 56 && r < 60) ? r : -1;
}

/* K = the body's clip matrix (scaled), Ap = its world matrix, bc = the body's constants of this draw (viewport, c160..163) */
static void tpg_draw(const float K[16], const float Ap[16], float bc[192][4], const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    static float gc[192][4];
    static uint32_t ver;
    float *mz = tp_guns[tp_slot].muzzle;
    static double last[2];
    uint32_t bestn = 0, sg = 0, j;
    int i, k, r, bb = -1, br = 0;
    float H[16], KH[16], AH[16], S[16], W[16], Wi[16], M[16], A[16], T[16];
    if (tph_n <= 0 || !tpg_n || s_gpu.flips - tpg_frame > 3u || gh_now() - tph_sock_t > 0.2)
        return;
    for (i = 0; i < tpg_n; i++) {                        /* the gun's main bone: the one with the most vertices */
        uint32_t n[160 / 4];
        memset(n, 0, sizeof n);
        for (j = 0; j < tpg_b[i].vin_n; j++)
            if ((r = tpg_row(&tpg_b[i], j)) >= 0)
                n[r >> 2]++;
        for (k = 0; k < 160 / 4; k++)
            if (n[k] > bestn) { bestn = n[k]; bb = i; br = k * 4; }
        sg = sg * 31u + tpg_b[i].vin_n * 7u + (uint32_t)(tpg_b[i].hash >> 20);
    }
    if (bb < 0)
        return;
    memset(A, 0, sizeof A); memset(M, 0, sizeof M);
    for (k = 0; k < 3; k++)
        for (j = 0; j < 4; j++) {
            A[k * 4 + j] = tpg_b[bb].c[168 + k][j];
            M[k * 4 + j] = tpg_b[bb].c[br + k][j];
        }
    A[15] = M[15] = 1.0f;
    gh_m4mul(W, A, M);
    if (!gh_m4inv(Wi, W))
        return;
    memset(H, 0, sizeof H);
    memcpy(H, tph_sock, 48);
    H[15] = 1.0f;
    {                                                    /* his correction for this weapon, in the gun's own axes about its grip */
        const volatile float *adj = coop_pose ? coop_hold[tp_slot].adj : g_tp_hadj;
        float y = -adj[3], p = adj[4], q = adj[5], cy = cosf(y), sy = sinf(y), cp = cosf(p), sp = sinf(p), cq = cosf(q), sq = sinf(q);
        float O[16] = { cy * cq - sy * sp * sq, -sy * cp, cy * sq + sy * sp * cq, adj[0] / cpb_fp_scale,
                        sy * cq + cy * sp * sq,  cy * cp, sy * sq - cy * sp * cq, adj[1] / cpb_fp_scale,
                        -cp * sq, sp, cp * cq, adj[2] / cpb_fp_scale, 0, 0, 0, 1 }, H0[16];      /* Rz(yaw) Rx(pitch) Ry(roll) */
        memcpy(H0, H, sizeof H0);
        gh_m4mul(H, H0, O);
    }
    gh_m4mul(KH, K, H);
    memcpy(S, Ap, sizeof S);
    for (k = 0; k < 3; k++)
        for (j = 0; j < 3; j++)
            S[k * 4 + j] *= cpb_fp_scale;
    gh_m4mul(AH, S, H);
    if (sg != tp_guns[tp_slot].signature) {                                     /* another weapon: its muzzle = the far end of the main bone's vertices, and a line for the log */
        const TpgBatch *t = &tpg_b[bb];
        float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f }, sx = 0, sz = 0;
        unsigned ns = 0;
        int pass;
        static int lines;
        tp_guns[tp_slot].signature = sg;
        for (pass = 0; pass < 2; pass++)
            for (j = 0; j < t->vin_n; j++) {
                const float *v = t->vin + ((size_t)j * t->nused + t->slot[0]) * 4;
                if (tpg_row(t, j) != br)
                    continue;
                if (!pass) {
                    for (k = 0; k < 3; k++) {
                        if (v[k] < lo[k]) lo[k] = v[k];
                        if (v[k] > hi[k]) hi[k] = v[k];
                    }
                } else if (v[1] > hi[1] - 0.02f) { sx += v[0]; sz += v[2]; ns++; }
            }
        mz[0] = ns ? sx / ns : 0.0f; mz[1] = hi[1]; mz[2] = ns ? sz / ns : 0.05f;
        {                                                /* the barrel may hang on another bone or batch (Thompson): the far end of all the parts */
            float top = -1e9f;
            ns = 0; sx = sz = 0.0f;
            for (pass = 0; pass < 2; pass++)
                for (i = 0; i < tpg_n; i++) {
                    const TpgBatch *u = &tpg_b[i];
                    for (k = 0; k < 3; k++)
                        for (j = 0; j < 4; j++)
                            A[k * 4 + j] = u->c[168 + k][j];
                    gh_m4mul(T, Wi, A);
                    for (j = 0; j < u->vin_n; j++) {
                        const float *v = u->vin + ((size_t)j * u->nused + u->slot[0]) * 4, *m;
                        float q[3], w[3];
                        if ((r = tpg_row(u, j)) < 0)
                            continue;
                        for (k = 0; k < 3; k++) {
                            m = u->c[r + k];
                            q[k] = m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3];
                        }
                        for (k = 0; k < 3; k++)
                            w[k] = T[k * 4] * q[0] + T[k * 4 + 1] * q[1] + T[k * 4 + 2] * q[2] + T[k * 4 + 3];
                        if (fabsf(w[0]) > 0.12f || w[2] < -0.10f || w[2] > 0.30f || w[1] > 1.6f)
                            continue;                    /* an arm, a magazine: not the barrel */
                        if (!pass) {
                            if (w[1] > top) top = w[1];
                        } else if (w[1] > top - 0.02f) { sx += w[0]; sz += w[2]; ns++; }
                    }
                }
            if (ns && top > mz[1]) {
                mz[0] = sx / ns; mz[1] = top; mz[2] = sz / ns;
            }
        }
        if (lines++ < 60) {
            fprintf(stderr, "[TPGUN] weapon: %d batches (%d hand batches left out, %d over), main bone row %d with %u vertices, box x %.2f..%.2f y %.2f..%.2f z %.2f..%.2f, muzzle %.2f %.2f %.2f, type %d\n",
                    tpg_n, tpg_hands, tpg_over, br, bestn, (double)lo[0], (double)hi[0], (double)lo[1], (double)hi[1], (double)lo[2], (double)hi[2],
                    (double)mz[0], (double)mz[1], (double)mz[2], TP_TYPE);
            for (i = 0; i < tpg_n; i++)
                fprintf(stderr, "[TPGUN]   batch %d: texture %016llx, %u vertices, %u triangles, blend %d, soldiers' program %d\n", i, (unsigned long long)tpg_b[i].hash, tpg_b[i].vin_n,
                        tpg_b[i].gi_n / 3, st->rs.blend_enable, tpg_b[i].nins == cpb_b[0].nins && !memcmp(tpg_b[i].prog, cpb_b[0].prog, (size_t)tpg_b[i].nins * 16));
        }
    }
    if (!coop_pose) {
        for (k = 0; k < 3; k++)                              /* the muzzle for the bullets and the flash (the body's yaw and feet are added by the game side) */
            g_tp_muzzle[k] = cpb_fp_scale * (H[k * 4] * mz[0] + H[k * 4 + 1] * mz[1] + H[k * 4 + 2] * mz[2] + H[k * 4 + 3]);
        for (k = 0; k < 3; k++)
            g_tp_barrel[k] = H[k * 4 + 1];
        for (k = 0; k < 3; k++)
            g_tp_fpw[k] = W[k * 4] * mz[0] + W[k * 4 + 1] * mz[1] + W[k * 4 + 2] * mz[2] + W[k * 4 + 3];
        g_tp_fpw_seq = tpg_seq;
        g_tp_fpw_ver++;
        g_tp_muzzle_t = GetTickCount64();
    } else {
        for (k = 0; k < 3; k++)
            g_coop_muzzle[tp_slot][k] = cpb_fp_scale * (H[k * 4] * mz[0] + H[k * 4 + 1] * mz[1] + H[k * 4 + 2] * mz[2] + H[k * 4 + 3]);
        g_coop_muzzle_t[tp_slot] = GetTickCount64();
    }
    for (i = 0; i < tpg_n; i++) {
        TpgBatch *t = &tpg_b[i];
        Nv2aGpuState s2 = t->st;
        Nv2aGpuProgram g2 = *pg;
        unsigned char done[160 / 4];
        int arm = 0;
        memset(done, 0, sizeof done);
        memcpy(gc, t->c, sizeof gc);
        for (k = 0; k < 3; k++)
            for (j = 0; j < 4; j++)
                A[k * 4 + j] = t->c[168 + k][j];
        gh_m4mul(T, Wi, A);                              /* this batch's object space -> the gun's own */
        for (j = 0; j < t->vin_n; j++) {
            const float *v;
            float m2[16];
            if ((r = tpg_row(t, j)) < 0)
                continue;
            if (!done[r >> 2]) {
                done[r >> 2] = 1;
                memset(M, 0, sizeof M);
                memcpy(M, t->c[r], 48);
                M[15] = 1.0f;
                gh_m4mul(m2, T, M);
                memcpy(gc[r], m2, 48);
            }
            v = t->vin + ((size_t)j * t->nused + t->slot[0]) * 4;
            if (fabsf(gc[r][0] * v[0] + gc[r][1] * v[1] + gc[r][2] * v[2] + gc[r][3]) > 0.6f) {
                arm = 1;                                 /* far beside the gun: an arm under another texture, not a part of it */
                break;
            }
        }
        if (arm)
            continue;
        memcpy(gc[56], bc[56], 4 * 16);
        memcpy(gc[160], bc[160], 4 * 16);
        memcpy(gc[164], KH, 4 * 16);
        memcpy(gc[168], AH, 3 * 16);
        gc[171][0] = gc[171][1] = gc[171][2] = 0.0f; gc[171][3] = 1.0f;
        s2.prog = &t->rcp;
        s2.color = st->color;
        s2.zeta_va = st->zeta_va;
        s2.zscale = st->zscale;
        s2.clip_x = st->clip_x; s2.clip_y = st->clip_y; s2.clip_w = st->clip_w; s2.clip_h = st->clip_h;
        s2.trace = 0;
        s2.zpass = 0;
        for (k = 0; k < 4; k++) {
            Nv2aGpuTexture *g = &s2.tex[k];
            if (g->valid && !g->from_surface && (g->slot >= TEXDEC_SLOTS || s_texdec_tab[g->slot].version != g->version
                                                 || s_texdec_tab[g->slot].argb != g->argb))
                g->valid = 0;
        }
        if (t->st.tex[0].valid && !s2.tex[0].valid)
            continue;                                    /* its picture is gone from the cache: the next weapon pass brings it back */
        if (t->nins == cpb_b[0].nins && !memcmp(t->prog, cpb_b[0].prog, (size_t)t->nins * 16)) {
            g2.prog = (const uint32_t (*)[4])cpb_b[0].prog;
            g2.prog_version = 0x7F00C0B0u;
        } else {
            g2.prog = (const uint32_t (*)[4])t->prog;
            g2.prog_version = 0x7E000000u | (t->prog_hash & 0x00FFFFFFu);
        }
        g2.nins = t->nins;
        g2.vin = (const float (*)[4])t->vin;
        g2.nused = t->nused;
        memcpy(g2.slot, t->slot, sizeof g2.slot);
        g2.consts = (const float (*)[4])gc;
        g2.const_version = 0xE6000000u + (++ver & 0x00FFFFFFu);
        g2.hud_k = 0.0f; g2.hud_ys = 0.0f; g2.hud_yo = 0.0f;
        g2.chrain = 0; g2.parallax = 0;
        g2.weapon = g2.hand = hib_fx != 0;               /* blood, dust, rain and snow as on his hands; the first-person gun reflections need its own view */
        if (!mp28_draw(&s2, &g2, t->vin_n))
            nv2a_gpu_draw_program(&s2, &g2, t->vin_n, t->gi, t->gi_n);
        tpg_drawn[tp_slot]++;
    }
    tpg_frames[tp_slot]++;
    if (gh_now() - last[tp_slot] > 5.0) {
        last[tp_slot] = gh_now();
        fprintf(stderr, "[TPGUN] P%d 5 s: weapon drawn in his hand in %u frames (%u batches), type %d aim %d pitch %.0f deg\n", tp_slot + 1, tpg_frames[tp_slot], tpg_drawn[tp_slot],
                TP_TYPE, TP_AIM, (double)((coop_pose ? coop_pitch[tp_slot] : g_tp_pitch) * 57.29578f));
        tpg_frames[tp_slot] = tpg_drawn[tp_slot] = 0;
    }
}

volatile int g_coop_names = 1;
static struct { uint32_t flip; float x,y; int valid; } coop_tag[2];

int nv2a_coop_tag(int id, float *x, float *y)
{
    if (!g_coop_names || !coop_tag[id].valid || coop_tag[id].flip != s_gpu.flips) return 0;
    *x = coop_tag[id].x;
    *y = coop_tag[id].y;
    return 1;
}

static void coop_head_tag(const float *K, const CpbPl *p, int id)
{
    float eye[3], clip[4];
    hib_eye_posed(p,eye);
    eye[2] += 0.22f / cpb_fp_scale;
    for (int i=0;i<4;i++)
        clip[i]=K[4*i]*eye[0]+K[4*i+1]*eye[1]+K[4*i+2]*eye[2]+K[4*i+3];
    if (!(clip[3]>0.3f && fabsf(clip[0])<clip[3] && fabsf(clip[1])<clip[3])) return;
    coop_tag[id].x = 0.5f + 0.5f*clip[0]/clip[3];
    coop_tag[id].y = 0.5f - 0.5f*clip[1]/clip[3];
    coop_tag[id].flip = s_gpu.flips + 1u; /* incremented just before present */
    coop_tag[id].valid = 1;
}

static void cpb_draw_player(const float pvm[16], const float vp[4][4], const CpbPl *p, const Nv2aGpuState *st, const Nv2aGpuProgram *pg, int fp)
{
    static uint32_t ver;
    static float gc[192][4];
    float Ap[16], K[16], cs = cosf(p->yaw), sn = sinf(p->yaw), w, x, y;
    float pos[3];
    const float (*c)[4] = pg->consts;
    int b, k;
    double t0 = gh_now(), dt;
    tp_slot = p == &cpb_pl[1];
    memcpy(pos, p->pos, sizeof pos);
    if (fp == 1) {                              /* his own body (first person): a little behind his eye (model +Y = forward = (-sin, cos)); prone: no body at all (as he wants it) */
        float bk = cpb_fp_back + (p->stance == 1 ? cpb_fp_crouchback : 0.0f);
        if (p->stance >= 2 || (p->stance == 1 && !cpb_fp_low))
            return;
        if (hib_state == 1) {                   /* high-poly body: its posed eyes HIB_BACK behind the camera (standing, and crouched when FP_LOW allows; prone: none) */
            float e[3];
            hib_keys();
            if (hib_pitchskip > 0.0f) {         /* a fast look down/up: one frame drew the body far in front (his test 2026-12-16): skip such frames */
                static float lastp = 1000.0f;
                static double lastt;
                float fl = sqrtf(pvm[12] * pvm[12] + pvm[13] * pvm[13] + pvm[14] * pvm[14]);
                float pt = fl > 0.0f ? asinf(pvm[14] / fl) * 57.29578f : 0.0f;
                double nw = gh_now();
                int fast = lastp < 999.0f && nw - lastt < 0.1 && fabsf(pt - lastp) > hib_pitchskip;
                lastp = pt; lastt = nw;
                if (fast) {
                    hib_n_pskip++;
                    return;
                }
            }
            if (hib_camyaw) {                   /* face where the CAMERA looks (his test: sprinting, the body swung left with the gun: the game's body yaw turns then) */
                /* the heading from the view's RIGHT axis (clip x row): the forward row flattens and flips looking at the floor (the log showed 170-179 deg
                 * jumps while looking down = the body in front for a moment, his test 2026-12-16). model right = (cos y, sin y) */
                float rx = pvm[0], ry = pvm[1], l = sqrtf(rx * rx + ry * ry);
                if (l > 1e-6f) {
                    float yc = atan2f(ry, rx), d = yc - p->yaw;
                    while (d > 3.14159265f) d -= 6.2831853f;
                    while (d < -3.14159265f) d += 6.2831853f;
                    if (fabsf(d) > hib_dbg_yawd) hib_dbg_yawd = fabsf(d);
                    cs = cosf(yc); sn = sinf(yc);
                    g_hib_camyaw = yc; g_hib_camyaw_t = gh_now();
                }
            }
            if (hib_anchor && gh_now() - cpb_fp_cam_t < 0.25) {   /* sideways the body sits under the CAMERA, not the feet: the camera sways sideways when sprinting */
                float dx = cpb_fp_cam[0] - pos[0], dy = cpb_fp_cam[1] - pos[1], lat = dx * cs + dy * sn;
                if (fabsf(lat) < 1.0f) {
                    pos[0] += lat * cs;
                    pos[1] += lat * sn;
                    if (fabsf(lat) > hib_dbg_lat) hib_dbg_lat = fabsf(lat);
                }
            }
            hib_eye_posed(p, e);
            if (hib_center) {                   /* sideways: the pelvis under the camera, not the eyes (the clips tilt the head right: the body sat a little left) */
                const float *pr = p->pose[0][0];
                e[0] = pr[2] * 0.96f + pr[3] - hib_side;
            }
            bk = hib_back;
            hib_dbg_eyez = pos[2] + cpb_fp_scale * e[2];
            hib_dbg_feetz = pos[2];
            pos[2] += hib_up;
            pos[0] -= cpb_fp_scale * (cs * e[0] - sn * e[1]);
            pos[1] -= cpb_fp_scale * (sn * e[0] + cs * e[1]);
        }
        pos[0] += bk * sn;
        pos[1] -= bk * cs;
    }
    /* cull: the chest behind the camera, too far, or well outside the picture (his own body: only when chest and feet are both behind it) */
    w = pvm[12] * pos[0] + pvm[13] * pos[1] + pvm[14] * (pos[2] + 1.0f) + pvm[15];
    x = pvm[0] * pos[0] + pvm[1] * pos[1] + pvm[2] * (pos[2] + 1.0f) + pvm[3];
    y = pvm[4] * pos[0] + pvm[5] * pos[1] + pvm[6] * (pos[2] + 1.0f) + pvm[7];
    cpb_culled = 0;
    if (fp == 1) {
        float wf = pvm[12] * pos[0] + pvm[13] * pos[1] + pvm[14] * pos[2] + pvm[15];
        if (w < 0.05f && wf < 0.05f) {
            cpb_n_cull++;
            return;
        }
    } else if (fp == 0) {
        /* the partner: 1.3 m round his middle against the picture's four sides. The chest alone was not enough in a half: the picture is only 16 deg
         * high each way there, and with him near and the camera down his legs were still in it when the test above gave up */
        float mz = pos[2] + 0.9f, m[4], wmax = -1e9f, g;
        for (k = 0; k < 4; k++)
            m[k] = pvm[k * 4] * pos[0] + pvm[k * 4 + 1] * pos[1] + pvm[k * 4 + 2] * mz + pvm[k * 4 + 3];
        for (g = -0.8f; g < 1.0f; g += 0.8f)                        /* feet, middle, head: one of them in front of the camera */
            wmax = fmaxf(wmax, m[3] + pvm[14] * g);
        if (wmax < 0.15f || m[3] > 600.0f)
            cpb_culled = 1;
        for (k = 0; k < 4 && !cpb_culled; k++) {
            const float *r = pvm + (k >> 1) * 4;
            float sg = (k & 1) ? -1.0f : 1.0f, a = pvm[12] + sg * r[0], b2 = pvm[13] + sg * r[1], c2 = pvm[14] + sg * r[2];
            if (m[3] + sg * m[k >> 1] < -1.3f * sqrtf(a * a + b2 * b2 + c2 * c2))
                cpb_culled = 1;
        }
        if (cpb_culled) {
            cpb_n_cull++;
            return;
        }
    } else if (w < 0.3f || w > 150.0f || fabsf(x) > w * 1.6f + 1.5f || fabsf(y) > w * 1.6f + 1.5f) {
        cpb_n_cull++;
        return;
    }
    memset(Ap, 0, sizeof Ap);
    Ap[0] = cs; Ap[1] = -sn; Ap[4] = sn; Ap[5] = cs; Ap[10] = 1.0f; Ap[15] = 1.0f;
    Ap[3] = pos[0]; Ap[7] = pos[1]; Ap[11] = pos[2];
    gh_m4mul(K, pvm, Ap);
    if (fp || hib_state == 1)                   /* Same high-poly scale in both views. */
        for (k = 0; k < 4; k++) {
            K[k * 4] *= cpb_fp_scale; K[k * 4 + 1] *= cpb_fp_scale; K[k * 4 + 2] *= cpb_fp_scale;
        }
    if (fp) {                                   /* where his feet, belt and chest land on the screen (x/w, y/w, w), and how far down the view looks: the log's answer to "is it in the picture" */
        static const float mz[3] = { 0.0f, 0.9f, 1.3f };
        float fl = sqrtf(pvm[12] * pvm[12] + pvm[13] * pvm[13] + pvm[14] * pvm[14]);
        for (k = 0; k < 3; k++) {
            float cx = K[3] + K[2] * mz[k], cy = K[7] + K[6] * mz[k], cw = K[15] + K[14] * mz[k];
            cpb_dbg[k][0] = cw != 0.0f ? cx / cw : 0.0f;
            cpb_dbg[k][1] = cw != 0.0f ? cy / cw : 0.0f;
            cpb_dbg[k][2] = cw;
        }
        cpb_dbg[3][0] = fl > 0.0f ? -asinf(pvm[14] / fl) * 57.29578f : 0.0f;
        if (fl > 0.0f) {                        /* clip z = 0 along the view axis: w there is the near plane */
            float w0 = pvm[12] * p->pos[0] + pvm[13] * p->pos[1] + pvm[14] * p->pos[2] + pvm[15];
            float z0 = pvm[8] * p->pos[0] + pvm[9] * p->pos[1] + pvm[10] * p->pos[2] + pvm[11];
            float zd = (pvm[8] * pvm[12] + pvm[9] * pvm[13] + pvm[10] * pvm[14]) / fl;
            if (fabsf(zd) > 1e-6f)
                cpb_dbg_near = w0 - fl * z0 / zd;
        }
    }
    if ((fp || coop_pose) && hib_state == 1 && hib_armlight && hib_arm_ok[tp_slot] && s_gpu.flips - hib_arm_frame[tp_slot] < 30u) {
        memcpy(gc, hib_arm_c[tp_slot], sizeof gc);                        /* lit like his arms (last frame's weapon pass) */
        hib_n_armlit++;
    } else
        memcpy(gc, cpb_base_c, sizeof gc);
    memcpy(gc[56], vp, 4 * 16);                                  /* this view's viewport, as its soldiers have it */
    if (c[163][0] == 0.0f && c[163][1] == 0.0f && c[163][2] == 0.0f && c[163][3] == 1.0f)
        memcpy(gc[160], c[160], 4 * 16);
    for (k = 0; k < 4; k++)
        memcpy(gc[164 + k], K + k * 4, 16);
    for (k = 0; k < 3; k++)
        memcpy(gc[168 + k], Ap + k * 4, 16);
    gc[171][0] = gc[171][1] = gc[171][2] = 0.0f; gc[171][3] = 1.0f;
    if (hib_state == 1) {
        hib_draw(K, gc, st, pg, p, fp);
        if (!fp && coop_pose && g_coop_names) coop_head_tag(K,p,p == &cpb_pl[1]);
        if (fp == 2 || (!fp && coop_pose))
            tpg_draw(K, Ap, gc, st, pg);        /* the weapon he holds, in his hand */
        if (fp) cpb_n_fpdraw++;
        cpb_n_draw++;
        return;
    }
    for (b = 0; b < cpb_nb; b++) {
        const CpbBatch *bt = &cpb_b[b];
        const CpbTex *tx = &cpb_t[bt->tex];
        Nv2aGpuState s2 = cpb_base_st;
        Nv2aGpuProgram g2 = *pg;
        memcpy(gc[0], p->pose[b][0], 56 * 16);
        memcpy(gc[60], p->pose[b][60], 12 * 16);
        s2.prog = &cpb_base_rcp;
        s2.color = st->color;
        s2.zeta_va = st->zeta_va;
        s2.zscale = st->zscale;
        s2.clip_x = st->clip_x; s2.clip_y = st->clip_y; s2.clip_w = st->clip_w; s2.clip_h = st->clip_h;
        s2.trace = 0;
        s2.zpass = 0;
        s2.tex[0].valid = 1;
        s2.tex[0].from_surface = 0;
        s2.tex[0].slot = CPB_SLOT0 + bt->tex;
        s2.tex[0].version = 1;
        s2.tex[0].argb = tx->argb;
        s2.tex[0].levels = tx->nlv;
        s2.tex[0].lv_off = tx->lv_off;
        s2.tex[0].lv_w = tx->lv_w;
        s2.tex[0].lv_h = tx->lv_h;
        for (k = 1; k < 4; k++) {                                  /* the soldier's other stages: only while their decodes still stand */
            Nv2aGpuTexture *g = &s2.tex[k];
            if (g->valid && !g->from_surface && (g->slot >= TEXDEC_SLOTS || s_texdec_tab[g->slot].version != g->version
                                                 || s_texdec_tab[g->slot].argb != g->argb))
                g->valid = 0;
        }
        g2.prog = (const uint32_t (*)[4])bt->prog;                  /* the recorded program (the GPU loads it by pointer + version) */
        g2.prog_version = 0x7F00C0B0u + (uint32_t)b;
        g2.nins = bt->nins;
        g2.vin = (const float (*)[4])bt->vin;
        g2.nused = bt->nused;
        memcpy(g2.slot, bt->slot, sizeof g2.slot);
        g2.consts = (const float (*)[4])gc;
        g2.const_version = 0xD0000000u + (++ver & 0x0FFFFFFFu);
        g2.hud_k = 0.0f; g2.hud_ys = 0.0f; g2.hud_yo = 0.0f;
        g2.hand = 0; g2.weapon = 0; g2.chrain = 0; g2.parallax = 0;
        if (fp == 1) {                                              /* standing and crouched: the same head-and-arms-less list, minus what lies too near his camera (prone: nothing) */
            if (cpb_fpgi[b] && cpb_fpgi_n[b]) {
                uint32_t nn = cpb_near_filter(b, p->pose[b], K, cpb_fpgi[b], cpb_fpgi_n[b]);
                if (nn)
                    nv2a_gpu_draw_program(&s2, &g2, bt->vin_n, cpb_neargi[b], nn);
            }
        } else
            nv2a_gpu_draw_program(&s2, &g2, bt->vin_n, bt->gi, bt->gi_n);
    }
    if (fp)
        cpb_n_fpdraw++;
    cpb_n_draw++;
    dt = gh_now() - t0;
    cpb_cost_sum += dt;
    if (dt > cpb_cost_max) cpb_cost_max = dt;
}

static float cpb_yawd(const float *pv)          /* the view's heading (right axis) minus the game camera's, -pi..pi */
{
    float d = atan2f(pv[1], pv[0]) - cpb_in[0].yaw;
    while (d > 3.14159265f) d -= 6.2831853f;
    while (d < -3.14159265f) d += 6.2831853f;
    return d;
}

static void gpu_batch_flush(void);

/* the camera matrix the game side published 'lag' slots ago, as a column-form view (row i = [M0i M1i M2i ti]); 0 when there is none */
static int cpb_tp_V(int lag, float Vc[16], float *fov)
{
    long s = g_tp_seq;
    const volatile float *m;
    int i;
    if (s < 4)
        return 0;
    m = g_tp_view[(s - lag) & 3];
    for (i = 0; i < 3; i++) {
        Vc[i * 4 + 0] = m[i];
        Vc[i * 4 + 1] = m[4 + i];
        Vc[i * 4 + 2] = m[8 + i];
        Vc[i * 4 + 3] = m[12 + i];
    }
    Vc[12] = Vc[13] = Vc[14] = 0.0f;
    Vc[15] = 1.0f;
    *fov = m[16];
    return 1;
}

/* a true view of his: learn the projection (the slot whose P = pv . inv(V) has the zeros of a projection; a view the run pose turned fits none) */
static void cpb_tp_cal(const float pv[16])
{
    static const int z[9] = { 1, 3, 4, 7, 8, 9, 12, 13, 15 };
    float Vc[16], Vi[16], P[16], bP[16], fov, bf = 0.0f, be = 1e9f;
    int L, k, bl = -1;
    for (L = 0; L < 4; L++) {
        float e = 0.0f, d;
        if (!cpb_tp_V(L, Vc, &fov) || !gh_m4inv(Vi, Vc))
            continue;
        gh_m4mul(P, pv, Vi);
        d = fabsf(P[0]) + fabsf(P[5]);
        if (d < 1e-6f)
            continue;
        for (k = 0; k < 9; k++)
            e += fabsf(P[z[k]]);
        e /= d;
        if (e < be) {
            be = e;
            bl = L;
            bf = fov;
            memcpy(bP, P, sizeof P);
        }
    }
    if (bl < 0)
        return;
    cpb_tp_err = be;
    if (be > 0.01f)
        return;
    memcpy(cpb_tp_P, bP, sizeof bP);
    cpb_tp_fov = bf;
    cpb_tp_lag = bl;
    cpb_n_tpcal++;
}

/* at the weapon marker, third person, no true view of his this frame: draw the body with the view made from the camera matrix */
static void cpb_tp_synth(void)
{
    float Vc[16], P[16], pv[16], fov;
    uint32_t f = s_gpu.flips;
    if (!cpb_tpsyn || cpb_fp_mode != 2 || cpb_tp_done == f || cpb_tp_sf != f || cpb_tp_lag < 0 || cpb_state != 1 || !cpb_pl[0].on
        || cpb_pl[1].on || !cpb_base_ok || !cpb_base_pg_ok || !cpb_fp_ready || gh_now() - cpb_fp_t > 1.0)
        return;
    if (!cpb_tp_V(cpb_tp_lag, Vc, &fov))
        return;
    memcpy(P, cpb_tp_P, sizeof P);
    if (fov > 1.0f && fov < 170.0f && cpb_tp_fov > 1.0f && cpb_tp_fov < 170.0f && fabsf(fov - cpb_tp_fov) > 0.01f) {
        float k = tanf(cpb_tp_fov * 0.00872665f) / tanf(fov * 0.00872665f);    /* the FOV changed since P was learned (aiming): x and y scale */
        P[0] *= k;
        P[5] *= k;
    }
    gh_m4mul(pv, P, Vc);
    {
        Nv2aGpuState s2 = cpb_base_st;
        Nv2aGpuProgram g2 = cpb_base_pg;
        s2.color = cpb_tp_st.color;
        s2.zeta_va = cpb_tp_st.zeta_va;
        s2.zscale = cpb_tp_st.zscale;
        s2.clip_x = cpb_tp_st.clip_x; s2.clip_y = cpb_tp_st.clip_y; s2.clip_w = cpb_tp_st.clip_w; s2.clip_h = cpb_tp_st.clip_h;
        memcpy(cpb_tp_cc[160], cpb_base_c[160], 4 * 16);
        g2.consts = (const float (*)[4])cpb_tp_cc;
        if (s_gpu_on > 0 && !cpb_in_flush)
            gpu_batch_flush();
        cpb_tp_done = f;
        cpb_n_tpsyn++;
        cpb_draw_player(pv, cpb_vp_ok[0] ? (const float (*)[4])cpb_vp[0] : (const float (*)[4])(cpb_base_c + 56), &cpb_pl[0], &s2, &g2, 2);
    }
}

static void cpb_hook(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, uint32_t gi_n)
{
    const float (*c)[4] = pg->consts;
    uint32_t frame = s_gpu.flips;
    float A[16], Ai[16], K[16], pv[16], eye[3], l;
    int i, skin, r, owner, fp_on;
    cpb_ensure();
    if (cpb_state != 1 || !c)
        return;
    if (frame != cpb_frame) {
        cpb_frame = frame;
        cpb_frame_begin();
    }
    if (!cpb_pl[0].on && !cpb_pl[1].on)
        return;
    /* NO SOLDIER NEEDED: his own arms are skinned with the soldiers' program in the weapon pass, every frame he holds a weapon. While no soldier of the
     * main pass has been seen, their render state and lighting stand in for it (only when the vertex program is byte for byte the recorded one: the
     * constants then have the same layout). A soldier's state replaces it as soon as one is drawn. */
    if (g_nv_wpn_pass && cpb_base_src != 1 && cpb_base_frame != frame && pg->nins == 34 && s_u_used == 0x1Fu && gi_n && vin_n && st->prog
        && pg->nins == cpb_b[0].nins && !memcmp(pg->prog, cpb_b[0].prog, (size_t)pg->nins * 16)) {
        int k;
        cpb_base_frame = frame;
        memcpy(cpb_base_c, c, sizeof cpb_base_c);
        cpb_base_st = *st;
        cpb_base_rcp = *st->prog;
        cpb_base_st.prog = &cpb_base_rcp;
        cpb_base_pg = *pg;
        cpb_base_pg_ok = 1;
        cpb_base_ver = pg->prog_version;
        cpb_base_ok = 1;
        if (cpb_base_src != 2) {
            fprintf(stderr, "[CPB] render state taken from the ARMS of the weapon pass (same vertex program as the recorded soldier); stages valid");
            for (k = 0; k < 4; k++)
                fprintf(stderr, " %d", st->tex[k].valid);
            fprintf(stderr, ", use_rc %d textured %d depth test %d write %d cull %d blend %d\n", st->use_rc, st->textured, st->rs.depth_test_enable,
                    st->rs.depth_write, st->rs.cull_enable, st->rs.blend_enable);
        }
        cpb_base_src = 2;
    }
    int light_slot = coop_pose ? (g_nv_wpn_seq & 1) : 0;
    if (hib_armlight && g_nv_wpn_pass && hib_arm_frame[light_slot] != frame && pg->nins == 34 && s_u_used == 0x1Fu && gi_n && vin_n && st->prog
        && st->rs.depth_write && pg->nins == cpb_b[0].nins && !memcmp(pg->prog, cpb_b[0].prog, (size_t)pg->nins * 16)) {
        memcpy(hib_arm_c[light_slot], c, sizeof hib_arm_c[light_slot]);
        hib_arm_frame[light_slot] = frame;
        hib_arm_ok[light_slot] = 1;
    }
    /* the main pass, or a split half of its own (his 2nd test 2026-12-07: player 1's view is drawn into a 640x239 target and
     * player 2's into the bottom of the 640x480 one, so a smaller target is not always a side pass) */
    if (g_nv_wpn_pass || st->color.width < cpb_main_w || st->color.height * 20u < cpb_main_h * 9u)
        return;
    if (c[171][0] != 0.0f || c[171][1] != 0.0f || c[171][2] != 0.0f || c[171][3] != 1.0f)
        return;
    for (r = 0; r < 3; r++) {
        l = c[168 + r][0] * c[168 + r][0] + c[168 + r][1] * c[168 + r][1] + c[168 + r][2] * c[168 + r][2];
        if (l < 0.96f || l > 1.04f)
            return;
    }
    if (st->color.width * st->color.height > cpb_main_w * cpb_main_h) {
        cpb_main_w = st->color.width;
        cpb_main_h = st->color.height;
        fprintf(stderr, "[CPB] main colour target %ux%u\n", (unsigned)cpb_main_w, (unsigned)cpb_main_h);
    }
    skin = pg->nins == 34 && s_u_used == 0x1Fu && gi_n && vin_n;
    if (skin && st->prog && (cpb_base_frame != frame || cpb_base_src != 1)) {             /* the soldiers' render state and lighting, once a frame (a soldier's state replaces the arms' at once) */
        int same = pg->nins == cpb_b[0].nins && !memcmp(pg->prog, cpb_b[0].prog, (size_t)pg->nins * 16);
        if (cpb_prog_same < 0) {
            cpb_prog_same = same;
            fprintf(stderr, "[CPB] the game's soldier program %s the recorded one\n", same ? "is the same as" : "DIFFERS from");
        }
        if (same || cpb_prog_same == 0) {                           /* with the same program known: only a batch that runs it */
            cpb_base_frame = frame;
            memcpy(cpb_base_c, c, sizeof cpb_base_c);
            cpb_base_st = *st;
            cpb_base_rcp = *st->prog;
            cpb_base_st.prog = &cpb_base_rcp;
            cpb_base_pg = *pg;
            cpb_base_pg_ok = 1;
            cpb_base_prog = same ? (const uint32_t (*)[4])cpb_b[0].prog : NULL;
            cpb_base_ver = pg->prog_version;
            cpb_base_ok = 1;
            if (cpb_base_src != 1) {
                int k;
                fprintf(stderr, "[CPB] render state taken from a SOLDIER of the main pass; stages valid");
                for (k = 0; k < 4; k++)
                    fprintf(stderr, " %d", st->tex[k].valid);
                fprintf(stderr, ", use_rc %d textured %d depth test %d write %d cull %d blend %d\n", st->use_rc, st->textured, st->rs.depth_test_enable,
                        st->rs.depth_write, st->rs.cull_enable, st->rs.blend_enable);
            }
            cpb_base_src = 1;
        }
    }
    if (cpb_pl[0].on && cpb_pl[1].on)       /* co-op: the views come from cpb_co_border, for every draw of a half */
        return;
    /* his own body in first person: single player only (player 2 off), fed within the last second */
    fp_on = cpb_pl[0].on && !cpb_pl[1].on && cpb_fp_ready && gh_now() - cpb_fp_t < 1.0;
    if (fp_on && cpb_fp_mode == 2 && !g_nv_wpn_pass && cpb_main_w && st->color.width == cpb_main_w && st->color.height == cpb_main_h) {
        cpb_tp_sf = frame;                  /* third person: the main picture of this frame (the target the view made from the camera draws into) */
        cpb_tp_st.color = st->color;
        cpb_tp_st.zeta_va = st->zeta_va;
        cpb_tp_st.zscale = st->zscale;
        cpb_tp_st.clip_x = st->clip_x; cpb_tp_st.clip_y = st->clip_y; cpb_tp_st.clip_w = st->clip_w; cpb_tp_st.clip_h = st->clip_h;
    }
    /* his own body never takes its view from the WEAPON pass: the sprint pose turns that view ~34 deg with the gun (his test 2026-12-16: the
     * body moved with the hands and the gun "exactly"; the log showed 33 deg between that view and the camera) */
    if (fp_on && g_nv_wpn_pass && cpb_wpnskip) {
        cpb_n_wpnview++;
        return;
    }
    /* the views drawn this frame, and the viewports known: nothing more to look at */
    if (cpb_owner_frame[0] == frame + 1u && (!cpb_pl[1].on || cpb_owner_frame[1] == frame + 1u)
        && !(skin && (!cpb_vp_ok[0] || (cpb_pl[1].on && !cpb_vp_ok[1]))))
        return;
    for (r = 0; r < 4; r++)
        for (i = 0; i < 4; i++) {
            A[r * 4 + i] = c[168 + r][i];
            K[r * 4 + i] = c[164 + r][i];
        }
    if (!gh_m4inv(Ai, A))
        return;
    gh_m4mul(pv, K, Ai);
    l = pv[12] * pv[12] + pv[13] * pv[13] + pv[14] * pv[14];
    if (l < 0.81f || l > 1.21f)
        return;
    if (!skin) {                        /* an object: only when the one before it gives the same view */
        float d = 0.0f;
        for (i = 0; i < 16; i++)
            d = fmaxf(d, fabsf(pv[i] - cpb_cand[i]) / (1.0f + fabsf(pv[i])));
        memcpy(cpb_cand, pv, sizeof pv);
        if (d >= 2e-3f)
            return;
    }
    if (!cpb_eye(pv, eye))
        return;
    owner = -1;
    {                                   /* the player whose feet are under the eye */
        float bd = 1.0f;
        for (i = 0; i < 2; i++) {
            CpbPl *p = &cpb_pl[i];
            float dx = eye[0] - p->pos[0], dy = eye[1] - p->pos[1], dz = eye[2] - p->pos[2];
            if (p->on && dx * dx + dy * dy < bd && dz > 0.1f && dz < 2.3f) {
                bd = dx * dx + dy * dy;
                owner = i;
            }
        }
    }
    if (owner < 0 && fp_on && gh_now() - cpb_fp_cam_t < 0.5) {      /* single player: the view whose eye is the one the game side just reported (in third person it is 2-3 m off his feet) */
        float dx = eye[0] - cpb_fp_cam[0], dy = eye[1] - cpb_fp_cam[1], dz = eye[2] - cpb_fp_cam[2];
        if (dx * dx + dy * dy + dz * dz < 1.44f)
            owner = 0;
    }
    if (fp_on && cpb_fp_mode == 2) {                     /* third person: one screen, the one view of a main-size target is his; log what the 1.2 m test above saw */
        static double tlog;
        double tn = gh_now();
        float dx = eye[0] - cpb_pl[0].pos[0], dy = eye[1] - cpb_pl[0].pos[1], dz = eye[2] - cpb_pl[0].pos[2];
        if (owner < 0 && dx * dx + dy * dy < 144.0f && dz > -1.0f && dz < 12.0f) {
            owner = 0;
            cpb_n_tpown++;
        }
        if (tn - tlog > 2.0) {
            tlog = tn;
            fprintf(stderr, "[CPB] third person: object view eye %.2f %.2f %.2f, game camera %.2f %.2f %.2f (%.0f ms old), feet %.2f %.2f %.2f -> %s (rescued %u)\n",
                    (double)eye[0], (double)eye[1], (double)eye[2], (double)cpb_fp_cam[0], (double)cpb_fp_cam[1], (double)cpb_fp_cam[2],
                    1000.0 * (tn - cpb_fp_cam_t), (double)cpb_pl[0].pos[0], (double)cpb_pl[0].pos[1], (double)cpb_pl[0].pos[2],
                    owner >= 0 ? "his view" : "nobody's", (unsigned)cpb_n_tpown);
        }
    }
    if (owner < 0) {                    /* the sky, a reflection, a pass of its own */
        static unsigned nlog;
        cpb_n_noowner++;
        if (nlog < 8) {
            nlog++;
            fprintf(stderr, "[CPB] eye %.2f %.2f %.2f is nobody's (p1 at %.2f %.2f %.2f, p2 at %.2f %.2f %.2f), %s\n", (double)eye[0], (double)eye[1],
                    (double)eye[2], (double)cpb_pl[0].pos[0], (double)cpb_pl[0].pos[1], (double)cpb_pl[0].pos[2], (double)cpb_pl[1].pos[0],
                    (double)cpb_pl[1].pos[1], (double)cpb_pl[1].pos[2], skin ? "a body" : "objects");
        }
        return;
    }
    /* his own stance: the game's eye height (in third person the PV's eye is the pulled-back camera, which drops when he looks up) */
    cpb_pl[owner].eyeh = fp_on && owner == 0 ? cpb_fp_eyeh : eye[2] - cpb_pl[owner].pos[2];
    cpb_pl[owner].eyeh_t = gh_now();
    if (skin || (fp_on && owner == 0 && !cpb_vp_ok[0])) {   /* the soldiers of this view carry its viewport (objects carry the full screen's; in single player they are the same) */
        if (!cpb_vp_ok[owner] || memcmp(cpb_vp[owner], c[56], sizeof cpb_vp[owner]) || cpb_tva[owner] != st->color.va
            || cpb_th[owner] != st->color.height) {
            static unsigned nlog;
            if (nlog < 12) {
                nlog++;
                fprintf(stderr, "[CPB] player %d's view: viewport %.1f %.1f / %.1f %.1f, target %08X %ux%u (from a soldier)\n", owner + 1,
                        (double)c[58][0], (double)c[58][1], (double)c[59][0], (double)c[59][1], (unsigned)st->color.va,
                        (unsigned)st->color.width, (unsigned)st->color.height);
            }
            memcpy(cpb_vp[owner], c[56], sizeof cpb_vp[owner]);
            cpb_tva[owner] = st->color.va;
            cpb_th[owner] = st->color.height;
        }
        cpb_vp_ok[owner] = 1;
        cpb_n_pvskin++;
    } else
        cpb_n_pvobj++;
    if (cpb_owner_frame[owner] == frame + 1u)
        return;
    if (fp_on && owner == 0 && cpb_wpnskip && cpb_fp_mode != 2) {        /* (third person has no run pose: every view of his is true) his own body: only a view that faces where the game camera faces. The sprint pose turns the gun's view
                                                      * ~34 deg (his test 2026-12-16: the body moved with the hands and the gun); such a view is not the world's */
        float l = sqrtf(pv[0] * pv[0] + pv[1] * pv[1]);
        if (l > 1e-6f) {
            float d = cpb_yawd(pv);
            /* SPRINT (his test 2026-12-16 #8): objects of the main pass whose matrices were made while the run pose had turned the camera carry the
             * turned view; with no soldier on screen they were all he had, so the body went left and then vanished. The turn the game added (E) is
             * published: rotate the view back about the eye, R = U^T S U (U = the view's right / up / forward), S = E in the sense (4 tried) that
             * brings the view back to the game camera's heading. */
            if (fabsf(d) > 0.035f) {
                float E[9], S[9], U[9], R[9], T[16], pc[16], best[16], bd = fabsf(d), ln;
                int k, a, b, m, bk = -1;
                for (k = 0; k < 9; k++) E[k] = g_wpn_E[k];
                for (a = 0; a < 3; a++) {
                    const float *row = pv + (a == 2 ? 12 : a * 4);
                    ln = sqrtf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
                    if (ln < 1e-6f) ln = 1.0f;
                    for (b = 0; b < 3; b++) U[a * 3 + b] = row[b] / ln;
                }
                for (k = 0; k < 4; k++) {
                    for (a = 0; a < 3; a++)
                        for (b = 0; b < 3; b++) {
                            float v = (k & 1) ? E[b * 3 + a] : E[a * 3 + b];
                            if ((k & 2) && ((a == 2) != (b == 2))) v = -v;     /* the camera's z the other way */
                            S[a * 3 + b] = v;
                        }
                    for (a = 0; a < 3; a++)
                        for (b = 0; b < 3; b++) {
                            float sum = 0.0f;
                            for (m = 0; m < 9; m++)
                                sum += U[(m / 3) * 3 + a] * S[(m / 3) * 3 + (m % 3)] * U[(m % 3) * 3 + b];
                            R[a * 3 + b] = sum;
                        }
                    for (a = 0; a < 3; a++) {
                        T[a * 4 + 0] = R[a * 3 + 0]; T[a * 4 + 1] = R[a * 3 + 1]; T[a * 4 + 2] = R[a * 3 + 2];
                        T[a * 4 + 3] = eye[a] - (R[a * 3 + 0] * eye[0] + R[a * 3 + 1] * eye[1] + R[a * 3 + 2] * eye[2]);
                    }
                    T[12] = T[13] = T[14] = 0.0f; T[15] = 1.0f;
                    gh_m4mul(pc, pv, T);
                    if (fabsf(cpb_yawd(pc)) < bd) {
                        bd = fabsf(cpb_yawd(pc));
                        memcpy(best, pc, sizeof best);
                        bk = k;
                    }
                }
                if (bk >= 0 && bd < 0.5f * fabsf(d)) {
                    memcpy(pv, best, sizeof best);
                    d = bd;
                    cpb_n_vfix[bk]++;
                }
            }
            if (fabsf(d) > cpb_viewtol) {
                cpb_n_wpnview++;
                if (fabsf(d) > cpb_dbg_vd) cpb_dbg_vd = fabsf(d);
                return;
            }
            cpb_n_viewok++;
        }
    }
    if (!cpb_base_ok || !cpb_vp_ok[owner]) {     /* no soldier seen yet: no render state / viewport to draw with */
        cpb_n_nobase++;
        return;
    }
    /* his eye, another target (a copy, a side pass). The game rotates 3 back buffers and cpb_tva is learned from soldiers only, so with no
     * soldier on screen 2 of 3 frames were rejected (the body flickered, more at a narrow FOV): his own body in single player takes any
     * target of the main size (the PV test above has already found a main-pass view whose eye is over his feet) */
    if (!(fp_on && owner == 0) || st->color.width != cpb_main_w || st->color.height != cpb_main_h) {
        cpb_n_othertgt++;
        return;
    }
    cpb_owner_frame[owner] = frame + 1u;
    cpb_n_views++;
    if (fp_on && owner == 0) {
        int mode = cpb_fp_mode == 2 ? 2 : 1;
        if (g_wpn_marks != cpb_last_marks) {                        /* the weapon pass's begin markers keep coming: the late draw can be used */
            cpb_last_marks = g_wpn_marks;
            cpb_nomark = 0;
        } else if (cpb_nomark < 1000)
            cpb_nomark++;
        if (cpb_pend_ok)
            cpb_n_lost++;                                           /* last frame's body never met its marker */
        cpb_pend_ok = 0;
        cpb_tp_cal(pv);                                             /* a true view of his: learn the projection (third person without soldiers) */
        if (mode == 2)
            cpb_n_tptrue++;
        if (cpb_fp_pos && cpb_nomark < 30) {                        /* keep what the draw needs; it is made at the marker (cpb_pass_begin) */
            memcpy(cpb_pend_pv, pv, sizeof pv);
            memcpy(cpb_pend_vp, cpb_vp[0], sizeof cpb_pend_vp);
            memcpy(cpb_pend_cc[160], c[160], 4 * 16);
            cpb_pend_pg = *pg;
            cpb_pend_pg.consts = (const float (*)[4])cpb_pend_cc;
            cpb_pend_st = *st;
            cpb_pend_mode = mode;
            cpb_pend_frame = frame;
            cpb_pend_ok = 1;
        } else {
            cpb_n_early++;
            cpb_draw_player(pv, cpb_vp[0], &cpb_pl[0], st, pg, mode);
        }
    }
}

static void ghost_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    static uint32_t last_frame = 0xFFFFFFFFu;
    static double last_log;
    const float (*c)[4] = pg->consts;
    if (s_mpb_state >= 0)
        mpb_rec(st, pg, vin_n, gi, gi_n);
    if (cpb_state >= 0)
        cpb_hook(st, pg, vin_n, gi_n);
    if (g_nv_cg.on)
        cg_hook(st, pg, vin_n, gi, gi_n);
    if (g_nv_body_probe)
        body_probe(pg, vin_n, gi_n);
    if (!g_nv_ghost.on)
        return;
    if (g_nv_ghost.frame != last_frame) {
        last_frame = g_nv_ghost.frame;
        gh_frame_begin();
    }
    if (g_nv_ghost.fp && c)
        gh_main_match(st, c);                                   /* learns which colour target is the main pass */
    ghost_soldier(st, pg, vin_n, gi, gi_n);
    if (gh_cache_ok && gh_sp_ok && c && gh_drawn_frame != g_nv_ghost.frame && (g_nv_ghost.fp ? gh_main_match(st, c) : gh_eye_match(c))) {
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
        fprintf(stderr, "[GHOST4] cache %d batches | frames: drawn %u (eye path %u, soldier path %u), no trigger %u, texture-invalid %u | eye-matching draws last frame %u | SP drift %g | loop %s %.2f s rate %.2f | player speed %.2f moving %d eye height %.2f | fp %d, body from squad mate %d, squad mates known %d | body draw CPU %.3f ms avg, %.3f ms worst over %u calls\n",
                gh_bn, gh_n_drawn, gh_n_eyedraw, gh_n_soldierdraw, gh_n_notrig, gh_n_texbad, gh_n_eye_last, (double)gh_sp_drift,
                gh_take.ready ? "ready" : gh_take.rec >= 0 ? "recording" : "none", gh_take.tlast - gh_take.t0, gh_play_rate,
                (double)g_nv_ghost.speed, gh_pmove, (double)g_nv_ghost.eyeh, g_nv_ghost.fp, gh_cache_friend, g_nv_ghost.nfr,
                gh_cost_n ? gh_cost_sum * 1000.0 / gh_cost_n : 0.0, gh_cost_max * 1000.0, gh_cost_n);
        gh_cost_sum = gh_cost_max = 0.0;
        gh_cost_n = 0;
    }
}

/* DISMEMBERMENT (Recomp Settings "Dismemberment", ai_tuning.c): a soldier whose head was shot off is drawn without his head. The game
 * thread owns the identity: every frame it sends the position of each headless soldier object (slot id -> feet x y z), so the entry
 * follows the body however it slides or rolls. A soldier is skinned rigidly: every vertex names one bone, a bone is 4 palette rows. A
 * bone with all-zero rows collapses its vertices to a point, so nothing of it is drawn. Which bone is the head comes from the model's
 * own bind pose (the vertex positions before the bone matrix: the head bones sit above 1.5 m in every soldier batch, the neck at 1.49,
 * the chest below), so it is the same in every pose and for lying bodies; it is worked out once per batch hash.
 * The stump: the model's real hole is found once per batch hash (bind pose): the edges that belong to exactly one triangle that is not
 * part of the head (positions welded, so texture seams do not count) near the body axis above 1.3 m are the rim of the opening, where
 * the neck was (in the head batch) or the collar is (in the shirt batch). A cap is built from COPIES of those very vertices (same
 * position, uv and bone, so it bends with the body and fits the outline): a lip, an inner ring pulled in and down, and a dark centre, in
 * dark red meat colour (the vertex colour tinted). It is appended to the draw, so it is part of the soldier model for the game's own
 * lighting and shadows. Blood spurts from the rim's centre for 3.5 s as 3D puffs.
 * Cost: nothing while no soldier is headless (one early return).
 * RECOMP_DECAP_LOG=1 prints what is decided (and every 2 s per entry why a draw was or was not masked). */
extern int game_decap_get(void);
extern void blood_puff_hit(const float p[3], const float dir[3], float scale);
extern void blood_puff_jet(const float p[3], const float dir[3], float scale, int n);
extern void blood_puff_stream(const float p[3], const float dir[3], float pressure, float scale);
extern int blood_puff_cam_get(float rot[9], float t[3], float eye[3], float *tanh_, float *tanv);
static int s_dc_stream_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("RECOMP_BLOODSTREAM"); v = !(e && e[0] == '0'); } return v; }
static int s_dc_headpiece_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("RECOMP_HEADPIECE"); v = !(e && e[0] == '0'); } return v; }

#define DC_MAX 104                          /* 2026-12-23, was 32: 100 bodies stay and every one may be cut (ai_tuning.c DCL_MAX is the same number) */
#define DC_BATCHES 512
#define DC_RIMMAX 64
/* LIMBS: four limbs per soldier, index = kind * 2 + side (0 left arm, 1 right arm, 2 left leg, 3 right leg; side = sign of the bind-pose x).
 * A cut limb is cut at the elbow / knee: the bones beyond the joint collapse onto the joint point (the seam triangles become a flat fan that
 * closes the stump), a flesh cap sits on the stump, and the piece itself is drawn a second time as its own object: frozen bone rows from the
 * moment of the cut, the world matrix replaced by a falling / tumbling one (dc_limb_motion), the other bones collapsed onto the cut. */
#define DC_FZ 24                            /* one per batch and level of detail the piece was seen in (12 were too few: the piece vanished at some distances) */
#define DC_NB 42                            /* rows 0..167 are scanned for bones; the world matrix follows at c[168] */
#define DC_CAMROW 160                       /* c[160..167] are the CAMERA (view, view-projection), not bones 40/41: never written by a piece */
/* late = 1: this batch was first seen long after the cut (another level of detail, gear that came into view): its frozen rows are a different pose, so
 * the piece is rebuilt from where the joint (J) and the limb's direction (ax) were at THAT moment (A = the body's matrix then) */
typedef struct { uint64_t hash; float rows[168][4]; float A[12], J[3], ax[3]; int late; } DcFz;
typedef struct {
    int on, burst;
    uint64_t t0, spurt_ns;
    float A[12];                            /* the body's world matrix at the cut (3 rows of rotation + translation) */
    float C0[3], v[3], gz, rest_h;          /* the piece: its centre at the cut, launch speed, ground height, centre height at rest */
    float nax[3], theta, psi;               /* tumble: turn about nax by theta (limb axis to horizontal), yaw by psi */
    float tau;                              /* how long the throw carries it sideways (s): short = it drops in place */
    DcFz *fz;
    int nfz;
    float ax0[3], Lc;                       /* the limb's direction at the cut and the piece centre's distance beyond the joint */
    int floor_q;                            /* 1: the game thread has been asked for the floor under the landing place (gz) */
    uint64_t stream_ns, dlog_ns;            /* the hose of blood from the stump; the draw counter's clock */
    unsigned ndraw;                         /* draws of this piece since the last log line */
} DcLimb;   /* index 4 = the head (a piece of its own since 2026-12-16) */
typedef struct { int kind; float hit[3]; uint64_t ns; } DcReq;
typedef struct { int on; float pos[3]; float trk[3]; uint64_t trk_ns, miss_ns; uint64_t last_ns, t0, log_ns, spurt_ns, cap_ns, cap_hash; int burst; unsigned n_masked, n_far, n_nomask; uint64_t hnear;
                 int head; uint64_t head_ns, stream_ns; DcLimb lm[5]; DcReq req[4]; int nreq; uint64_t lcap_ns[5][2], lcap_hash[5][2];
                 float jw[4][3], ja[4][3], jA[4][12]; uint64_t jns[4]; } DcEnt;   /* the last world joint, limb axis and body matrix seen per limb (from any batch) */
typedef struct {
    uint64_t hash; uint64_t head; int nbones;   /* head: one bit per palette bone (the high-detail model has 40 of them) */
    uint64_t used;                          /* the bones this batch's vertices really follow: the only palette rows a severed piece may rewrite */
    int neckonly;                           /* a body batch whose head is a batch of its own (the high-detail model): it still gets the neck stump */
    int neck, logged;                       /* 1: a neck stump is built for this batch; 1: its first draw was logged */
    int ncv, nci, cap_nuse;                 /* the stump: vertices, indices (a draw of its own) */
    float *cv;                              /* ncv vertex records in the draw's layout */
    uint32_t *ci;
    float cen[3], cen_bone, rad;            /* the neck's top centre (bind pose), the bone value it follows, its radius */
    int lmok;                               /* limbs classified */
    uint64_t dist[4];                       /* the bones beyond the joint, per limb (bit = bone) */
    float jc[4][3];                         /* the real joint of each limb in this batch (bind pose): the seam between the body-side and the beyond bones, DC_EB when not found */
    int8_t prox[4], near_d[4];              /* the bone on the body side of the joint, the beyond bone nearest the joint (-1: none in this batch) */
    float bonev[DC_NB];                     /* the bone value in the vertex data, per bone */
    float *lcv[5][2]; uint32_t *lci[5][2];  /* the caps: [limb][0 on the stump, 1 on the piece]; limb 4 = the head's cut face (mirrored neck stump) */
    int lncv[5][2], lnci[5][2], lcap_nuse;
    float lcap_bone[5][2], lrad[5][2];
    int llogged[5][2];
} DcBat;
static DcEnt s_dc[DC_MAX];
static int s_dc_hi;                         /* the entries in use are below this */
static volatile LONG s_dc_n;
static SRWLOCK s_dc_lock = SRWLOCK_INIT;
static DcBat s_dcb[DC_BATCHES];
static uint64_t s_dcb_h[DC_BATCHES];        /* their hashes alone, for the search */
static int s_dcb_n;
static int s_dc_logon = -1;
static DcBat *s_dc_capbat;                  /* set by dc_hook: the draw just made gets its neck stump (dc_cap_draw) */
/* what the draw just made also gets (dc_lcap_draw): limb caps on the body, severed pieces, caps on the pieces */
typedef struct { DcBat *b; int idx; int piece; const float (*consts)[4]; int pi; } DcCapQ;
static DcCapQ s_dc_capq[8];
static int s_dc_ncq;
static int s_dc_pc[5], s_dc_npc;
static uint64_t s_dc_pdist[5];              /* the beyond-joint bones of each queued piece (for the log) */            /* limb indices of the pieces to draw after this batch (consts in s_dc_gp) */
static float s_dc_gp[5][192][4];

static void dc_entry_free(DcEnt *e)
{
    int i;
    for (i = 0; i < 5; i++) {
        free(e->lm[i].fz);
        e->lm[i].fz = NULL;
    }
}

/* a severed piece needs the floor under its landing place: the object's z is not it (a corpse's root can sit well above the ground, which left pieces
 * hanging). The game thread asks here, casts its ray, and answers. */
int nv2a_decap_floor_want(int *slot, int *li, float q[3], float from[3])
{
    int i, k, got = 0;
    AcquireSRWLockExclusive(&s_dc_lock);
    for (i = 0; i < s_dc_hi && !got; i++)
        for (k = 0; k < 5 && !got; k++) {
            DcLimb *lm = &s_dc[i].lm[k];
            if (!s_dc[i].on || !lm->on || lm->floor_q)
                continue;
            lm->floor_q = 1;
            *slot = i; *li = k;
            q[0] = lm->C0[0] + lm->v[0] * (lm->tau > 0.0f ? lm->tau : 0.25f);
            q[1] = lm->C0[1] + lm->v[1] * (lm->tau > 0.0f ? lm->tau : 0.25f);
            q[2] = lm->C0[2];
            from[0] = lm->C0[0]; from[1] = lm->C0[1]; from[2] = lm->C0[2];
            got = 1;
        }
    ReleaseSRWLockExclusive(&s_dc_lock);
    return got;
}

/* a wall is in the way of the throw: the piece goes only k of the distance */
void nv2a_decap_throw_scale(int slot, int li, float k)
{
    if (slot < 0 || slot >= DC_MAX || li < 0 || li >= 5 || !(k >= 0.0f && k <= 1.0f))
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    if (s_dc[slot].on && s_dc[slot].lm[li].on) {
        s_dc[slot].lm[li].v[0] *= k;
        s_dc[slot].lm[li].v[1] *= k;
    }
    ReleaseSRWLockExclusive(&s_dc_lock);
}

/* LIMB BLEED (2026-12-18, his request: a severed limb bleeds from its cut while it flies, drops mark the floor, a small pool when it lies still,
 * ~10 s). The game thread asks here every frame for each severed limb (not the head) younger than 11 s: out[i] = cut face (world) x y z, the
 * way out of the cut x y z, the piece's speed x y z, its age (s), 1 when it lies at rest; id[i] = slot * 8 + limb. The cut face of the piece is
 * the joint at the cut moved with the piece: C + R * (-ax0 * Lc) (dc_piece_x: world = C + R * (X - C0), and the joint was C0 - ax0 * Lc). */
static void dc_limb_motion(const DcLimb *lm, float t, float R[9], float C[3]);
int nv2a_limb_bleed_get(int max, int *id, float (*out)[11])
{
    int i, k, j, n = 0;
    uint64_t now = xbox_HostNowNs();
    if (max <= 0 || !s_dc_n)
        return 0;
    AcquireSRWLockExclusive(&s_dc_lock);
    for (i = 0; i < s_dc_hi && n < max; i++) {
        if (!s_dc[i].on)
            continue;
        for (k = 0; k < 5 && n < max; k++) {      /* 0..3 the limbs, 4 the head (his 12-18 request: the head bleeds the same) */
            const DcLimb *lm = &s_dc[i].lm[k];
            float t, R[9], C[3], R1[9], C1[3], tl, zr, z0, vz, tau, *o;
            if (!lm->on || !lm->t0 || now < lm->t0)
                continue;
            t = (float)((double)(now - lm->t0) * 1e-9);
            if (t > 11.0f)
                continue;
            dc_limb_motion(lm, t, R, C);
            dc_limb_motion(lm, t > 0.02f ? t - 0.02f : 0.0f, R1, C1);
            o = out[n];
            for (j = 0; j < 3; j++) {
                float a = -(R[j * 3] * lm->ax0[0] + R[j * 3 + 1] * lm->ax0[1] + R[j * 3 + 2] * lm->ax0[2]);
                o[3 + j] = a;
                o[j] = C[j] + a * lm->Lc;
                o[6 + j] = t > 0.02f ? (C[j] - C1[j]) / 0.02f : lm->v[j];
            }
            /* at rest: landed (one small bounce done), the slide over (4 tau), turned flat */
            z0 = lm->C0[2]; zr = lm->gz + lm->rest_h; vz = lm->v[2]; tau = lm->tau > 0.0f ? lm->tau : 0.25f;
            tl = 0.0f;
            if (z0 > zr) {
                float vb;
                tl = (vz + sqrtf(vz * vz + 2.0f * 9.8f * (z0 - zr))) / 9.8f;
                vb = -(vz - 9.8f * tl) * 0.25f;
                if (vb > 0.35f)
                    tl += 2.0f * vb / 9.8f;
            }
            o[9] = t;
            o[10] = (t > tl + 0.4f && t > 4.0f * tau) ? 1.0f : 0.0f;
            id[n] = i * 8 + k;
            n++;
        }
    }
    ReleaseSRWLockExclusive(&s_dc_lock);
    return n;
}

void nv2a_decap_floor_set(int slot, int li, float z)
{
    if (slot < 0 || slot >= DC_MAX || li < 0 || li >= 5)
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    if (s_dc[slot].on && s_dc[slot].lm[li].on)
        s_dc[slot].lm[li].gz = z;
    ReleaseSRWLockExclusive(&s_dc_lock);
}

/* the game thread, every frame: headless soldier number id has his feet at (x, y, z) */
void nv2a_decap_set(int id, float x, float y, float z)
{
    int i;
    LONG n = 0;
    uint64_t now = xbox_HostNowNs();
    if (id < 0 || id >= DC_MAX)
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    if (!s_dc[id].on) {
        dc_entry_free(&s_dc[id]);
        memset(&s_dc[id], 0, sizeof s_dc[id]);
        s_dc[id].on = 1;
        s_dc[id].t0 = now;
        if (id >= s_dc_hi)
            s_dc_hi = id + 1;
        for (i = 0; i < DC_MAX; i++)
            n += s_dc[i].on;
        s_dc_n = n;
    }
    s_dc[id].pos[0] = x; s_dc[id].pos[1] = y; s_dc[id].pos[2] = z;
    s_dc[id].last_ns = now;
    ReleaseSRWLockExclusive(&s_dc_lock);
}

void nv2a_decap_drop(int id)
{
    int i;
    LONG n = 0;
    if (id < 0 || id >= DC_MAX)
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    dc_entry_free(&s_dc[id]);
    s_dc[id].on = 0;
    for (i = 0; i < DC_MAX; i++)
        n += s_dc[i].on;
    s_dc_n = n;
    ReleaseSRWLockExclusive(&s_dc_lock);
}

/* GIBS (mygame gibs.c): a soldier a blast took apart is not drawn at all. The game thread sends his feet position every frame; a soldier
 * draw near it (his body and the gun in his hands: same program, same matrix) is dropped. While the death animation still walks him the
 * entry follows his draws; once he lies still the draw's matrix does not change any more and only that exact place is matched, so a
 * living soldier who walks over the spot stays visible. */
#define GIB_HIDE_MAX 128
static struct { int on, have, logged; float pos[3], trk[3]; uint64_t t0, move_ns, seen_ns; float M[12]; uint64_t still_ns; int lock; } s_gibh[GIB_HIDE_MAX];
static volatile LONG s_gibh_n;

/* THE OTHER SOLDIERS (2026-12-23). An entry whose body had not been drawn for half a second (out of view, or never matched) took ANY soldier
 * draw within 0.35 m of its place and then followed it: a living man standing where another was blown apart lost his body, and only the gun
 * in his hands (its own matrix, at the height of the hands) stayed on screen. So the game thread sends where every soldier who is NOT blown
 * apart stands (nv2a_sol_begin / add / end, once a frame) and a draw at one of those places is never taken, unless it is the corpse's own
 * matrix to the last digit. The last four frames are kept: the renderer runs a little behind the game. */
#define SOL_MAX 160
#define SOL_HIST 4
typedef struct { float p[3]; uint32_t obj; int alive, lod; float fade; } SolPos;
static SolPos s_sol[SOL_HIST][SOL_MAX];
static int s_sol_n[SOL_HIST], s_sol_w, s_sol_wn;
static SRWLOCK s_sol_lock = SRWLOCK_INIT;

void nv2a_sol_begin(void) { AcquireSRWLockExclusive(&s_sol_lock); s_sol_wn = 0; }
void nv2a_sol_add(uint32_t obj, float x, float y, float z, int alive, int lod, float fade)
{
    SolPos *q;
    if (s_sol_wn >= SOL_MAX)
        return;
    q = &s_sol[(s_sol_w + 1) % SOL_HIST][s_sol_wn++];
    q->p[0] = x; q->p[1] = y; q->p[2] = z; q->obj = obj; q->alive = alive; q->lod = lod; q->fade = fade;
}
void nv2a_sol_end(void)
{
    s_sol_w = (s_sol_w + 1) % SOL_HIST;
    s_sol_n[s_sol_w] = s_sol_wn;
    ReleaseSRWLockExclusive(&s_sol_lock);
}
/* he was blown apart or cut just now: his places of the last frames must not protect his own body */
void nv2a_sol_forget(uint32_t obj)
{
    int h, i;
    AcquireSRWLockExclusive(&s_sol_lock);
    for (h = 0; h < SOL_HIST; h++)
        for (i = 0; i < s_sol_n[h]; i++)
            if (s_sol[h][i].obj == obj) { s_sol[h][i].alive = 0; s_sol[h][i].p[2] = -1e9f; }
    ReleaseSRWLockExclusive(&s_sol_lock);
}

/* the nearest other soldier to a draw at (x, y, z): his distance over the ground, 1e9 when none is within a metre. live = only living ones */
static float sol_near(float x, float y, float z, int live, uint32_t *obj)
{
    float bd = 1.0f;
    int h, i;
    AcquireSRWLockShared(&s_sol_lock);
    for (h = 0; h < SOL_HIST; h++)
        for (i = 0; i < s_sol_n[h]; i++) {
            const SolPos *q = &s_sol[h][i];
            float dx = x - q->p[0], dy = y - q->p[1], d;
            if ((live && !q->alive) || fabsf(dx) > bd || fabsf(dy) > bd || fabsf(z - q->p[2]) > 0.6f)
                continue;
            d = sqrtf(dx * dx + dy * dy);
            if (d < bd) { bd = d; if (obj) *obj = q->obj; }
        }
    ReleaseSRWLockShared(&s_sol_lock);
    return bd < 1.0f ? bd : 1e9f;
}
static int mat12_same(const float *a, const float *b)
{
    int k;
    for (k = 0; k < 12; k++)
        if (!(fabsf(a[k] - b[k]) < 0.003f))
            return 0;
    return 1;
}

static void gibh_count(void)
{
    int i;
    LONG n = 0;
    for (i = 0; i < GIB_HIDE_MAX; i++)
        n += s_gibh[i].on;
    s_gibh_n = n;
}

void nv2a_gib_set(int id, float x, float y, float z)
{
    uint64_t now = xbox_HostNowNs();
    if (id < 0 || id >= GIB_HIDE_MAX)
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    if (!s_gibh[id].on) {
        memset(&s_gibh[id], 0, sizeof s_gibh[id]);
        s_gibh[id].on = 1;
        s_gibh[id].t0 = now;
    } else if (fabsf(x - s_gibh[id].pos[0]) + fabsf(y - s_gibh[id].pos[1]) + fabsf(z - s_gibh[id].pos[2]) > 0.03f)
        { s_gibh[id].move_ns = now; s_gibh[id].lock = 0; }
    s_gibh[id].pos[0] = x; s_gibh[id].pos[1] = y; s_gibh[id].pos[2] = z;
    gibh_count();
    ReleaseSRWLockExclusive(&s_dc_lock);
}

void nv2a_gib_drop(int id)
{
    if (id < 0 || id >= GIB_HIDE_MAX)
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    s_gibh[id].on = 0;
    gibh_count();
    ReleaseSRWLockExclusive(&s_dc_lock);
}

void nv2a_gib_clear(void)
{
    AcquireSRWLockExclusive(&s_dc_lock);
    memset(s_gibh, 0, sizeof s_gibh);
    s_gibh_n = 0;
    ReleaseSRWLockExclusive(&s_dc_lock);
}

static void hole_clear(void);
void nv2a_decap_clear(void)
{
    int i;
    hole_clear();
    AcquireSRWLockExclusive(&s_dc_lock);
    for (i = 0; i < DC_MAX; i++)
        dc_entry_free(&s_dc[i]);
    memset(s_dc, 0, sizeof s_dc);
    s_dc_n = 0;
    s_dc_hi = 0;
    ReleaseSRWLockExclusive(&s_dc_lock);
}

/* the game thread, once per cut: kind 0 the head, 1 an arm, 2 a leg; (hx, hy, hz) is where the bullet hit (world). The renderer picks the
 * side (left / right) from the draw: the limb whose joint is nearest to the hit. */
void nv2a_decap_cut(int id, int kind, float hx, float hy, float hz)
{
    uint64_t now = xbox_HostNowNs();
    DcEnt *e;
    if (id < 0 || id >= DC_MAX || kind < 0 || kind > 2)
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    e = &s_dc[id];
    if (e->on) {
        if (kind == 0) {
            if (!e->head) { e->head = 1; e->head_ns = now; }
        } else if (e->nreq < 4) {
            e->req[e->nreq].kind = kind;
            e->req[e->nreq].hit[0] = hx; e->req[e->nreq].hit[1] = hy; e->req[e->nreq].hit[2] = hz;
            e->req[e->nreq].ns = now;
            e->nreq++;
        }
    }
    ReleaseSRWLockExclusive(&s_dc_lock);
}

/* The neck stump. Not found from the mesh's topology (a soldier is cut into several batches, the collar is a shell of its own: a rim read from one
 * batch is only a piece of the opening). It is a small fixed mesh in the bind pose: a lumpy dome on the top of the neck bone, with a short skirt that
 * goes down into the neck, skinned to that bone (the non-head bone with the highest vertices inside the neck's cylinder: |x| < 7.5 cm, y -6..11.5
 * cm, z 1.38..1.52 m), so it bends, falls and lies with the body, under the game's own lights. It is drawn as a draw of its own right after the
 * batch (the way the heal syringe is), painted with the picture mods\recomp\decap\flesh.png (a procedural dark red flesh when the file is missing). */
#define DC_FLESH_SLOT 1024u                 /* the GPU texture slot after the game's TEXDEC_SLOTS (GPU_TEX_SLOTS is one larger) */
#define DC_RING 16
extern uint32_t *decap_flesh_load(uint32_t *w, uint32_t *h);
static uint32_t *s_dc_fl_px;
static uint32_t s_dc_fl_off[12], s_dc_fl_w[12], s_dc_fl_h[12], s_dc_fl_n;
static int s_dc_fl_state;                   /* 0 not tried, 1 ready, -1 failed */
static int s_dc_fl_file;                    /* 1: the picture came from the file */

static float dc_noise(uint32_t a, uint32_t b)
{
    uint32_t h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA6Bu;
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
    return (float)(h & 0xFFFFu) / 32767.5f - 1.0f;           /* -1..1 */
}

static int dc_flesh_get(void)
{
    uint32_t w = 0, h = 0, *px, total = 0, l, i, x, y;
    if (s_dc_fl_state)
        return s_dc_fl_state > 0;
    s_dc_fl_state = -1;
    px = decap_flesh_load(&w, &h);
    if (px && (w < 8 || h < 8 || w > 1024 || h > 1024)) {
        free(px);
        px = NULL;
    }
    s_dc_fl_file = px != NULL;
    if (!px) {                                  /* no picture: dark red meat, noisy */
        w = h = 64;
        px = (uint32_t *)malloc((size_t)w * h * 4);
        if (!px)
            return 0;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                float n = 0.5f + 0.5f * dc_noise(x / 3u + 11u, y / 3u + 5u), m = 0.5f + 0.5f * dc_noise(x * 7u + 3u, y * 5u + 1u);
                uint32_t r = (uint32_t)(70.0f + 90.0f * n), g = (uint32_t)(6.0f + 20.0f * m * n), b = (uint32_t)(8.0f + 14.0f * m);
                px[y * w + x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
    }
    for (i = 0; i < w * h; i++)
        px[i] |= 0xFF000000u;
    s_dc_fl_n = 0;
    {   /* the mip chain: 2 x 2 boxes */
        uint32_t cw = w, ch = h;
        for (l = 0; l < 12; l++) {
            s_dc_fl_off[l] = total; s_dc_fl_w[l] = cw; s_dc_fl_h[l] = ch;
            total += cw * ch;
            s_dc_fl_n++;
            if (cw == 1 && ch == 1)
                break;
            cw = cw > 1 ? cw / 2 : 1;
            ch = ch > 1 ? ch / 2 : 1;
        }
    }
    s_dc_fl_px = (uint32_t *)malloc((size_t)total * 4);
    if (!s_dc_fl_px) {
        free(px);
        return 0;
    }
    memcpy(s_dc_fl_px, px, (size_t)w * h * 4);
    free(px);
    for (l = 1; l < s_dc_fl_n; l++) {
        const uint32_t *s = s_dc_fl_px + s_dc_fl_off[l - 1];
        uint32_t *d = s_dc_fl_px + s_dc_fl_off[l], sw = s_dc_fl_w[l - 1], sh = s_dc_fl_h[l - 1];
        for (y = 0; y < s_dc_fl_h[l]; y++)
            for (x = 0; x < s_dc_fl_w[l]; x++) {
                uint32_t x0 = x * 2 < sw ? x * 2 : sw - 1, x1 = x * 2 + 1 < sw ? x * 2 + 1 : sw - 1;
                uint32_t y0 = y * 2 < sh ? y * 2 : sh - 1, y1 = y * 2 + 1 < sh ? y * 2 + 1 : sh - 1;
                uint32_t p[4] = { s[y0 * sw + x0], s[y0 * sw + x1], s[y1 * sw + x0], s[y1 * sw + x1] }, ch2, o = 0xFF000000u;
                for (ch2 = 0; ch2 < 24; ch2 += 8)
                    o |= (((p[0] >> ch2 & 255u) + (p[1] >> ch2 & 255u) + (p[2] >> ch2 & 255u) + (p[3] >> ch2 & 255u) + 2u) / 4u) << ch2;
                d[y * s_dc_fl_w[l] + x] = o;
            }
    }
    s_dc_fl_state = 1;
    fprintf(stderr, "[DECAP] flesh texture: %s, %ux%u, %u levels\n", s_dc_fl_file ? "mods\\recomp\\decap\\flesh.png" : "procedural (flesh.png not found)", s_dc_fl_w[0], s_dc_fl_h[0], s_dc_fl_n);
    return 1;
}

/* the limbs' own pictures: mods\recomp\decap\arm.png (a cut arm: muscle, tendons, bone) and leg.png (a cut leg), cropped from his photos. Missing: the neck's
 * flesh picture is used. */
#define DC_ARM_SLOT 1032u
#define DC_LEG_SLOT 1033u
extern uint32_t *decap_flesh_load_n(int which, uint32_t *w, uint32_t *h);
typedef struct { uint32_t *px; uint32_t off[12], w[12], h[12], n; int state; } DcTex;
static DcTex s_dct[2];
static DcTex *dc_tex_limb(int idx)
{
    DcTex *t = &s_dct[idx < 2 ? 0 : 1];
    uint32_t w = 0, h = 0, *px, total = 0, l, i, x, y, cw, ch;
    if (t->state)
        return t->state > 0 ? t : NULL;
    t->state = -1;
    px = decap_flesh_load_n(idx < 2 ? 1 : 2, &w, &h);
    if (px && (w < 8 || h < 8 || w > 1024 || h > 1024)) {
        free(px);
        px = NULL;
    }
    if (!px)
        return NULL;
    cw = w; ch = h;
    for (l = 0; l < 12; l++) {
        t->off[l] = total; t->w[l] = cw; t->h[l] = ch;
        total += cw * ch;
        t->n++;
        if (cw == 1 && ch == 1)
            break;
        cw = cw > 1 ? cw / 2 : 1;
        ch = ch > 1 ? ch / 2 : 1;
    }
    t->px = (uint32_t *)malloc((size_t)total * 4);
    if (!t->px) {
        free(px);
        t->n = 0;
        return NULL;
    }
    memcpy(t->px, px, (size_t)w * h * 4);
    free(px);
    for (i = 0; i < w * h; i++)
        t->px[i] |= 0xFF000000u;
    for (l = 1; l < t->n; l++) {
        const uint32_t *s = t->px + t->off[l - 1];
        uint32_t *d = t->px + t->off[l], sw = t->w[l - 1], sh = t->h[l - 1];
        for (y = 0; y < t->h[l]; y++)
            for (x = 0; x < t->w[l]; x++) {
                uint32_t x0 = x * 2 < sw ? x * 2 : sw - 1, x1 = x * 2 + 1 < sw ? x * 2 + 1 : sw - 1;
                uint32_t y0 = y * 2 < sh ? y * 2 : sh - 1, y1 = y * 2 + 1 < sh ? y * 2 + 1 : sh - 1;
                uint32_t p[4] = { s[y0 * sw + x0], s[y0 * sw + x1], s[y1 * sw + x0], s[y1 * sw + x1] }, ch2, o = 0xFF000000u;
                for (ch2 = 0; ch2 < 24; ch2 += 8)
                    o |= (((p[0] >> ch2 & 255u) + (p[1] >> ch2 & 255u) + (p[2] >> ch2 & 255u) + (p[3] >> ch2 & 255u) + 2u) / 4u) << ch2;
                d[y * t->w[l] + x] = o;
            }
    }
    t->state = 1;
    fprintf(stderr, "[DECAP] %s texture: %ux%u, %u levels\n", idx < 2 ? "arm" : "leg", t->w[0], t->h[0], t->n);
    return t;
}

/* where the neck is in one batch, and its stump mesh (b->head must be set) */
static void dc_neck(DcBat *b, const Nv2aGpuProgram *pg, uint32_t vin_n)
{
    uint32_t nuse = pg->nused, v, i, r;
    int cnt[DC_NB], k, best = -1;
    float zsum[DC_NB], ztop[DC_NB], rmax[DC_NB], bonev[DC_NB];
    if ((!b->head && !b->neckonly) || nuse * 4 > 64 || nuse < 5)
        return;
    for (k = 0; k < DC_NB; k++) { cnt[k] = 0; zsum[k] = 0.0f; ztop[k] = 0.0f; rmax[k] = 0.0f; bonev[k] = 0.0f; }
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
        int row = (int)(bw[0] + 96.5f), bi;
        float dx, dy, d;
        if (row < 0 || row > 4 * DC_NB - 4)
            continue;
        bi = row >> 2;
        if (b->head & (1ull << bi))
            continue;
        if (p[2] < 1.38f || p[2] > 1.52f || fabsf(p[0]) > 0.075f || p[1] < -0.06f || p[1] > 0.115f)
            continue;
        cnt[bi]++;
        zsum[bi] += p[2];
        if (p[2] > ztop[bi]) ztop[bi] = p[2];
        dx = p[0]; dy = p[1] - 0.03f;
        d = sqrtf(dx * dx + dy * dy);
        if (d > rmax[bi]) rmax[bi] = d;
        bonev[bi] = bw[0];
    }
    for (k = 0; k < DC_NB; k++)
        if (cnt[k] >= 3 && (best < 0 || zsum[k] / (float)cnt[k] > zsum[best] / (float)cnt[best]))
            best = k;
    if (best < 0 || ztop[best] < 1.40f) {
        if (s_dc_logon > 0)
            fprintf(stderr, "[DECAP] batch %016llX neck: no neck bone in the cylinder -> no stump\n", (unsigned long long)b->hash);
        return;
    }
    {
        float rad = rmax[best] * 1.10f, zt = ztop[best], cx = 0.0f, cy = 0.03f;
        const uint32_t nrow = 6, nv = 1u + DC_RING * nrow;        /* rows: skirt, lip, three dome rings, the centre */
        float *cv = (float *)malloc((size_t)nv * nuse * 16);
        uint32_t *ci = (uint32_t *)malloc((size_t)DC_RING * 5 * 12 * 4);
        uint32_t ni = 0;
        static const float rf[5] = { 0.97f, 1.04f, 0.78f, 0.50f, 0.25f };
        static const float dz[5] = { -0.030f, -0.004f, 0.006f, 0.016f, 0.021f };
        if (rad < 0.050f) rad = 0.050f;
        if (rad > 0.075f) rad = 0.075f;
        if (!cv || !ci) { free(cv); free(ci); return; }
        for (i = 0; i < nv; i++) {
            float *q = cv + (size_t)i * nuse * 4, *pp, *uv, *cc, *nn, *bb;
            float x, y, z, nx, ny, nz, nl;
            uint32_t row_i = i == 0 ? 5u : (i - 1u) / DC_RING, ang = i == 0 ? 0u : (i - 1u) % DC_RING;
            float a = (float)ang * (6.2831853f / (float)DC_RING), ca = cosf(a), sa = sinf(a);
            for (k = 0; k < (int)nuse * 4; k++)
                q[k] = (k & 3) == 3 ? 1.0f : 0.0f;
            pp = q + (size_t)pg->slot[0] * 4;
            uv = q + (size_t)pg->slot[1] * 4;
            cc = q + (size_t)pg->slot[2] * 4;
            nn = q + (size_t)pg->slot[3] * 4;
            bb = q + (size_t)pg->slot[4] * 4;
            if (row_i == 5) {                                       /* the centre of the dome */
                x = cx; y = cy; z = zt + 0.022f + 0.004f * dc_noise(77u, 5u);
                nx = 0.0f; ny = 0.0f; nz = 1.0f;
            } else {
                float f = rf[row_i], rr = rad * f * (1.0f + (row_i == 0 ? 0.0f : 0.06f * dc_noise(ang + 1u, row_i + 40u)));
                x = cx + ca * rr; y = cy + sa * rr;
                z = zt + dz[row_i] + (row_i >= 2 ? 0.005f * dc_noise(ang + 9u, row_i + 3u) : row_i == 1 ? 0.003f * dc_noise(ang + 2u, 7u) : 0.0f);
                if (row_i == 0)      { nx = ca; ny = sa; nz = 0.0f; }
                else if (row_i == 1) { nx = ca * 0.8f; ny = sa * 0.8f; nz = 0.6f; }
                else                 { nx = ca * 0.35f * f; ny = sa * 0.35f * f; nz = 1.0f; }
            }
            nl = sqrtf(nx * nx + ny * ny + nz * nz);
            pp[0] = x; pp[1] = y; pp[2] = z;
            uv[0] = 0.5f + (x - cx) / (2.0f * rad) * 0.84f;
            uv[1] = 0.5f + (y - cy) / (2.0f * rad) * 0.84f;
            cc[0] = cc[1] = cc[2] = 0.498f;
            nn[0] = nx / nl; nn[1] = ny / nl; nn[2] = nz / nl;
            bb[0] = bonev[best]; bb[1] = 0.0f; bb[2] = 0.0f;
        }
        for (r = 0; r < 4; r++)                                     /* the rings, outside in: skirt-lip-dome rings */
            for (i = 0; i < DC_RING; i++) {
                uint32_t a0 = 1u + r * DC_RING + i, a1 = 1u + r * DC_RING + (i + 1u) % DC_RING, b0 = a0 + DC_RING, b1 = a1 + DC_RING;
                ci[ni++] = a0; ci[ni++] = a1; ci[ni++] = b0;   ci[ni++] = a0; ci[ni++] = b0; ci[ni++] = a1;
                ci[ni++] = a1; ci[ni++] = b1; ci[ni++] = b0;   ci[ni++] = a1; ci[ni++] = b0; ci[ni++] = b1;
            }
        for (i = 0; i < DC_RING; i++) {                             /* the innermost ring to the centre */
            uint32_t a0 = 1u + 4u * DC_RING + i, a1 = 1u + 4u * DC_RING + (i + 1u) % DC_RING;
            ci[ni++] = 0; ci[ni++] = a0; ci[ni++] = a1;   ci[ni++] = 0; ci[ni++] = a1; ci[ni++] = a0;
        }
        b->cv = cv; b->ci = ci; b->ncv = (int)nv; b->nci = (int)ni; b->cap_nuse = (int)nuse;
        b->cen[0] = cx; b->cen[1] = cy; b->cen[2] = zt + 0.01f; b->cen_bone = bonev[best]; b->rad = rad;
        b->neck = 1;
        if (s_dc_logon > 0)
            fprintf(stderr, "[DECAP] batch %016llX neck: bone %d (value %.0f, %d vertices in the cylinder), top z %.3f, radius %.3f -> stump built (%u vertices, %u indices)\n",
                    (unsigned long long)b->hash, best, (double)bonev[best], cnt[best], (double)zt, (double)rad, nv, ni);
    }
}

/* the stump's own draw, right after the batch it belongs to (the state of that batch, the finished program, the soldier's bone matrices) */
static void dc_cap_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    DcBat *b = s_dc_capbat;
    s_dc_capbat = NULL;
    if (!b)
        return;
    if (!b->cv || b->cap_nuse != (int)pg->nused || !dc_flesh_get()) {
        if (!b->logged) {
            b->logged = 1;
            fprintf(stderr, "[DECAP] stump NOT drawn: batch %016llX cv %d nuse %d/%u flesh %d\n", (unsigned long long)b->hash, b->cv != NULL, b->cap_nuse, pg->nused, s_dc_fl_state);
        }
        return;
    }
    {
        Nv2aGpuState s2 = *st;
        Nv2aGpuProgram g2 = *pg;
        s2.tex[0].valid = 1;
        s2.tex[0].slot = DC_FLESH_SLOT;
        s2.tex[0].version = 1;
        s2.tex[0].argb = s_dc_fl_px;
        s2.tex[0].levels = s_dc_fl_n;
        s2.tex[0].lv_off = s_dc_fl_off;
        s2.tex[0].lv_w = s_dc_fl_w;
        s2.tex[0].lv_h = s_dc_fl_h;
        s2.tex[0].from_surface = 0;
        s2.tex[0].force_alpha = 0;
        s2.rs.blend_enable = 0;
        s2.alpha_test = 0;
        g2.vin = (const float (*)[4])b->cv;
        nv2a_gpu_draw_program(&s2, &g2, (uint32_t)b->ncv, b->ci, (uint32_t)b->nci);
    }
    if (!b->logged) {
        b->logged = 1;
        fprintf(stderr, "[DECAP] stump drawn (first): batch %016llX, neck bone value %.0f, radius %.3f, %d vertices, %d indices, flesh %s\n", (unsigned long long)b->hash,
                (double)b->cen_bone, (double)b->rad, b->ncv, b->nci, s_dc_fl_file ? "flesh.png" : "procedural");
    }
}

/* ---- LIMBS ---- */
/* the joints in the bind pose (the elbow, the knee: the boundary between the two bones) and the direction from the joint to the cut-away part */
static const float DC_EB[4][3] = { { -0.380f, -0.010f, 1.165f }, { 0.380f, -0.010f, 1.165f }, { -0.115f, 0.030f, 0.520f }, { 0.115f, 0.030f, 0.520f } };
static const float DC_AXB[4][3] = { { -0.700f, 0.030f, -0.714f }, { 0.700f, 0.030f, -0.714f }, { -0.070f, 0.030f, -0.997f }, { 0.070f, 0.030f, -0.997f } };

/* the point p (bind pose) through bone k's rows (3 rows of 4 at c[4k]) */
static void dc_mat_apply(const float (*c)[4], int k, const float p[3], float out[3])
{
    int j;
    for (j = 0; j < 3; j++)
        out[j] = c[4 * k + j][0] * p[0] + c[4 * k + j][1] * p[1] + c[4 * k + j][2] * p[2] + c[4 * k + j][3];
}

/* The soldiers' vertex program also draws VEHICLES. A man's bind pose fits in a box about him; a tank (metres long) does not. Everything that
 * edits soldiers asks this first: without it the needle filter removed a tank's large plates and left its tracks and wheels floating. */
static int dc_human_batch(const Nv2aGpuProgram *pg, uint32_t vin_n, int *nbones)
{
    uint32_t v, nuse = pg->nused;
    uint64_t seen = 0;
    int n = 0;
    float xmax = 0.0f, zmax = -10.0f;
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        int row = (int)(pg->vin[(size_t)v * nuse + pg->slot[4]][0] + 96.5f);
        if (!(fabsf(p[0]) <= 1.15f && fabsf(p[1]) <= 0.85f && p[2] >= -0.40f && p[2] <= 2.35f))
            return 0;
        if (fabsf(p[0]) > xmax) xmax = fabsf(p[0]);
        if (p[2] > zmax) zmax = p[2];
        if (row >= 0 && row < 4 * DC_NB)
            seen |= 1ull << (row >> 2);
    }
    if (xmax < 0.07f && zmax < 0.6f)          /* a gun: thin, on the middle line, at the ground of its own space. It was cut up as "legs" */
        return 0;
    for (; seen; seen &= seen - 1)
        n++;
    if (nbones)
        *nbones = n;
    return 1;
}

/* is the bind-pose point p on the far side of limb li's cut (the elbow / knee at jc)? Decided from the vertex's own place, not from its bone: the
 * models split their bones differently and a bone-based choice left forearms and shins on the body */
static int dc_beyond(const float *p, int li, const float jc[3])
{
    float d[3], ax, perp2;
    int j;
    for (j = 0; j < 3; j++) d[j] = p[j] - jc[j];
    ax = d[0] * DC_AXB[li][0] + d[1] * DC_AXB[li][1] + d[2] * DC_AXB[li][2];
    if (!(ax > 0.0f) || ax > 0.80f || ((li & 1) ? p[0] <= 0.0f : p[0] >= 0.0f))
        return 0;
    perp2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2] - ax * ax;
    if (li < 2)
        return fabsf(p[0]) > 0.28f && perp2 < 0.16f * 0.16f;
    return fabsf(p[0]) < 0.45f && perp2 < 0.28f * 0.28f;
}

static void dc_collapse(float (*g)[4], int k, const float p[3])
{
    int j;
    for (j = 0; j < 3; j++) {
        g[4 * k + j][0] = g[4 * k + j][1] = g[4 * k + j][2] = 0.0f;
        g[4 * k + j][3] = p[j];
    }
    g[4 * k + 3][0] = g[4 * k + 3][1] = g[4 * k + 3][2] = g[4 * k + 3][3] = 0.0f;
}

/* a limb's stump (piece = 0: on the body, the dome points away from the body) or the cut face of the piece (piece = 1: the dome points back
 * at the body): the same lumpy flesh dome as the neck, a disc at the joint across the limb's axis, skinned to `bone` */
/* the limb's own cross-section at the cut: the vertices of `bone` that form the ring nearest the seam (side 0: the body-side bone, the ring just before the
 * joint; side 1: the beyond bone, just after it). Gives the ring's centre (bind pose) and its radius in DC_RING directions round it, measured from the
 * real vertices, so the cap is the shape of the sleeve and not a circle. Returns the number of vertices used (0: not enough, use a circle). */
static void dc_limb_basis(int idx, float a[3], float u[3], float w[3])
{
    float ref[3] = { 0.0f, 1.0f, 0.0f }, l;
    int k;
    for (k = 0; k < 3; k++) a[k] = DC_AXB[idx][k];
    if (fabsf(a[1]) > 0.9f) { ref[0] = 1.0f; ref[1] = 0.0f; }
    u[0] = a[1] * ref[2] - a[2] * ref[1]; u[1] = a[2] * ref[0] - a[0] * ref[2]; u[2] = a[0] * ref[1] - a[1] * ref[0];
    l = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    u[0] /= l; u[1] /= l; u[2] /= l;
    w[0] = a[1] * u[2] - a[2] * u[1]; w[1] = a[2] * u[0] - a[0] * u[2]; w[2] = a[0] * u[1] - a[1] * u[0];
}
static int dc_rim(const DcBat *b, int idx, const Nv2aGpuProgram *pg, uint32_t vin_n, int bone0, int bone1, float ctr[3], float rp[DC_RING])
{
    /* the seam ring is split between the two bones (each vertex has one bone), so both bones' vertices nearest the joint are used together */
    uint32_t nuse = pg->nused, v, ns = 0;
    float a[3], u[3], w[3], lim0 = -1e9f, lim1 = 1e9f, su = 0.0f, sw = 0.0f, mean = 0.0f;
    float sx[96], sy[96];
    int k, pass, i;
    if (bone0 < 0 && bone1 < 0)
        return 0;
    dc_limb_basis(idx, a, u, w);
    for (pass = 0; pass < 2; pass++)
        for (v = 0; v < vin_n; v++) {
            const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
            const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
            int row = (int)(bw[0] + 96.5f), bk = row >> 2, take = 0;
            float d[3], ax, du, dw;
            if (row < 0 || row > 4 * DC_NB - 1 || (bk != bone0 && bk != bone1))
                continue;
            for (k = 0; k < 3; k++) d[k] = p[k] - b->jc[idx][k];
            ax = d[0] * a[0] + d[1] * a[1] + d[2] * a[2];
            du = d[0] * u[0] + d[1] * u[1] + d[2] * u[2];
            dw = d[0] * w[0] + d[1] * w[1] + d[2] * w[2];
            if (du * du + dw * dw > 0.15f * 0.15f)
                continue;
            if (bk == bone0 && ax <= 0.03f) {               /* the body-side bone: the ring just before the joint */
                if (pass == 0) { if (ax > lim0) lim0 = ax; }
                else if (ax >= lim0 - 0.025f) take = 1;
            } else if (bk == bone1 && ax >= -0.03f) {       /* the beyond bone: the ring just after it */
                if (pass == 0) { if (ax < lim1) lim1 = ax; }
                else if (ax <= lim1 + 0.025f) take = 1;
            }
            if (pass == 1 && take && ns < 96u) { sx[ns] = du; sy[ns] = dw; su += du; sw += dw; ns++; }
        }
    if (ns < 4u)
        return 0;
    su /= (float)ns; sw /= (float)ns;
    {
        float sa[96], sr[96];
        for (i = 0; i < (int)ns; i++) {
            float dx = sx[i] - su, dy = sy[i] - sw;
            sa[i] = atan2f(dy, dx);
            sr[i] = sqrtf(dx * dx + dy * dy);
            mean += sr[i];
        }
        mean /= (float)ns;
        if (mean < 0.015f)
            return 0;
        {   /* a real sleeve goes all the way round: a strap or a pouch is a partial ring and gets the plain circle */
            float gap = 0.0f, rmin = 1e9f, rmax = 0.0f;
            int j2;
            for (i = 1; i < (int)ns; i++) {
                float ka = sa[i], kr = sr[i];
                j2 = i - 1;
                while (j2 >= 0 && sa[j2] > ka) { sa[j2 + 1] = sa[j2]; sr[j2 + 1] = sr[j2]; j2--; }
                sa[j2 + 1] = ka; sr[j2 + 1] = kr;
            }
            for (i = 0; i < (int)ns; i++) {
                float g = i + 1 < (int)ns ? sa[i + 1] - sa[i] : sa[0] + 6.2831853f - sa[i];
                if (g > gap) gap = g;
                if (sr[i] < rmin) rmin = sr[i];
                if (sr[i] > rmax) rmax = sr[i];
            }
            if (gap > 2.2f || rmax > 2.6f * rmin)
                return 0;
        }
        for (i = 0; i < DC_RING; i++) {
            float an = (float)i * (6.2831853f / (float)DC_RING), ws = 0.0f, rs = 0.0f;
            int j;
            for (j = 0; j < (int)ns; j++) {
                float dd = fabsf(fmodf(sa[j] - an, 6.2831853f));
                if (dd > 3.14159265f) dd = 6.2831853f - dd;
                {
                    float wgt = expf(-(dd * dd) / (2.0f * 0.35f * 0.35f));
                    ws += wgt; rs += wgt * sr[j];
                }
            }
            rp[i] = ws > 0.05f ? rs / ws : mean;
            if (rp[i] < 0.02f) rp[i] = 0.02f;
            if (rp[i] > 0.16f) rp[i] = 0.16f;
        }
    }
    for (k = 0; k < 3; k++)
        ctr[k] = b->jc[idx][k] + u[k] * su + w[k] * sw;
    return (int)ns;
}

/* a limb's stump (piece = 0: on the body, the dome points away from the body) or the cut face of the piece (piece = 1: the dome points back
 * at the body): the same lumpy flesh dome as the neck, a disc at the joint across the limb's axis, skinned to `bone` */
static void dc_lcap_build(DcBat *b, int idx, int piece, const Nv2aGpuProgram *pg, int bone, float rad, const float *rp, const float *ctr)
{
    uint32_t nuse = pg->nused, i, r;
    const uint32_t NR = 6u;                 /* rings: a tube going back into the sleeve (hides the collapsed seam fan behind the face), the face, the dome */
    const uint32_t nv = 1u + DC_RING * NR;
    float *cv;
    uint32_t *ci, ni = 0;
    float a[3], u[3], w[3], ref[3] = { 0.0f, 1.0f, 0.0f }, l, sgn = piece ? -1.0f : 1.0f;
    static const float rf[6] = { 0.86f, 0.92f, 1.00f, 0.80f, 0.52f, 0.26f };   /* the tube stays inside the sleeve; the face is the sleeve's own opening */
    static const float dz[6] = { -0.100f, -0.050f, -0.004f, 0.004f, 0.014f, 0.019f };
    int k;
    if (nuse * 4 > 64 || nuse < 5 || bone < 0)
        return;
    for (k = 0; k < 3; k++) a[k] = DC_AXB[idx][k];
    if (fabsf(a[1]) > 0.9f) { ref[0] = 1.0f; ref[1] = 0.0f; }
    u[0] = a[1] * ref[2] - a[2] * ref[1]; u[1] = a[2] * ref[0] - a[0] * ref[2]; u[2] = a[0] * ref[1] - a[1] * ref[0];
    l = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    u[0] /= l; u[1] /= l; u[2] /= l;
    w[0] = a[1] * u[2] - a[2] * u[1]; w[1] = a[2] * u[0] - a[0] * u[2]; w[2] = a[0] * u[1] - a[1] * u[0];
    cv = (float *)malloc((size_t)nv * nuse * 16);
    ci = (uint32_t *)malloc((size_t)DC_RING * 6 * 12 * 4);
    if (!cv || !ci) { free(cv); free(ci); return; }
    for (i = 0; i < nv; i++) {
        float *q = cv + (size_t)i * nuse * 4, *pp, *uv, *cc, *nn, *bb;
        float lx, ly, lh, nx, ny, nz, nl;
        uint32_t row_i = i == 0 ? NR : (i - 1u) / DC_RING, ang = i == 0 ? 0u : (i - 1u) % DC_RING;
        float an = (float)ang * (6.2831853f / (float)DC_RING), ca = cosf(an), sa = sinf(an);
        for (k = 0; k < (int)nuse * 4; k++)
            q[k] = (k & 3) == 3 ? 1.0f : 0.0f;
        pp = q + (size_t)pg->slot[0] * 4;
        uv = q + (size_t)pg->slot[1] * 4;
        cc = q + (size_t)pg->slot[2] * 4;
        nn = q + (size_t)pg->slot[3] * 4;
        bb = q + (size_t)pg->slot[4] * 4;
        if (row_i == NR) {
            lx = 0.0f; ly = 0.0f; lh = 0.022f + 0.003f * dc_noise(77u + (uint32_t)idx, 5u);
            nx = 0.0f; ny = 0.0f; nz = 1.0f;
        } else {
            float f = rf[row_i], rr = (rp ? rp[ang] : rad) * f * (1.0f + (row_i <= 1 ? 0.0f : 0.025f * dc_noise(ang + 1u + (uint32_t)idx * 31u, row_i + 40u)));
            lx = ca * rr; ly = sa * rr;
            lh = dz[row_i] + (row_i >= 3 ? 0.004f * dc_noise(ang + 9u, row_i + 3u + (uint32_t)idx) : 0.0f);
            if (row_i <= 1)      { nx = ca; ny = sa; nz = 0.0f; }
            else if (row_i == 2) { nx = ca * 0.8f; ny = sa * 0.8f; nz = 0.6f; }
            else                 { nx = ca * 0.35f * f; ny = sa * 0.35f * f; nz = 1.0f; }
        }
        nl = sqrtf(nx * nx + ny * ny + nz * nz);
        nx /= nl; ny /= nl; nz /= nl;
        for (k = 0; k < 3; k++) {
            pp[k] = (ctr ? ctr[k] : b->jc[idx][k]) + u[k] * lx + w[k] * ly + a[k] * sgn * lh;
            nn[k] = u[k] * nx + w[k] * ny + a[k] * sgn * nz;
        }
        uv[0] = 0.5f + lx / (2.0f * rad) * 0.84f;      /* rad = the mean radius when the cap follows the real rim */
        uv[1] = 0.5f + ly / (2.0f * rad) * 0.84f;
        cc[0] = cc[1] = cc[2] = 0.498f;
        bb[0] = b->bonev[bone]; bb[1] = 0.0f; bb[2] = 0.0f;
    }
    for (r = 0; r + 1 < NR; r++)
        for (i = 0; i < DC_RING; i++) {
            uint32_t a0 = 1u + r * DC_RING + i, a1 = 1u + r * DC_RING + (i + 1u) % DC_RING, b0 = a0 + DC_RING, b1 = a1 + DC_RING;
            ci[ni++] = a0; ci[ni++] = a1; ci[ni++] = b0;   ci[ni++] = a0; ci[ni++] = b0; ci[ni++] = a1;
            ci[ni++] = a1; ci[ni++] = b1; ci[ni++] = b0;   ci[ni++] = a1; ci[ni++] = b0; ci[ni++] = b1;
        }
    for (i = 0; i < DC_RING; i++) {
        uint32_t a0 = 1u + (NR - 1u) * DC_RING + i, a1 = 1u + (NR - 1u) * DC_RING + (i + 1u) % DC_RING;
        ci[ni++] = 0; ci[ni++] = a0; ci[ni++] = a1;   ci[ni++] = 0; ci[ni++] = a1; ci[ni++] = a0;
    }
    b->lcv[idx][piece] = cv; b->lci[idx][piece] = ci;
    b->lncv[idx][piece] = (int)nv; b->lnci[idx][piece] = (int)ni;
    b->lcap_nuse = (int)nuse; b->lcap_bone[idx][piece] = b->bonev[bone]; b->lrad[idx][piece] = rad;
}

/* which bones of one batch are the arms' and legs' far parts, from the bind pose (the same in every pose): per bone the mean position of its
 * vertices. Arms along x: beyond the elbow = |x| .40-.75 at z .80-1.26 (gear on the shoulders sits at z 1.37+); legs: |x| .04-.32, z below .45 (the
 * soles, shins). The body-side bone = the bone of the same side (a candidate by its mean position) that has a vertex nearest the joint. */
static void dc_limb_classify(DcBat *b, const Nv2aGpuProgram *pg, uint32_t vin_n)
{
    uint32_t nuse = pg->nused, v;
    int n[DC_NB], kind[DC_NB], limb[DC_NB], ringn[DC_NB], i, k;
    float s[DC_NB][3], md[DC_NB], ringr[DC_NB];
    b->lmok = 1;
    for (i = 0; i < 4; i++) { b->dist[i] = 0; b->prox[i] = -1; b->near_d[i] = -1; }
    for (k = 0; k < DC_NB; k++) { n[k] = 0; kind[k] = 0; limb[k] = 0; ringn[k] = 0; s[k][0] = s[k][1] = s[k][2] = 0.0f; md[k] = 1e9f; ringr[k] = 0.0f; b->bonev[k] = 0.0f; }
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
        int row = (int)(bw[0] + 96.5f);
        if (row < 0 || row > 4 * DC_NB - 1)
            continue;
        k = row >> 2;
        n[k]++;
        s[k][0] += p[0]; s[k][1] += p[1]; s[k][2] += p[2];
        b->bonev[k] = bw[0];
    }
    for (k = 0; k < DC_NB; k++) {
        float mx, my, mz, ax;
        int side;
        if (n[k] < 1)
            continue;
        mx = s[k][0] / (float)n[k]; my = s[k][1] / (float)n[k]; mz = s[k][2] / (float)n[k];
        side = mx < 0.0f ? 0 : 1;
        ax = fabsf(mx);
        if (ax >= 0.40f && ax <= 0.75f && mz >= 0.80f && mz <= 1.26f && fabsf(my) < 0.16f)      { kind[k] = 1; limb[k] = side; }
        else if (ax >= 0.04f && ax < 0.32f && mz > -0.05f && mz < 0.45f)                        { kind[k] = 1; limb[k] = 2 + side; }
        else if (ax >= 0.10f && ax < 0.40f && mz >= 1.0f && mz <= 1.5f)                        { kind[k] = 2; limb[k] = side; }
        else if (ax >= 0.04f && ax < 0.32f && mz >= 0.40f && mz <= 1.1f)                       { kind[k] = 2; limb[k] = 2 + side; }
    }
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
        int row = (int)(bw[0] + 96.5f), j;
        float d[3], dl, ax, perp;
        if (row < 0 || row > 4 * DC_NB - 1)
            continue;
        k = row >> 2;
        if (!kind[k])
            continue;
        for (j = 0; j < 3; j++) d[j] = p[j] - DC_EB[limb[k]][j];
        dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dl < md[k]) md[k] = dl;
        ax = d[0] * DC_AXB[limb[k]][0] + d[1] * DC_AXB[limb[k]][1] + d[2] * DC_AXB[limb[k]][2];
        perp = sqrtf(fmaxf(dl * dl - ax * ax, 0.0f));
        if (fabsf(ax) < 0.04f && perp < 0.12f) {
            ringn[k]++;
            ringr[k] += perp;                       /* summed: the mean is the limb's real radius (the max would catch a flared cuff) */
        }
    }
    for (k = 0; k < DC_NB; k++)
        if (ringn[k] > 0) ringr[k] /= (float)ringn[k];
    for (i = 0; i < 4; i++) {
        float bp = 0.12f, bd = 0.35f;
        int j;
        for (k = 0; k < DC_NB; k++) {
            if (!kind[k] || limb[k] != i)
                continue;
            if (kind[k] == 1) {
                b->dist[i] |= 1ull << k;
                if (md[k] < bd) { bd = md[k]; b->near_d[i] = (int8_t)k; }
            } else if (md[k] < bp) {
                bp = md[k];
                b->prox[i] = (int8_t)k;
            }
        }
        for (j = 0; j < 3; j++) b->jc[i][j] = DC_EB[i][j];
        if (b->prox[i] >= 0) {              /* the real joint of this model: the seam between the last body-side ring and the first beyond ring (models differ in proportions: a fixed point left a gap) */
            int kp = b->prox[i], kq = b->near_d[i], pass, np = 0, nq = 0;
            float axp = -1e9f, axq = 1e9f, cp[3] = { 0.0f, 0.0f, 0.0f }, cq[3] = { 0.0f, 0.0f, 0.0f };
            for (pass = 0; pass < 2; pass++)
                for (v = 0; v < vin_n; v++) {
                    const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
                    const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
                    int row = (int)(bw[0] + 96.5f), kk;
                    float d[3], ax, perp;
                    if (row < 0 || row > 4 * DC_NB - 1)
                        continue;
                    kk = row >> 2;
                    if (kk != kp && kk != kq)
                        continue;
                    for (j = 0; j < 3; j++) d[j] = p[j] - DC_EB[i][j];
                    ax = d[0] * DC_AXB[i][0] + d[1] * DC_AXB[i][1] + d[2] * DC_AXB[i][2];
                    perp = sqrtf(fmaxf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] - ax * ax, 0.0f));
                    if (perp >= 0.15f)
                        continue;
                    if (pass == 0) {
                        if (kk == kp && ax < 0.20f && ax > axp) axp = ax;
                        if (kk == kq && ax > -0.20f && ax < axq) axq = ax;
                    } else {
                        if (kk == kp && ax >= axp - 0.025f) { np++; for (j = 0; j < 3; j++) cp[j] += p[j]; }
                        if (kk == kq && ax <= axq + 0.025f) { nq++; for (j = 0; j < 3; j++) cq[j] += p[j]; }
                    }
                }
            if (np > 0) {
                float jj[3], dd = 0.0f;
                for (j = 0; j < 3; j++) {
                    jj[j] = nq > 0 ? 0.5f * (cp[j] / (float)np + cq[j] / (float)nq) : cp[j] / (float)np;
                    dd += (jj[j] - DC_EB[i][j]) * (jj[j] - DC_EB[i][j]);
                }
                if (dd < 0.2f * 0.2f)
                    for (j = 0; j < 3; j++) b->jc[i][j] = jj[j];
            }
        }
        int rimn[2] = { 0, 0 };
        float rimr[2] = { 0.0f, 0.0f };
        {
            float rp[DC_RING], ctr[3], mx = i < 2 ? 0.085f : 0.120f, rm = 0.0f;
            int nr = 0, q;
            if (b->prox[i] >= 0)
                nr = dc_rim(b, i, pg, vin_n, b->prox[i], b->near_d[i], ctr, rp);
            if (nr >= 4)
                for (q = 0; q < DC_RING; q++) rm += rp[q] / (float)DC_RING;
            if (nr >= 4 && (rm > (i < 2 ? 0.105f : 0.150f) || rm < 0.025f || fabsf(ctr[0] - b->jc[i][0]) + fabsf(ctr[1] - b->jc[i][1]) + fabsf(ctr[2] - b->jc[i][2]) > 0.12f))
                nr = 0;                             /* a rim that is not a limb's section (coat hem, webbing, a pouch) is a failed measurement: never a fat cap */
            rimn[0] = rimn[1] = nr; rimr[0] = rimr[1] = nr >= 4 ? rm : 0.0f;
            /* a full ring measured from the real vertices IS the proof that the joint is here (the old tests below look at a fixed nominal joint, which
             * models with another build never match: no stump picture on them). Without a good ring the old gated circle stays. */
            if (b->prox[i] >= 0 && (nr >= 4 || (ringn[b->prox[i]] >= 3 && md[b->prox[i]] < 0.115f))) {
                float r = nr >= 4 ? rm : ringr[b->prox[i]] * 1.02f;
                dc_lcap_build(b, i, 0, pg, b->prox[i], r < 0.03f ? 0.03f : r > mx ? mx : r, nr >= 4 ? rp : NULL, nr >= 4 ? ctr : NULL);
            }
            if (b->prox[i] >= 0 && b->near_d[i] >= 0 && (nr >= 4 || (ringn[b->near_d[i]] >= 3 && md[b->near_d[i]] < 0.115f))) {
                float r = nr >= 4 ? rm : ringr[b->near_d[i]] * 1.02f;
                dc_lcap_build(b, i, 1, pg, b->near_d[i], r < 0.03f ? 0.03f : r > mx ? mx : r, nr >= 4 ? rp : NULL, nr >= 4 ? ctr : NULL);
            }
            if (nr >= 4)                            /* ONE centre for everything: the collapse of the seam, the stump cap, the piece, its cap and the blood jets */
                for (q = 0; q < 3; q++) b->jc[i][q] = ctr[q];
        }
        if (b->dist[i] || b->prox[i] >= 0)
            fprintf(stderr, "[LIMB] batch %016llX limb %d: beyond-joint bones %llX, body-side bone %d (nearest vertex %.3f m, ring %.3f), beyond bone nearest %d, stump cap %s, piece cap %s (rim vertices %d / %d, radius %.3f / %.3f), joint %.3f %.3f %.3f (bind %.3f %.3f %.3f)\n",
                    (unsigned long long)b->hash, i, (unsigned long long)b->dist[i], b->prox[i], b->prox[i] >= 0 ? (double)md[b->prox[i]] : -1.0,
                    b->prox[i] >= 0 ? (double)ringr[b->prox[i]] : -1.0, b->near_d[i], b->lcv[i][0] ? "built" : "no", b->lcv[i][1] ? "built" : "no", rimn[0], rimn[1], (double)rimr[0], (double)rimr[1],
                    (double)b->jc[i][0], (double)b->jc[i][1], (double)b->jc[i][2], (double)DC_EB[i][0], (double)DC_EB[i][1], (double)DC_EB[i][2]);
    }
}

/* where the joint of limb idx is in the world (bone k's rows, then the body's matrix A) */
static void dc_world_pt(const float (*c)[4], const float A[16], int k, const float p[3], float out[3])
{
    float o[3];
    int j;
    dc_mat_apply(c, k, p, o);
    for (j = 0; j < 3; j++)
        out[j] = A[j * 4] * o[0] + A[j * 4 + 1] * o[1] + A[j * 4 + 2] * o[2] + A[j * 4 + 3];
}

/* the cut piece's centre C and rotation R (3 x 3, row major, about its centre at the cut) t seconds after the cut: it falls (one small bounce), slides
 * a little, and turns until its axis lies flat. */
static void dc_limb_motion(const DcLimb *lm, float t, float R[9], float C[3])
{
    const float g = 9.8f;
    float z0 = lm->C0[2], zr = lm->gz + lm->rest_h, vz = lm->v[2], tl = 0.0f, z, tau = lm->tau > 0.0f ? lm->tau : 0.25f, e = 1.0f - expf(-t / tau);
    float s, th, ps, ct, st, cp, sp, n[3], Rn[9];
    int i;
    if (z0 <= zr) {
        z = z0;
    } else {
        tl = (vz + sqrtf(vz * vz + 2.0f * g * (z0 - zr))) / g;
        if (t < tl)
            z = z0 + vz * t - 0.5f * g * t * t;
        else {
            float vl = vz - g * tl, vb = -vl * 0.25f, tt = t - tl, tb = 2.0f * vb / g;
            z = (vb > 0.35f && tt < tb) ? zr + vb * tt - 0.5f * g * tt * tt : zr;
        }
    }
    C[0] = lm->C0[0] + lm->v[0] * tau * e;
    C[1] = lm->C0[1] + lm->v[1] * tau * e;
    C[2] = z;
    s = t / (tl + 0.20f);
    if (s > 1.0f) s = 1.0f;
    s = s * s * (3.0f - 2.0f * s);
    th = lm->theta * s;
    ps = lm->psi * s;
    ct = cosf(th); st = sinf(th); cp = cosf(ps); sp = sinf(ps);
    n[0] = lm->nax[0]; n[1] = lm->nax[1]; n[2] = lm->nax[2];
    Rn[0] = ct + (1.0f - ct) * n[0] * n[0];        Rn[1] = (1.0f - ct) * n[0] * n[1] - st * n[2]; Rn[2] = (1.0f - ct) * n[0] * n[2] + st * n[1];
    Rn[3] = (1.0f - ct) * n[1] * n[0] + st * n[2]; Rn[4] = ct + (1.0f - ct) * n[1] * n[1];        Rn[5] = (1.0f - ct) * n[1] * n[2] - st * n[0];
    Rn[6] = (1.0f - ct) * n[2] * n[0] - st * n[1]; Rn[7] = (1.0f - ct) * n[2] * n[1] + st * n[0]; Rn[8] = ct + (1.0f - ct) * n[2] * n[2];
    for (i = 0; i < 3; i++) {                       /* R = Rz(ps) * Rn */
        R[0 * 3 + i] = cp * Rn[0 * 3 + i] - sp * Rn[1 * 3 + i];
        R[1 * 3 + i] = sp * Rn[0 * 3 + i] + cp * Rn[1 * 3 + i];
        R[2 * 3 + i] = Rn[2 * 3 + i];
    }
}

/* limb idx has been shot: where it flies from (the joint seen through bone jb, Ew in the world), and how it tumbles */
static void dc_limb_init(DcEnt *e, int idx, const float aw0[3], const float A[12], uint64_t now, const float Ew[3])
{
    DcLimb *lm = &e->lm[idx];
    float aw[3], l, Lc = idx == 4 ? 0.11f : idx < 2 ? 0.22f : 0.28f, ox, oy, sp, el, hx, hy, hl;
    int k;
    memset(lm, 0, sizeof *lm);
    for (k = 0; k < 3; k++) aw[k] = aw0[k];
    lm->on = 1;
    lm->t0 = now;
    for (k = 0; k < 12; k++) lm->A[k] = A[k];
    for (k = 0; k < 3; k++) lm->C0[k] = Ew[k] + aw[k] * Lc;
    for (k = 0; k < 3; k++) lm->ax0[k] = aw[k];
    lm->Lc = Lc;
    /* away from the body: out from the feet to the joint, plus the way the limb points (a hand carries on in its own direction) */
    ox = Ew[0] - e->pos[0]; oy = Ew[1] - e->pos[1];
    l = sqrtf(ox * ox + oy * oy);
    if (l < 0.05f) { float an = 3.0f * dc_noise((uint32_t)(now >> 20), (uint32_t)idx); ox = cosf(an); oy = sinf(an); l = 1.0f; }
    ox /= l; oy /= l;
    hx = ox + aw[0] * 1.2f; hy = oy + aw[1] * 1.2f;
    hl = sqrtf(hx * hx + hy * hy);
    if (hl > 0.2f) { ox = hx / hl; oy = hy / hl; }
    /* VARIETY (2026-12-16): a quarter of the cuts just drop beside the body, most are thrown about 0.6 m, a fifth fly about 2 m; the throw
     * leans the way the shot travelled (from the eye to the joint) and swings up to 35 degrees to either side */
    {
        float rot[9], tr[3], eye[3], th, tv, kindr, a, ca, sa, tx;
        if (blood_puff_cam_get(rot, tr, eye, &th, &tv)) {
            float sx = Ew[0] - eye[0], sy = Ew[1] - eye[1], sl = sqrtf(sx * sx + sy * sy);
            if (sl > 0.1f) {
                sx = ox * 0.6f + sx / sl; sy = oy * 0.6f + sy / sl;
                sl = sqrtf(sx * sx + sy * sy);
                if (sl > 0.2f) { ox = sx / sl; oy = sy / sl; }
            }
        }
        a = 0.6f * dc_noise((uint32_t)(now >> 16), 21u + (uint32_t)idx);
        ca = cosf(a); sa = sinf(a); tx = ox * ca - oy * sa; oy = ox * sa + oy * ca; ox = tx;
        kindr = 0.5f + 0.5f * dc_noise((uint32_t)(now >> 15), 33u + (uint32_t)idx * 7u);
        if (kindr < 0.26f) {                                /* drops in place */
            sp = 0.45f + 0.35f * dc_noise((uint32_t)(now >> 18), 3u + (uint32_t)idx);
            lm->v[2] = 0.25f + 0.25f * dc_noise((uint32_t)(now >> 17), 5u + (uint32_t)idx);
            lm->tau = 0.22f;
        } else if (kindr < 0.78f) {                         /* the usual throw */
            sp = 2.4f + 0.9f * dc_noise((uint32_t)(now >> 18), 3u + (uint32_t)idx);
            lm->v[2] = 1.1f + 0.5f * dc_noise((uint32_t)(now >> 17), 5u + (uint32_t)idx);
            lm->tau = 0.26f;
        } else {                                            /* flies */
            sp = 4.9f + 0.9f * dc_noise((uint32_t)(now >> 18), 3u + (uint32_t)idx);
            lm->v[2] = 2.4f + 0.6f * dc_noise((uint32_t)(now >> 17), 5u + (uint32_t)idx);
            lm->tau = 0.45f;
        }
        lm->v[0] = ox * sp; lm->v[1] = oy * sp;
    }
    lm->gz = e->pos[2];
    lm->rest_h = idx == 4 ? 0.10f : idx < 2 ? 0.05f : 0.075f;
    el = asinf(aw[2] > 1.0f ? 1.0f : aw[2] < -1.0f ? -1.0f : aw[2]);
    lm->theta = -el;
    lm->nax[0] = aw[1]; lm->nax[1] = -aw[0]; lm->nax[2] = 0.0f;
    l = sqrtf(lm->nax[0] * lm->nax[0] + lm->nax[1] * lm->nax[1]);
    if (l < 0.05f) { lm->nax[0] = 1.0f; lm->nax[1] = 0.0f; }
    else { lm->nax[0] /= l; lm->nax[1] /= l; }
    lm->psi = 0.8f * dc_noise((uint32_t)(now >> 19), 9u + (uint32_t)idx);
    if (sp > 1.5f)                                          /* a thrown piece spins more, a far one turns over once in the air */
        lm->psi *= 3.0f;
    if (sp > 3.8f)
        lm->theta += dc_noise((uint32_t)(now >> 14), 41u + (uint32_t)idx) < 0.0f ? -6.2831853f : 6.2831853f;
}

/* every draw that shows a limb's joint notes where it is (world), which way the limb points, and the body matrix: the two sides of a pair
 * (two legs) can sit in different batches, so the requests are settled from this note and not from one draw. Only while a request waits. */
static void dc_limb_note(DcEnt *e, const DcBat *b, const float (*c)[4], const float A[16], uint64_t now)
{
    int i, k, r;
    if (!e->nreq)
        return;
    for (i = 0; i < 4; i++) {
        int jb = b->prox[i];                        /* only the body-side bone gives the joint truly (a glove / gear batch through a far bone gives junk) */
        float m[3], aw[3], l;
        if (jb < 0)
            continue;
        dc_world_pt(c, A, jb, b->jc[i], e->jw[i]);
        for (r = 0; r < 3; r++)
            m[r] = c[4 * jb + r][0] * DC_AXB[i][0] + c[4 * jb + r][1] * DC_AXB[i][1] + c[4 * jb + r][2] * DC_AXB[i][2];
        for (r = 0; r < 3; r++)
            aw[r] = A[r * 4] * m[0] + A[r * 4 + 1] * m[1] + A[r * 4 + 2] * m[2];
        l = sqrtf(aw[0] * aw[0] + aw[1] * aw[1] + aw[2] * aw[2]);
        if (l < 1e-3f) { aw[0] = 0.0f; aw[1] = 0.0f; aw[2] = -1.0f; l = 1.0f; }
        for (k = 0; k < 3; k++) e->ja[i][k] = aw[k] / l;
        for (k = 0; k < 12; k++) e->jA[i][k] = A[k];
        e->jns[i] = now;
    }
}

/* the requests waiting for the joints of both sides (seen in any batch within the last 0.4 s; after 0.8 s the side that was seen alone): the limb
 * of that kind whose joint is nearest the hit is cut */
static void dc_limb_resolve(DcEnt *e, int ent, const DcBat *b, const float (*c)[4], const float A[16], uint64_t now)
{
    int r = 0, q;
    (void)c; (void)A;
    dc_limb_note(e, b, c, A, now);
    while (r < e->nreq) {
        int kind = e->req[r].kind, base = kind == 1 ? 0 : 2, s, pick = -1, nfresh = 0, fresh[2], gone = 0;
        float best = 1e9f;
        const float *h = e->req[r].hit;
        int hit_ok = (h[0] - h[0] == 0.0f) && (h[1] - h[1] == 0.0f) && (h[2] - h[2] == 0.0f) && (h[0] != 0.0f || h[1] != 0.0f || h[2] != 0.0f);
        uint64_t age = now - e->req[r].ns;
        if (age > 3000000000ull) {
            fprintf(stderr, "[LIMB] entry %d: request for a %s dropped (no joint of it seen within 3 s; seen %d %d)\n", ent, kind == 1 ? "arm" : "leg",
                    e->jns[base] != 0, e->jns[base + 1] != 0);
            gone = 1;
        } else {
            for (s = 0; s < 2; s++) {
                fresh[s] = e->jns[base + s] && now - e->jns[base + s] < 400000000ull;
                nfresh += fresh[s];
            }
            if (nfresh == 2 || (nfresh == 1 && age > 800000000ull)) {
                for (s = 0; s < 2; s++) {
                    float d;
                    const float *w = e->jw[base + s];
                    if (!fresh[s]) continue;
                    d = hit_ok ? sqrtf((w[0] - h[0]) * (w[0] - h[0]) + (w[1] - h[1]) * (w[1] - h[1]) + (w[2] - h[2]) * (w[2] - h[2]))
                               : (s == (h[1] > 0.5f) ? 0.0f : 0.5f);       /* no hit point (an explosion, blast_gore.c): h[1] is the side asked for */
                    if (d < best) { best = d; pick = base + s; }
                }
                if (!hit_ok && pick >= 0 && e->lm[pick].on && fresh[(pick - base) ^ 1])
                    pick = base + ((pick - base) ^ 1);          /* an explosion's second limb of the kind: the side still on */
                if (pick < 0) {
                    gone = 1;
                } else {
                    if (e->lm[pick].on) {                       /* the nearest one is already off: a second shot into the stump */
                    } else if (best > (kind == 1 ? 0.75f : 0.90f)) {
                        fprintf(stderr, "[LIMB] entry %d: a %s hit %.2f m from the nearest joint (hit %.2f %.2f %.2f, joint %.2f %.2f %.2f): too far, no cut\n", ent, kind == 1 ? "arm" : "leg",
                                (double)best, (double)h[0], (double)h[1], (double)h[2], (double)e->jw[pick][0], (double)e->jw[pick][1], (double)e->jw[pick][2]);
                    } else {
                        dc_limb_init(e, pick, e->ja[pick], e->jA[pick], now, e->jw[pick]);
                        fprintf(stderr, "[LIMB] entry %d: %s %s cut at %.2f %.2f %.2f (hit %.2f m from the joint, %d side(s) seen, batch %016llX)\n", ent, (pick & 1) ? "right" : "left", kind == 1 ? "arm" : "leg",
                                (double)e->jw[pick][0], (double)e->jw[pick][1], (double)e->jw[pick][2], (double)best, nfresh, (unsigned long long)b->hash);
                    }
                    gone = 1;
                }
            }
        }
        if (gone) {
            for (q = r; q + 1 < e->nreq; q++)
                e->req[q] = e->req[q + 1];
            e->nreq--;
        } else
            r++;
    }
}

/* the piece of limb idx for this batch: frozen bone rows from the first draw after the cut, everything else collapsed onto the cut, the world
 * matrix of the falling piece; fills gp (192 rows) */
/* the smallest rotation (3 x 3, row major) that turns unit vector a onto unit vector b */
static void dc_rot_to(const float a[3], const float b[3], float M[9])
{
    float v[3], c, k;
    v[0] = a[1] * b[2] - a[2] * b[1]; v[1] = a[2] * b[0] - a[0] * b[2]; v[2] = a[0] * b[1] - a[1] * b[0];
    c = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    if (c < -0.98f) c = -0.98f;
    k = 1.0f / (1.0f + c);
    M[0] = c + k * v[0] * v[0];    M[1] = k * v[0] * v[1] - v[2]; M[2] = k * v[0] * v[2] + v[1];
    M[3] = k * v[1] * v[0] + v[2]; M[4] = c + k * v[1] * v[1];    M[5] = k * v[1] * v[2] - v[0];
    M[6] = k * v[2] * v[0] - v[1]; M[7] = k * v[2] * v[1] + v[0]; M[8] = c + k * v[2] * v[2];
}

static int dc_piece_clip(const float (*c)[4], float (*gp)[4]);
static int dc_piece_x(DcEnt *e, int idx, DcBat *b, uint64_t dist, int jb0, const float jc[3], const float (*c)[4], uint64_t now, float (*gp)[4])
{
    DcLimb *lm = &e->lm[idx];
    DcFz *f = NULL;
    int j, k, r, jb;
    float R[9], C[3], P[3], A[12], t = (float)((double)(now - lm->t0) * 1e-9);
    if (idx == 4 && !dist)
        return 0;
    if (!lm->fz) {
        lm->fz = (DcFz *)calloc(DC_FZ, sizeof(DcFz));
        lm->nfz = 0;
        if (!lm->fz)
            return 0;
    }
    jb = jb0;
    if (jb < 0 && idx < 4)
        jb = b->prox[idx];
    if (jb < 0)
        for (k = 0; k < DC_NB; k++)
            if ((idx == 4 ? dist : b->used) & (1ull << k)) { jb = k; break; }
    if (jb < 0)
        return 0;
    for (j = 0; j < lm->nfz; j++)
        if (lm->fz[j].hash == b->hash) { f = &lm->fz[j]; break; }
    if (!f) {
        if (lm->nfz >= DC_FZ)
            return 0;
        f = &lm->fz[lm->nfz++];
        f->hash = b->hash;
        memcpy(f->rows, c, sizeof f->rows);
        f->late = 0;
        for (j = 0; j < 3; j++)                         /* the frozen rows are relative to THIS object matrix */
            for (k = 0; k < 4; k++)
                f->A[j * 4 + k] = c[168 + j][k];
        if (now - lm->t0 > 250000000ull && (idx == 4 || b->prox[idx] >= 0)) {
            float o[3], l;
            int q = idx == 4 ? jb : b->prox[idx];
            dc_mat_apply(c, q, jc, o);
            for (j = 0; j < 3; j++)
                f->J[j] = f->A[j * 4] * o[0] + f->A[j * 4 + 1] * o[1] + f->A[j * 4 + 2] * o[2] + f->A[j * 4 + 3];
            for (j = 0; j < 3; j++)
                o[j] = idx == 4 ? c[4 * q + j][2] : c[4 * q + j][0] * DC_AXB[idx][0] + c[4 * q + j][1] * DC_AXB[idx][1] + c[4 * q + j][2] * DC_AXB[idx][2];
            for (j = 0; j < 3; j++)
                f->ax[j] = f->A[j * 4] * o[0] + f->A[j * 4 + 1] * o[1] + f->A[j * 4 + 2] * o[2];
            l = sqrtf(f->ax[0] * f->ax[0] + f->ax[1] * f->ax[1] + f->ax[2] * f->ax[2]);
            if (l > 1e-4f) {
                for (j = 0; j < 3; j++) f->ax[j] /= l;
                f->late = 1;
            }
        }
        fprintf(stderr, "[LIMB] piece %d: batch %016llX frozen %.2f s after the cut%s\n", idx, (unsigned long long)b->hash,
                (double)((double)(now - lm->t0) * 1e-9), f->late ? " (late: its own frame)" : "");
    }
    memcpy(gp, c, 192 * 16);                    /* the LIVE constants: the camera (c[160..167]), the viewport and the lights stay this frame's */
    dc_mat_apply((const float (*)[4])f->rows, jb, jc, P);
    /* only the bones this batch's vertices follow are touched (the camera rows from 160 are never written). A limb piece is just the triangles
     * beyond the cut, so every bone takes its frozen pose; the head still folds the other bones onto the neck. */
    for (k = 0; k < DC_NB && 4 * k + 3 < DC_CAMROW; k++) {
        if (!(b->used & (1ull << k)))
            continue;
        if (idx < 4 || (dist & (1ull << k)))
            memcpy(gp[4 * k], f->rows[4 * k], 4 * 16);
        else
            dc_collapse(gp, k, P);
    }
    dc_limb_motion(lm, t, R, C);
    lm->ndraw++;
    {
        static uint64_t lastlog;
        if (now - lastlog > 700000000ull && t < 6.0f) {
            lastlog = now;
            fprintf(stderr, "[LIMB] piece %d at t %.2f s: centre %.2f %.2f %.2f (cut %.2f %.2f %.2f, floor %.2f)\n", idx, (double)t, (double)C[0], (double)C[1],
                    (double)C[2], (double)lm->C0[0], (double)lm->C0[1], (double)lm->C0[2], (double)lm->gz);
        }
    }
    {
        float Q[9], C0[3], T[3];
        if (f->late) {                          /* world = C + R * Rfix * (A_f * o + t_f - C0_f) */
            float M[9];
            dc_rot_to(f->ax, lm->ax0, M);
            for (r = 0; r < 3; r++)
                for (j = 0; j < 3; j++)
                    Q[r * 3 + j] = R[r * 3] * M[j] + R[r * 3 + 1] * M[3 + j] + R[r * 3 + 2] * M[6 + j];
            for (j = 0; j < 3; j++) C0[j] = f->J[j] + f->ax[j] * lm->Lc;
            memcpy(A, f->A, sizeof A);
        } else {
            memcpy(Q, R, sizeof Q);
            for (j = 0; j < 3; j++) C0[j] = lm->C0[j];
            memcpy(A, f->A, sizeof A);
        }
        for (j = 0; j < 3; j++) T[j] = A[j * 4 + 3] - C0[j];
        for (r = 0; r < 3; r++) {
            for (j = 0; j < 3; j++)
                gp[168 + r][j] = Q[r * 3] * A[0 * 4 + j] + Q[r * 3 + 1] * A[1 * 4 + j] + Q[r * 3 + 2] * A[2 * 4 + j];
            gp[168 + r][3] = C[r] + Q[r * 3] * T[0] + Q[r * 3 + 1] * T[1] + Q[r * 3 + 2] * T[2];
        }
    }
    return dc_piece_clip(c, gp);
}

/* THE PIECE'S PLACE ON THE SCREEN. The program takes the position from c[164..167] = K = SP * V * A (object -> clip), NOT from c[168..170]
 * (object -> world): writing only A left every piece drawn exactly where the body's own matrix put it (a limb stuck to the torso, or hanging
 * in the air where he had stood). So K' = K * inverse(A_live) * A_piece. */
static int dc_piece_clip(const float (*c)[4], float (*gp)[4])
{
    float a[3][3], inv[3][3], m[3][4], det, id;
    int r, j;
    for (r = 0; r < 3; r++)
        for (j = 0; j < 3; j++)
            a[r][j] = c[168 + r][j];
    inv[0][0] = a[1][1] * a[2][2] - a[1][2] * a[2][1];
    inv[0][1] = a[0][2] * a[2][1] - a[0][1] * a[2][2];
    inv[0][2] = a[0][1] * a[1][2] - a[0][2] * a[1][1];
    inv[1][0] = a[1][2] * a[2][0] - a[1][0] * a[2][2];
    inv[1][1] = a[0][0] * a[2][2] - a[0][2] * a[2][0];
    inv[1][2] = a[0][2] * a[1][0] - a[0][0] * a[1][2];
    inv[2][0] = a[1][0] * a[2][1] - a[1][1] * a[2][0];
    inv[2][1] = a[0][1] * a[2][0] - a[0][0] * a[2][1];
    inv[2][2] = a[0][0] * a[1][1] - a[0][1] * a[1][0];
    det = a[0][0] * inv[0][0] + a[0][1] * inv[1][0] + a[0][2] * inv[2][0];
    if (!(fabsf(det) > 1e-6f))
        return 0;
    id = 1.0f / det;
    for (r = 0; r < 3; r++)
        for (j = 0; j < 3; j++)
            inv[r][j] *= id;
    for (r = 0; r < 3; r++) {                       /* M = inverse(A_live) * A_piece */
        for (j = 0; j < 4; j++)
            m[r][j] = inv[r][0] * gp[168][j] + inv[r][1] * gp[169][j] + inv[r][2] * gp[170][j];
        m[r][3] -= inv[r][0] * c[168][3] + inv[r][1] * c[169][3] + inv[r][2] * c[170][3];
    }
    for (r = 164; r < 168; r++) {
        for (j = 0; j < 4; j++)
            gp[r][j] = c[r][0] * m[0][j] + c[r][1] * m[1][j] + c[r][2] * m[2][j];
        gp[r][3] += c[r][3];
    }
    return 1;
}

static int dc_limb_piece(DcEnt *e, int idx, DcBat *b, const float (*c)[4], uint64_t now, float (*gp)[4])
{
    return dc_piece_x(e, idx, b, b->dist[idx], b->near_d[idx], b->jc[idx], c, now, gp);
}

static int dc_grow_u32(uint32_t **p, uint32_t *cap, uint32_t n);

/* ORPHAN PIECES (2026-12-16). A severed piece (and the cap on its cut face) is an extra draw of its corpse's batch, so it vanished for as
 * long as the game did not draw that corpse (culled beside or behind the view; his video: the arm on the pier blinking). The last draw of
 * each one is kept - state, program, vertices, the corpse's constants - and made again at the weapon pass's marker in every frame that
 * missed it, with this frame's camera. */
/* 2026-12-23 (his report: limbs vanish when the camera moves). 96 records for up to 100 cut bodies were full all the time, and the one given up was
 * the one drawn longest ago: exactly the piece whose corpse is out of view, the only one that needs its record. Now 768; an outlived record (another
 * level of detail took its place) is given up first; the vertices are shared by all pieces of the same mesh and stay in the card's memory
 * (Nv2aGpuGeo), so a piece sends only its few triangles; a piece wholly outside the picture is not sent at all; and a texture that was thrown
 * out of the cache, or got its replacement picture later, is looked up again instead of leaving the piece out. */
#define DCR_MAX 768
#define DCV_MAX 256
typedef struct { int ent, jb0; DcBat *b; uint64_t dist; float jc[3]; } DcPieceArg;
static DcPieceArg s_dc_pa[5];                   /* what each queued piece was made from */
typedef struct { uint64_t h; float *v; size_t cap; int refs; Nv2aGpuGeo g; } DcVin;    /* one mesh's vertices */
static DcVin s_dcv[DCV_MAX];
typedef struct { uint32_t nins, prog[136][4]; } DcProg;
static DcProg s_dcp[32];                        /* the vertex programs of the kept draws (one or two in practice) */
static int s_dcp_n;
typedef struct { uint32_t offset, color, width, height, palette; uint64_t hash; } DcTexKey;
typedef struct {
    DcPieceArg a;
    uint64_t t0;
    Nv2aGpuState st;
    Nv2aGpuProgram pg;
    Nv2aRcProg rc;
    float live[192][4];                         /* the corpse's constants of that draw */
    DcVin *dv;
    int prog;
    DcTexKey tk[4];
    uint32_t *gi; uint32_t gi_cap, gi_n;
} DcRec;
typedef struct { uint64_t hash; uint32_t flip; int16_t ent; int8_t idx, cap; } DcrKey;  /* what is searched, on its own: a record is 5 KB. ent < 0 = free */
static DcRec *s_dcr;                            /* allocated at the first severed piece */
static DcrKey s_dcrk[DCR_MAX];
static int s_dcr_hi;                            /* the records in use are below this */
static uint32_t s_dcr_new[DC_MAX][5][2];        /* the frame a piece (or its cap) was last drawn with its corpse, in any level of detail */
static unsigned s_dcr_lost, s_dcr_out, s_dcr_wait;   /* log: given up although still wanted / outside the picture / waiting for a texture */
static float s_dcr_spv[4][4], s_dcr_view[3][4];  /* world -> clip and world -> view of the last soldier draw */
static uint32_t s_dcr_spv_flip;
static int s_dcr_spv_have, s_dcr_view_have;
static float s_dcr_tan[2];                      /* the camera's half-view tangents when s_dcr_spv was taken (the scope narrows them) */
static uint32_t s_dcr_wd_flip, s_dcr_wd_n, s_dcr_in_flip;   /* this frame's solid world draws, and the frame the pieces were last redrawn in */
static unsigned s_dcr_where[3];                 /* redraws at the border / at the depth clear / frames with none */

static int dcr_view_t(float v[3][4], float tan2[2])
{
    float rot[9], t[3], eye[3], th, tv;
    int a;
    if (!blood_puff_cam_get(rot, t, eye, &th, &tv))
        return 0;
    if (tan2) { tan2[0] = th; tan2[1] = tv; }
    for (a = 0; a < 3; a++) {
        v[a][0] = rot[a]; v[a][1] = rot[3 + a]; v[a][2] = rot[6 + a]; v[a][3] = t[a];
    }
    return 1;
}

static int dcr_view(float v[3][4])
{
    return dcr_view_t(v, NULL);
}

/* K * inverse(from) * to, both affine object -> world (or world -> view) matrices */
static int dcr_retarget(const float K[4][4], const float from[3][4], const float to[3][4], float out[4][4])
{
    static float c[192][4], gp[192][4];
    int r;
    memcpy(c[164], K, 16 * sizeof(float));
    memcpy(c[168], from, 12 * sizeof(float));
    memcpy(gp[168], to, 12 * sizeof(float));
    if (!dc_piece_clip((const float (*)[4])c, gp))
        return 0;
    for (r = 0; r < 4; r++)
        memcpy(out[r], gp[164 + r], 4 * sizeof(float));
    return 1;
}

/* a soldier's draw of this frame gives the frame's own world -> clip matrix (once a frame) */
static void dcr_world(const float (*c)[4])
{
    static const float ident[3][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } };
    float K[4][4];
    if (s_dcr_spv_have && s_dcr_spv_flip == s_gpu.flips)
        return;
    memcpy(K, c[164], sizeof K);
    if (!dcr_retarget(K, (const float (*)[4])c[168], ident, s_dcr_spv))
        return;
    s_dcr_spv_flip = s_gpu.flips;
    s_dcr_spv_have = 1;
    s_dcr_view_have = dcr_view_t(s_dcr_view, s_dcr_tan);
}

/* the shared copy of these vertices (one more user of it). NULL = no room */
static DcVin *dcv_take(const float *v, uint32_t nv, uint32_t nused)
{
    const size_t vb = (size_t)nv * nused * 16u, n8 = vb / 8u;
    uint64_t h = 0xCBF29CE484222325ull ^ vb, w;
    DcVin *q = NULL;
    size_t k;
    int i;
    for (k = 0; k < n8; k++) {
        memcpy(&w, (const uint8_t *)v + k * 8u, 8);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    for (i = 0; i < DCV_MAX; i++) {
        DcVin *d = &s_dcv[i];
        if (d->v && d->h == h && d->g.nv == nv && d->g.nused == nused && !memcmp(d->v, v, vb)) {
            d->refs++;
            return d;
        }
        if (!d->refs && (!q || (q->v && !d->v)))
            q = d;
    }
    if (!q)
        return NULL;
    if (vb > q->cap) {
        float *nv2 = (float *)realloc(q->v, vb);
        if (!nv2)
            return NULL;
        q->v = nv2; q->cap = vb;
    }
    memcpy(q->v, v, vb);
    q->h = h;
    q->refs = 1;
    memset(&q->g, 0, sizeof q->g);              /* gen 0: not in the card's memory yet */
    q->g.vin = (const float (*)[4])q->v;
    q->g.nv = nv; q->g.nused = nused; q->g.uses = 2;
    return q;
}

static int dcr_prog(const Nv2aGpuProgram *pg)
{
    int i;
    for (i = 0; i < s_dcp_n; i++)
        if (s_dcp[i].nins == pg->nins && !memcmp(s_dcp[i].prog, pg->prog, (size_t)pg->nins * 16u))
            return i;
    if (s_dcp_n >= (int)(sizeof s_dcp / sizeof s_dcp[0]))
        return -1;
    s_dcp[s_dcp_n].nins = pg->nins;
    memcpy(s_dcp[s_dcp_n].prog, pg->prog, (size_t)pg->nins * 16u);
    return s_dcp_n++;
}

static int dcr_find(int ent, int idx, int cap, uint64_t hash)
{
    int i;
    for (i = 0; i < s_dcr_hi; i++) {
        const DcrKey *k = &s_dcrk[i];
        if (k->hash == hash && k->ent == ent && k->idx == idx && k->cap == cap)
            return i;
    }
    return -1;
}

static void dcr_off(int i)
{
    if (s_dcr[i].dv) {
        s_dcr[i].dv->refs--;
        s_dcr[i].dv = NULL;
    }
    s_dcrk[i].ent = -1;
    s_dcrk[i].hash = 0;
    while (s_dcr_hi > 0 && s_dcrk[s_dcr_hi - 1].ent < 0)
        s_dcr_hi--;
}

/* a free record: a new one, else an outlived one, else the one drawn longest ago */
static int dcr_slot(void)
{
    int i, old = -1, dead = -1;
    for (i = 0; i < s_dcr_hi; i++) {
        const DcrKey *k = &s_dcrk[i];
        if (k->ent < 0)
            return i;
        if (!s_dc[k->ent].on || s_dc[k->ent].t0 != s_dcr[i].t0 || k->flip != s_dcr_new[k->ent][k->idx][k->cap]) {
            if (dead < 0 || (int32_t)(k->flip - s_dcrk[dead].flip) < 0) dead = i;
        } else if (old < 0 || (int32_t)(k->flip - s_dcrk[old].flip) < 0)
            old = i;
    }
    if (s_dcr_hi < DCR_MAX)
        return s_dcr_hi++;
    if (dead >= 0)
        return dead;
    s_dcr_lost++;
    return old;
}

/* remember the draw of queued piece pi about to be made (cap: the cap on its cut face). NULL = it is not kept */
static DcRec *dcr_keep(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, const float (*live)[4], uint32_t vin_n,
                       const uint32_t *gi, uint32_t gi_n, int pi, int idx, int cap)
{
    const DcPieceArg *a = &s_dc_pa[pi];
    DcrKey *key;
    DcRec *r;
    int i, k, prog;
    if (!a->b || !st->rs.color_mask || pg->nins > 136 || !pg->prog || !st->prog || !pg->vin || !vin_n || !pg->nused || !gi_n)
        return NULL;
    if (!s_dcr) {
        if (!(s_dcr = (DcRec *)calloc(DCR_MAX, sizeof *s_dcr)))
            return NULL;
        for (i = 0; i < DCR_MAX; i++)
            s_dcrk[i].ent = -1;
    }
    if ((prog = dcr_prog(pg)) < 0)
        return NULL;
    i = dcr_find(a->ent, idx, cap, a->b->hash);
    if (i < 0)
        i = dcr_slot();
    r = &s_dcr[i];
    key = &s_dcrk[i];
    /* a piece's vertices are the bind-pose mesh: they do not change while it is the same soldier's same batch */
    if (!r->dv || key->ent != a->ent || key->idx != idx || key->cap != cap || key->hash != a->b->hash || r->t0 != s_dc[a->ent].t0
        || r->dv->g.nv != vin_n || r->dv->g.nused != pg->nused) {
        DcVin *dv = dcv_take((const float *)pg->vin, vin_n, pg->nused);
        if (r->dv) { r->dv->refs--; r->dv = NULL; }
        if (!dv) { s_dcr_lost++; dcr_off(i); return NULL; }
        r->dv = dv;
    }
    if (!dc_grow_u32(&r->gi, &r->gi_cap, gi_n)) { dcr_off(i); return NULL; }
    memcpy(r->gi, gi, (size_t)gi_n * sizeof(uint32_t));
    r->gi_n = gi_n;
    r->a = *a; r->t0 = s_dc[a->ent].t0; r->prog = prog;
    key->ent = (int16_t)a->ent; key->idx = (int8_t)idx; key->cap = (int8_t)cap; key->hash = a->b->hash; key->flip = s_gpu.flips;
    s_dcr_new[a->ent][idx][cap] = s_gpu.flips;
    r->st = *st; r->pg = *pg;
    r->rc = *st->prog;
    memcpy(r->live, live, sizeof r->live);
    for (k = 0; k < 4; k++)
        if (st->tex[k].valid && !st->tex[k].from_surface && st->tex[k].slot < TEXDEC_SLOTS) {
            const TexDec *e = &s_texdec_tab[st->tex[k].slot];
            r->tk[k].offset = e->offset; r->tk[k].color = e->color; r->tk[k].width = e->width; r->tk[k].height = e->height;
            r->tk[k].palette = e->palette; r->tk[k].hash = e->hash;
        }
    return r;
}

/* the kept draw's pictures as the cache holds them now. 0 = one is gone: wait for the corpse */
static int dcr_textures(DcRec *q)
{
    int k;
    for (k = 0; k < 4; k++) {
        Nv2aGpuTexture *g = &q->st.tex[k];
        const DcTexKey *t = &q->tk[k];
        TexDec *e;
        if (!g->valid)
            continue;
        if (g->from_surface)
            return 0;
        if (g->slot >= TEXDEC_SLOTS)            /* a picture of ours (the cut's flesh) */
            continue;
        e = &s_texdec_tab[g->slot];
        if (e->version != g->version) {         /* decoded again, or moved to another place: the same game picture is the right one */
            int i, at = -1;
            for (i = -1; i < TEXDEC_SLOTS && at < 0; i++) {
                const TexDec *c = i < 0 ? e : &s_texdec_tab[i];
                if (c->gen && c->hash == t->hash && c->offset == t->offset && c->color == t->color && c->width == t->width && c->height == t->height
                    && c->palette == t->palette)
                    at = (int)(c - s_texdec_tab);
            }
            if (at < 0)
                return 0;
            e = &s_texdec_tab[at];
            g->slot = (uint32_t)at;
            g->version = e->version;
            g->argb = e->argb;
            g->levels = e->nlv;
            g->lv_off = e->lv_off; g->lv_w = e->lv_w; g->lv_h = e->lv_h;
        }
        e->used = s_texdec_tick;                /* it is in use: not the next one to be thrown out */
    }
    return 1;
}

/* 0 = a ball of radius rad round p is wholly outside the picture (m = world -> clip) */
static int dcr_in_view(const float (*m)[4], const float p[3], float rad)
{
    int a, s;
    for (a = 0; a < 2; a++)
        for (s = -1; s <= 1; s += 2) {
            float n[4], d;
            int j;
            for (j = 0; j < 4; j++)
                n[j] = 1.05f * m[3][j] + (float)s * m[a][j];
            d = n[0] * p[0] + n[1] * p[1] + n[2] * p[2] + n[3];
            if (d < -rad * sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]))
                return 0;
        }
    return 1;
}

/* the frame's world is drawn: every kept piece the game did not draw in it is drawn now */
static void dc_orphan_replay(void)
{
    static float gp[192][4];
    static uint32_t ver;
    static unsigned n_re, n_fr;
    static uint64_t log_ns;
    Nv2aGpuState base;
    float spv[4][4];
    uint64_t now;
    int i, j, r, ready = 0;
    if (s_gpu_on <= 0 || !s_dcr || !s_dc_n || !s_dcr_spv_have)
        return;
    now = xbox_HostNowNs();
    n_fr++;
    for (i = 0; i < s_dcr_hi; i++) {
        const DcrKey *key = &s_dcrk[i];
        DcRec *q = &s_dcr[i];
        Nv2aGpuState st;
        Nv2aGpuProgram pg;
        float K[4][4];
        int ok;
        if (key->ent < 0)
            continue;
        if (!s_dc[key->ent].on || s_dc[key->ent].t0 != q->t0 || q->a.b->hash != key->hash) { dcr_off(i); continue; }
        if (key->flip == s_gpu.flips)
            continue;
        if (key->flip != s_dcr_new[key->ent][key->idx][key->cap]) {    /* a later draw of the same piece (another level of detail) replaced this one */
            if (s_gpu.flips - key->flip > 600u)
                dcr_off(i);
            continue;
        }
        if (!ready) {
            memset(&base, 0, sizeof base);
            if (!gpu_surface_desc(&base.color))
                return;
            base.zeta_va = s_gpu.zeta_offset ? dma_resolve(s_gpu.zeta_offset) : 0;
            base.zscale = ((s_gpu.format >> 4) & 0xF) == 1 ? 65535.0f : 16777215.0f;
            base.clip_x = s_gpu.clip_x; base.clip_y = s_gpu.clip_y; base.clip_w = s_gpu.clip_w; base.clip_h = s_gpu.clip_h;
            memcpy(spv, s_dcr_spv, sizeof spv);
            if (s_dcr_spv_flip != s_gpu.flips) {    /* no soldier at all in this frame: the last one's matrix, moved by the camera */
                /* P = spv * inverse(old view) is the projection alone; its x / y scale follows this frame's view width (the scope),
                 * its centre stays; then spv = P * this frame's view */
                static const float ident[3][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 } };
                float v[3][4], P[4][4], m[4][4], tn[2];
                if (s_dcr_view_have && dcr_view_t(v, tn) && dcr_retarget(spv, (const float (*)[4])s_dcr_view, ident, P)) {
                    if (tn[0] > 1e-4f && tn[1] > 1e-4f && s_dcr_tan[0] > 1e-4f && s_dcr_tan[1] > 1e-4f) {
                        float kx = s_dcr_tan[0] / tn[0], ky = s_dcr_tan[1] / tn[1];
                        P[0][0] *= kx; P[0][1] *= kx;
                        P[1][0] *= ky; P[1][1] *= ky;
                    }
                    if (dcr_retarget((const float (*)[4])P, ident, (const float (*)[4])v, m))
                        memcpy(spv, m, sizeof spv);
                }
            }
            ready = 1;
        }
        {   /* wholly beside, above or below the picture, or behind the eye: nothing of it would show. A limb is well inside 2 m of its middle */
            const DcLimb *lm = &s_dc[key->ent].lm[key->idx];
            float R[9], ctr[3];
            AcquireSRWLockShared(&s_dc_lock);
            dc_limb_motion(lm, (float)((double)(now - lm->t0) * 1e-9), R, ctr);
            ReleaseSRWLockShared(&s_dc_lock);
            if (!dcr_in_view((const float (*)[4])spv, ctr, 2.0f)) {
                s_dcr_out++;
                if (((s_gpu.flips + (uint32_t)i) & 7u) == 0)
                    dcr_textures(q);                /* its pictures stay in the cache for when he looks back */
                continue;
            }
        }
        if (!dcr_textures(q)) {                     /* the picture it was drawn with is gone from the cache: wait for the corpse */
            s_dcr_wait++;
            continue;
        }
        AcquireSRWLockExclusive(&s_dc_lock);
        ok = dc_piece_x(&s_dc[key->ent], key->idx, q->a.b, q->a.dist, q->a.jb0, q->a.jc, (const float (*)[4])q->live, now, gp);
        ReleaseSRWLockExclusive(&s_dc_lock);
        if (!ok)
            continue;
        for (r = 0; r < 4; r++) {                   /* K = world -> clip of this frame * the piece's object -> world */
            for (j = 0; j < 4; j++)
                K[r][j] = spv[r][0] * gp[168][j] + spv[r][1] * gp[169][j] + spv[r][2] * gp[170][j];
            K[r][3] += spv[r][3];
        }
        memcpy(gp[164], K, sizeof K);
        st = q->st;
        st.color = base.color; st.zeta_va = base.zeta_va; st.zscale = base.zscale;
        st.clip_x = base.clip_x; st.clip_y = base.clip_y; st.clip_w = base.clip_w; st.clip_h = base.clip_h;
        st.prog = &q->rc;
        st.zpass = 0; st.trace = 0;
        pg = q->pg;
        pg.prog = (const uint32_t (*)[4])s_dcp[q->prog].prog;
        pg.prog_version = 0xE6000000u + (uint32_t)q->prog;
        pg.consts = (const float (*)[4])gp;
        pg.const_version = 0xE5000000u + (++ver & 0x00FFFFFFu);
        pg.vin = q->dv->g.vin;
        nv2a_gpu_geo(&q->dv->g);
        nv2a_gpu_draw_program(&st, &pg, q->dv->g.nv, q->gi, q->gi_n);
        n_re++;
    }
    nv2a_gpu_geo(NULL);
    if (n_re + s_dcr_out && now - log_ns > 2000000000ull) {
        log_ns = now;
        fprintf(stderr, "[LIMB] drawn without the corpse: %u piece draws in the last 2 s, %u left out (outside the picture), %u waiting for a texture, %u lost (list full); %d kept"
                " (frames: at the border %u, at the depth clear %u, none %u)\n",
                n_re, s_dcr_out, s_dcr_wait, s_dcr_lost, s_dcr_hi, s_dcr_where[0], s_dcr_where[1], s_dcr_where[2]);
        n_re = n_fr = 0;
        s_dcr_out = s_dcr_wait = s_dcr_lost = 0;
        s_dcr_where[0] = s_dcr_where[1] = s_dcr_where[2] = 0;
    }
}

/* WHERE THE PIECES ARE REDRAWN (2026-12-18, his video: limbs through walls at the screen's edges, blinking with the scope / a fast turn).
 * The weapon marker came after the game's depth clear: the pieces of a corpse the game culled were drawn on an empty depth, over every wall.
 * Now they go where the gibs go: at the border between the solid world draws (20 or more wrote depth) and the first draw that blends without
 * writing depth (smoke, fire, glass), into the live depth, so walls hide them and smoke covers them. If a frame has no such border, the
 * depth clear before the weapon draws them, while the world's depth is still in the plane. Once a frame. */
static void dcr_frame(void)
{
    if (s_dcr_wd_flip != s_gpu.flips) {
        s_dcr_wd_flip = s_gpu.flips;
        s_dcr_wd_n = 0;
    }
}

static void dcr_border(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    if (!s_dcr || !s_dc_n || s_gpu_on <= 0)
        return;
    dcr_frame();
    if (g_nv_wpn_pass || pg->weapon || pg->hud_k > 0.0f || !st->zeta_va || !st->rs.color_mask
        || st->color.width < 600 || st->color.height < 400)
        return;
    if (st->rs.depth_write && st->rs.depth_test_enable) {
        s_dcr_wd_n++;
        return;
    }
    if (st->rs.blend_enable && s_dcr_wd_n >= 20u && s_dcr_in_flip != s_gpu.flips) {
        s_dcr_in_flip = s_gpu.flips;
        s_dcr_where[0]++;
        dc_orphan_replay();                     /* inside the batch flush, before this draw: the draws before it are already sent */
    }
}

static void gpu_batch_flush(void);
static void cpb_border(const Nv2aGpuState *st, const Nv2aGpuProgram *pg);
static void cpb_at_clear(void);
static void cpb_co_border(const Nv2aGpuState *st, const Nv2aGpuProgram *pg);
static void cpb_co_clear(void);
/* ONLY 20 or more solid draws end the world here. 2026-12-23: "or the second clear of the frame" was tried for views with few draws. The game clears other
 * things first, so that was the clear after the 7 backdrop draws: the limbs went in before the world, were painted over, and their draws made
 * nv2a_gpu_clear take that clear for the world's end too (pools, AO, contact shadows, shine on an empty picture). Such views do not occur anyway
 * ([LIMB] none 0 of 90 000 frames). tools_dbg/order_test.py checks it. */
static void dcr_at_clear(void)
{
    if (!s_dcr || !s_dc_n || g_nv_wpn_pass)
        return;
    dcr_frame();
    if (s_dcr_wd_n < 20u || s_dcr_in_flip == s_gpu.flips)
        return;
    gpu_batch_flush();
    s_dcr_in_flip = s_gpu.flips;
    s_dcr_where[1]++;
    dc_orphan_replay();
}

/* the head's cut face for the piece: the neck stump turned over (its dome hangs under the head), riding a head bone */
static void dc_head_cap(DcBat *b, const Nv2aGpuProgram *pg)
{
    uint32_t nuse = pg->nused, i;
    int k, hb = -1;
    float z0 = b->cen[2] - 0.01f, *cv;
    uint32_t *ci;
    if (!b->cv || b->ncv <= 0 || b->nci < 3 || b->cap_nuse != (int)nuse || b->lcv[4][1])
        return;
    for (k = 0; k < DC_NB; k++)
        if (b->head & (1ull << k)) { hb = k; break; }
    if (hb < 0)
        return;
    cv = (float *)malloc((size_t)b->ncv * nuse * 16u);
    ci = (uint32_t *)malloc((size_t)b->nci * sizeof(uint32_t));
    if (!cv || !ci) { free(cv); free(ci); return; }
    memcpy(cv, b->cv, (size_t)b->ncv * nuse * 16u);
    memcpy(ci, b->ci, (size_t)b->nci * sizeof(uint32_t));
    for (i = 0; i < (uint32_t)b->ncv; i++) {
        float *q = cv + (size_t)i * nuse * 4;
        q[pg->slot[0] * 4 + 2] = 2.0f * z0 - q[pg->slot[0] * 4 + 2];
        q[pg->slot[3] * 4 + 2] = -q[pg->slot[3] * 4 + 2];
        q[pg->slot[4] * 4] = b->bonev[hb];
    }
    for (i = 0; i + 2 < (uint32_t)b->nci; i += 3) {
        uint32_t t = ci[i + 1]; ci[i + 1] = ci[i + 2]; ci[i + 2] = t;
    }
    b->lcv[4][1] = cv; b->lci[4][1] = ci;
    b->lncv[4][1] = b->ncv; b->lnci[4][1] = b->nci;
    b->lcap_nuse = (int)nuse; b->lrad[4][1] = b->rad;
}

/* the head bones of one batch, from the bind pose: bones whose vertices (at least 4) have a mean height of 1.5 m or more. A batch with
 * fewer than 6 bones (a weapon, a prop) or with more than 4 such bones has no head. */
static DcBat *dc_bat(const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    uint64_t hash = gh_hash(pg, vin_n, gi_n);
    uint32_t v, nuse = pg->nused;
    int i;
    DcBat *b;
    float zs[DC_NB];
    int zn[DC_NB], k, nb = 0, nh = 0;
    uint64_t mk = 0;
    for (i = 0; i < s_dcb_n; i++)
        if (s_dcb_h[i] == hash)
            return &s_dcb[i];
    if (s_dcb_n >= DC_BATCHES) {
        static int told;
        if (!told++)
            fprintf(stderr, "[LIMB] the list of soldier batches is full (%d): cuts on new ones do not show\n", DC_BATCHES);
        return NULL;
    }
    for (k = 0; k < DC_NB; k++) { zs[k] = 0.0f; zn[k] = 0; }
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
        int row = (int)(bw[0] + 96.5f);
        if (row < 0 || row > 4 * DC_NB - 4)
            continue;
        zs[row >> 2] += p[2];
        zn[row >> 2]++;
    }
    for (k = 0; k < DC_NB; k++) {
        if (zn[k] > 0)
            nb++;
        if (zn[k] >= 4 && zs[k] / (float)zn[k] >= 1.5f) {
            mk |= 1ull << k;
            nh++;
        }
    }
    if (nb < 6 || nh > 12)
        mk = 0;
    if (!mk && nb >= 1 && nb < 6) {          /* the high-detail model draws the head, the face and the helmet as small batches of their own: a small batch that sits wholly at head height IS head */
        float zt = 0.0f;
        int nt = 0;
        for (k = 0; k < DC_NB; k++) { zt += zs[k]; nt += zn[k]; }
        if (nt >= 8 && zt / (float)nt >= 1.5f)
            for (k = 0; k < DC_NB; k++)
                if (zn[k] > 0) mk |= 1ull << k;
    }
    s_dcb_h[s_dcb_n] = hash;
    b = &s_dcb[s_dcb_n++];
    memset(b, 0, sizeof *b);
    b->hash = hash;
    b->head = mk;
    for (k = 0; k < DC_NB && 4 * k + 3 < DC_CAMROW; k++)
        if (zn[k] > 0)
            b->used |= 1ull << k;
    b->nbones = nb;
    b->neckonly = (!mk && nb >= 6) ? 1 : 0;
    if (s_dc_logon > 0)
        fprintf(stderr, "[DECAP] batch %016llX: %d bones, head bones mask %llX (bind pose)\n", (unsigned long long)hash, nb, (unsigned long long)mk);
    (void)gi; (void)gi_n;
    if (mk ? nb >= 6 : b->neckonly)
        dc_neck(b, pg, vin_n);
    dc_limb_classify(b, pg, vin_n);
    if (mk && b->neck)
        dc_head_cap(b, pg);
    return b;
}

/* LIMBS research (RECOMP_DECAP_LOG=1): every soldier-like batch once - how many vertices, which bones, and where each bone's vertices sit in the
 * bind pose (mean, box), so the arms and legs can be told apart and the elbow / knee found. Printed as [LIMB] lines. */
static uint64_t s_ld_seen[256];
static int s_ld_n;
static void dc_limb_diag(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, uint32_t gi_n)
{
    uint64_t hash = gh_hash(pg, vin_n, gi_n);
    uint32_t v, nuse = pg->nused;
    int i, k;
    struct { int n; float s[3], lo[3], hi[3]; } b[DC_NB];
    int bad = 0, badlo = 100000, badhi = -100000;
    float bad_raw[3] = { 0.0f, 0.0f, 0.0f };
    if (!vin_n || !nuse)
        return;
    for (i = 0; i < s_ld_n; i++)
        if (s_ld_seen[i] == hash)
            return;
    if (s_ld_n >= 256)
        return;
    s_ld_seen[s_ld_n++] = hash;
    memset(b, 0, sizeof b);
    for (k = 0; k < DC_NB; k++)
        for (i = 0; i < 3; i++) { b[k].lo[i] = 1e9f; b[k].hi[i] = -1e9f; }
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
        int row = (int)(bw[0] + 96.5f);
        if (row < 0 || row > 4 * DC_NB - 1) {
            if (bad < 3) { bad_raw[bad] = bw[0]; }
            bad++;
            if (row < badlo) badlo = row;
            if (row > badhi) badhi = row;
            continue;
        }
        k = row >> 2;
        b[k].n++;
        for (i = 0; i < 3; i++) {
            b[k].s[i] += p[i];
            if (p[i] < b[k].lo[i]) b[k].lo[i] = p[i];
            if (p[i] > b[k].hi[i]) b[k].hi[i] = p[i];
        }
    }
    fprintf(stderr, "[LIMB] batch %016llX: %u vertices, %u indices, tex slot %u\n", (unsigned long long)hash, vin_n, gi_n, (unsigned)st->tex[0].slot);
    if (bad)
        fprintf(stderr, "[LIMB]   %d vertices outside the palette (rows %d..%d), raw bone values %.2f %.2f %.2f\n", bad, badlo, badhi, (double)bad_raw[0], (double)bad_raw[1], (double)bad_raw[2]);
    for (k = 0; k < DC_NB; k++)
        if (b[k].n)
            fprintf(stderr, "[LIMB]   bone %2d: %4d vertices, mean %6.3f %6.3f %6.3f, x %6.3f..%6.3f, y %6.3f..%6.3f, z %6.3f..%6.3f\n", k, b[k].n,
                    (double)(b[k].s[0] / b[k].n), (double)(b[k].s[1] / b[k].n), (double)(b[k].s[2] / b[k].n), (double)b[k].lo[0], (double)b[k].hi[0],
                    (double)b[k].lo[1], (double)b[k].hi[1], (double)b[k].lo[2], (double)b[k].hi[2]);
}

/* a jet direction: the stump's axis `up` tilted by `spread` towards the angle `a` round it */
static void dc_fan(const float up[3], float a, float spread, float out[3])
{
    float r[3] = {1.0f, 0.0f, 0.0f}, p1[3], p2[3], l;
    if (fabsf(up[0]) > 0.8f) { r[0] = 0.0f; r[1] = 1.0f; }
    p1[0] = up[1] * r[2] - up[2] * r[1]; p1[1] = up[2] * r[0] - up[0] * r[2]; p1[2] = up[0] * r[1] - up[1] * r[0];
    l = sqrtf(p1[0] * p1[0] + p1[1] * p1[1] + p1[2] * p1[2]);
    if (l < 1e-4f) l = 1.0f;
    p1[0] /= l; p1[1] /= l; p1[2] /= l;
    p2[0] = up[1] * p1[2] - up[2] * p1[1]; p2[1] = up[2] * p1[0] - up[0] * p1[2]; p2[2] = up[0] * p1[1] - up[1] * p1[0];
    {
        float ca = cosf(a) * spread, sa = sinf(a) * spread;
        int k;
        for (k = 0; k < 3; k++)
            out[k] = up[k] * 0.9f + p1[k] * ca + p2[k] * sa;
    }
}

/* RECOMP_DECAP_LOG=1: draws near a dismembered soldier that are NOT the soldier program (other vertex programs: a leg that is drawn another way?) */
static void dc_other_diag(const Nv2aGpuProgram *pg, uint32_t vin_n)
{
    const float (*c)[4] = pg->consts;
    static struct { uint32_t nins, used; } seen[32];
    static int ns, on = -1;
    float A[16];
    int k, i;
    if (on < 0) {
        const char *e = getenv("RECOMP_DECAP_LOG");
        on = e && e[0] == '1';
    }
    if (on <= 0 || !c || !vin_n || ns >= 32)
        return;
    for (k = 0; k < 16; k++)
        A[k] = c[168 + (k >> 2)][k & 3];
    if (A[12] != 0.0f || A[13] != 0.0f || A[14] != 0.0f || A[15] != 1.0f)
        return;
    {
        float l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
        if (l1 < 0.96f || l1 > 1.04f)
            return;
    }
    for (i = 0; i < ns; i++)
        if (seen[i].nins == pg->nins && seen[i].used == s_u_used)
            return;
    AcquireSRWLockShared(&s_dc_lock);
    for (i = 0; i < DC_MAX; i++)
        if (s_dc[i].on) {
            float dx = A[3] - s_dc[i].pos[0], dy = A[7] - s_dc[i].pos[1];
            if (sqrtf(dx * dx + dy * dy) < 0.6f && fabsf(A[11] - s_dc[i].pos[2]) < 1.0f) {
                seen[ns].nins = pg->nins; seen[ns].used = s_u_used; ns++;
                fprintf(stderr, "[DECAP-OTHER] a draw at the soldier's place with another vertex program: %u instructions, inputs %04X, %u vertices, nused %u, det %.2f\n", pg->nins, s_u_used, vin_n, pg->nused,
                        (double)(A[0] * (A[5] * A[10] - A[6] * A[9]) - A[1] * (A[4] * A[10] - A[6] * A[8]) + A[2] * (A[4] * A[9] - A[5] * A[8])));
                break;
            }
        }
    ReleaseSRWLockShared(&s_dc_lock);
}

/* POOL ANCHOR (blood pools, 2026-12-10). A soldier who dies does not fall where he stood: the death animation walks his draw matrix away from his
 * root (up to ~1.8 m) and the physics push him further. The game thread registers the dead soldier (id, his root); every body draw whose matrix is near
 * the last matched one (continuity, so living men beside him do not steal it) is skinned on the CPU for the centre of his torso (the same bone-row
 * maths as body_probe: M = c[row..row+2], o = M * bind, world = A * o). The game thread asks for that centre and for how long it has been
 * still: the pool opens under the body where it came to rest. */
#define PA_MAX 8
typedef struct {
    int on, have;
    uint32_t id;
    float trk[3], ctr[3], ref[3], aref[3];
    uint64_t t0, trk_ns, move_ns, amove_ns;
} PaEnt;
static PaEnt s_pa[PA_MAX];
static SRWLOCK s_pa_lock = SRWLOCK_INIT;
static volatile LONG s_pa_n;

static void pa_count(void)
{
    int i;
    LONG n = 0;
    for (i = 0; i < PA_MAX; i++)
        n += s_pa[i].on;
    s_pa_n = n;
}

void nv2a_pool_anchor_add(uint32_t id, float x, float y, float z)
{
    int i, slot = -1;
    uint64_t now = xbox_HostNowNs(), old = ~0ull;
    AcquireSRWLockExclusive(&s_pa_lock);
    for (i = 0; i < PA_MAX; i++)
        if (s_pa[i].on && s_pa[i].id == id) { slot = i; break; }
    if (slot < 0)
        for (i = 0; i < PA_MAX; i++)
            if (!s_pa[i].on) { slot = i; break; }
    if (slot < 0)
        for (i = 0; i < PA_MAX; i++)
            if (s_pa[i].t0 < old) { old = s_pa[i].t0; slot = i; }
    memset(&s_pa[slot], 0, sizeof s_pa[slot]);
    s_pa[slot].on = 1;
    s_pa[slot].id = id;
    s_pa[slot].trk[0] = s_pa[slot].aref[0] = x; s_pa[slot].trk[1] = s_pa[slot].aref[1] = y; s_pa[slot].trk[2] = s_pa[slot].aref[2] = z;
    s_pa[slot].t0 = s_pa[slot].move_ns = s_pa[slot].amove_ns = now;
    pa_count();
    ReleaseSRWLockExclusive(&s_pa_lock);
}

void nv2a_pool_anchor_drop(uint32_t id)
{
    int i;
    AcquireSRWLockExclusive(&s_pa_lock);
    for (i = 0; i < PA_MAX; i++)
        if (s_pa[i].on && s_pa[i].id == id)
            s_pa[i].on = 0;
    pa_count();
    ReleaseSRWLockExclusive(&s_pa_lock);
}

void nv2a_pool_anchor_clear(void)
{
    AcquireSRWLockExclusive(&s_pa_lock);
    memset(s_pa, 0, sizeof s_pa);
    s_pa_n = 0;
    ReleaseSRWLockExclusive(&s_pa_lock);
}

/* 0 = no such anchor. ctr = the torso centre (valid when *have), feet = the last matched draw's matrix translation (or the registered root),
 * age = seconds since the registration, still = seconds the body has not moved (3 cm), seen = seconds since a draw matched (-1: never) */
int nv2a_pool_anchor_get(uint32_t id, float ctr[3], int *have, float feet[3], float *age, float *still, float *seen)
{
    int i, r = 0;
    uint64_t now = xbox_HostNowNs();
    AcquireSRWLockShared(&s_pa_lock);
    for (i = 0; i < PA_MAX; i++)
        if (s_pa[i].on && s_pa[i].id == id) {
            const PaEnt *e = &s_pa[i];
            uint64_t m = e->move_ns > e->amove_ns ? e->move_ns : e->amove_ns;
            memcpy(ctr, e->ctr, sizeof e->ctr);
            memcpy(feet, e->trk, sizeof e->trk);
            *have = e->have;
            *age = (float)((double)(now - e->t0) * 1e-9);
            *still = (float)((double)(now - m) * 1e-9);
            *seen = e->trk_ns ? (float)((double)(now - e->trk_ns) * 1e-9) : -1.0f;
            r = 1;
            break;
        }
    ReleaseSRWLockShared(&s_pa_lock);
    return r;
}

static void pa_hook(const Nv2aGpuProgram *pg, uint32_t vin_n)
{
    const float (*c)[4] = pg->consts;
    float A[12], l1, bd = 99.0f, sum[3] = { 0.0f, 0.0f, 0.0f };
    uint32_t v, nuse = pg->nused, cnt = 0;
    int i, k, ent = -1;
    uint64_t now;
    if (!s_pa_n || pg->nins != 34 || s_u_used != 0x1Fu || !c || !vin_n || !nuse || nuse > 16 || !pg->vin)
        return;
    if (c[171][0] != 0.0f || c[171][1] != 0.0f || c[171][2] != 0.0f || c[171][3] != 1.0f)
        return;
    for (k = 0; k < 12; k++)
        A[k] = c[168 + (k >> 2)][k & 3];
    l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
    if (l1 < 0.96f || l1 > 1.04f)
        return;
    now = xbox_HostNowNs();
    AcquireSRWLockExclusive(&s_pa_lock);
    for (i = 0; i < PA_MAX; i++)
        if (s_pa[i].on) {
            PaEnt *e = &s_pa[i];
            float dx = A[3] - e->trk[0], dy = A[7] - e->trk[1], d = sqrtf(dx * dx + dy * dy);
            float gate = !e->trk_ns ? 0.9f : (now - e->trk_ns < 1500000000ull ? 0.5f : 1.2f);
            if (d < gate && d < bd && fabsf(A[11] - e->trk[2]) < 1.2f) { bd = d; ent = i; }
        }
    if (ent >= 0) {
        PaEnt *e = &s_pa[ent];
        float dx, dy;
        e->trk[0] = A[3]; e->trk[1] = A[7]; e->trk[2] = A[11];
        e->trk_ns = now;
        dx = A[3] - e->aref[0]; dy = A[7] - e->aref[1];
        if (dx * dx + dy * dy > 0.03f * 0.03f || fabsf(A[11] - e->aref[2]) > 0.05f) {
            e->aref[0] = A[3]; e->aref[1] = A[7]; e->aref[2] = A[11];
            e->amove_ns = now;
        }
    }
    ReleaseSRWLockExclusive(&s_pa_lock);
    if (ent < 0)
        return;
    for (v = 0; v < vin_n; v += 2) {                            /* the torso: bind pose height 0.8 .. 1.4 m, within 0.4 m of the spine */
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        const float *bi = pg->vin[(size_t)v * nuse + pg->slot[4]];
        const float *m;
        float o[3];
        int row = (int)(bi[0] + 96.5f);
        if (row < 0 || row > 53 || p[2] < 0.8f || p[2] > 1.4f || fabsf(p[0]) > 0.4f)
            continue;
        m = &c[0][0] + row * 4;
        for (k = 0; k < 3; k++)
            o[k] = m[k * 4] * p[0] + m[k * 4 + 1] * p[1] + m[k * 4 + 2] * p[2] + m[k * 4 + 3];
        for (k = 0; k < 3; k++)
            sum[k] += A[k * 4] * o[0] + A[k * 4 + 1] * o[1] + A[k * 4 + 2] * o[2] + A[k * 4 + 3];
        cnt++;
    }
    if (cnt < 6)
        return;
    AcquireSRWLockExclusive(&s_pa_lock);
    if (s_pa[ent].on) {
        PaEnt *e = &s_pa[ent];
        float n[3], dx, dy, dz;
        for (k = 0; k < 3; k++)
            n[k] = sum[k] / (float)cnt;
        if (!e->have) {
            memcpy(e->ctr, n, sizeof n);
            memcpy(e->ref, n, sizeof n);
            e->have = 1;
        } else {
            for (k = 0; k < 3; k++)
                e->ctr[k] += (n[k] - e->ctr[k]) * 0.5f;
        }
        dx = e->ctr[0] - e->ref[0]; dy = e->ctr[1] - e->ref[1]; dz = e->ctr[2] - e->ref[2];
        if (dx * dx + dy * dy + dz * dz > 0.03f * 0.03f) {
            memcpy(e->ref, e->ctr, sizeof e->ctr);
            e->move_ns = now;
        }
    }
    ReleaseSRWLockExclusive(&s_pa_lock);
}

/* SPIKE FILTER. The highest-detail soldier model, once a body lies dead, has bones whose matrices the game no longer drives: their vertices fly
 * off and draw long needles ("spikes"). A body's edges are all well under half a metre, so every soldier triangle with an edge longer than
 * 0.55 m (posed here as the vertex program does it, one bone's 3 rows per vertex) or with a non-finite corner is dropped from this draw's index
 * list. RECOMP_SPIKE_FILTER=0 turns it off. Log: [SPIKE] */
static uint32_t *s_spk_gi;
static uint32_t s_spk_gcap;
static float *s_spk_p;
static uint32_t s_spk_pcap;
static void spike_filter(const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t **gip, uint32_t *gi_np)
{
    static int on = -1;
    static unsigned logn;
    const float (*c)[4] = pg->consts;
    uint32_t nuse = pg->nused, v, t, gi_n = *gi_np, n = 0, dropped = 0;
    const uint32_t *gi = *gip;
    __m128 bone[DC_NB][4], lim = _mm_set1_ps(0.55f * 0.55f);
    uint64_t have = 0;
    if (on < 0) {
        const char *e = getenv("RECOMP_SPIKE_FILTER");
        on = !(e && e[0] == '0');
    }
    if (!on || pg->nins != 34 || s_u_used != 0x1Fu || !c || !vin_n || !nuse || !pg->vin || !gi || gi_n < 3u)
        return;
    if (s_spk_pcap < vin_n) {
        float *np = (float *)realloc(s_spk_p, (size_t)vin_n * 4 * sizeof(float));
        if (!np) return;
        s_spk_p = np; s_spk_pcap = vin_n;
    }
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        const float *bw = pg->vin[(size_t)v * nuse + pg->slot[4]];
        int row = (int)(bw[0] + 96.5f);
        float *o = s_spk_p + (size_t)v * 4;
        if (row < 0 || row > 4 * DC_NB - 4)
            o[0] = o[1] = o[2] = 1e30f, o[3] = 0.0f;                      /* not a bone of the palette: left alone (no filter on it) */
        else {
            /* dc_mat_apply, three rows at once: the same products added in the same order, so the same bits */
            int k = row >> 2;
            __m128 *m = bone[k], q;
            if (!(have & (1ull << k))) {
                m[0] = _mm_loadu_ps(c[4 * k]);
                m[1] = _mm_loadu_ps(c[4 * k + 1]);
                m[2] = _mm_loadu_ps(c[4 * k + 2]);
                m[3] = _mm_setzero_ps();
                _MM_TRANSPOSE4_PS(m[0], m[1], m[2], m[3]);
                have |= 1ull << k;
            }
            q = _mm_add_ps(_mm_mul_ps(m[0], _mm_set1_ps(p[0])), _mm_mul_ps(m[1], _mm_set1_ps(p[1])));
            q = _mm_add_ps(q, _mm_mul_ps(m[2], _mm_set1_ps(p[2])));
            _mm_storeu_ps(o, _mm_add_ps(q, m[3]));
        }
    }
    if (s_spk_gcap < gi_n) {
        uint32_t *ng = (uint32_t *)realloc(s_spk_gi, (size_t)gi_n * sizeof(uint32_t));
        if (!ng) return;
        s_spk_gi = ng; s_spk_gcap = gi_n;
    }
    for (t = 0; t + 2 < gi_n; t += 3) {
        uint32_t a = gi[t], b = gi[t + 1], d = gi[t + 2];
        int bad = 0;
        if (a < vin_n && b < vin_n && d < vin_n) {
            const float *pa = s_spk_p + (size_t)a * 4, *pb = s_spk_p + (size_t)b * 4, *pd = s_spk_p + (size_t)d * 4;
            /* every edge at or under 0.55 m (a NaN is not): nothing to look at, which is nearly every triangle */
            __m128 va = _mm_loadu_ps(pa), vb = _mm_loadu_ps(pb), vd = _mm_loadu_ps(pd), e, z4 = _mm_setzero_ps();
            __m128 x = _mm_sub_ps(va, vb), y = _mm_sub_ps(vb, vd), w = _mm_sub_ps(vd, va);
            x = _mm_mul_ps(x, x); y = _mm_mul_ps(y, y); w = _mm_mul_ps(w, w);
            _MM_TRANSPOSE4_PS(x, y, w, z4);
            e = _mm_add_ps(_mm_add_ps(x, y), w);
            if (_mm_movemask_ps(_mm_cmple_ps(e, lim)) == 15) {
                if (dropped) { s_spk_gi[n] = a; s_spk_gi[n + 1] = b; s_spk_gi[n + 2] = d; }
                n += 3;
                continue;
            }
            if (pa[0] < 1e29f && pb[0] < 1e29f && pd[0] < 1e29f) {
                float e0 = (pa[0] - pb[0]) * (pa[0] - pb[0]) + (pa[1] - pb[1]) * (pa[1] - pb[1]) + (pa[2] - pb[2]) * (pa[2] - pb[2]);
                float e1 = (pb[0] - pd[0]) * (pb[0] - pd[0]) + (pb[1] - pd[1]) * (pb[1] - pd[1]) + (pb[2] - pd[2]) * (pb[2] - pd[2]);
                float e2 = (pd[0] - pa[0]) * (pd[0] - pa[0]) + (pd[1] - pa[1]) * (pd[1] - pa[1]) + (pd[2] - pa[2]) * (pd[2] - pa[2]);
                float m = e0 > e1 ? e0 : e1;
                if (e2 > m) m = e2;
                /* a needle is an edge both long AND stretched to over twice its bind length. This program also draws tanks and guns: their
                 * long rigid edges keep their length and stay. */
                if (!(m == m))
                    bad = 1;
                else if (m > 0.55f * 0.55f) {
                    const float *qa = pg->vin[(size_t)a * nuse + pg->slot[0]], *qb = pg->vin[(size_t)b * nuse + pg->slot[0]],
                                *qd = pg->vin[(size_t)d * nuse + pg->slot[0]];
                    const float *P[3] = { pa, pb, pd }, *Q[3] = { qa, qb, qd };
                    int k, j;
                    for (k = 0; k < 3 && !bad; k++) {
                        int k2 = (k + 1) % 3;
                        float lp = 0.0f, lq = 0.0f;
                        for (j = 0; j < 3; j++) {
                            lp += (P[k][j] - P[k2][j]) * (P[k][j] - P[k2][j]);
                            lq += (Q[k][j] - Q[k2][j]) * (Q[k][j] - Q[k2][j]);
                        }
                        if (lp > 0.55f * 0.55f && lp > 4.0f * lq)
                            bad = 1;
                    }
                }
            }
        }
        if (bad) {
            if (!dropped++)                                  /* the first one: the list so far was the draw's own */
                memcpy(s_spk_gi, gi, (size_t)n * sizeof(uint32_t));
            continue;
        }
        if (dropped) { s_spk_gi[n] = a; s_spk_gi[n + 1] = b; s_spk_gi[n + 2] = d; }
        n += 3;
    }
    if (!dropped)
        return;
    if (logn < 20u && (logn++ % 4u) == 0u)
        fprintf(stderr, "[SPIKE] dropped %u of %u triangles (batch of %u vertices)\n", dropped, gi_n / 3u, vin_n);
    *gip = s_spk_gi;
    *gi_np = n;
}

/* an edited soldier draw: the body's own vertex and index lists with the cut limbs taken off, and each severed piece's triangles */
static float *s_dc_bvin;
static size_t s_dc_bvin_cap;
static uint32_t *s_dc_bgi, *s_dc_pgi[5];
static uint32_t s_dc_bgi_cap, s_dc_pgi_cap[5], s_dc_pgn[5];
static const float (*s_dc_ovin)[4];             /* the draw's untouched vertices (what the pieces are drawn from) */
static const uint32_t *s_dc_ogi;
static uint32_t s_dc_ogn;
static uint8_t *s_dc_mark;                      /* per vertex: bit li = beyond limb li's cut */
static uint32_t s_dc_mark_cap;

static int dc_grow_u32(uint32_t **p, uint32_t *cap, uint32_t n)
{
    uint32_t *q;
    if (*cap >= n)
        return 1;
    q = (uint32_t *)realloc(*p, (size_t)n * sizeof(uint32_t));
    if (!q)
        return 0;
    *p = q; *cap = n;
    return 1;
}

/* cuts the limbs in `cut` (bit li) off this draw. Body: a triangle wholly beyond a cut goes; a triangle across it is kept with its far vertices
 * flattened onto the cut (a round stump of the limb's width) and bound to the body-side bone, so nothing stretches. Also marks, per limb, which
 * vertices are beyond (s_dc_mark) for the pieces. */
static void dc_cut_body(Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t **gip, uint32_t *gi_np, const DcBat *b, unsigned cut)
{
    uint32_t nuse = pg->nused, gi_n = *gi_np, v, t, n = 0;
    const uint32_t *gi = *gip;
    size_t need = (size_t)vin_n * nuse * 4;
    int li, j, any = 0;
    if (s_dc_mark_cap < vin_n) {
        uint8_t *q = (uint8_t *)realloc(s_dc_mark, vin_n);
        if (!q) return;
        s_dc_mark = q; s_dc_mark_cap = vin_n;
    }
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        int row = (int)(pg->vin[(size_t)v * nuse + pg->slot[4]][0] + 96.5f);
        uint8_t m = 0;
        for (li = 0; li < 4; li++) {
            if (!(cut & (1u << li)))
                continue;
            float ax = (p[0] - b->jc[li][0]) * DC_AXB[li][0] + (p[1] - b->jc[li][1]) * DC_AXB[li][1] + (p[2] - b->jc[li][2]) * DC_AXB[li][2];
            if (dc_beyond(p, li, b->jc[li]) || (ax > -0.03f && row >= 0 && row < 4 * DC_NB && (b->dist[li] & (1ull << (row >> 2))) && ((li & 1) ? p[0] > 0.0f : p[0] < 0.0f)))
                m |= (uint8_t)(1u << li);
        }
        s_dc_mark[v] = m;
        any |= m;
    }
    if (!any)
        return;
    if (s_dc_bvin_cap < need) {
        float *q = (float *)realloc(s_dc_bvin, need * sizeof(float));
        if (!q) return;
        s_dc_bvin = q; s_dc_bvin_cap = need;
    }
    if (!dc_grow_u32(&s_dc_bgi, &s_dc_bgi_cap, gi_n))
        return;
    memcpy(s_dc_bvin, pg->vin, need * sizeof(float));
    for (v = 0; v < vin_n; v++) {
        float *q = s_dc_bvin + (size_t)v * nuse * 4, *p = q + pg->slot[0] * 4, d[3], ax, pl, rmax;
        if (!s_dc_mark[v])
            continue;
        for (li = 0; li < 4 && !(s_dc_mark[v] & (1u << li)); li++) ;
        for (j = 0; j < 3; j++) d[j] = p[j] - b->jc[li][j];
        ax = d[0] * DC_AXB[li][0] + d[1] * DC_AXB[li][1] + d[2] * DC_AXB[li][2];
        if (ax > 0.0f)
            for (j = 0; j < 3; j++) d[j] -= ax * DC_AXB[li][j];
        rmax = li < 2 ? 0.055f : 0.080f;
        pl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (pl > rmax)
            for (j = 0; j < 3; j++) d[j] *= rmax / pl;
        for (j = 0; j < 3; j++) p[j] = b->jc[li][j] + d[j];
        if (b->prox[li] >= 0)
            q[pg->slot[4] * 4] = b->bonev[b->prox[li]];
    }
    for (t = 0; t + 2 < gi_n; t += 3) {
        uint32_t a = gi[t], c1 = gi[t + 1], d1 = gi[t + 2];
        uint8_t all, some;
        if (a >= vin_n || c1 >= vin_n || d1 >= vin_n)
            continue;
        all = s_dc_mark[a] & s_dc_mark[c1] & s_dc_mark[d1];
        some = s_dc_mark[a] | s_dc_mark[c1] | s_dc_mark[d1];
        if (all)
            continue;
        if (some) {                             /* across the cut: without a body-side bone in this batch there is nothing to bind to */
            for (li = 0; li < 4 && !(some & (1u << li)); li++) ;
            if (b->prox[li] < 0)
                continue;
        }
        s_dc_bgi[n++] = a; s_dc_bgi[n++] = c1; s_dc_bgi[n++] = d1;
    }
    {
        static uint64_t seenk[128];
        static int nseen;
        uint64_t key = b->hash * 31u + cut;
        int i;
        for (i = 0; i < nseen && seenk[i] != key; i++) ;
        if (i == nseen && nseen < 128) {
            seenk[nseen++] = key;
            for (li = 0; li < 4; li++) {
                uint32_t nv = 0, whole = 0, across = 0;
                uint64_t bones = 0;
                if (!(cut & (1u << li)))
                    continue;
                for (v = 0; v < vin_n; v++)
                    if (s_dc_mark[v] & (1u << li)) {
                        int row = (int)(pg->vin[(size_t)v * nuse + pg->slot[4]][0] + 96.5f);
                        nv++;
                        if (row >= 0 && row < 4 * DC_NB)
                            bones |= 1ull << (row >> 2);
                    }
                for (t = 0; t + 2 < gi_n; t += 3) {
                    uint32_t a = gi[t], c1 = gi[t + 1], d1 = gi[t + 2], m3;
                    if (a >= vin_n || c1 >= vin_n || d1 >= vin_n)
                        continue;
                    m3 = ((s_dc_mark[a] >> li) & 1u) + ((s_dc_mark[c1] >> li) & 1u) + ((s_dc_mark[d1] >> li) & 1u);
                    whole += m3 == 3u;
                    across += m3 == 1u || m3 == 2u;
                }
                fprintf(stderr, "[CUT] batch %016llX (%u v) limb %d: %u vertices beyond, bones %llX, %u triangles to the piece, %u across (%s)\n",
                        (unsigned long long)b->hash, vin_n, li, nv, (unsigned long long)bones, whole, across, b->prox[li] >= 0 ? "stump" : "dropped");
            }
        }
    }
    pg->vin = (const float (*)[4])s_dc_bvin;
    *gip = s_dc_bgi;
    *gi_np = n;
}

/* the triangles of limb li's piece (all three vertices beyond its cut) into slot s; returns the index count */
static uint32_t dc_piece_tris(int s, int li, uint32_t vin_n)
{
    uint32_t t, n = 0, a, c1, d1;
    if (!dc_grow_u32(&s_dc_pgi[s], &s_dc_pgi_cap[s], s_dc_ogn ? s_dc_ogn : 1u))
        return 0;
    for (t = 0; t + 2 < s_dc_ogn; t += 3) {
        a = s_dc_ogi[t]; c1 = s_dc_ogi[t + 1]; d1 = s_dc_ogi[t + 2];
        if (a < vin_n && c1 < vin_n && d1 < vin_n && (s_dc_mark[a] & s_dc_mark[c1] & s_dc_mark[d1] & (1u << li))) {
            s_dc_pgi[s][n++] = a; s_dc_pgi[s][n++] = c1; s_dc_pgi[s][n++] = d1;
        }
    }
    s_dc_pgn[s] = n;
    return n;
}

/* the gun in a soldier's hands (dc_human_batch turns it down on purpose) */
static int dc_gun_batch(const Nv2aGpuProgram *pg, uint32_t vin_n)
{
    uint32_t v, nuse = pg->nused;
    for (v = 0; v < vin_n; v++) {
        const float *p = pg->vin[(size_t)v * nuse + pg->slot[0]];
        if (!(fabsf(p[0]) < 0.07f && fabsf(p[1]) <= 0.85f && p[2] >= -0.40f && p[2] < 0.6f))
            return 0;
    }
    return 1;
}

/* is this draw a soldier that was blown apart? (see nv2a_gib_set) */
static int gib_hidden_draw(const Nv2aGpuProgram *pg, uint32_t vin_n)
{
    const float (*c)[4] = pg->consts;
    float A[12], l1, bd = 1e9f;
    int i, k, hit = -1, exact = 0;
    uint64_t now;
    if (pg->nins != 34 || s_u_used != 0x1Fu || !c || !vin_n || !pg->nused || !pg->vin || pg->weapon)
        return 0;
    for (k = 0; k < 12; k++)
        A[k] = c[168 + (k >> 2)][k & 3];
    l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
    if (l1 < 0.96f || l1 > 1.04f)
        return 0;
    now = xbox_HostNowNs();
    AcquireSRWLockExclusive(&s_dc_lock);
    for (i = 0; i < GIB_HIDE_MAX; i++) {
        float dx, dy, d = 1e9f;
        int loose, ex;
        if (!s_gibh[i].on)
            continue;
        ex = s_gibh[i].have && mat12_same(A, s_gibh[i].M);
        loose = !s_gibh[i].lock && (now - s_gibh[i].t0 < 3500000000ull || (s_gibh[i].move_ns && now - s_gibh[i].move_ns < 1000000000ull) ||
                !s_gibh[i].have || now - s_gibh[i].seen_ns > 500000000ull);
        if (s_gibh[i].have) {
            dx = A[3] - s_gibh[i].trk[0]; dy = A[7] - s_gibh[i].trk[1];
            d = sqrtf(dx * dx + dy * dy);
            if (!(fabsf(A[11] - s_gibh[i].trk[2]) < (loose ? 1.0f : 0.1f)) || d > (loose ? 0.35f : 0.03f))
                d = 1e9f;
        }
        if (loose && fabsf(A[11] - s_gibh[i].pos[2]) < 1.0f) {
            float e;
            dx = A[3] - s_gibh[i].pos[0]; dy = A[7] - s_gibh[i].pos[1];
            e = sqrtf(dx * dx + dy * dy);
            if (e < 0.35f && e < d) d = e;
        }
        if (d < bd) { bd = d; hit = i; exact = ex; }
    }
    ReleaseSRWLockExclusive(&s_dc_lock);
    if (hit < 0 || bd > 0.35f)
        return 0;
    if (!exact) {                                           /* another man's place? then it is his body, not the corpse */
        uint32_t who = 0;
        float dl = sol_near(A[3], A[7], A[11], 1, &who);
        if (dl < 0.12f || (dl < 0.5f && dl < bd) || sol_near(A[3], A[7], A[11], 0, NULL) < bd) {
            static uint32_t last;
            static unsigned nl;
            if (dl < 0.5f && who != last && nl < 60) {      /* before this rule he would have vanished */
                last = who; nl++;
                fprintf(stderr, "[GIBS] living soldier %08X stays visible at body %d's place (%.2f m from his own, %.2f m from the body)\n", (unsigned)who, hit, (double)dl, (double)bd);
            }
            return 0;
        }
    }
    if (!dc_human_batch(pg, vin_n, NULL) && !dc_gun_batch(pg, vin_n))
        return 0;
    AcquireSRWLockExclusive(&s_dc_lock);
    if (!exact || !s_gibh[hit].still_ns)
        s_gibh[hit].still_ns = now;
    s_gibh[hit].trk[0] = A[3]; s_gibh[hit].trk[1] = A[7]; s_gibh[hit].trk[2] = A[11];
    memcpy(s_gibh[hit].M, A, sizeof A);
    s_gibh[hit].have = 1;
    s_gibh[hit].seen_ns = now;
    /* the death animation is over and nothing moved for a second: from now on only this very place is his, however long he is out of view */
    if (!s_gibh[hit].lock && now - s_gibh[hit].t0 > 3500000000ull && now - s_gibh[hit].still_ns > 700000000ull &&
        (!s_gibh[hit].move_ns || now - s_gibh[hit].move_ns > 1000000000ull))
        s_gibh[hit].lock = 1;
    k = s_gibh[hit].logged;
    s_gibh[hit].logged = 1;
    ReleaseSRWLockExclusive(&s_dc_lock);
    if (!k)
        fprintf(stderr, "[GIBS] body %d hidden: its draw at %.2f %.2f %.2f, %.2f m from the object\n", hit, (double)A[3], (double)A[7], (double)A[11], (double)bd);
    return 1;
}

/* A LIVING SOLDIER WITHOUT A BODY: every 16th frame the places of all soldier-program draws are noted; a living soldier with a draw at the
 * height of his hands (the gun) but none at his feet (the body), three samples running, is written to the log with what the game says
 * about him. It only watches. */
static float s_nb_p[512][3];
static int s_nb_n;
static uint32_t s_nb_frame = 0xFFFFFFFFu;
static void nobody_check(void)
{
    static struct { uint32_t obj; int cnt, said; } tab[24];
    static unsigned total;
    int i, j, k, h = s_sol_w;
    if (!s_nb_n || total > 200)
        return;
    AcquireSRWLockShared(&s_sol_lock);
    for (i = 0; i < s_sol_n[h]; i++) {
        const SolPos *q = &s_sol[h][i];
        int body = 0, gun = 0, slot = -1;
        if (!q->alive)
            continue;
        for (j = 0; j < s_nb_n; j++) {
            float dx = s_nb_p[j][0] - q->p[0], dy = s_nb_p[j][1] - q->p[1], dz = s_nb_p[j][2] - q->p[2], d2 = dx * dx + dy * dy;
            if (d2 < 0.36f && fabsf(dz) < 0.45f) body = 1;
            else if (d2 < 0.81f && dz >= 0.45f && dz < 1.9f) gun = 1;
        }
        for (k = 0; k < 24; k++)
            if (tab[k].obj == q->obj) slot = k;
        if (body || !gun) {
            if (slot >= 0) { tab[slot].obj = 0; tab[slot].cnt = tab[slot].said = 0; }
            continue;
        }
        if (slot < 0)
            for (k = 0; k < 24; k++)
                if (!tab[k].obj) { slot = k; tab[k].obj = q->obj; tab[k].cnt = tab[k].said = 0; break; }
        if (slot < 0)
            continue;
        if (++tab[slot].cnt >= 3 && !tab[slot].said) {
            tab[slot].said = 1;
            total++;
            fprintf(stderr, "[NOBODY] living soldier %08X at %.2f %.2f %.2f: his gun is drawn, his body is not (level %d, fade %.2f, frame %u)\n", (unsigned)q->obj,
                    (double)q->p[0], (double)q->p[1], (double)q->p[2], q->lod, (double)q->fade, s_gpu.flips);
        }
    }
    ReleaseSRWLockShared(&s_sol_lock);
}
static void nobody_note(const Nv2aGpuProgram *pg)
{
    const float (*c)[4] = pg->consts;
    uint32_t f = s_gpu.flips;
    if (s_nb_frame != f && s_nb_n) {                    /* the sampled frame is over: looked at right away, with the places the soldiers had in it */
        nobody_check();
        s_nb_n = 0;
    }
    if (pg->nins != 34 || s_u_used != 0x1Fu || !c || g_nv_wpn_pass || (f & 15u))
        return;
    s_nb_frame = f;
    if (s_nb_n < 512) {
        s_nb_p[s_nb_n][0] = c[168][3]; s_nb_p[s_nb_n][1] = c[169][3]; s_nb_p[s_nb_n][2] = c[170][3];
        s_nb_n++;
    }
}

static void dc_hook(const Nv2aGpuState *st, Nv2aGpuProgram *pg, uint32_t *vin_np, const uint32_t **gip, uint32_t *gi_np)
{
    const float (*c)[4] = pg->consts;
    uint32_t vin_n = *vin_np, gi_n = *gi_np;
    float A[16];
    uint32_t v, nuse = pg->nused;
    int i, k, ent = -1;
    uint64_t hmask;
    int limbany = 0, hneck = 0;
    DcBat *bat;
    float bd = 0.35f, dd = 99.0f;
    uint64_t now;
    int yaw;

    if (s_gibh_n && gib_hidden_draw(pg, vin_n)) {
        *gi_np = 0;                                         /* blown apart: nothing of him is drawn */
        return;
    }
    if (pg->nins == 34 && s_u_used == 0x1Fu && vin_n && nuse && pg->vin && game_decap_get()) {
        static int ld = -1;
        if (ld < 0) {
            const char *e = getenv("RECOMP_LIMB_LOG");
            ld = e && e[0] == '1';
        }
        if (ld > 0)
            dc_limb_diag(st, pg, vin_n, gi_n);
    }
    if (s_dc_n && (pg->nins != 34 || s_u_used != 0x1Fu) && game_decap_get())
        dc_other_diag(pg, vin_n);
    if (!s_dc_n || pg->nins != 34 || s_u_used != 0x1Fu || !c || !vin_n || !nuse || !game_decap_get())
        return;
    for (k = 0; k < 16; k++)
        A[k] = c[168 + (k >> 2)][k & 3];
    if (A[12] != 0.0f || A[13] != 0.0f || A[14] != 0.0f || A[15] != 1.0f)
        return;
    {
        float l1 = A[0] * A[0] + A[1] * A[1] + A[2] * A[2];
        if (l1 < 0.96f || l1 > 1.04f)
            return;
    }
    if (!dc_human_batch(pg, vin_n, NULL))       /* a vehicle beside a corpse is not the corpse */
        return;
    s_dc_ovin = pg->vin; s_dc_ogi = *gip; s_dc_ogn = *gi_np;
    if (!pg->weapon && st->rs.color_mask && st->zeta_va)
        dcr_world(c);                           /* for the severed pieces whose corpse is not drawn this frame */
    /* a soldier's body has a pure yaw A, a ragdoll may be tilted: any rigid A is accepted, the position decides */
    yaw = !(fabsf(A[2]) > 1e-3f || fabsf(A[6]) > 1e-3f || fabsf(A[8]) > 1e-3f || fabsf(A[9]) > 1e-3f || fabsf(A[10] - 1.0f) > 1e-3f);
    if (s_dc_logon < 0) {
        const char *e = getenv("RECOMP_DECAP_LOG");
        s_dc_logon = e && e[0] == '1';
    }
    now = xbox_HostNowNs();
    AcquireSRWLockExclusive(&s_dc_lock);
    /* A soldier killed by the shot plays a death animation with root motion: the draw's matrix walks away from the object's position (up to
     * ~1.8 m) and the object only catches up when the animation ends, so the game's position alone matches late. The entry also follows the
     * last matched draw (trk): a draw close to where the body was drawn a moment ago is the same body. */
    for (i = 0; i < s_dc_hi; i++)
        if (s_dc[i].on) {
            float dx = A[3] - s_dc[i].pos[0], dy = A[7] - s_dc[i].pos[1], d = sqrtf(dx * dx + dy * dy), ez = s_dc[i].pos[2];
            if (d < dd) dd = d;
            if (s_dc[i].trk_ns && now - s_dc[i].trk_ns < 500000000ull) {
                float tx = A[3] - s_dc[i].trk[0], ty = A[7] - s_dc[i].trk[1], dt = sqrtf(tx * tx + ty * ty);
                if (dt < d) { d = dt; ez = s_dc[i].trk[2]; }
            }
            if (d < bd && fabsf(A[11] - ez) < 1.0f) { bd = d; ent = i; }
        }
    if (ent < 0) {
        if (s_dc_logon > 0 && dd < 3.0f)                /* near a headless soldier but not matched */
            for (i = 0; i < DC_MAX; i++)
                if (s_dc[i].on) {
                    float dx = A[3] - s_dc[i].pos[0], dy = A[7] - s_dc[i].pos[1];
                    if (sqrtf(dx * dx + dy * dy) < 3.0f) {
                        s_dc[i].n_far++;
                        if (now - s_dc[i].miss_ns > 250000000ull && now - s_dc[i].t0 < 4000000000ull) {
                            s_dc[i].miss_ns = now;
                            fprintf(stderr, "[DECAP-MISS] entry %d %d ms old: game pos %.2f %.2f %.2f, a soldier draw at %.2f %.2f %.2f, off %.2f m, tracked %s\n", i,
                                    (int)((now - s_dc[i].t0) / 1000000ull), (double)s_dc[i].pos[0], (double)s_dc[i].pos[1], (double)s_dc[i].pos[2],
                                    (double)A[3], (double)A[7], (double)A[11], (double)sqrtf(dx * dx + dy * dy), s_dc[i].trk_ns ? "yes" : "no");
                        }
                    }
                }
        ReleaseSRWLockExclusive(&s_dc_lock);
        return;
    }
    if (!(s_dc[ent].trk_ns && fabsf(A[3] - s_dc[ent].trk[0]) < 0.003f && fabsf(A[7] - s_dc[ent].trk[1]) < 0.003f && fabsf(A[11] - s_dc[ent].trk[2]) < 0.003f)) {
        float dl = sol_near(A[3], A[7], A[11], 1, NULL);        /* a living man at that place keeps his head and limbs */
        if (dl < 0.12f && dl < bd + 0.02f) {
            ReleaseSRWLockExclusive(&s_dc_lock);
            return;
        }
    }
    s_dc[ent].trk[0] = A[3]; s_dc[ent].trk[1] = A[7]; s_dc[ent].trk[2] = A[11];
    s_dc[ent].trk_ns = now;
    ReleaseSRWLockExclusive(&s_dc_lock);
    bat = dc_bat(pg, vin_n, *gip, gi_n);
    if (!bat)
        return;
    AcquireSRWLockExclusive(&s_dc_lock);
    if (!s_dc[ent].on) {                                /* dropped by the game thread meanwhile */
        ReleaseSRWLockExclusive(&s_dc_lock);
        return;
    }
    hmask = s_dc[ent].head ? bat->head : 0;
    hneck = s_dc[ent].head && bat->neckonly;
    dc_limb_resolve(&s_dc[ent], ent, bat, c, A, now);
    for (i = 0; i < 4; i++)
        if (s_dc[ent].lm[i].on)
            limbany = 1;
    if (s_dc_logon > 0) {
        if (hmask) s_dc[ent].n_masked++; else { s_dc[ent].n_nomask++; s_dc[ent].hnear = bat->hash; }
        if (now - s_dc[ent].log_ns > 2000000000ull) {
            s_dc[ent].log_ns = now;
            fprintf(stderr, "[DECAP] entry %d at %.2f %.2f %.2f: modified draws %u, untouched %u (last %016llX), near but unmatched %u, pure yaw now %d\n", ent,
                    (double)s_dc[ent].pos[0], (double)s_dc[ent].pos[1], (double)s_dc[ent].pos[2], s_dc[ent].n_masked, s_dc[ent].n_nomask,
                    (unsigned long long)s_dc[ent].hnear, s_dc[ent].n_far, yaw);
            s_dc[ent].n_masked = s_dc[ent].n_nomask = s_dc[ent].n_far = 0;
        }
    }
    for (i = 0; i < 5; i++) {                           /* how often each severed piece was drawn (if it vanishes, the count falls to 0 while the entry is on) */
        DcLimb *pl = &s_dc[ent].lm[i];
        if (!pl->on)
            continue;
        if (!pl->dlog_ns) pl->dlog_ns = now;
        else if (now - pl->dlog_ns > 2000000000ull) {
            fprintf(stderr, "[LIMB] piece %d of entry %d: %u draws in the last %.1f s (%.1f s after the cut)\n", i, ent, pl->ndraw, (double)(now - pl->dlog_ns) * 1e-9, (double)(now - pl->t0) * 1e-9);
            pl->ndraw = 0; pl->dlog_ns = now;
        }
    }
    if (hmask || limbany || hneck) {
        static float gc[192][4];
        int owncap = 0;
        static uint32_t ver;
        float w[3], up[3] = {0.0f, 0.0f, 1.0f};
        int have_w = 0;
        int hm2 = hmask || hneck;
        int young = hm2 && now - s_dc[ent].head_ns < 3500000000ull;
        int doburst = hm2 && !s_dc[ent].burst;
        int dospurt = young && !doburst && now - s_dc[ent].spurt_ns > 110000000ull;
        int dostream = hm2 && !doburst && now - s_dc[ent].head_ns < 3300000000ull && now - s_dc[ent].stream_ns > 28000000ull;
        float hage = (float)((double)(now - s_dc[ent].head_ns) * 1e-9);
        struct { float w[3], up[3]; int burst, idx, spurt, stream; float age; } lj[4];
        int nlj = 0, li;
        memcpy(gc, c, sizeof gc);
        for (k = 0; k < DC_NB; k++)
            if (hmask & (1ull << k))
                memset(gc[k * 4], 0, 4 * sizeof gc[0]);
        {
            unsigned cut = 0;
            for (li = 0; li < 4; li++)
                if (s_dc[ent].lm[li].on)
                    cut |= 1u << li;
            if (cut) {
                memset(s_dc_mark, 0, s_dc_mark_cap);
                dc_cut_body(pg, vin_n, gip, gi_np, bat, cut);
            }
        }
        for (li = 0; li < 4; li++) {                        /* the cut limbs: their pieces, stump caps and blood */
            DcLimb *lm = &s_dc[ent].lm[li];
            int pc;
            if (!lm->on)
                continue;
            if (s_dc_npc < 5 && s_dc_mark_cap >= vin_n && dc_piece_tris(s_dc_npc, li, vin_n) && dc_limb_piece(&s_dc[ent], li, bat, c, now, s_dc_gp[s_dc_npc])) {
                s_dc_pc[s_dc_npc] = li;
                s_dc_pdist[s_dc_npc] = bat->used;
                s_dc_pa[s_dc_npc].ent = ent; s_dc_pa[s_dc_npc].b = bat; s_dc_pa[s_dc_npc].dist = bat->dist[li];
                s_dc_pa[s_dc_npc].jb0 = bat->near_d[li]; memcpy(s_dc_pa[s_dc_npc].jc, bat->jc[li], 3 * sizeof(float));
                if (bat->lcv[li][1]) {
                    uint64_t *oh = &s_dc[ent].lcap_hash[li][1], *on_ = &s_dc[ent].lcap_ns[li][1];
                    if (s_dc_ncq < 8 && (!*oh || *oh == bat->hash || now - *on_ > 150000000ull)) {
                        *oh = bat->hash; *on_ = now;
                        s_dc_capq[s_dc_ncq].b = bat; s_dc_capq[s_dc_ncq].idx = li; s_dc_capq[s_dc_ncq].piece = 1;
                        s_dc_capq[s_dc_ncq].consts = (const float (*)[4])s_dc_gp[s_dc_npc];
                        s_dc_capq[s_dc_ncq].pi = s_dc_npc;
                        s_dc_ncq++;
                    }
                }
                s_dc_npc++;
            }
            pc = 0;
            if (bat->lcv[li][0] && s_dc_ncq < 8) {            /* the stump's cap: one per limb, the first batch that has one owns it */
                uint64_t *oh = &s_dc[ent].lcap_hash[li][0], *on_ = &s_dc[ent].lcap_ns[li][0];
                if (!*oh || *oh == bat->hash || now - *on_ > 150000000ull) {
                    *oh = bat->hash; *on_ = now;
                    s_dc_capq[s_dc_ncq].b = bat; s_dc_capq[s_dc_ncq].idx = li; s_dc_capq[s_dc_ncq].piece = 0; s_dc_capq[s_dc_ncq].consts = NULL;
                    s_dc_ncq++;
                    pc = 1;
                }
            }
            (void)pc;
            if (bat->prox[li] >= 0 && nlj < 4 && (!lm->burst || (now - lm->t0 < 2500000000ull && (now - lm->spurt_ns > 140000000ull || now - lm->stream_ns > 28000000ull)))) {
                float m[3], l;
                int pb = bat->prox[li];
                dc_world_pt(c, A, pb, bat->jc[li], lj[nlj].w);
                for (k = 0; k < 3; k++)
                    m[k] = c[4 * pb + k][0] * DC_AXB[li][0] + c[4 * pb + k][1] * DC_AXB[li][1] + c[4 * pb + k][2] * DC_AXB[li][2];
                for (k = 0; k < 3; k++)
                    lj[nlj].up[k] = A[k * 4] * m[0] + A[k * 4 + 1] * m[1] + A[k * 4 + 2] * m[2];
                l = sqrtf(lj[nlj].up[0] * lj[nlj].up[0] + lj[nlj].up[1] * lj[nlj].up[1] + lj[nlj].up[2] * lj[nlj].up[2]);
                if (l > 1e-4f) { lj[nlj].up[0] /= l; lj[nlj].up[1] /= l; lj[nlj].up[2] /= l; }
                else { lj[nlj].up[0] = lj[nlj].up[1] = 0.0f; lj[nlj].up[2] = 1.0f; }
                lj[nlj].burst = !lm->burst;
                lj[nlj].idx = li;
                lj[nlj].spurt = lj[nlj].burst || now - lm->spurt_ns > 140000000ull;
                lj[nlj].stream = !lj[nlj].burst && now - lm->stream_ns > 28000000ull;
                lj[nlj].age = (float)((double)(now - lm->t0) * 1e-9);
                lm->burst = 1;
                if (lj[nlj].spurt) lm->spurt_ns = now;
                if (lj[nlj].stream) lm->stream_ns = now;
                nlj++;
            }
        }
        pg->consts = (const float (*)[4])gc;
        pg->const_version = 0xE2000000u + (++ver & 0x00FFFFFFu);
        if (hm2 && bat->neck && (!s_dc[ent].cap_hash || s_dc[ent].cap_hash == bat->hash || now - s_dc[ent].cap_ns > 150000000ull)) {
            s_dc[ent].cap_hash = bat->hash;             /* one stump per soldier: the first batch with a neck owns it */
            s_dc[ent].cap_ns = now;
            owncap = 1;
        }
        if (hm2 && (doburst || dospurt || dostream) && bat->neck) {           /* where the neck is now: the rim's centre through its bone and the body's matrix */
            int row = (int)(bat->cen_bone + 96.5f);
            if (row >= 0 && row <= 53) {
                float o[3];
                for (k = 0; k < 3; k++) {
                    const float *m = c[row + k];
                    o[k] = m[0] * bat->cen[0] + m[1] * bat->cen[1] + m[2] * bat->cen[2] + m[3];
                }
                for (k = 0; k < 3; k++)
                    w[k] = A[k * 4] * o[0] + A[k * 4 + 1] * o[1] + A[k * 4 + 2] * o[2] + A[k * 4 + 3];
                {   /* the neck's own up (bind pose +z through the bone, then the body's matrix): the jets leave along it, however the body lies */
                    float u[3], l;
                    for (k = 0; k < 3; k++)
                        u[k] = c[row + k][2];
                    for (k = 0; k < 3; k++)
                        up[k] = A[k * 4] * u[0] + A[k * 4 + 1] * u[1] + A[k * 4 + 2] * u[2];
                    l = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
                    if (l > 1e-4f) { up[0] /= l; up[1] /= l; up[2] /= l; }
                    else { up[0] = up[1] = 0.0f; up[2] = 1.0f; }
                }
                have_w = 1;
                if (doburst) s_dc[ent].burst = 1;
                if (doburst || dospurt) s_dc[ent].spurt_ns = now;
                if (dostream) s_dc[ent].stream_ns = now;
            }
        }
        if (hmask && s_dc_headpiece_on()) {                         /* the head itself: it falls and lies there as a piece of its own */
            DcEnt *he = &s_dc[ent];
            int hjb = -1, hq;
            float hjc[3] = { 0.0f, 0.03f, 1.48f };
            if (bat->neck) {
                int hr = (int)(bat->cen_bone + 96.5f) >> 2;
                if (hr >= 0 && hr < DC_NB) { hjb = hr; for (hq = 0; hq < 3; hq++) hjc[hq] = bat->cen[hq]; }
            }
            if (hjb < 0)
                for (hq = 0; hq < DC_NB; hq++)
                    if (hmask & (1ull << hq)) { hjb = hq; break; }
            if (hjb >= 0) {
                if (!he->lm[4].on) {
                    float wp[3], u[3], aw[3], l;
                    dc_world_pt(c, A, hjb, hjc, wp);
                    for (hq = 0; hq < 3; hq++) u[hq] = c[4 * hjb + hq][2];
                    for (hq = 0; hq < 3; hq++) aw[hq] = A[hq * 4] * u[0] + A[hq * 4 + 1] * u[1] + A[hq * 4 + 2] * u[2];
                    l = sqrtf(aw[0] * aw[0] + aw[1] * aw[1] + aw[2] * aw[2]);
                    if (l > 1e-4f) { aw[0] /= l; aw[1] /= l; aw[2] /= l; } else { aw[0] = aw[1] = 0.0f; aw[2] = 1.0f; }
                    dc_limb_init(he, 4, aw, A, now, wp);
                    fprintf(stderr, "[LIMB] head piece starts: neck at %.2f %.2f %.2f, axis %.2f %.2f %.2f, batch %016llX\n", (double)wp[0], (double)wp[1], (double)wp[2],
                            (double)aw[0], (double)aw[1], (double)aw[2], (unsigned long long)bat->hash);
                }
                if (s_dc_npc < 5 && dc_grow_u32(&s_dc_pgi[s_dc_npc], &s_dc_pgi_cap[s_dc_npc], s_dc_ogn) && dc_piece_x(he, 4, bat, hmask, hjb, hjc, c, now, s_dc_gp[s_dc_npc])) {
                    memcpy(s_dc_pgi[s_dc_npc], s_dc_ogi, (size_t)s_dc_ogn * sizeof(uint32_t));
                    s_dc_pgn[s_dc_npc] = s_dc_ogn;
                    s_dc_pc[s_dc_npc] = 4;
                    s_dc_pdist[s_dc_npc] = hmask;
                    s_dc_pa[s_dc_npc].ent = ent; s_dc_pa[s_dc_npc].b = bat; s_dc_pa[s_dc_npc].dist = hmask;
                    s_dc_pa[s_dc_npc].jb0 = hjb; memcpy(s_dc_pa[s_dc_npc].jc, hjc, 3 * sizeof(float));
                    if (bat->lcv[4][1]) {
                        uint64_t *oh = &he->lcap_hash[4][1], *on_ = &he->lcap_ns[4][1];
                        if (s_dc_ncq < 8 && (!*oh || *oh == bat->hash || now - *on_ > 150000000ull)) {
                            *oh = bat->hash; *on_ = now;
                            s_dc_capq[s_dc_ncq].b = bat; s_dc_capq[s_dc_ncq].idx = 4; s_dc_capq[s_dc_ncq].piece = 1;
                            s_dc_capq[s_dc_ncq].consts = (const float (*)[4])s_dc_gp[s_dc_npc];
                            s_dc_capq[s_dc_ncq].pi = s_dc_npc;
                            s_dc_ncq++;
                        }
                    }
                    s_dc_npc++;
                }
            }
        }
        ReleaseSRWLockExclusive(&s_dc_lock);

        if (owncap)
            s_dc_capbat = bat;                          /* the stump is drawn right after this batch (dc_cap_draw) */
        (void)vin_np; (void)gi_n; (void)v;

        if (have_w) {
            float d[3];
            static unsigned nb;
            nb++;
            if (doburst) {
                if (s_dc_logon > 0 || nb < 6)
                    fprintf(stderr, "[DECAP] head gone: batch %016llX, neck at %.2f %.2f %.2f\n", (unsigned long long)bat->hash, (double)w[0], (double)w[1], (double)w[2]);
                for (i = 0; i < 6; i++) {                           /* jets, not a cloud: six streams fanned round the stump's axis */
                    float a = (float)i * 1.0472f + (float)(nb & 7) * 0.4f;
                    dc_fan(up, a, 0.45f, d);
                    blood_puff_jet(w, d, 1.6f, 5);
                }
            } else if (dospurt) {                                   /* the neck keeps pumping: a jet every 0.11 s for 3.5 s */
                float a = (float)(nb % 17) * 0.37f;
                dc_fan(up, a, 0.25f, d);
                blood_puff_jet(w, d, 1.3f, 3);
            }
            if (dostream && s_dc_stream_on()) {                     /* a hose: a thin continuous stream out of the middle of the cut face, pulsing with the heart, fading in 3.3 s */
                float pr = 1.0f - hage / 3.3f;
                if (pr > 0.0f) {
                    pr = pr * pr * (0.70f + 0.30f * sinf(hage * 10.0f));
                    blood_puff_stream(w, up, pr, 1.0f);
                }
            }
        }
        for (li = 0; li < nlj; li++) {                              /* the limbs' stumps: a burst once, then a thinner pumping for 2.5 s */
            float d[3];
            static unsigned nl2;
            nl2++;
            if (lj[li].burst) {
                fprintf(stderr, "[LIMB] limb %d gone: stump at %.2f %.2f %.2f, axis %.2f %.2f %.2f\n", lj[li].idx, (double)lj[li].w[0], (double)lj[li].w[1], (double)lj[li].w[2],
                        (double)lj[li].up[0], (double)lj[li].up[1], (double)lj[li].up[2]);
                for (i = 0; i < 4; i++) {
                    dc_fan(lj[li].up, (float)i * 1.5708f + (float)(nl2 & 7) * 0.4f, 0.40f, d);
                    blood_puff_jet(lj[li].w, d, 1.2f, 4);
                }
            } else if (lj[li].spurt) {
                dc_fan(lj[li].up, (float)(nl2 % 17) * 0.37f, 0.25f, d);
                blood_puff_jet(lj[li].w, d, 1.0f, 2);
            }
            if (lj[li].stream && s_dc_stream_on()) {
                float pr = 1.0f - lj[li].age / 2.5f;
                if (pr > 0.0f) {
                    pr = pr * pr * (0.70f + 0.30f * sinf(lj[li].age * 10.0f));
                    blood_puff_stream(lj[li].w, lj[li].up, pr * 0.85f, 0.9f);
                }
            }
        }
        return;
    }
    ReleaseSRWLockExclusive(&s_dc_lock);
}

/* after the batch's own draw: the limb caps on the bodies' stumps, the severed pieces (this batch again, with the pieces' own matrices), and the
 * caps on the cut faces of the pieces */
static void dc_lcap_draw(const Nv2aGpuState *st, const Nv2aGpuProgram *pg, uint32_t vin_n, const uint32_t *gi, uint32_t gi_n)
{
    int i, pass;
    static uint32_t ver3;
    if (!dc_flesh_get()) {
        s_dc_ncq = 0;
        s_dc_npc = 0;
        return;
    }
    for (pass = 0; pass < 3; pass++) {
        if (pass == 1) {
            /* every extra draw that is seen (ghost bodies, caps, holes) gets vertex and index arrays of its own; only the severed pieces and the probes
             * re-sent the executor's arrays of the draw just made, and they were the ones that never showed (2026-12-15): same data, private copies */
            static float *pc_vin;
            static size_t pc_vin_cap;
            size_t vb = (size_t)vin_n * pg->nused * 16u;
            int have_pc = 0;
            static Nv2aGpuState s2;                     /* static: st points at it for the rest of this call */
            if (!s_dc_ovin)
                s_dc_npc = 0;
            if (!st->rs.color_mask)                     /* a depth-only pass (shadow map, pre-pass): nothing to show there */
                s_dc_npc = 0;
            s2 = *st;
            {   /* what state the corpse's draw left (first draws only), and the same state made plain: a piece must show whatever pass its draw came from */
                static int slog, pfix = -1;
                if (pfix < 0) { const char *pe = getenv("RECOMP_PIECE_STATE"); pfix = pe && pe[0] == '1'; }   /* off: a piece keeps the body's own state (the state was never the fault) */
                if (s_dc_npc && slog < 24) {
                    slog++;
                    fprintf(stderr, "[LIMB] piece state: blend %u src %X dst %X eq %X, alpha_test %u/%u func %X ref %u, depth test %u func %X write %u, cmask %08X, cull %u, stencil %u func %X ref %u wmask %X, zeta %08X, color %08X %ux%u\n",
                            st->rs.blend_enable, st->rs.blend_src, st->rs.blend_dst, st->rs.blend_eq, st->rs.alpha_test_enable, st->alpha_test, st->alpha_func, st->alpha_ref,
                            st->rs.depth_test_enable, st->rs.depth_func, st->rs.depth_write, st->rs.color_mask, st->rs.cull_enable, st->rs.stencil_enable, st->rs.stencil_func,
                            st->rs.stencil_ref, st->rs.stencil_write_mask, st->zeta_va, (unsigned)st->color.va, (unsigned)st->clip_w, (unsigned)st->clip_h);
                }
                if (pfix) {
                    s2.rs.stencil_enable = 0;
                    s2.rs.blend_enable = 0;                 /* like the caps (which always showed): opaque, whatever pass the corpse's draw came from */
                    s2.alpha_test = 0;
                    s2.rs.alpha_test_enable = 0;
                    s2.rs.depth_test_enable = 1;
                    s2.rs.depth_func = 0x203;
                    s2.rs.depth_write = 1;
                }
            }
            for (i = 0; i < s_dc_npc; i++) {
                Nv2aGpuProgram g2 = *pg;
                const DcPieceArg *pa = &s_dc_pa[i];
                DcRec *rec;
                int ri = s_dcr && pa->b ? dcr_find(pa->ent, s_dc_pc[i], 0, pa->b->hash) : -1;
                if (ri >= 0 && s_dcr[ri].dv && s_dcr[ri].t0 == s_dc[pa->ent].t0 && s_dcr[ri].dv->g.nv == vin_n && s_dcr[ri].dv->g.nused == pg->nused)
                    g2.vin = s_dcr[ri].dv->g.vin;           /* this very piece was drawn before: its kept vertices */
                else {
                    if (!have_pc) {
                        if (vb > pc_vin_cap) {
                            float *nvp = (float *)realloc(pc_vin, vb);
                            if (!nvp)
                                break;
                            pc_vin = nvp; pc_vin_cap = vb;
                        }
                        memcpy(pc_vin, s_dc_ovin, vb);
                        have_pc = 1;
                    }
                    g2.vin = (const float (*)[4])pc_vin;
                }
                g2.consts = (const float (*)[4])s_dc_gp[i];
                g2.const_version = 0xE3000000u + (++ver3 & 0x00FFFFFFu);
                st = &s2;
                gi = s_dc_pgi[i];
                gi_n = s_dc_pgn[i];
                spike_filter(&g2, vin_n, &gi, &gi_n);                  /* a dead man's undriven bones make needles on the piece too */
                if (!gi_n)
                    continue;
                rec = dcr_keep(st, &g2, pg->consts, vin_n, gi, gi_n, i, s_dc_pc[i], 0);
                if (rec) {
                    g2.vin = rec->dv->g.vin;
                    nv2a_gpu_geo(&rec->dv->g);              /* from the card's memory */
                }
                nv2a_gpu_draw_program(st, &g2, vin_n, gi, gi_n);
                nv2a_gpu_geo(s_geo_card);
                {   extern int g_dbg_dret; static int nr; if (nr < 8) { nr++; fprintf(stderr, "[LIMB] piece draw result: draw_common return site %d (0 = drawn)\n", g_dbg_dret); } }
                {   /* where the piece is ON THE SCREEN, through the matrix the program really uses (c[164..167]): its first vertex against the body's */
                    static int nck; static double last[8];
                    if (nck < 300 && gh_now() - last[s_dc_pc[i] & 7] > 0.4) {   /* by time: the first lines are the freeze (both equal), the later ones show whether it travels */
                        uint32_t vv;
                        for (vv = 0; vv < vin_n; vv++) {
                            const float *p0 = pg->vin[(size_t)vv * pg->nused + pg->slot[0]];
                            int row0 = (int)(pg->vin[(size_t)vv * pg->nused + pg->slot[4]][0] + 96.5f), r3;
                            float o0[3], k0[4], k1[4];
                            if (row0 < 0 || row0 + 3 >= DC_CAMROW || !(s_dc_pdist[i] & (1ull << (row0 >> 2))))
                                continue;
                            for (r3 = 0; r3 < 3; r3++)
                                o0[r3] = s_dc_gp[i][row0 + r3][0] * p0[0] + s_dc_gp[i][row0 + r3][1] * p0[1] + s_dc_gp[i][row0 + r3][2] * p0[2] + s_dc_gp[i][row0 + r3][3];
                            for (r3 = 0; r3 < 4; r3++) {
                                k0[r3] = pg->consts[164 + r3][0] * o0[0] + pg->consts[164 + r3][1] * o0[1] + pg->consts[164 + r3][2] * o0[2] + pg->consts[164 + r3][3];
                                k1[r3] = s_dc_gp[i][164 + r3][0] * o0[0] + s_dc_gp[i][164 + r3][1] * o0[1] + s_dc_gp[i][164 + r3][2] * o0[2] + s_dc_gp[i][164 + r3][3];
                            }
                            nck++; last[s_dc_pc[i] & 7] = gh_now();
                            fprintf(stderr, "[LIMB] piece screen (limb %d): through the body's matrix %.2f %.2f w %.2f, moved piece %.2f %.2f w %.2f\n", s_dc_pc[i],
                                    (double)(k0[3] ? k0[0] / k0[3] : 0.0f), (double)(k0[3] ? k0[1] / k0[3] : 0.0f), (double)k0[3],
                                    (double)(k1[3] ? k1[0] / k1[3] : 0.0f), (double)(k1[3] ? k1[1] / k1[3] : 0.0f), (double)k1[3]);
                            break;
                        }
                    }
                }
                {   /* RECOMP_LIMB_PROBE=1: the same piece once more, 0.8 m higher: if it shows there the draw works and the ground hides the other */
                    static int probe = -1, nlog;
                    if (probe < 0) {
                        const char *pe = getenv("RECOMP_LIMB_PROBE");
                        probe = pe && pe[0] == '1';
                    }
                    if (nlog < 8) {
                        nlog++;
                        {
                            int rr, jj2, bad = 0;
                            for (rr = 0; rr < 192; rr++)
                                for (jj2 = 0; jj2 < 4; jj2++)
                                    if (!(fabsf(s_dc_gp[i][rr][jj2]) < 1e6f)) bad++;
                            fprintf(stderr, "[LIMB] piece draw %d (limb %d): %u vertices, %u indices, nused %u, world %.2f %.2f %.2f %.2f / %.2f %.2f %.2f %.2f / %.2f %.2f %.2f %.2f, non-finite consts %d, zpass %d, blend %d\n", i, s_dc_pc[i], (unsigned)vin_n,
                                    (unsigned)gi_n, (unsigned)pg->nused, (double)s_dc_gp[i][168][0], (double)s_dc_gp[i][168][1], (double)s_dc_gp[i][168][2], (double)s_dc_gp[i][168][3],
                                    (double)s_dc_gp[i][169][0], (double)s_dc_gp[i][169][1], (double)s_dc_gp[i][169][2], (double)s_dc_gp[i][169][3],
                                    (double)s_dc_gp[i][170][0], (double)s_dc_gp[i][170][1], (double)s_dc_gp[i][170][2], (double)s_dc_gp[i][170][3], bad, (int)st->zpass, (int)st->rs.blend_enable);
                        }
                    }
                    static int pvn;
                    if (nlog < 9 && nlog > 0 && pvn < 12) {         /* where the piece's first beyond-joint vertex lands, worked out on the CPU with the piece's own constants */
                        uint32_t vv;
                        pvn++;
                        for (vv = 0; vv < vin_n; vv++) {
                            const float *p0 = pg->vin[(size_t)vv * pg->nused + pg->slot[0]];
                            const float *bw0 = pg->vin[(size_t)vv * pg->nused + pg->slot[4]];
                            int row0 = (int)(bw0[0] + 96.5f), jj3;
                            float o0[3], w0[3];
                            if (row0 < 0 || row0 > 4 * DC_NB - 1 || !(s_dc_pdist[i] & (1ull << (row0 >> 2))))
                                continue;
                            for (jj3 = 0; jj3 < 3; jj3++)
                                o0[jj3] = s_dc_gp[i][row0 + jj3][0] * p0[0] + s_dc_gp[i][row0 + jj3][1] * p0[1] + s_dc_gp[i][row0 + jj3][2] * p0[2] + s_dc_gp[i][row0 + jj3][3];
                            for (jj3 = 0; jj3 < 3; jj3++)
                                w0[jj3] = s_dc_gp[i][168 + jj3][0] * o0[0] + s_dc_gp[i][168 + jj3][1] * o0[1] + s_dc_gp[i][168 + jj3][2] * o0[2] + s_dc_gp[i][168 + jj3][3];
                            fprintf(stderr, "[LIMB] piece vertex %u (bone %d) bind %.2f %.2f %.2f -> bone space %.2f %.2f %.2f -> world %.2f %.2f %.2f\n", (unsigned)vv, row0 >> 2, (double)p0[0], (double)p0[1], (double)p0[2],
                                    (double)o0[0], (double)o0[1], (double)o0[2], (double)w0[0], (double)w0[1], (double)w0[2]);
                            break;
                        }
                    }
                    if (probe > 0) {                    /* the body's own constants (its limbs collapsed), 1.6 m higher: a limbless copy of the soldier must float there if a second draw of this batch shows at all */
                        static float gb[192][4];
                        memcpy(gb, pg->consts, sizeof gb);
                        gb[170][3] += 1.6f;
                        g2.consts = (const float (*)[4])gb;
                        g2.const_version = 0xE3000000u + (++ver3 & 0x00FFFFFFu);
                        nv2a_gpu_draw_program(st, &g2, vin_n, gi, gi_n);
                    }
                    if (probe > 0) {
                        static float gl[192][4];
                        memcpy(gl, s_dc_gp[i], sizeof gl);
                        gl[170][3] += 0.8f;
                        g2.consts = (const float (*)[4])gl;
                        g2.const_version = 0xE3000000u + (++ver3 & 0x00FFFFFFu);
                        nv2a_gpu_draw_program(st, &g2, vin_n, gi, gi_n);
                    }
                }
            }
            continue;
        }
        for (i = 0; i < s_dc_ncq; i++) {
            DcCapQ *q = &s_dc_capq[i];
            DcBat *b = q->b;
            Nv2aGpuState s2;
            Nv2aGpuProgram g2;
            if ((pass == 0) != (q->piece == 0))
                continue;
            if (!b->lcv[q->idx][q->piece] || b->lcap_nuse != (int)pg->nused)
                continue;
            s2 = *st;
            g2 = *pg;
            s2.tex[0].valid = 1;
            {
                DcTex *lt = q->idx == 4 ? NULL : dc_tex_limb(q->idx);            /* his cut-arm / cut-leg photo, or the neck's picture when it is missing */
                s2.tex[0].version = 1;
                if (lt) {
                    s2.tex[0].slot = q->idx < 2 ? DC_ARM_SLOT : DC_LEG_SLOT;
                    s2.tex[0].argb = lt->px;
                    s2.tex[0].levels = lt->n;
                    s2.tex[0].lv_off = lt->off;
                    s2.tex[0].lv_w = lt->w;
                    s2.tex[0].lv_h = lt->h;
                } else {
                    s2.tex[0].slot = DC_FLESH_SLOT;
                    s2.tex[0].argb = s_dc_fl_px;
                    s2.tex[0].levels = s_dc_fl_n;
                    s2.tex[0].lv_off = s_dc_fl_off;
                    s2.tex[0].lv_w = s_dc_fl_w;
                    s2.tex[0].lv_h = s_dc_fl_h;
                }
            }
            s2.tex[0].from_surface = 0;
            s2.tex[0].force_alpha = 0;
            s2.rs.blend_enable = 0;
            s2.alpha_test = 0;
            g2.vin = (const float (*)[4])b->lcv[q->idx][q->piece];
            if (q->consts) {
                g2.consts = q->consts;
                g2.const_version = 0xE3000000u + (++ver3 & 0x00FFFFFFu);
            }
            nv2a_gpu_draw_program(&s2, &g2, (uint32_t)b->lncv[q->idx][q->piece], b->lci[q->idx][q->piece], (uint32_t)b->lnci[q->idx][q->piece]);
            if (q->piece && q->consts && q->pi < s_dc_npc)
                dcr_keep(&s2, &g2, pg->consts, (uint32_t)b->lncv[q->idx][q->piece], b->lci[q->idx][q->piece], (uint32_t)b->lnci[q->idx][q->piece], q->pi, q->idx, 1);
            if (!b->llogged[q->idx][q->piece]) {
                b->llogged[q->idx][q->piece] = 1;
                fprintf(stderr, "[LIMB] %s cap drawn (first): batch %016llX limb %d, radius %.3f, %d vertices, %d indices\n", q->piece ? "piece" : "stump", (unsigned long long)b->hash, q->idx,
                        (double)b->lrad[q->idx][q->piece], b->lncv[q->idx][q->piece], b->lnci[q->idx][q->piece]);
            }
        }
    }
    s_dc_ncq = 0;
    s_dc_npc = 0;
}

#include "nv2a_hole.inc"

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
#ifdef RECOMP_DEV_BUILD
        const char *e = getenv("RECOMP_DEV_KEYS");
        dev = e && e[0] == '1';
#else
        dev = 0;
#endif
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
    /* World marker sprites, independent of texture replacement resolution. */
    if (g_pickup_glint && st.tex[0].valid && st.tex[0].slot < TEXDEC_SLOTS) {
        /* P8 dumps use decoded pixels, independent of unused palette entries. */
        uint64_t h = s_texdec_tab[st.tex[0].slot].phash;
        if (h == 0xc555781bf27d29c3ULL || h == 0xf1dcbab1ca5c95dfULL ||
            h == 0xe40fc065af71e607ULL || h == 0xcd939ee99d9b0fc6ULL ||
            h == 0x0e944d6741c7a97eULL || /* green grenade pickup */
            h == 0x5182a3a1c3708df7ULL) { /* blue soldier (revive) */
            s_gv_n = s_gi_n = s_gvs = 0;
            return;
        }
    }
    /* SQUAD MARKER: hidden, resized or recoloured */
    if (st.tex[0].valid && st.tex[0].slot < TEXDEC_SLOTS && s_texdec_tab[st.tex[0].slot].phash == SQM_PHASH) {
        if (!g_sqm_on) {
            s_gv_n = s_gi_n = s_gvs = 0;
            return;
        }
        if (!s_gvs && s_gv_n && (g_sqm_size != 100 || g_sqm_op != 100 || g_sqm_shape > 0))
            sqm_edit_verts(&st);
    }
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
        sh_room_fix();
        pg.consts = nv2a_vsh_constants(&pg.const_version);
        pg.vin = (const float (*)[4])s_vin;
        pg.nused = s_vin_nused;
        memcpy(pg.slot, s_vin_slot, sizeof pg.slot);
        hud_probe(&st, &pg);
        if (g_texcap_until || s_tc_on)
            texcap_hook(&st);
        pg.hud_k =hud_batch_k(&st, &pg, &pg.hud_shift, &pg.hud_ys, &pg.hud_yo);
        pg.weapon = wpn_batch(&st, &pg);
        if (g_pickup_glint && !g_nv_wpn_pass && pg.nins == 32 && s_u_used == 0x0fu && pg.consts &&
            st.rs.depth_test_enable && st.rs.depth_write && st.tex[0].valid && st.tex[0].slot < TEXDEC_SLOTS) {
            extern int game_pickup_at(float, float, float);
            /* Rigid prop shader: c4..6 hold the world transform. */
            pg.pickup_glint = s_texdec_tab[st.tex[0].slot].hash == 0xa4ce8a54c397dbdbULL ||
                game_pickup_at(pg.consts[4][3], pg.consts[5][3], pg.consts[6][3]);
        }
        pg.parallax = plx_batch(&st, &pg);
        if ((pg.parallax || pg.weapon) && st.tex[0].slot < TEXDEC_SLOTS) { /* stage-0 material maps for world and first-person draws */
            pg.plx_hash = s_texdec_tab[st.tex[0].slot].hash;
            pg.plx_phash = s_texdec_tab[st.tex[0].slot].phash;
        }
        if (!s_gvs_check) {
            dcr_border(&st, &pg);
            cpb_border(&st, &pg);                                       /* his own body: at the same border, in the live depth */
            cpb_co_border(&st, &pg);                                    /* co-op: each half's view, and the other player's body in it */
        }                                       /* severed pieces whose corpse is not drawn: at the gibs' border, in the live depth */
        s_hh.syr_pending = 0;
        s_hh.bd_pending = 0;
        s_hh.rad_pending = 0;
        s_dc_capbat = NULL;
        s_dc_ncq = 0;
        s_dc_npc = 0;
        if (s_hh.active)
            heal_hand_edit(&st, &pg);                        /* HEAL HAND: the left arm's bone matrices while a heal plays */
        uint32_t d_vin_n = s_vin_n, d_gi_n = s_gi_n;
        const uint32_t *d_gi = s_gi;
        if (!s_gvs_check)
            charmdl_replace(&pg, &d_vin_n, &d_gi, &d_gi_n);
        if (!s_gvs_check && s_pa_n)
            pa_hook(&pg, d_vin_n);                                      /* BLOOD POOLS: where a dead soldier's body lies */
        if (!s_gvs_check)
            dc_hook(&st, &pg, &d_vin_n, &d_gi, &d_gi_n);
        if (!s_gvs_check && d_gi_n)
            nobody_note(&pg);
        if (!s_gvs_check)
            hole_hook(&pg, d_vin_n, d_gi, d_gi_n);                          /* BULLET HOLES: the marks this soldier draw carries */
        if (!s_gvs_check)
            spike_filter(&pg, d_vin_n, &d_gi, &d_gi_n);                     /* the needles of a dead body's high-detail model */                /* DISMEMBERMENT: a headless soldier's head bone is zeroed */
        pg.aa_sx = s_gpu.aa_sx;
        pg.aa_sy = s_gpu.aa_sy;
        pg.near_o2 = s_xf_o[2];
        pg.near_z = near_z;
        pg.fog_enable = s_gpu.fog_enable != 0 && !fog_degenerate();
        pg.fog_mode = s_gpu.fog_mode;
        pg.fog_param[0] = s_gpu.fog_param[0];
        fog_mult_poll();
        pg.fog_param[1] = s_gpu.fog_param[1] / fog_mult();
        nv2a_gpu_geo(s_geo_card);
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
        } else if (d_gi_n || s_dc_npc || s_dc_ncq) {
            if (d_gi_n) {
                tpg_capture(&st, &pg, d_vin_n, d_gi, d_gi_n);   /* THIRD PERSON: the gun of the weapon pass, kept for the soldier's hand */
                if (!g_nv_wpn_pass || !mp28_draw(&st, &pg, d_vin_n))
                    nv2a_gpu_draw_program(&st, &pg, d_vin_n, d_gi, d_gi_n);
                ghost_draw(&st, &pg, d_vin_n, d_gi, d_gi_n);
            }
            if (s_hh.syr_pending)
                heal_syringe_draw(&st, &pg);
            if (s_hh.bd_pending)
                heal_bandage_draw(&st, &pg);
            if (s_hh.rad_pending)
                heal_radio_draw(&st, &pg);
            if (s_dc_capbat)
                dc_cap_draw(&st, &pg);
            if (s_dc_ncq || s_dc_npc)
                dc_lcap_draw(&st, &pg, d_vin_n, d_gi, d_gi_n);
            if (s_hm_nq)
                hole_draw(&st, &pg);
        }
        nv2a_gpu_geo(NULL);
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

/* The weapon pass's BEGIN marker: the world of the main pass is queued, the weapon pass's depth clear and the HUD are still to come. His own
 * body (kept by cpb_hook of this frame) is drawn here, into the colour and depth the world used, so walls hide it and nothing but the weapon
 * and the HUD is over it. A body kept in an earlier frame is dropped (the view it was made for is gone). */
static void cpb_draw_late(int where)
{
    uint32_t done = cpb_tp_done;
    if (!cpb_pend_ok) {
        cpb_tp_synth();                     /* third person, no true view this frame: the view made from the camera */
        if (cpb_tp_done != done)
            cpb_n_where[where]++;
        return;
    }
    cpb_pend_ok = 0;
    if (cpb_state != 1 || !cpb_pl[0].on || cpb_pl[1].on || cpb_pend_frame != s_gpu.flips) {
        cpb_n_lost++;
        cpb_tp_synth();
        if (cpb_tp_done != done)
            cpb_n_where[where]++;
        return;
    }
    if (s_gpu_on > 0 && !cpb_in_flush)
        gpu_batch_flush();
    cpb_n_late++;
    cpb_n_where[where]++;
    cpb_tp_done = s_gpu.flips;
    cpb_draw_player(cpb_pend_pv, cpb_pend_vp, &cpb_pl[0], &cpb_pend_st, &cpb_pend_pg, cpb_pend_mode);
}

/* ---- CO-OP: the other player's body in each half (see cpb_co) ---- */

/* half h's world is there and its depth is in the plane: put the other player's body in */
static void cpb_co_put(int h, int where)
{
    static float bc[192][4];
    CpbCo *q = &cpb_co[h];
    Nv2aGpuState s2;
    Nv2aGpuProgram g2;
    float hx, hy, x0, y0;
    /* a second time only over a new world (20 draws, or more than there were before the clear): what little may follow the weapon's depth clear is not one */
    if (!q->ok || q->drawn || q->n < (!q->ndrawn ? 1 : q->nb < 19 ? q->nb + 1 : 20) || !cpb_base_ok || !cpb_base_pg_ok)
        return;
    q->drawn = 1;
    /* the half's own rectangle, from its viewport (scale c58, centre c59): 320 -119.5 / 320.5 120.0 -> 0 0 640 239 */
    hx = fabsf(cpb_co_vp[h][2][0]); hy = fabsf(cpb_co_vp[h][2][1]);
    x0 = cpb_co_vp[h][3][0] - hx; y0 = cpb_co_vp[h][3][1] - hy;
    s2 = cpb_base_st;
    s2.color = q->st.color;
    s2.zeta_va = q->st.zeta_va;
    s2.zscale = q->st.zscale;
    s2.clip_x = x0 > 0.0f ? (uint32_t)x0 : 0u;
    s2.clip_y = y0 > 0.0f ? (uint32_t)y0 : 0u;
    s2.clip_w = (uint32_t)(2.0f * hx + 0.5f);
    s2.clip_h = (uint32_t)(2.0f * hy + 0.5f);
    g2 = cpb_base_pg;
    memcpy(bc, cpb_base_c, sizeof bc);
    g2.consts = (const float (*)[4])bc;
    g2.hud_k = g2.hud_shift = g2.hud_ys = g2.hud_yo = 0.0f;
    g2.hand = g2.weapon = g2.chrain = g2.pickup_glint = g2.parallax = 0;
    cpb_draw_player(q->pv, cpb_co_vp[h], &cpb_pl[1 - h], &s2, &g2, 0);
    if (!q->ndrawn++) {
        cpb_n_views++;
        if (cpb_culled)
            cpb_co_lg[h].out++;
        else
            cpb_co_lg[h].where[where]++;
    } else
        cpb_co_lg[h].where[4]++;
}

/* a new renderer frame: the last one's halves are counted (a half whose world came without the body says why), and all is forgotten */
static void cpb_co_new(void)
{
    static unsigned nlog;
    static double last;
    double now = gh_now();
    int h, i;
    for (h = 0; h < 2; h++) {
        CpbCo *q = &cpb_co[h];
        if (q->seen && q->frame == cpb_co_flip + 1u) {
            cpb_co_lg[h].frames++;
            if (!q->ndrawn) {
                cpb_co_lg[h].miss++;
                if (nlog < 60) {
                    nlog++;
                    fprintf(stderr, "[CPB] co-op: %s half WITHOUT the other body: %u solid draws, view %s, eyes refused %u (last %.1f m off), draws with a view since the last clear %d, render state %d %d\n",
                            h ? "bottom" : "top", q->seen, q->ok ? "known" : q->cand_ok ? "seen once" : "NONE", q->refused, (double)q->eyed, q->n, cpb_base_ok, cpb_base_pg_ok);
                }
            }
        }
        q->ok = q->cand_ok = q->sk = q->n = q->nb = q->drawn = q->ndrawn = 0;
        q->seen = q->refused = 0;
        q->eyed = 0.0f;
    }
    if (now - last > 2.0) {
        last = now;
        for (h = 0; h < 2; h++)
            if (cpb_co_lg[h].frames)
                fprintf(stderr, "[CPB] co-op 2 s, %s half: %u frames, the other body in %u (before smoke %u, at the clear %u, at the weapon %u, at the end %u, again %u), outside the picture %u, MISSING %u | "
                        "view from the world %u, compared with a soldier's %u: worst difference %.5f | eye %.2f m from the feet | draws of no half %u\n",
                        h ? "bottom" : "top", cpb_co_lg[h].frames, cpb_co_lg[h].where[0] + cpb_co_lg[h].where[1] + cpb_co_lg[h].where[2] + cpb_co_lg[h].where[3],
                        cpb_co_lg[h].where[0], cpb_co_lg[h].where[1], cpb_co_lg[h].where[2], cpb_co_lg[h].where[3], cpb_co_lg[h].where[4], cpb_co_lg[h].out, cpb_co_lg[h].miss,
                        cpb_co_lg[h].nview, cpb_co_lg[h].nsold, (double)cpb_co_lg[h].maxd, (double)cpb_co_lg[h].hdist, cpb_co_nohalf);
        for (i = 0; i < 2; i++)
            memset(&cpb_co_lg[i], 0, sizeof cpb_co_lg[i]);
        cpb_co_nohalf = 0;
    }
    cpb_co_h = -1;
}

static int cpb_co_on(void)
{
    if (cpb_state != 1 || s_gpu_on <= 0 || !cpb_pl[0].on || !cpb_pl[1].on || !cpb_main_w)
        return 0;
    if (cpb_co_flip != s_gpu.flips) {
        cpb_co_new();
        cpb_co_flip = s_gpu.flips;
    }
    return 1;
}

/* the half a draw belongs to, by its viewport: half as high as the picture, above or below its middle. -1 = neither */
static int cpb_co_half(const float (*c)[4])
{
    if (!(fabsf(c[58][1]) < 0.3f * (float)cpb_main_h && fabsf(c[58][1]) > 0.2f * (float)cpb_main_h && fabsf(c[58][0]) > 0.3f * (float)cpb_main_w))
        return -1;
    return c[59][1] < 0.5f * (float)cpb_main_h ? 0 : 1;
}

/* a solid draw of half h: count it, and take the half's view from it until one is known */
static void cpb_co_view(int h, const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    const float (*c)[4] = pg->consts;
    CpbCo *q = &cpb_co[h];
    int skin = pg->nins == 34 && s_u_used == 0x1Fu, i, r;
    float pv[16], eye[3], l, dx, dy, dz;
    q->frame = s_gpu.flips + 1u;
    q->seen++;
    if (skin) {
        if (c[171][0] != 0.0f || c[171][1] != 0.0f || c[171][2] != 0.0f || c[171][3] != 1.0f)
            return;
    } else if (pg->nins < 20)                                       /* the backdrop (12), quads (7), sprites (8, 9): not the world */
        return;
    else {                                                          /* world -> clip: the w row is the unit view direction (most props' c[0..3] is not one) */
        l = c[3][0] * c[3][0] + c[3][1] * c[3][1] + c[3][2] * c[3][2];
        if (!(l > 0.98f && l < 1.02f))
            return;
    }
    q->n++;
    q->st.color = st->color;
    q->st.zeta_va = st->zeta_va;
    q->st.zscale = st->zscale;
    if (q->ok && (!skin || q->sk))
        return;
    if (skin) {
        float A[16], Ai[16], K[16];
        for (r = 0; r < 4; r++)
            for (i = 0; i < 4; i++) {
                A[r * 4 + i] = c[168 + r][i];
                K[r * 4 + i] = c[164 + r][i];
            }
        if (!gh_m4inv(Ai, A))
            return;
        gh_m4mul(pv, K, Ai);
        l = pv[12] * pv[12] + pv[13] * pv[13] + pv[14] * pv[14];
        if (!(l > 0.98f && l < 1.02f))
            return;
        if (q->ok) {                                                /* the proof in the log: the world's view and the soldier's are one */
            float d = 0.0f;
            for (i = 0; i < 16; i++)
                d = fmaxf(d, fabsf(pv[i] - q->pv[i]) / (1.0f + fabsf(pv[i])));
            q->sk = 1;
            cpb_co_lg[h].nsold++;
            cpb_co_lg[h].maxd = fmaxf(cpb_co_lg[h].maxd, d);
            return;
        }
    } else {
        memcpy(pv, c[0], sizeof pv);
        if (!q->cand_ok || memcmp(q->cand, pv, sizeof pv)) {        /* two draws running with the same matrix: the view, not one object's own */
            memcpy(q->cand, pv, sizeof pv);
            q->cand_ok = 1;
            return;
        }
    }
    if (!memcmp(cpb_co[1 - h].pv, pv, sizeof pv) || !cpb_eye(pv, eye))      /* (the other half's: constants somebody left there) */
        return;
    dx = eye[0] - cpb_pl[h].pos[0]; dy = eye[1] - cpb_pl[h].pos[1]; dz = eye[2] - cpb_pl[h].pos[2];
    if (!(dx * dx + dy * dy < 6.25f && dz > -0.5f && dz < 4.0f)) {
        q->refused++;
        q->eyed = sqrtf(dx * dx + dy * dy + dz * dz);
        return;
    }
    memcpy(q->pv, pv, sizeof q->pv);
    memcpy(cpb_co_vp[h], c[56], sizeof cpb_co_vp[h]);
    q->ok = 1;
    if (!skin)
        cpb_co_lg[h].nview++;
    cpb_co_lg[h].hdist = sqrtf(dx * dx + dy * dy);
    cpb_pl[h].eyeh = dz;                                            /* his stance, and where he aims, for his body in the other half */
    cpb_pl[h].eyeh_t = gh_now();
    coop_pitch[h] = asinf(fmaxf(-1.0f, fminf(1.0f, pv[14])));       /* (the w row has length 1) */
}

/* before each draw is sent (next to cpb_border) */
static void cpb_co_border(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    int h, solid;
    if (!cpb_co_on() || g_nv_wpn_pass || pg->weapon || pg->hud_k > 0.0f || !pg->consts || !st->zeta_va || !st->rs.color_mask
        || st->color.width < cpb_main_w || st->color.height * 20u < cpb_main_h * 9u)
        return;
    solid = st->rs.depth_write && st->rs.depth_test_enable;
    if (!solid && !st->rs.blend_enable)
        return;
    h = cpb_co_half(pg->consts);
    if (h < 0) {
        cpb_co_nohalf++;
        return;
    }
    if (h != cpb_co_h) {
        if (cpb_co_h >= 0)
            cpb_co_put(cpb_co_h, 3);                                /* the half before had no blended draw, no clear and no weapon */
        cpb_co_h = h;
    }
    if (solid)
        cpb_co_view(h, st, pg);
    else
        cpb_co_put(h, 0);                                           /* smoke, glass and sprites go over the body */
}

/* the main picture's depth is about to be cleared: the end of a world (or of the backdrop, whose draws have no view) */
static void cpb_co_clear(void)
{
    int h;
    if (!cpb_co_on() || g_nv_wpn_pass || s_gpu.clip_w < cpb_main_w || s_gpu.clip_h * 20u < cpb_main_h * 9u)
        return;
    gpu_batch_flush();
    if (cpb_co_h < 0 || (cpb_co[cpb_co_h].n && cpb_co[cpb_co_h].st.zeta_va != (s_gpu.zeta_offset ? dma_resolve(s_gpu.zeta_offset) : 0)))
        return;
    cpb_co_put(cpb_co_h, 1);
    for (h = 0; h < 2; h++) {
        cpb_co[h].nb = cpb_co[h].n;
        cpb_co[h].n = cpb_co[h].drawn = 0;
    }
}

/* the BEGIN marker of player h's weapon pass (where 2), or the HUD follows (where 3): his world is over */
static void cpb_co_marker(int h, int where)
{
    if (!cpb_co_on() || h < 0)
        return;
    gpu_batch_flush();
    cpb_co_put(h, where);
}

static void cpb_pass_begin(void)
{
    cpb_draw_late(2);
    cpb_co_marker(g_nv_wpn_seq & 1, 2);
}

/* called by gpu_batch_flush before each draw is sent (next to dcr_border): the border of the solid world */
static void cpb_border(const Nv2aGpuState *st, const Nv2aGpuProgram *pg)
{
    if (!cpb_border_on || cpb_state != 1 || s_gpu_on <= 0)
        return;
    if (cpb_bd_wd_flip != s_gpu.flips) {
        cpb_bd_wd_flip = s_gpu.flips;
        cpb_bd_wd_n = 0;
    }
    if (cpb_bd_flip == s_gpu.flips || g_nv_wpn_pass || pg->weapon || pg->hud_k > 0.0f || !st->zeta_va || !st->rs.color_mask
        || st->color.width < 600 || st->color.height < 400)
        return;
    if (st->rs.depth_write && st->rs.depth_test_enable) {
        cpb_bd_wd_n++;
        return;
    }
    if (st->rs.blend_enable && cpb_bd_wd_n >= 20u) {
        cpb_bd_flip = s_gpu.flips;
        cpb_in_flush = 1;                   /* inside the batch flush: the draws before this one are sent already */
        cpb_draw_late(0);
        cpb_in_flush = 0;
    }
}

/* the depth clear of the main pass with no border met: draw now, while the world's depth is still in the plane */
static void cpb_at_clear(void)
{
    if (!cpb_border_on || cpb_state != 1 || g_nv_wpn_pass || cpb_bd_flip == s_gpu.flips)
        return;
    if (cpb_bd_wd_flip != s_gpu.flips || cpb_bd_wd_n < 20u)
        return;
    cpb_bd_flip = s_gpu.flips;
    cpb_draw_late(1);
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
    volatile LONG running[NV_RASTER_MAX_THREADS];   /* 1 while the worker is inside fn (for the hang report) */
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
            if (b < e) {
                s_par.running[k] = 1;
                s_par.fn(b, e);
                s_par.running[k] = 0;
            }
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
    {   /* a worker that never reports (2026-12-15: the game froze here, the executor spinning, every worker idle): after ~2 s say what the pool looks
         * like and wake everyone once; after ~4 s give the batch up (some vertices unfetched for one frame) rather than freeze the game */
        uint64_t t0 = __rdtsc();
        int tries = 0;
        while (s_par.pending) {
            YieldProcessor();
            if (__rdtsc() - t0 > 7000000000ull) {
                t0 = __rdtsc();
                tries++;
                fprintf(stderr, "[PAR-HANG] try %d: pending %ld gen %ld n %d total %u asleep %ld %ld %ld running %ld %ld %ld\n", tries, (long)s_par.pending, (long)s_par.gen, s_par.n, (unsigned)s_par.total,
                        (long)s_par.asleep[0], (long)s_par.asleep[1], (long)s_par.asleep[2], (long)s_par.running[0], (long)s_par.running[1], (long)s_par.running[2]);
                for (k = 0; k < s_par.n - 1; k++)
                    SetEvent(s_par.start[k]);
                if (tries >= 2) {
                    InterlockedExchange(&s_par.pending, 0);
                    break;
                }
            }
        }
    }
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
    s_gi = s_gi_own;
    if (s_gi_n + n > s_gi_cap) {
        uint32_t cap = s_gi_cap ? s_gi_cap : 3 * 8192;
        uint32_t *q;
        while (cap < s_gi_n + n)
            cap *= 2;
        q = (uint32_t *)realloc(s_gi_own, (size_t)cap * sizeof *q);
        if (!q)
            return 0;
        s_gi = s_gi_own = q;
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

/* The four floats of one element, the same bits as the loop in vin_range_c below gives (divps rounds as divss). The inputs come from
 * tools_dbg/vin_range_test.c's comparison. */
static void vin_range_c(uint32_t b, uint32_t e, uint32_t only);
static void vin_range(uint32_t b, uint32_t e)
{
    static int plain = -1;
    const __m128 one = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);      /* 0, 0, 0, 1 */
    const __m128 xyz = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
    uint32_t j, k;
    const size_t step = (size_t)s_vin_nused * 4;
    if (plain < 0) {
        const char *v = getenv("RECOMP_VIN_SIMD");
        plain = v && v[0] == '0';
    }
    for (k = 0; k < s_fa_n; k++) {
        const FastAttr *f = &s_fa[k];
        const uint8_t *base = f->base;
        const uint32_t *ix = s_u_idx;
        const uint32_t max_ix = f->max_ix, stride = f->stride;
        float *d = f->dst + (size_t)b * step;
        if (plain) {
            vin_range_c(b, e, k);
            continue;
        }
        if (!f->kind) {
            const __m128 c = _mm_loadu_ps(f->imm);
            for (j = b; j < e; j++, d += step)
                _mm_storeu_ps(d, c);
            continue;
        }
#define VIN_LOOP(expr) \
        for (j = b; j < e; j++, d += step) { \
            const uint8_t *q; \
            if (ix[j] > max_ix) { _mm_storeu_ps(d, one); continue; } \
            q = base + (size_t)ix[j] * stride; \
            _mm_storeu_ps(d, expr); \
        }
        if (f->type == 2 && f->size == 3)
            VIN_LOOP(_mm_movelh_ps(_mm_castpd_ps(_mm_load_sd((const double *)q)),
                                   _mm_unpacklo_ps(_mm_load_ss((const float *)(q + 8)), _mm_set_ss(1.0f))))
        else if (f->type == 2 && f->size == 4)
            VIN_LOOP(_mm_loadu_ps((const float *)q))
        else if (f->type == 2 && f->size == 2)
            VIN_LOOP(_mm_movelh_ps(_mm_castpd_ps(_mm_load_sd((const double *)q)), _mm_movehl_ps(one, one)))
        else if (f->type == 0 || (f->type == 4 && f->size == 4)) {
            const __m128i z = _mm_setzero_si128();
            const __m128 s = _mm_set1_ps(255.0f);
            if (f->type == 0)
                VIN_LOOP(_mm_div_ps(_mm_cvtepi32_ps(_mm_shuffle_epi32(_mm_unpacklo_epi16(_mm_unpacklo_epi8(
                         _mm_cvtsi32_si128(*(const int32_t *)q), z), z), _MM_SHUFFLE(3, 0, 1, 2))), s))
            else
                VIN_LOOP(_mm_div_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(
                         _mm_cvtsi32_si128(*(const int32_t *)q), z), z)), s))
        } else if (f->type == 6) {
            const __m128 s = _mm_set_ps(1.0f, 511.0f, 1023.0f, 1023.0f);
            for (j = b; j < e; j++, d += step) {
                uint32_t v;
                if (ix[j] > max_ix) { _mm_storeu_ps(d, one); continue; }
                v = *(const uint32_t *)(base + (size_t)ix[j] * stride);
                _mm_storeu_ps(d, _mm_or_ps(_mm_and_ps(_mm_div_ps(_mm_cvtepi32_ps(_mm_set_epi32(0, (int32_t)v >> 22,
                              (int32_t)(v << 10) >> 21, (int32_t)(v << 21) >> 21)), s), xyz), one));
            }
        } else if ((f->type == 5 || f->type == 1) && f->size >= 2) {
            /* 16-bit integers, 2 to 4 of them; only the element's own bytes are read */
            const uint32_t sz = f->size;
            const __m128 s = _mm_set1_ps(f->type == 1 ? 32767.0f : 1.0f);
            const __m128 keep = _mm_castsi128_ps(sz == 4 ? _mm_set1_epi32(-1) : sz == 3 ? _mm_set_epi32(0, -1, -1, -1) : _mm_set_epi32(0, 0, -1, -1));
            for (j = b; j < e; j++, d += step) {
                const uint8_t *q;
                __m128i w;
                __m128 v;
                if (ix[j] > max_ix) { _mm_storeu_ps(d, one); continue; }
                q = base + (size_t)ix[j] * stride;
                w = sz == 4 ? _mm_loadl_epi64((const __m128i *)q) : _mm_cvtsi32_si128(*(const int32_t *)q);
                if (sz == 3)
                    w = _mm_insert_epi16(w, *(const int16_t *)(q + 4), 2);
                v = _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(w, w), 16));
                if (f->type == 1)
                    v = _mm_div_ps(v, s);
                _mm_storeu_ps(d, _mm_or_ps(_mm_and_ps(v, keep), _mm_andnot_ps(keep, one)));
            }
        } else
            vin_range_c(b, e, k);
#undef VIN_LOOP
    }
}

static void vin_range_c(uint32_t b, uint32_t e, uint32_t only)
{
    uint32_t j, k, nu = s_vin_nused;
    for (k = only; k <= only; k++) {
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
static uint32_t gvs_tris(uint32_t n)
{
    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:      return n / 3;
    case NV_PRIM_TRIANGLE_STRIP:
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:        return n >= 3 ? n - 2 : 0;
    case NV_PRIM_QUADS:          return (n / 4) * 2;
    case NV_PRIM_QUAD_STRIP:     return n >= 4 ? ((n - 2) / 2) * 2 : 0;
    default:                     return 0;
    }
}
static void gvs_assemble(uint32_t n)
{
    uint32_t i, tris = gvs_tris(n);
    if (!tris || !gi_reserve(tris * 3))
        return;
    {
        uint32_t *o = s_gi + s_gi_n;
        const uint32_t *map = s_u_map;
#define GVS_TRI(x, y, z) do { o[0] = map[x]; o[1] = map[y]; o[2] = map[z]; o += 3; } while (0)
    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        memcpy(o, map, (size_t)tris * 12);
        o += (size_t)tris * 3;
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
        s_gi_n = (uint32_t)(o - s_gi);
    }
    s_gpu.xf_drawn += tris;
    s_gpu.tris_drawn += tris;
}

#include "nv2a_geo.inc"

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

/* Is the batch about to be drawn the marker, with a look that needs screen-space vertices? Asked only for small batches. */
static int sqm_batch_edit(void)
{
    const TexDec *td;
    const Texture *t = &s_gpu.texs[0];
    if (!g_sqm_on || (g_sqm_size == 100 && g_sqm_op == 100 && g_sqm_shape <= 0)      /* Off and the star alone need no vertex edit; our shapes show health */
        || t->color != 0x0B || t->width != 32 || t->height != 32 || s_gpu.idx_count > 256)
        return 0;
    td = texdec_lookup(t);
    return td && td->phash == SQM_PHASH;
}

/* Health of one marker, read from the game's own tint: green 1, yellow 0.5, red 0. */
float sqm_health_from_tint(float r, float g)
{
    if (r < 0.0f) r = 0.0f;
    if (g < 0.0f) g = 0.0f;
    float h;
    if (r + g < 0.02f)
        return 1.0f;
    /* the game's tint at full health is about (0.13, 0.50, 0.13) (log of 2026-12-18): green when g is well above r, yellow where they
     * meet, red when r is well above g. Calibrated on the full-health value; the log line shows other values as the health falls. */
    h = 0.5f + 0.5f * (g - r) / 0.37f;
    return h < 0.0f ? 0.0f : h > 1.0f ? 1.0f : h;
}

/* One of our shapes: the batch (triangles of the marker quad, tint still the game's) becomes the whole shape dimmed, then the part
 * of it below a cut that falls with health, so the shape empties from the top. Returns how many leading vertices are the dim copy. */
static uint32_t sqm_fill_pass(Nv2aGpuState *st)
{
    static const float yr[4][2] = { { 0, 0 }, { -0.40f, 0.60f }, { -0.55f, 0.75f }, { -0.65f, 0.55f } };   /* top, bottom of each shape in [-1, 1] */
    static int said;
    Nv2aGpuVertex fill[96];
    uint32_t nf = 0, n0, grp, g0, i, j;
    (void)st;
    if (s_gi_n) {                                         /* an indexed batch: a plain triangle list first */
        Nv2aGpuVertex *flat = (Nv2aGpuVertex *)malloc((size_t)s_gi_n * sizeof *flat);
        if (!flat)
            return 0;
        for (i = 0; i < s_gi_n; i++)
            flat[i] = s_gv[s_gi[i]];
        if (!gv_reserve(s_gi_n)) {
            free(flat);
            return 0;
        }
        memcpy(s_gv, flat, (size_t)s_gi_n * sizeof *flat);
        s_gv_n = s_gi_n;
        s_gi_n = 0;
        free(flat);
    }
    n0 = s_gv_n;
    if (n0 < 3 || n0 > 48 || n0 % 3)
        return 0;
    grp = n0 % 6 == 0 ? 6 : n0;
    for (g0 = 0; g0 + grp <= n0; g0 += grp) {
        float vmin = 1e30f, vmax = -1e30f, h, cut, y0 = yr[g_sqm_shape & 3][0], y1 = yr[g_sqm_shape & 3][1];
        for (i = g0; i < g0 + grp; i++) {
            float q = s_gv[i].tex[0][3] != 0.0f ? s_gv[i].tex[0][3] : 1.0f, w = s_gv[i].tex[0][1] / q;
            vmin = fminf(vmin, w); vmax = fmaxf(vmax, w);
        }
        h = sqm_health_from_tint(s_gv[g0].d0[0], s_gv[g0].d0[1]);
        {   /* one line each time the tint changes by a visible step, so a play log shows the whole green -> red ramp */
            static int last_q = -1, nlog;
            int q = (int)(h * 20.0f + 0.5f) * 1000 + (int)(s_gv[g0].d0[0] * 50.0f) * 10 + (int)(s_gv[g0].d0[1] * 50.0f);
            if (q != last_q && nlog < 60) {
                last_q = q;
                nlog++;
                fprintf(stderr, "[SQMARK] tint %.3f %.3f %.3f alpha %.2f -> health %.2f\n", s_gv[g0].d0[0], s_gv[g0].d0[1], s_gv[g0].d0[2], s_gv[g0].d0[3], h);
            }
        }
        if (said < 0) {
            said++;
            fprintf(stderr, "[SQMARK] health %.2f from tint %.2f %.2f %.2f, v %.3f..%.3f\n", h, s_gv[g0].d0[0], s_gv[g0].d0[1], s_gv[g0].d0[2], vmin, vmax);
        }
        if (h >= 0.995f || vmax - vmin < 1e-6f) {         /* full health: the whole shape again, over the dim copy */
            for (i = g0; i < g0 + grp && nf + 1 <= 96; i++)
                fill[nf++] = s_gv[i];
            continue;
        }
        cut = vmin + (vmax - vmin) * (((y0 + (y1 - y0) * (1.0f - h)) + 1.0f) * 0.5f);
        for (i = g0; i + 3 <= g0 + grp && nf + 6 <= 96; i += 3) {
            Nv2aGpuVertex in[3], poly[4];
            float wv[3];
            int np = 0;
            for (j = 0; j < 3; j++) {
                float q = s_gv[i + j].tex[0][3] != 0.0f ? s_gv[i + j].tex[0][3] : 1.0f;
                in[j] = s_gv[i + j];
                wv[j] = s_gv[i + j].tex[0][1] / q - cut;
            }
            for (j = 0; j < 3; j++) {                      /* keep the side where v >= cut */
                uint32_t nx = (j + 1) % 3;
                if (wv[j] >= 0.0f)
                    poly[np++] = in[j];
                if ((wv[j] >= 0.0f) != (wv[nx] >= 0.0f)) {
                    float t = wv[j] / (wv[j] - wv[nx]);
                    const float *pa = (const float *)&in[j], *pb = (const float *)&in[nx];
                    float *po = (float *)&poly[np++];
                    uint32_t c;
                    for (c = 0; c < sizeof(Nv2aGpuVertex) / sizeof(float); c++)
                        po[c] = pa[c] + (pb[c] - pa[c]) * t;
                }
            }
            for (j = 1; (int)j + 1 < np; j++) {
                fill[nf++] = poly[0]; fill[nf++] = poly[j]; fill[nf++] = poly[j + 1];
            }
        }
    }
    if (!nf || !gv_reserve(nf))
        return 0;
    memcpy(&s_gv[s_gv_n], fill, (size_t)nf * sizeof fill[0]);
    s_gv_n += nf;
    return n0;
}

/* Size, colour and opacity, on the screen-space triangles: each triangle grows about the point where the picture's centre lands. */
static void sqm_edit_verts(Nv2aGpuState *st)
{
    static int said;
    float rgb[3], k = (float)g_sqm_size / 100.0f, op = (float)g_sqm_op / 100.0f;
    uint32_t i, j, n_dim = 0;
    sqm_rgb(rgb);
    if (said < 3) {
        said++;
        fprintf(stderr, "[SQMARK] verts %u idx %u use_rc %d d0 %.2f %.2f %.2f %.2f pos %.1f %.1f uv %.2f %.2f depth %d\n",
                s_gv_n, s_gi_n, st->use_rc, s_gv[0].d0[0], s_gv[0].d0[1], s_gv[0].d0[2], s_gv[0].d0[3],
                s_gv[0].pos[0], s_gv[0].pos[1], s_gv[0].tex[0][0], s_gv[0].tex[0][1], (int)st->rs.depth_test_enable);
    }
    for (i = 0; k != 1.0f && i + 3 <= s_gv_n; i += 3) {
        Nv2aGpuVertex *v = &s_gv[i];
        float u[3], w[3], du1, dv1, du2, dv2, det, a, b, cx, cy, mu, mw;
        for (j = 0; j < 3; j++) {
            float q = v[j].tex[0][3] != 0.0f ? v[j].tex[0][3] : 1.0f;
            u[j] = v[j].tex[0][0] / q;
            w[j] = v[j].tex[0][1] / q;
        }
        du1 = u[1] - u[0]; dv1 = w[1] - w[0]; du2 = u[2] - u[0]; dv2 = w[2] - w[0];
        det = du1 * dv2 - du2 * dv1;
        if (fabsf(det) < 1e-6f)
            continue;
        mu = 0.5f * (fminf(fminf(u[0], u[1]), u[2]) + fmaxf(fmaxf(u[0], u[1]), u[2]));      /* the picture's centre, whatever the units */
        mw = 0.5f * (fminf(fminf(w[0], w[1]), w[2]) + fmaxf(fmaxf(w[0], w[1]), w[2]));
        a = ((mu - u[0]) * dv2 - du2 * (mw - w[0])) / det;
        b = (du1 * (mw - w[0]) - (mu - u[0]) * dv1) / det;
        cx = v[0].pos[0] + a * (v[1].pos[0] - v[0].pos[0]) + b * (v[2].pos[0] - v[0].pos[0]);
        cy = v[0].pos[1] + a * (v[1].pos[1] - v[0].pos[1]) + b * (v[2].pos[1] - v[0].pos[1]);
        for (j = 0; j < 3; j++) {
            v[j].pos[0] = cx + (v[j].pos[0] - cx) * k;
            v[j].pos[1] = cy + (v[j].pos[1] - cy) * k;
        }
    }
    if (g_sqm_shape > 0) {
        n_dim = sqm_fill_pass(st);
        if (n_dim)
            st->rs.depth_write = 0;                      /* the full copy sits at the same depth as the dim one: it must not fail the depth test against it */
    }
    if (g_sqm_op != 100 || g_sqm_shape > 0) {   /* the picture is white: texel x vertex colour is the whole look */
        float amax = 0.0f;
        for (i = 0; i < s_gv_n; i++)
            amax = fmaxf(amax, s_gv[i].d0[3]);
        for (i = 0; i < s_gv_n; i++) {
            if (g_sqm_shape > 0) {                       /* our shapes wear the player's colour; only the star shows health by colour */
                s_gv[i].d0[0] = rgb[0]; s_gv[i].d0[1] = rgb[1]; s_gv[i].d0[2] = rgb[2];
            }
            s_gv[i].d0[3] = (amax > 0.01f ? s_gv[i].d0[3] : 1.0f) * op;      /* a whole batch without alpha: the game blends it elsewhere */
            if (i < n_dim)
                s_gv[i].d0[3] *= 0.30f;                  /* the empty part of the shape */
        }
        st->use_rc = 0;
        st->textured = 1;
    }
}

static void raster_batch_program(void)
{
    int fast = 0;
    s_gvs = 0;
    s_vin = s_vin_own;
    s_gi = s_gi_own;
    s_geo_hit = NULL;
    s_geo_card = NULL;
    s_geo_key = 0;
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
        /* The GPU runs the program (RECOMP_GPU_VS=0: the CPU does). */
        static int gvs_env = -1;
        uint32_t bpp = surface_bpp();
        int gpu_runs;
        if (gvs_env < 0) {
            /* On unless RECOMP_GPU_VS=0 (played through on MoH: European
             * Assault's heaviest scenes, 2026-10-23). */
            const char *e = getenv("RECOMP_GPU_VS");
            gvs_env = !(e && e[0] == '0');
        }
        nv2a_vsh_prepare();
        s_u_used = nv2a_vsh_inputs_used();     /* decoded here, not on the pool */
        s_u_failed = 0;
        gpu_runs = gvs_env && gpu_on() && !backend_draws() && (bpp == 2 || bpp == 4)
                   && nv2a_gpu_program_ok() && !sqm_batch_edit();
        if (gpu_runs && s_ftrace != 2) {
            uint32_t pn, pv;
            nv2a_vsh_program(&pn, &pv);
            if (pn > 9u)                       /* (the 3 and 9 instruction programs are the HUD's, which hud_batch_k edits) */
                s_geo_hit = geo_find(n, s_u_used);
        }
        if (s_geo_hit) {
            uint32_t a, k = 0;
            for (a = 0; a < NV2A_VSH_INPUTS; a++)
                s_vin_slot[a] = (s_u_used & (1u << a)) ? k++ : 0;
            s_geo_card = &s_geo_hit->g;
            s_vin_nused = s_geo_hit->g.nused;
            s_vin = (float (*)[4])s_geo_hit->g.vin;
            s_vin_n = s_u_n = nu = s_geo_hit->g.nv;
            s_gvs = 1;
            s_gvs_check = 0;
            GP_MARK(0);
            goto have_inputs;
        }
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
        {
            uint32_t a, k = 0;
            if (gpu_runs) {
                uint32_t pn, pv;
                nv2a_vsh_program(&pn, &pv);
                for (a = 0; a < NV2A_VSH_INPUTS; a++)
                    s_vin_slot[a] = (s_u_used & (1u << a)) ? k++ : 0;
                s_vin_nused = k ? k : 1;
                if ((size_t)nu * s_vin_nused > s_vin_cap) {
                    free(s_vin_own);
                    s_vin_cap = (uint32_t)((size_t)nu * s_vin_nused * 2);
                    s_vin = s_vin_own = (float (*)[4])malloc((size_t)s_vin_cap * 16);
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
        have_inputs:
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
    if (s_gvs) {
        if (s_geo_hit) {
            s_gi = (uint32_t *)s_geo_hit->g.gi;
            s_gi_n = s_geo_hit->g.ngi;
            s_gpu.xf_drawn += s_geo_hit->tris;
            s_gpu.tris_drawn += s_geo_hit->tris;
        } else {
            gvs_assemble(n);
            geo_store(n);
        }
        geo_report();
    } else if (fast) {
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
        {   /* OBJECT PROBE (F1 row): one presented frame's draws, with the pixels each wrote (px 0 = drawn but nothing visible) */
            extern volatile long g_draw_probe;
            static uint32_t pstart, pn;
            if (g_draw_probe) {
                if (g_draw_probe == 1) {
                    g_draw_probe = 2;
                    pstart = s_gpu.flips + 1;
                    pn = 0;
                }
                if (s_gpu.flips == pstart) {
                    if (pn++ < 4000)
                        fprintf(stderr, "[DRAWPROBE] #%u prim %u n %u tex %08X %ux%u z %u/%X/%u blend %u tris %u px %llu%s\n",
                                pn, s_gpu.prim, s_gpu.idx_count, s_gpu.texs[0].valid ? s_gpu.texs[0].offset : 0u,
                                s_gpu.texs[0].width, s_gpu.texs[0].height, s_gpu.depth_test, s_gpu.depth_func,
                                s_gpu.depth_mask, s_gpu.blend_enable, s_gpu.tris_drawn - t0,
                                (unsigned long long)(s_px_count - p0), (s_gpu.xf_mode & 3) == 2 ? " prg" : " ffp");
                    if (pn <= 4000 && (s_gpu.xf_mode & 3) == 2 && s_xf && s_gpu.idx_count)
                        fprintf(stderr, "[DRAWPROBE]     v0 %.1f %.1f %.1f %.1f\n", s_xf[0].pos[0], s_xf[0].pos[1], s_xf[0].pos[2],
                                s_xf[0].pos[3]);
                } else if (s_gpu.flips > pstart) {
                    fprintf(stderr, "[DRAWPROBE] frame %u done: %u draws\n", pstart, pn);
                    g_draw_probe = 0;
                }
            }
        }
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
        memcpy(&s_reg[method / 4], w, (size_t)count * 4);
        nv2a_vsh_constant_words(w, count);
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
        if ((param & 0x01) && s_gpu_on > 0 && nv2a_gpu_pd_on())
            gpu_batch_flush();                  /* the world's last batch must be in the depth plane before the puff depth copy (nv2a_gpu_clear) */
        if ((param & 0x01) && s_gpu_on > 0)
            dcr_at_clear();
        if ((param & 0x01) && s_gpu_on > 0)
            cpb_at_clear();                     /* his own body, if the border was not met */                     /* severed pieces not drawn yet this frame: now, while the world's depth is still there */
        if ((param & 0x01) && s_gpu_on > 0)
            cpb_co_clear();                     /* co-op: the other player's body at the end of a half's world */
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
        /* CO-OP split HUD markers (mygame coop.c, written like the weapon ones): 0x57504C14 player 1's HUD follows (top half),
         * 0x57504C16 player 2's (bottom half), 0x57504C18 the end */
        if (param == 0x57504C14u || param == 0x57504C16u || param == 0x57504C18u) {
            if (param == 0x57504C14u)
                cpb_co_marker(cpb_co_h, 3);         /* both worlds are over: a body that found no place in the bottom half yet goes in now */
            g_nv_coop_hud = param == 0x57504C14u ? 1 : param == 0x57504C16u ? 2 : 0;
            return;
        }
        /* The weapon pass markers (recomp_manual.c wpn_mark): 0x57504C12 begin, 0x57504C10 end (the low five bits are never 1 or 5,
         * which D3D's own software methods use). Taken here, before the swap interval below would read them as one. */
        if ((param & 0xFFFFFF00u) == 0x57504C00u) {
            g_nv_wpn_pass = (int)((param >> 1) & 1u);
            if (g_nv_wpn_pass) {
                g_nv_wpn_seq = (int)((param >> 5) & 7u);
                g_wpn_marks++;
                if (nv2a_gpu_ao_level() > 0) {
                    if (s_gpu_on > 0)
                        gpu_batch_flush();          /* the world's last batch must reach the GPU before the AO reads the depth */
                    nv2a_gpu_ao_pass();             /* the world is drawn: ambient occlusion goes over it before the weapon and the HUD */
                }
                cpb_pass_begin();                   /* his own body (single player, "Player body"): after the world, before the weapon and the HUD */
                if (s_dc_n && s_dcr && s_dcr_in_flip != s_gpu.flips)
                    s_dcr_where[2]++;               /* severed pieces: NOT redrawn here any more - the depth is already cleared for the weapon, they showed through walls */
            } else if (s_gpu_on > 0) {
                int pd = nv2a_gpu_pd_on(), fl = nv2a_gpu_filter_active();
                if (pd || fl)
                    gpu_batch_flush();              /* the weapon is in the depth plane: keep a copy for the blood / smoke shaders, before the HUD writes there */
                if (pd)
                    nv2a_gpu_pd_late();
                if (fl)
                    nv2a_gpu_filter_pass();         /* the screen filter: over the finished world and gun, the HUD is drawn after it */
            }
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
