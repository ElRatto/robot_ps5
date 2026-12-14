/* DDRAW und DSOUND als COM-Objekte im Gastspeicher.
 *
 * Ein Objekt ist [vtbl][Referenzen][Host-Index]; die vtbl enthaelt
 * Thunk-Adressen der Pseudo-DLL "COM". DirectDraw wird nur fuer die
 * Fenster-Initialisierung gebraucht (Vollbild schlaegt absichtlich fehl,
 * das Spiel bleibt dann im Fenster). DirectSound spielt der Audio-Rueckruf
 * des Frontends ueber dx_audio_mix ab. */
#include "emu.h"

#include <math.h>
#include <string.h>

#define E(t) ((t)->emu)
#define API(n) static uint32_t n(Thread *t)
#define DDERR_GENERIC 0x80004005u
#define E_NOINTERFACE 0x80004002u

static uint32_t this_idx(Thread *t) { return g_rd32(E(t), arg(t, 0) + 8); }

/* ---- Objekte ---- */

static uint32_t make_vtbl(Emu *e, const char *const *names, int n)
{
    uint32_t v = emu_low_alloc(e, 4u * (uint32_t)n);
    int i;
    for (i = 0; i < n; i++) g_wr32(e, v + 4u * (uint32_t)i, emu_thunk_for(e, "COM", names[i]));
    return v;
}

static uint32_t com_new(Emu *e, uint32_t vtbl, uint32_t idx)
{
    uint32_t o = emu_low_alloc(e, 16);
    g_wr32(e, o, vtbl);
    g_wr32(e, o + 4, 1);
    g_wr32(e, o + 8, idx);
    return o;
}

static const char *const DD_METHODS[] = {
    "DD.QueryInterface", "DD.AddRef", "DD.Release", "DD.Compact", "DD.CreateClipper", "DD.CreatePalette",
    "DD.CreateSurface", "DD.DuplicateSurface", "DD.EnumDisplayModes", "DD.EnumSurfaces", "DD.FlipToGDISurface",
    "DD.GetCaps", "DD.GetDisplayMode", "DD.GetFourCCCodes", "DD.GetGDISurface", "DD.GetMonitorFrequency",
    "DD.GetScanLine", "DD.GetVerticalBlankStatus", "DD.Initialize", "DD.RestoreDisplayMode",
    "DD.SetCooperativeLevel", "DD.SetDisplayMode", "DD.WaitForVerticalBlank", "DD.GetAvailableVidMem",
};
static const char *const DS_METHODS[] = {
    "DS.QueryInterface", "DS.AddRef", "DS.Release", "DS.CreateSoundBuffer", "DS.GetCaps",
    "DS.DuplicateSoundBuffer", "DS.SetCooperativeLevel", "DS.Compact", "DS.GetSpeakerConfig",
    "DS.SetSpeakerConfig", "DS.Initialize",
};
static const char *const DSB_METHODS[] = {
    "DSB.QueryInterface", "DSB.AddRef", "DSB.Release", "DSB.GetCaps", "DSB.GetCurrentPosition",
    "DSB.GetFormat", "DSB.GetVolume", "DSB.GetPan", "DSB.GetFrequency", "DSB.GetStatus", "DSB.Initialize",
    "DSB.Lock", "DSB.Play", "DSB.SetCurrentPosition", "DSB.SetFormat", "DSB.SetVolume", "DSB.SetPan",
    "DSB.SetFrequency", "DSB.Stop", "DSB.Unlock", "DSB.Restore",
};
static const char *const DSN_METHODS[] = {
    "DSN.QueryInterface", "DSN.AddRef", "DSN.Release", "DSN.SetNotificationPositions",
};
#define N(a) ((int)(sizeof a / sizeof a[0]))

static uint32_t vt_dd, vt_ds, vt_dsb, vt_dsn;

static void ensure_vtbls(Emu *e)
{
    if (vt_dd) return;
    vt_dd = make_vtbl(e, DD_METHODS, N(DD_METHODS));
    vt_ds = make_vtbl(e, DS_METHODS, N(DS_METHODS));
    vt_dsb = make_vtbl(e, DSB_METHODS, N(DSB_METHODS));
    vt_dsn = make_vtbl(e, DSN_METHODS, N(DSN_METHODS));
}

