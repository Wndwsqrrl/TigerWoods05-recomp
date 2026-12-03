/**
 * The PVIDEO overlay for a presenter other than fb_present.c.
 *
 * A GPU back end that owns the game's window (rather than the framebuffer
 * window reading guest memory) still has to do the scanout's other job: take
 * each bank the title submits and hand it back, or a movie player waiting for
 * its buffer stalls -- a second a frame. This does what fb_overlay() does for
 * the framebuffer window, into a caller's buffer the caller composites over
 * its own frame.
 */
#include "video_player.h"
#include "pvideo_scanout.h"
#include "../nv2a/nv2a_mmio_hook.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#endif

extern ptrdiff_t xbox_GetMemoryOffset(void);

static uint8_t *s_source;          /* the last bank shown, kept: the title may reuse it */
static size_t   s_bytes;
static unsigned s_bank;
static uint32_t s_regs[0x1000 / 4];
/* Calls since the title last submitted a bank. A movie submits one every
 * frame or two; when that stops the overlay goes, as it would once the title
 * writes STOP -- which a snapshot can miss, leaving the last movie frame over
 * everything that follows. */
static unsigned s_idle;
#define PVIDEO_HOST_IDLE_LIMIT 30u

/* Guest memory a bank points at is readable (committed, not guarded). */
static bool readable(const void *p, size_t bytes)
{
#if defined(_WIN32)
    MEMORY_BASIC_INFORMATION m;
    return VirtualQuery(p, &m, sizeof(m)) && m.State == MEM_COMMIT &&
           !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
           bytes <= m.RegionSize - (size_t)((const uint8_t *)p - (const uint8_t *)m.BaseAddress);
#else
    (void)p; (void)bytes;
    return true;   /* the guest arena is mapped whole */
#endif
}

/* dst is w x h 0xAARRGGBB in display-mode pixels. The colour key is not
 * honoured: dst is prefilled with it (alpha 0), so a keyed overlay draws its
 * whole rectangle at alpha 255 and everything outside stays alpha 0. */
static int draw(const uint32_t *regs, const uint8_t *source, size_t bytes, unsigned bank,
                uint32_t *dst, unsigned w, unsigned h)
{
    const uint32_t key = regs[NV_PVIDEO_COLOR_KEY / 4] & 0xFFFFFFu;
    size_t i, n = (size_t)w * h;
    for (i = 0; i < n; ++i)
        dst[i] = key;
    return pvideo_scanout(regs, source, bytes, dst, w, h, bank, w, h);
}

int xbox_PvideoHostOverlay(uint32_t *dst, unsigned w, unsigned h)
{
    uint32_t regs[0x1000 / 4];
    unsigned bank;
    int shown = 0;

    if (!dst || !w || !h || !nv2a_hook_pvideo_snapshot(regs))
        return 0;
    if ((regs[NV_PVIDEO_STOP / 4] & 1u) ||
        (s_source && regs[(NV_PVIDEO_SIZE_IN + s_bank * 4) / 4] == UINT32_MAX)) {
        free(s_source);
        s_source = NULL;
        if (regs[NV_PVIDEO_STOP / 4] & 1u)
            return 0;
    }
    for (bank = 0; bank < 2; ++bank) {
        uint64_t physical = (uint64_t)regs[(NV_PVIDEO_BASE + bank * 4) / 4] +
                            regs[(NV_PVIDEO_OFFSET + bank * 4) / 4];
        unsigned pitch = regs[(NV_PVIDEO_FORMAT + bank * 4) / 4] & NV_PVIDEO_FORMAT_PITCH;
        unsigned height = (regs[(NV_PVIDEO_SIZE_IN + bank * 4) / 4] >> 16) & 0x7ff;
        uint64_t bytes = (uint64_t)pitch * height;
        const uint8_t *va;
        uint8_t *snapshot;

        if (!(regs[NV_PVIDEO_BUFFER / 4] & (1u << (bank * 4u)))) continue;
        if (!bytes || physical + bytes > 0x04000000u) continue;
        va = (const uint8_t *)((uintptr_t)(0x80000000u + (uint32_t)physical) +
                               (uintptr_t)xbox_GetMemoryOffset());
        if (!readable(va, (size_t)bytes)) continue;
        snapshot = (uint8_t *)malloc((size_t)bytes);
        if (!snapshot) continue;
        memcpy(snapshot, va, (size_t)bytes);
        if (!draw(regs, snapshot, (size_t)bytes, bank, dst, w, h)) {
            free(snapshot);
            continue;
        }
        free(s_source);
        s_source = snapshot;
        s_bytes = (size_t)bytes;
        s_bank = bank;
        memcpy(s_regs, regs, sizeof(s_regs));
        shown = 1;
        nv2a_hook_pvideo_consume(bank);
    }
    if (shown) {
        s_idle = 0;
    } else if (s_source && ++s_idle > PVIDEO_HOST_IDLE_LIMIT) {
        free(s_source);
        s_source = NULL;
    }
    if (!shown && s_source)
        shown = draw(s_regs, s_source, s_bytes, s_bank, dst, w, h);
    return shown;
}
