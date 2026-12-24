/* How busy the graphics card is, from NVIDIA's own library (nvml.dll, part of the driver; what nvidia-smi shows).
 * Development only: called by gpu_prof.inl while a session records itself. Windows' own counter (D3DKMTQueryStatistics) was tried first and is
 * wrong here: with hardware scheduling on it showed half of a card that was 99% busy.
 * gpu_busy_poll: at most five times a second, about 0.01 ms. gpu_busy_take: the averages since the last take; 0 = not known (no NVIDIA card). */
#if defined(_WIN32)
#include <windows.h>

typedef struct { unsigned gpu, mem; } NvUse;
static int (*s_use)(void *, NvUse *);
static int (*s_clock)(void *, int, unsigned *);
static void *s_card;
static int s_state;                     /* 0 not tried, 1 ready, -1 not available */
static double s_sum, s_mhz;
static unsigned s_n;
static DWORD s_tick;

static void nv_open(void)
{
    HMODULE m = LoadLibraryExA("nvml.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    int (*init)(void), (*get)(unsigned, void **);
    s_state = -1;
    if (!m)
        return;
    init = (int (*)(void))(void *)GetProcAddress(m, "nvmlInit_v2");
    get = (int (*)(unsigned, void **))(void *)GetProcAddress(m, "nvmlDeviceGetHandleByIndex_v2");
    s_use = (int (*)(void *, NvUse *))(void *)GetProcAddress(m, "nvmlDeviceGetUtilizationRates");
    s_clock = (int (*)(void *, int, unsigned *))(void *)GetProcAddress(m, "nvmlDeviceGetClockInfo");
    if (init && get && s_use && s_clock && !init() && !get(0, &s_card))
        s_state = 1;
}

void gpu_busy_poll(void)
{
    NvUse u;
    unsigned mhz = 0;
    if (!s_state)
        nv_open();
    if (s_state < 0 || GetTickCount() - s_tick < 200u)
        return;
    s_tick = GetTickCount();
    if (s_use(s_card, &u))
        return;
    s_clock(s_card, 0, &mhz);
    s_sum += u.gpu;
    s_mhz += mhz;
    s_n++;
}

int gpu_busy_take(double *percent, double *mhz)
{
    int ok = s_n > 0;
    *percent = ok ? s_sum / s_n : 0.0;
    *mhz = ok ? s_mhz / s_n : 0.0;
    s_sum = s_mhz = 0.0;
    s_n = 0;
    return ok;
}
#else
void gpu_busy_poll(void) {}
int gpu_busy_take(double *p, double *m) { *p = *m = 0.0; return 0; }
#endif