API(c_AddRef)
{
    uint32_t o = arg(t, 0), n = g_rd32(E(t), o + 4) + 1;
    g_wr32(E(t), o + 4, n);
    return n;
}
API(c_Release)
{
    Emu *e = E(t);
    uint32_t o = arg(t, 0), n = g_rd32(e, o + 4);
    if (n) n--;
    g_wr32(e, o + 4, n);
    if (!n && g_rd32(e, o) == vt_dsb) {
        uint32_t i = g_rd32(e, o + 8);
        SDL_LockMutex(e->obj_lock);
        if (i < MAX_DSBUF) e->dsbuf[i].used = 0;
        SDL_UnlockMutex(e->obj_lock);
    }
    return n;
}
API(c_ok) { (void)t; return 0; }
API(c_fail)
{
    emu_log(E(t), "COM-Methode nicht unterstuetzt (Ruecksprung %08X)", g_rd32(E(t), t->cpu.r[ESP]));
    return DDERR_GENERIC;
}

/* ---- DirectDraw ---- */

API(x_DirectDrawCreate)
{
    Emu *e = E(t);
    ensure_vtbls(e);
    g_wr32(e, arg(t, 1), com_new(e, vt_dd, 0));
    return 0;
}
API(dd_QueryInterface)
{
    Emu *e = E(t);
    uint32_t iid = g_rd32(e, arg(t, 1));
    if (iid == 0xB3A6F3E0u || iid == 0x6C14DB80u) {
        g_wr32(e, arg(t, 2), arg(t, 0));
        c_AddRef(t);
        return 0;
    }
    g_wr32(e, arg(t, 2), 0);
    return E_NOINTERFACE;
}
API(dd_GetCaps)
{
    Emu *e = E(t);
    uint32_t a = arg(t, 1), b = arg(t, 2);
    if (a) memset(e->mem + a + 4, 0, g_rd32(e, a) > 4 ? g_rd32(e, a) - 4 : 0);
    if (b) memset(e->mem + b + 4, 0, g_rd32(e, b) > 4 ? g_rd32(e, b) - 4 : 0);
    return 0;
}

/* ---- DirectSound ---- */

API(x_DirectSoundEnumerateA)
{
    Emu *e = E(t);
    static uint32_t guid, desc, mod;
    uint32_t a[4];
    if (!guid) {
        guid = emu_low_alloc(e, 16);
        desc = emu_low_alloc(e, 32);
        mod = emu_low_alloc(e, 16);
        g_wr32(e, guid, 0xDEF00000u);
        g_strcpy(e, desc, "Primary Sound Driver", 32);
        g_strcpy(e, mod, "emu.wav", 16);
    }
    a[0] = guid;
    a[1] = desc;
    a[2] = mod;
    a[3] = arg(t, 1);
    emu_call(t, arg(t, 0), 4, a);
    return 0;
}
API(x_DirectSoundCreate)
{
    Emu *e = E(t);
    ensure_vtbls(e);
    g_wr32(e, arg(t, 1), com_new(e, vt_ds, 0));
    return 0;
}
API(ds_CreateSoundBuffer)
{
    Emu *e = E(t);
    uint32_t desc = arg(t, 1), flags = g_rd32(e, desc + 4), bytes = g_rd32(e, desc + 8), wfx = g_rd32(e, desc + 16);
    int i;
    DsBuffer *b;
    SDL_LockMutex(e->obj_lock);
    for (i = 0; i < MAX_DSBUF && e->dsbuf[i].used; i++) {}
    if (i == MAX_DSBUF) {
        SDL_UnlockMutex(e->obj_lock);
        return DDERR_GENERIC;
    }
    b = &e->dsbuf[i];
    memset(b, 0, sizeof *b);
    b->used = 1;
    b->primary = (flags & 1) != 0;
    b->rate = 22050;
    b->channels = 2;
    b->bits = 16;
    if (wfx) {
        b->channels = g_rd16(e, wfx + 2);
        b->rate = (int)g_rd32(e, wfx + 4);
        b->bits = g_rd16(e, wfx + 14);
    }
    if (!b->primary) {
        b->size = bytes;
        b->data = emu_alloc(e, bytes);
    }
    b->obj = com_new(e, vt_dsb, (uint32_t)i);
    SDL_UnlockMutex(e->obj_lock);
    emu_log(e, "CreateSoundBuffer: %s, %u Bytes, %d Hz, %d Kanaele, %d Bit", b->primary ? "primaer" : "sekundaer",
            bytes, b->rate, b->channels, b->bits);
    g_wr32(e, arg(t, 2), b->obj);
    return 0;
}

