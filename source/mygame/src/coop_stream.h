/* Campaign detail cells. Each camera requests the occupied cells of a 5x5
 * window. The game's loader has 25 slots and consumes pairs of grid indices. */
#ifndef COOP_STREAM_H
#define COOP_STREAM_H
#include <math.h>
#include <stdint.h>

enum { COOP_CELL_CAP = 25 };
typedef struct { int x, y; } CoopCell;
typedef struct { float x, y, fx, fy; } CoopStreamView;

static int coop_cell_find(const CoopCell *cells, int n, CoopCell c)
{
    for (int i = 0; i < n; ++i)
        if (cells[i].x == c.x && cells[i].y == c.y) return i;
    return -1;
}

/* Only used when the union exceeds the pool. Protect the player's immediate
 * surroundings, then prefer cells within the view over distant side cells. */
static float coop_cell_priority(CoopCell cell, CoopStreamView view)
{
    float dx = cell.x + 0.5f - view.x, dy = cell.y + 0.5f - view.y;
    float d2 = dx*dx + dy*dy;
    float along = dx*view.fx + dy*view.fy;
    float side = fabsf(dx*view.fy - dy*view.fx);
    return d2 + (d2 > 2.25f && side > along + 1.0f ? 32.0f : 0.0f);
}

static int coop_merge_cells(CoopCell *out, CoopCell windows[2][COOP_CELL_CAP],
                            const int count[2], const CoopStreamView view[2])
{
    int n = 0;
    for (int p = 0; p < 2; ++p) {
        for (int i = 0; i < count[p]; ++i) {
            CoopCell c = windows[p][i];
            if (coop_cell_find(out, n, c) >= 0) continue;
            if (n == COOP_CELL_CAP) goto crowded;
            out[n++] = c;
        }
    }
    return n;

crowded:
    for (int p = 0; p < 2; ++p) {
        for (int i = 1; i < count[p]; ++i) {
            CoopCell c = windows[p][i];
            float score = coop_cell_priority(c, view[p]);
            int j = i;
            while (j && coop_cell_priority(windows[p][j-1], view[p]) > score) {
                windows[p][j] = windows[p][j-1];
                --j;
            }
            windows[p][j] = c;
        }
    }
    n = 0;
    for (int i = 0; i < COOP_CELL_CAP && n < COOP_CELL_CAP; ++i)
        for (int p = 0; p < 2 && n < COOP_CELL_CAP; ++p)
            if (i < count[p] && coop_cell_find(out, n, windows[p][i]) < 0)
                out[n++] = windows[p][i];
    return n;
}
#endif
