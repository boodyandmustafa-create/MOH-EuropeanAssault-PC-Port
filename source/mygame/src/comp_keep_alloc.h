/* Block allocator of the kept map cells (comp_keep.c): plain C, no guest access, so tools_dbg can test it alone.
 * One region, blocks sorted by address, best fit. Addresses are guest addresses, all multiples of 128. */
#ifndef COMP_KEEP_ALLOC_H
#define COMP_KEEP_ALLOC_H
#include <stdint.h>
#include <string.h>

#define CK_MAX 64
typedef struct { uint32_t at, len; } CkBlk;
typedef struct { uint32_t base, size; int n; CkBlk b[CK_MAX]; } CkPool;

/* what one cell file needs: the game's own 0x82 bytes of slack + 2 KB, rounded to the 128 the resources are aligned to */
static uint32_t ck_len(uint32_t file)
{
    return (file + 0x82u + 0x800u + 127u) & ~127u;
}

/* start of the smallest gap that holds len bytes, 0 = none */
static uint32_t ck_fit(const CkPool *p, uint32_t len)
{
    uint32_t pos = p->base, best = 0, bestgap = 0xFFFFFFFFu;
    int i;
    if (!p->base || !len || p->n >= CK_MAX)
        return 0;
    for (i = 0; i <= p->n; i++) {
        uint32_t next = i < p->n ? p->b[i].at : p->base + p->size;
        uint32_t gap = next - pos;
        if (gap >= len && gap < bestgap) {
            best = pos;
            bestgap = gap;
        }
        if (i < p->n)
            pos = p->b[i].at + p->b[i].len;
    }
    return best;
}

static uint32_t ck_take(CkPool *p, uint32_t len)
{
    uint32_t at = ck_fit(p, len);
    int i;
    if (!at)
        return 0;
    for (i = p->n; i > 0 && p->b[i - 1].at > at; i--)
        p->b[i] = p->b[i - 1];
    p->b[i].at = at;
    p->b[i].len = len;
    p->n++;
    return at;
}

static int ck_give(CkPool *p, uint32_t at)
{
    int i;
    for (i = 0; i < p->n; i++)
        if (p->b[i].at == at) {
            memmove(&p->b[i], &p->b[i + 1], (size_t)(p->n - i - 1) * sizeof p->b[0]);
            p->n--;
            return 1;
        }
    return 0;
}

static uint32_t ck_block_len(const CkPool *p, uint32_t at)
{
    int i;
    for (i = 0; i < p->n; i++)
        if (p->b[i].at == at)
            return p->b[i].len;
    return 0;
}
#endif