static DsBuffer *buf_of(Thread *t)
{
    uint32_t i = this_idx(t);
    return i < MAX_DSBUF && E(t)->dsbuf[i].used ? &E(t)->dsbuf[i] : NULL;
}

API(dsb_QueryInterface)
{
    Emu *e = E(t);
    uint32_t iid = g_rd32(e, arg(t, 1));
    if (iid == 0xB0210783u) {                   /* IID_IDirectSoundNotify */
        g_wr32(e, arg(t, 2), com_new(e, vt_dsn, this_idx(t)));
        return 0;
    }
    g_wr32(e, arg(t, 2), 0);
    return E_NOINTERFACE;
}
API(dsb_GetCaps)
{
    Emu *e = E(t);
    DsBuffer *b = buf_of(t);
    uint32_t p = arg(t, 1);
    if (!b) return DDERR_GENERIC;
    memset(e->mem + p + 4, 0, 16);
    g_wr32(e, p + 4, b->primary ? 1u : 0x10128u);
    g_wr32(e, p + 8, b->size);
    return 0;
}
API(dsb_GetFormat)
{
    Emu *e = E(t);
    DsBuffer *b = buf_of(t);
    uint32_t p = arg(t, 1);
    if (!b) return DDERR_GENERIC;
    if (p && arg(t, 2) >= 16) {
        g_wr16(e, p, 1);
        g_wr16(e, p + 2, (uint16_t)b->channels);
        g_wr32(e, p + 4, (uint32_t)b->rate);
        g_wr32(e, p + 8, (uint32_t)(b->rate * b->channels * b->bits / 8));
        g_wr16(e, p + 12, (uint16_t)(b->channels * b->bits / 8));
        g_wr16(e, p + 14, (uint16_t)b->bits);
        if (arg(t, 2) >= 18) g_wr16(e, p + 16, 0);
    }
    if (arg(t, 3)) g_wr32(e, arg(t, 3), 18);
    return 0;
}
API(dsb_SetFormat)
{
    Emu *e = E(t);
    DsBuffer *b = buf_of(t);
    uint32_t w = arg(t, 1);
    if (!b) return DDERR_GENERIC;
    b->channels = g_rd16(e, w + 2);
    b->rate = (int)g_rd32(e, w + 4);
    b->bits = g_rd16(e, w + 14);
    if (b->primary) e->audio_rate = b->rate;
    return 0;
}
API(dsb_GetCurrentPosition)
{
    Emu *e = E(t);
    DsBuffer *b = buf_of(t);
    uint32_t pp;
    if (!b) return DDERR_GENERIC;
    SDL_LockMutex(e->obj_lock);
    pp = b->play_pos;
    SDL_UnlockMutex(e->obj_lock);
    if (arg(t, 1)) g_wr32(e, arg(t, 1), pp);
    if (arg(t, 2)) g_wr32(e, arg(t, 2), b->size ? (pp + 4096) % b->size : 0);
    return 0;
}
API(dsb_GetStatus)
{
    DsBuffer *b = buf_of(t);
    g_wr32(E(t), arg(t, 1), b && b->playing ? (b->looping ? 5u : 1u) : 0u);
    return 0;
}
API(dsb_GetVolume)
{
    DsBuffer *b = buf_of(t);
    g_wr32(E(t), arg(t, 1), b ? (uint32_t)b->volume : 0);
    return 0;
}
API(dsb_SetVolume)
{
    DsBuffer *b = buf_of(t);
    if (b) b->volume = (int)arg(t, 1);
    return 0;
}
API(dsb_Lock)
{
    Emu *e = E(t);
    DsBuffer *b = buf_of(t);
    uint32_t off = arg(t, 1), n = arg(t, 2), fl = arg(t, 7);
    if (!b || !b->size) return DDERR_GENERIC;
    if (fl & 2) n = b->size;
    if (fl & 1) off = (b->play_pos + 4096) % b->size;
    off %= b->size;
    if (n > b->size) n = b->size;
    g_wr32(e, arg(t, 3), b->data + off);
    if (off + n <= b->size) {
        g_wr32(e, arg(t, 4), n);
        if (arg(t, 5)) g_wr32(e, arg(t, 5), 0);
        if (arg(t, 6)) g_wr32(e, arg(t, 6), 0);
    } else {
        g_wr32(e, arg(t, 4), b->size - off);
        if (arg(t, 5)) g_wr32(e, arg(t, 5), b->data);
        if (arg(t, 6)) g_wr32(e, arg(t, 6), n - (b->size - off));
    }
    return 0;
}
API(dsb_Play)
{
    Emu *e = E(t);
    DsBuffer *b = buf_of(t);
    if (!b) return DDERR_GENERIC;
    SDL_LockMutex(e->obj_lock);
    b->playing = 1;
    b->looping = arg(t, 3) & 1;
    e->audio_open_request = 1;
    SDL_UnlockMutex(e->obj_lock);
    return 0;
}
API(dsb_Stop)
{
    DsBuffer *b = buf_of(t);
    if (b) b->playing = 0;
    return 0;
}
API(dsb_SetCurrentPosition)
{
    DsBuffer *b = buf_of(t);
    if (b && b->size) b->play_pos = arg(t, 1) % b->size;
    return 0;
}
API(dsn_SetNotificationPositions)
{
    Emu *e = E(t);
    uint32_t i = this_idx(t), n = arg(t, 1), p = arg(t, 2), k;
    DsBuffer *b;
    if (i >= MAX_DSBUF) return DDERR_GENERIC;
    b = &e->dsbuf[i];
    SDL_LockMutex(e->obj_lock);
    if (n > 8) n = 8;
    b->nnotify = (int)n;
    for (k = 0; k < n; k++) {
        b->notify_off[k] = g_rd32(e, p + 8 * k);
        b->notify_event[k] = g_rd32(e, p + 8 * k + 4);
        {
            Handle *h = emu_handle(e, b->notify_event[k]);
            if (h && h->type == OBJ_EVENT) h->audio = 1;
        }
    }
    SDL_UnlockMutex(e->obj_lock);
    return 0;
}

