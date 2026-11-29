/*
 * settings.c - persistent records in code flash (see settings.h).
 * The V3F application runs from RAM_CODE, so erasing/programming flash here is safe (the CPU
 * only stalls on flash reads while the flash is busy). Erased flash on this chip reads as a
 * constant pattern (0xE339E339, not FF), so "free" = all words of a slot equal.
 *
 * Record store: one erase page at 'addr', used as slots of 'slot' bytes (multiple of 256, the
 * fast-programming page). Slot = magic, version, seq, payload, crc. Each save appends a slot; the
 * page is erased only when it is full. Records: user settings (SETTINGS_ADDR, 256-byte slots),
 * parametric EQ (PEQ_ADDR, 256) and EQ presets (PEQ_PRESET_ADDR, 1024) - see bootflag.h.
 */
#include <string.h>
#include "debug.h"
#include "settings.h"
#include "bootflag.h"
#include "rp_swd.h"                  /* Crc32_Update */

#define SET_MAGIC    0x53464941u     /* "AIFS" */
#define SET_VERSION  1u
#define REC_HDR      12u             /* magic, version, seq */
#define REC_MAX      1024u

static uint32_t page_size(void)
{
    return (((*(volatile uint32_t *)FLASH_CFGR0_BASE) & (1u << 28)) != 0) ? 0x2000u : 0x1000u;
}

static const uint32_t *slot_at(uint32_t addr, uint32_t slot, uint32_t i)
{
    return (const uint32_t *)(BOOT_FLASH_ALIAS + addr + i * slot);
}

static int slot_valid(const uint32_t *p, uint32_t slot, uint32_t magic)
{
    return p[0] == magic && p[1] == SET_VERSION &&
           p[slot / 4u - 1u] == Crc32_Update(0, (const uint8_t *)p, slot - 4u);
}

static int slot_erased(const uint32_t *w, uint32_t slot, uint32_t magic)
{
    for (uint32_t i = 1; i < slot / 4u; i++) if (w[i] != w[0]) return 0;
    return w[0] != magic;
}

static int find_last(uint32_t addr, uint32_t slot, uint32_t magic, uint32_t *seq)
{
    int best = -1;
    uint32_t n = page_size() / slot, bs = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        const uint32_t *p = slot_at(addr, slot, i);
        if (slot_valid(p, slot, magic) && (best < 0 || p[2] > bs)) { best = (int)i; bs = p[2]; }
    }
    if (seq) *seq = bs;
    return best;
}

int Rec_Load(uint32_t addr, uint32_t slot, uint32_t magic, void *d, uint32_t len)
{
    if (len > slot - REC_HDR - 4u) return -2;
    int i = find_last(addr, slot, magic, 0);
    if (i < 0) return -1;
    memcpy(d, (const uint8_t *)slot_at(addr, slot, (uint32_t)i) + REC_HDR, len);
    return 0;
}

int Rec_Save(uint32_t addr, uint32_t slot, uint32_t magic, const void *d, uint32_t len)
{
    static uint32_t buf[REC_MAX / 4u];
    if (slot > REC_MAX || (slot % 256u) || len > slot - REC_HDR - 4u) return -2;
    uint32_t seq = 0, n = page_size() / slot;
    int last = find_last(addr, slot, magic, &seq);
    uint32_t next = (last < 0) ? 0u : (uint32_t)last + 1u;

    if (last >= 0 && memcmp((const uint8_t *)slot_at(addr, slot, (uint32_t)last) + REC_HDR, d, len) == 0)
        return 0;                                                   /* unchanged */

    memset(buf, 0xFF, slot);
    buf[0] = magic;
    buf[1] = SET_VERSION;
    buf[2] = seq + 1u;
    memcpy((uint8_t *)buf + REC_HDR, d, len);
    buf[slot / 4u - 1u] = Crc32_Update(0, (const uint8_t *)buf, slot - 4u);

    FLASH_Unlock_Fast();
    if (next >= n || !slot_erased(slot_at(addr, slot, next), slot, magic))
    {
        if (FLASH_ErasePage(BOOT_FLASH_ALIAS + addr) != FLASH_COMPLETE) { FLASH_Lock_Fast(); return -1; }
        next = 0;
    }
    for (uint32_t k = 0; k < slot / 256u; k++)
        FLASH_ProgramPage_Fast(BOOT_FLASH_ALIAS + addr + next * slot + 256u * k, buf + 64u * k);
    FLASH_Lock_Fast();
    return memcmp((const void *)slot_at(addr, slot, next), buf, slot) ? -1 : 0;
}

/* user settings: same layout as before the record store (slot 256 = 12 header + payload + crc) */
_Static_assert(sizeof(app_settings_t) <= 256 - 16, "settings record too big for its slot");
int Settings_Load(app_settings_t *s) { return Rec_Load(SETTINGS_ADDR, 256u, SET_MAGIC, s, sizeof(*s)); }
int Settings_Save(const app_settings_t *s) { return Rec_Save(SETTINGS_ADDR, 256u, SET_MAGIC, s, sizeof(*s)); }