/* ---- Abspielen (Audio-Thread des Frontends) ---- */

static void fire(Emu *e, DsBuffer *b, uint32_t from, uint32_t to)
{
    int k;
    for (k = 0; k < b->nnotify; k++) {
        uint32_t o = b->notify_off[k];
        int hit = from <= to ? (o >= from && o < to) : (o >= from || o < to);
        if (hit) {
            Handle *h = emu_handle(e, b->notify_event[k]);
            if (h && h->type == OBJ_EVENT) {
                if (h->signaled) e->audio_late++;   /* Nachfuellen hinkt hinterher */
                h->signaled = 1;
            }
            emu_signal(e);
        }
    }
}

void dx_audio_mix(Emu *e, int16_t *out, int frames, int rate)
{
    int i, f;
    memset(out, 0, (size_t)frames * 4);
    SDL_LockMutex(e->obj_lock);
    for (i = 0; i < MAX_DSBUF; i++) {
        DsBuffer *b = &e->dsbuf[i];
        int bpf, acc[2];
        double gain, step, pos;
        uint32_t start;
        if (!b->used || b->primary || !b->playing || !b->size || !b->data) continue;
        bpf = b->channels * b->bits / 8;
        if (bpf <= 0) continue;
        gain = b->volume < 0 ? pow(10.0, b->volume / 2000.0) : 1.0;
        step = (double)b->rate / rate;
        start = b->play_pos;
        pos = b->play_pos / (uint32_t)bpf;
        for (f = 0; f < frames; f++) {
            uint32_t fr = (uint32_t)pos, a = b->data + (fr * (uint32_t)bpf) % b->size;
            if (b->bits == 16) {
                acc[0] = (int16_t)g_rd16(e, a);
                acc[1] = b->channels > 1 ? (int16_t)g_rd16(e, a + 2) : acc[0];
            } else {
                acc[0] = ((int)e->mem[a] - 128) << 8;
                acc[1] = b->channels > 1 ? ((int)e->mem[a + 1] - 128) << 8 : acc[0];
            }
            {
                int l = out[2 * f] + (int)(acc[0] * gain), r = out[2 * f + 1] + (int)(acc[1] * gain);
                out[2 * f] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
                out[2 * f + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
            }
            pos += step;
        }
        {
            uint32_t total = b->size / (uint32_t)bpf;
            uint32_t nf = (uint32_t)pos;
            if (!b->looping && nf >= total) {
                b->playing = 0;
                nf = total;
            }
            b->play_pos = (nf % total) * (uint32_t)bpf;
            /* Bruchteil geht verloren; bei gleicher Rate ist step = 1 */
        }
        fire(e, b, start, b->play_pos);
    }
    SDL_UnlockMutex(e->obj_lock);
}

const ApiDef api_ddraw[] = {
    {"DirectDrawCreate", 3, x_DirectDrawCreate}, {NULL, 0, NULL},
};
const ApiDef api_dsound[] = {
    {"#1", 3, x_DirectSoundCreate}, {"#2", 2, x_DirectSoundEnumerateA},
    {"DirectSoundCreate", 3, x_DirectSoundCreate}, {"DirectSoundEnumerateA", 2, x_DirectSoundEnumerateA},
    {NULL, 0, NULL},
};

const ApiDef api_com[] = {
    {"DD.QueryInterface", 3, dd_QueryInterface}, {"DD.AddRef", 1, c_AddRef}, {"DD.Release", 1, c_Release},
    {"DD.Compact", 1, c_ok}, {"DD.CreateClipper", 4, c_fail}, {"DD.CreatePalette", 5, c_fail},
    {"DD.CreateSurface", 4, c_fail}, {"DD.DuplicateSurface", 3, c_fail}, {"DD.EnumDisplayModes", 5, c_fail},
    {"DD.EnumSurfaces", 5, c_fail}, {"DD.FlipToGDISurface", 1, c_ok}, {"DD.GetCaps", 3, dd_GetCaps},
    {"DD.GetDisplayMode", 2, c_fail}, {"DD.GetFourCCCodes", 3, c_fail}, {"DD.GetGDISurface", 2, c_fail},
    {"DD.GetMonitorFrequency", 2, c_fail}, {"DD.GetScanLine", 2, c_fail}, {"DD.GetVerticalBlankStatus", 2, c_fail},
    {"DD.Initialize", 2, c_ok}, {"DD.RestoreDisplayMode", 1, c_ok}, {"DD.SetCooperativeLevel", 3, c_ok},
    {"DD.SetDisplayMode", 6, c_fail}, {"DD.WaitForVerticalBlank", 3, c_ok}, {"DD.GetAvailableVidMem", 4, c_fail},

    {"DS.QueryInterface", 3, c_fail}, {"DS.AddRef", 1, c_AddRef}, {"DS.Release", 1, c_Release},
    {"DS.CreateSoundBuffer", 4, ds_CreateSoundBuffer}, {"DS.GetCaps", 2, c_fail},
    {"DS.DuplicateSoundBuffer", 3, c_fail}, {"DS.SetCooperativeLevel", 3, c_ok}, {"DS.Compact", 1, c_ok},
    {"DS.GetSpeakerConfig", 2, c_fail}, {"DS.SetSpeakerConfig", 2, c_ok}, {"DS.Initialize", 2, c_ok},

    {"DSB.QueryInterface", 3, dsb_QueryInterface}, {"DSB.AddRef", 1, c_AddRef}, {"DSB.Release", 1, c_Release},
    {"DSB.GetCaps", 2, dsb_GetCaps}, {"DSB.GetCurrentPosition", 3, dsb_GetCurrentPosition},
    {"DSB.GetFormat", 4, dsb_GetFormat}, {"DSB.GetVolume", 2, dsb_GetVolume}, {"DSB.GetPan", 2, c_fail},
    {"DSB.GetFrequency", 2, c_fail}, {"DSB.GetStatus", 2, dsb_GetStatus}, {"DSB.Initialize", 3, c_ok},
    {"DSB.Lock", 8, dsb_Lock}, {"DSB.Play", 4, dsb_Play}, {"DSB.SetCurrentPosition", 2, dsb_SetCurrentPosition},
    {"DSB.SetFormat", 2, dsb_SetFormat}, {"DSB.SetVolume", 2, dsb_SetVolume}, {"DSB.SetPan", 2, c_ok},
    {"DSB.SetFrequency", 2, c_ok}, {"DSB.Stop", 1, dsb_Stop}, {"DSB.Unlock", 5, c_ok}, {"DSB.Restore", 1, c_ok},

    {"DSN.QueryInterface", 3, c_fail}, {"DSN.AddRef", 1, c_AddRef}, {"DSN.Release", 1, c_Release},
    {"DSN.SetNotificationPositions", 3, dsn_SetNotificationPositions},
    {NULL, 0, NULL},
};

/* Schnellspeichern: Vtable-Adressen der COM-Objekte */
void dx_snap(Snap *s)
{
    snap_io(s, &vt_dd, 4);
    snap_io(s, &vt_ds, 4);
    snap_io(s, &vt_dsb, 4);
    snap_io(s, &vt_dsn, 4);
}
