/* USER32, GDI32 und kleinere DLLs: Fenster, Nachrichten, Bildausgabe. */
#include "emu.h"

#include <stdlib.h>
#include <string.h>

#define E(t) ((t)->emu)
#define API(n) static uint32_t n(Thread *t)

#define HWND_BASE 0x00020000u
#define HDC_BASE 0x00030000u
#define HPAL_BASE 0x00070000u
#define WM_TIMER 0x113
#define WM_PAINT 0x0F
#define WM_QUIT 0x12

/* ---- Fensterklassen und Paletten ---- */

static struct { char name[64]; uint32_t proc; } classes[8];
static int nclasses;

#define MAX_PAL 64
static struct { int used; uint32_t rgb[256]; } palettes[MAX_PAL];
static uint32_t dc_palette[MAX_WINDOWS + 1];

static Window *win(Emu *e, uint32_t h)
{
    uint32_t i = h - HWND_BASE;
    if (h < HWND_BASE || i >= MAX_WINDOWS || !e->windows[i].used) return NULL;
    return &e->windows[i];
}

uint32_t user_main_window(Emu *e)
{
    int i;
    for (i = 0; i < MAX_WINDOWS; i++)
        if (e->windows[i].used) return HWND_BASE + (uint32_t)i;
    return 0;
}

/* obj_lock wird gehalten */
void user_post(Emu *e, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Msg *m;
    if (e->msg_count >= MSGQ_SIZE) return;
    m = &e->msgq[(e->msg_head + e->msg_count) % MSGQ_SIZE];
    m->hwnd = hwnd;
    m->msg = msg;
    m->wparam = wp;
    m->lparam = lp;
    m->time = emu_ticks(e);
    e->msg_count++;
    emu_signal(e);
}

static uint32_t send(Thread *t, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp)
{
    Window *w = win(E(t), hwnd);
    uint32_t a[4];
    if (!w || !w->wndproc) return 0;
    a[0] = hwnd;
    a[1] = msg;
    a[2] = wp;
    a[3] = lp;
    return emu_call(t, w->wndproc, 4, a);
}

/* Holt eine Nachricht (obj_lock gehalten). Liefert 1, wenn eine da ist. */
static int fetch_msg(Emu *e, Msg *out, int remove, uint32_t *next_timer)
{
    uint32_t now = SDL_GetTicks();
    int i;
    *next_timer = 0xFFFFFFFFu;
    if (e->msg_count) {
        *out = e->msgq[e->msg_head];
        if (remove) {
            e->msg_head = (e->msg_head + 1) % MSGQ_SIZE;
            e->msg_count--;
        }
        return 1;
    }
    if (e->quit_posted) {
        memset(out, 0, sizeof *out);
        out->msg = WM_QUIT;
        out->wparam = e->quit_code;
        return 1;
    }
    for (i = 0; i < MAX_WINDOWS; i++) {
        if (e->windows[i].used && e->windows[i].dirty) {
            memset(out, 0, sizeof *out);
            out->hwnd = HWND_BASE + (uint32_t)i;
            out->msg = WM_PAINT;
            return 1;
        }
    }
    for (i = 0; i < MAX_TIMERS; i++) {
        Timer *tm = &e->timers[i];
        if (!tm->used) continue;
        if ((int32_t)(now - tm->next) >= 0) {
            memset(out, 0, sizeof *out);
            out->hwnd = tm->hwnd;
            out->msg = WM_TIMER;
            out->wparam = tm->id;
            out->time = now;
            if (remove) tm->next = now + tm->interval;
            return 1;
        }
        if (tm->next - now < *next_timer) *next_timer = tm->next - now;
    }
    return 0;
}

static void write_msg(Emu *e, uint32_t p, const Msg *m)
{
    g_wr32(e, p, m->hwnd);
    g_wr32(e, p + 4, m->msg);
    g_wr32(e, p + 8, m->wparam);
    g_wr32(e, p + 12, m->lparam);
    g_wr32(e, p + 16, m->time);
    g_wr32(e, p + 20, (uint32_t)e->mouse_x);
    g_wr32(e, p + 24, (uint32_t)e->mouse_y);
}

/* Frontend-Wuensche im Hauptthread: Schnellspeichern/-laden und ganzes
 * Spielfeld (640x348) neu zeichnen wie 0x4026b0. 1 = geladen, API abbrechen */
static int host_redraw(Thread *t)
{
    Emu *e = E(t);
    if (!e->boot_done) emu_snap_boot(t);
    if (e->qs_request && emu_snap_poll(t)) return 1;
    if (e->host_redraw && t->depth == 1) {
        static const uint32_t a[6] = {0, 0, 0x280, 0x15c, 1, 1};
        e->host_redraw = 0;
        emu_call(t, 0x42ac10u, 6, a);
    }
    return 0;
}

API(u_PeekMessageA)
{
    Emu *e = E(t);
    Msg m;
    uint32_t nt;
    int r;
    if (host_redraw(t)) return 0;
    SDL_LockMutex(e->obj_lock);
    r = fetch_msg(e, &m, arg(t, 4) & 1, &nt);
    SDL_UnlockMutex(e->obj_lock);
    if (r) write_msg(e, arg(t, 0), &m);
    return (uint32_t)r;
}

API(u_GetMessageA)
{
    Emu *e = E(t);
    Msg m;
    if (host_redraw(t)) return 0;
    for (;;) {
        uint32_t nt, g;
        SDL_LockMutex(e->obj_lock);
        if (fetch_msg(e, &m, 1, &nt) || e->exiting) {
            SDL_UnlockMutex(e->obj_lock);
            if (e->exiting) {
                memset(&m, 0, sizeof m);
                m.msg = WM_QUIT;
            }
            write_msg(e, arg(t, 0), &m);
            return m.msg != WM_QUIT;
        }
        g = e->obj_gen;
        emu_baton_unlock(e);
        if (nt > 100) nt = 100;
        while (e->obj_gen == g && !e->exiting) {
            if (SDL_CondWaitTimeout(e->obj_cond, e->obj_lock, nt ? nt : 1) == SDL_MUTEX_TIMEDOUT) break;
        }
        SDL_UnlockMutex(e->obj_lock);
        emu_baton_lock(e);
        if (t->abort_api || host_redraw(t)) return 0;
    }
}

API(u_PostMessageA)
{
    Emu *e = E(t);
    SDL_LockMutex(e->obj_lock);
    user_post(e, arg(t, 0), arg(t, 1), arg(t, 2), arg(t, 3));
    SDL_UnlockMutex(e->obj_lock);
    return 1;
}
API(u_PostQuitMessage)
{
    Emu *e = E(t);
    SDL_LockMutex(e->obj_lock);
    e->quit_posted = 1;
    e->quit_code = arg(t, 0);
    emu_signal(e);
    SDL_UnlockMutex(e->obj_lock);
    return 0;
}
API(u_SendMessageA) { return send(t, arg(t, 0), arg(t, 1), arg(t, 2), arg(t, 3)); }
API(u_DispatchMessageA)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 0);
    uint32_t msg = g_rd32(e, p + 4);
    if (e->trace && msg >= 0x100 && msg <= 0x109) emu_log(e, "  Taste %03X vk=%02X", msg, g_rd32(e, p + 8));
    if (msg == WM_TIMER && g_rd32(e, p + 12)) {
        uint32_t a[4] = {g_rd32(e, p), WM_TIMER, g_rd32(e, p + 8), emu_ticks(e)};
        return emu_call(t, g_rd32(e, p + 12), 4, a);
    }
    return send(t, g_rd32(e, p), msg, g_rd32(e, p + 8), g_rd32(e, p + 12));
}

/* virtuelle Taste -> Zeichen (US-Belegung, ausreichend fuer das Spiel) */
static int vk_char(Emu *e, uint32_t vk)
{
    int shift = (e->keys[0x10] & 0x80) != 0;
    if (vk >= 'A' && vk <= 'Z') return shift ? (int)vk : (int)vk + 32;
    if (vk >= '0' && vk <= '9') return (int)vk;
    if (vk >= 0x60 && vk <= 0x69) return '0' + (int)(vk - 0x60);
    switch (vk) {
    case 0x20: return ' ';
    case 0x0D: return 13;
    case 0x1B: return 27;
    case 0x08: return 8;
    case 0x09: return 9;
    case 0xBD: return '-';
    case 0xBB: return shift ? '+' : '=';
    case 0x6B: return '+';
    case 0x6D: return '-';
    case 0xBE: return '.';
    case 0xBC: return ',';
    default: return 0;
    }
}

API(u_TranslateMessage)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 0), msg = g_rd32(e, p + 4), vk = g_rd32(e, p + 8);
    int ch;
    if (msg != 0x100 && msg != 0x104) return 0;
    ch = vk_char(e, vk);
    if ((e->keys[0x11] & 0x80) && vk >= 'A' && vk <= 'Z') ch = (int)vk - 'A' + 1;
    if (!ch) return 0;
    SDL_LockMutex(e->obj_lock);
    user_post(e, g_rd32(e, p), msg == 0x100 ? 0x102u : 0x106u, (uint32_t)ch, g_rd32(e, p + 12));
    SDL_UnlockMutex(e->obj_lock);
    return 1;
}

API(u_DefWindowProcA)
{
    Emu *e = E(t);
    uint32_t h = arg(t, 0), msg = arg(t, 1), wp = arg(t, 2);
    switch (msg) {
    case 0x10: {                                /* WM_CLOSE -> zerstoeren */
        Window *w = win(e, h);
        send(t, h, 2, 0, 0);
        if (w) w->used = 0;
        return 0;
    }
    case 0x112:                                 /* WM_SYSCOMMAND */
        if ((wp & 0xFFF0) == 0xF060) {
            SDL_LockMutex(e->obj_lock);
            user_post(e, h, 0x10, 0, 0);
            SDL_UnlockMutex(e->obj_lock);
        }
        return 0;
    case 0x14: return 1;                        /* WM_ERASEBKGND */
    default: return 0;
    }
}

API(u_RegisterClassExA)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 0);
    if (nclasses >= 8) return 0;
    classes[nclasses].proc = g_rd32(e, p + 8);
    SDL_strlcpy(classes[nclasses].name, gstr(e, g_rd32(e, p + 40)), 64);
    nclasses++;
    return 0xC000u + (uint32_t)nclasses;
}

API(u_CreateWindowExA)
{
    Emu *e = E(t);
    const char *cls = gstr(e, arg(t, 1));
    uint32_t proc = 0, hwnd, cs, r;
    int i;
    Window *w;
    for (i = 0; i < nclasses; i++)
        if (!SDL_strcasecmp(classes[i].name, cls)) proc = classes[i].proc;
    for (i = 0; i < MAX_WINDOWS && e->windows[i].used; i++) {}
    if (!proc || i == MAX_WINDOWS) {
        emu_log(e, "CreateWindowExA: Klasse %s unbekannt", cls);
        return 0;
    }
    w = &e->windows[i];
    memset(w, 0, sizeof *w);
    w->used = 1;
    w->wndproc = proc;
    w->exstyle = arg(t, 0);
    w->style = arg(t, 3);
    w->x = 0;
    w->y = 0;
    w->w = (int)arg(t, 6);
    w->h = (int)arg(t, 7);
    if (arg(t, 2)) SDL_strlcpy(w->title, gstr(e, arg(t, 2)), sizeof w->title);
    hwnd = HWND_BASE + (uint32_t)i;
    emu_log(e, "CreateWindowExA(%s, \"%s\") -> %08X", cls, w->title, hwnd);
    cs = emu_alloc(e, 48);
    g_wr32(e, cs + 0, arg(t, 11));
    g_wr32(e, cs + 4, arg(t, 10));
    g_wr32(e, cs + 8, arg(t, 9));
    g_wr32(e, cs + 12, arg(t, 8));
    g_wr32(e, cs + 16, (uint32_t)w->h);
    g_wr32(e, cs + 20, (uint32_t)w->w);
    g_wr32(e, cs + 32, w->style);
    g_wr32(e, cs + 36, arg(t, 2));
    g_wr32(e, cs + 40, arg(t, 1));
    g_wr32(e, cs + 44, w->exstyle);
    r = send(t, hwnd, 1, 0, cs);
    emu_free(e, cs);
    if (r == 0xFFFFFFFFu) {
        emu_log(e, "WM_CREATE fehlgeschlagen");
        w->used = 0;
        return 0;
    }
    return hwnd;
}

API(u_GetWindowLongA)
{
    Window *w = win(E(t), arg(t, 0));
    int32_t idx = (int32_t)arg(t, 1);
    if (!w) return 0;
    switch (idx) {
    case -21: return w->userdata;
    case -4: return w->wndproc;
    case -16: return w->style;
    case -20: return w->exstyle;
    case -6: return EMU_IMAGE_BASE;
    default: return 0;
    }
}
API(u_SetWindowLongA)
{
    Window *w = win(E(t), arg(t, 0));
    int32_t idx = (int32_t)arg(t, 1);
    uint32_t v = arg(t, 2), old = 0;
    if (!w) return 0;
    switch (idx) {
    case -21: old = w->userdata; w->userdata = v; break;
    case -4: old = w->wndproc; w->wndproc = v; break;
    case -16: old = w->style; w->style = v; break;
    case -20: old = w->exstyle; w->exstyle = v; break;
    default: break;
    }
    return old;
}

static void resize(Thread *t, uint32_t h, int x, int y, int cx, int cy, int move, int size)
{
    Window *w = win(E(t), h);
    if (!w) return;
    if (move) { w->x = x; w->y = y; }
    if (size && (cx != w->w || cy != w->h)) {
        emu_log(E(t), "Fenstergroesse %dx%d", cx, cy);
        w->w = cx;
        w->h = cy;
        send(t, h, 5, 0, ((uint32_t)cy << 16) | ((uint32_t)cx & 0xFFFF));
    }
}
API(u_SetWindowPos)
{
    uint32_t fl = arg(t, 6);
    resize(t, arg(t, 0), (int)arg(t, 2), (int)arg(t, 3), (int)arg(t, 4), (int)arg(t, 5), !(fl & 2), !(fl & 1));
    return 1;
}
API(u_MoveWindow)
{
    resize(t, arg(t, 0), (int)arg(t, 1), (int)arg(t, 2), (int)arg(t, 3), (int)arg(t, 4), 1, 1);
    return 1;
}
API(u_ShowWindow)
{
    Emu *e = E(t);
    Window *w = win(e, arg(t, 0));
    if (w && arg(t, 1) && !(w->style & 0x10000000u)) {
        w->style |= 0x10000000u;
        send(t, arg(t, 0), 6, 1, 0);           /* WM_ACTIVATE */
        w->dirty = 1;
    }
    return 0;
}
API(u_UpdateWindow)
{
    Window *w = win(E(t), arg(t, 0));
    if (w && w->dirty) send(t, arg(t, 0), WM_PAINT, 0, 0);
    return 1;
}
API(u_InvalidateRect)
{
    Emu *e = E(t);
    Window *w = win(e, arg(t, 0));
    SDL_LockMutex(e->obj_lock);
    if (w) w->dirty = 1;
    emu_signal(e);
    SDL_UnlockMutex(e->obj_lock);
    return 1;
}
static void write_rect(Emu *e, uint32_t p, int l, int tp, int r, int b)
{
    g_wr32(e, p, (uint32_t)l);
    g_wr32(e, p + 4, (uint32_t)tp);
    g_wr32(e, p + 8, (uint32_t)r);
    g_wr32(e, p + 12, (uint32_t)b);
}
API(u_GetClientRect)
{
    Window *w = win(E(t), arg(t, 0));
    if (!w) return 0;
    write_rect(E(t), arg(t, 1), 0, 0, w->w, w->h);
    return 1;
}
API(u_GetWindowRect)
{
    Window *w = win(E(t), arg(t, 0));
    if (!w) return 0;
    write_rect(E(t), arg(t, 1), w->x, w->y, w->x + w->w, w->y + w->h);
    return 1;
}
API(u_BeginPaint)
{
    Emu *e = E(t);
    Window *w = win(e, arg(t, 0));
    uint32_t ps = arg(t, 1), hdc = HDC_BASE + (arg(t, 0) - HWND_BASE);
    if (!w) return 0;
    memset(e->mem + ps, 0, 64);
    g_wr32(e, ps, hdc);
    write_rect(e, ps + 8, 0, 0, w->w, w->h);
    SDL_LockMutex(e->obj_lock);
    w->dirty = 0;
    SDL_UnlockMutex(e->obj_lock);
    return hdc;
}
API(u_EndPaint) { (void)t; return 1; }
API(u_GetDC) { return arg(t, 0) ? HDC_BASE + (arg(t, 0) - HWND_BASE) : HDC_BASE + MAX_WINDOWS; }
API(u_ReleaseDC) { (void)t; return 1; }
API(u_GetWindowTextLengthA)
{
    Window *w = win(E(t), arg(t, 0));
    return w ? (uint32_t)strlen(w->title) : 0;
}
API(u_GetWindowTextA)
{
    Window *w = win(E(t), arg(t, 0));
    if (!w || !arg(t, 2)) return 0;
    g_strcpy(E(t), arg(t, 1), w->title, arg(t, 2));
    return (uint32_t)strlen(gstr(E(t), arg(t, 1)));
}

API(u_SetTimer)
{
    Emu *e = E(t);
    int i, free_i = -1;
    SDL_LockMutex(e->obj_lock);
    for (i = 0; i < MAX_TIMERS; i++) {
        Timer *tm = &e->timers[i];
        if (tm->used && tm->hwnd == arg(t, 0) && tm->id == arg(t, 1)) break;
        if (!tm->used && free_i < 0) free_i = i;
    }
    if (i == MAX_TIMERS) i = free_i;
    if (i >= 0) {
        Timer *tm = &e->timers[i];
        tm->used = 1;
        tm->hwnd = arg(t, 0);
        tm->id = arg(t, 1);
        tm->interval = arg(t, 2) ? arg(t, 2) : 1;
        tm->next = SDL_GetTicks() + tm->interval;
        emu_signal(e);
    }
    SDL_UnlockMutex(e->obj_lock);
    return arg(t, 1) ? arg(t, 1) : 1;
}
API(u_KillTimer)
{
    Emu *e = E(t);
    int i;
    SDL_LockMutex(e->obj_lock);
    for (i = 0; i < MAX_TIMERS; i++)
        if (e->timers[i].used && e->timers[i].hwnd == arg(t, 0) && e->timers[i].id == arg(t, 1)) e->timers[i].used = 0;
    SDL_UnlockMutex(e->obj_lock);
    return 1;
}

API(u_GetAsyncKeyState) { return (E(t)->keys[arg(t, 0) & 0xFF] & 0x80) ? 0xFFFF8000u : 0; }
API(u_GetKeyState) { return (E(t)->keys[arg(t, 0) & 0xFF] & 0x80) ? 0xFFFF8000u : 0; }
API(u_GetCursorPos)
{
    g_wr32(E(t), arg(t, 0), (uint32_t)E(t)->mouse_x);
    g_wr32(E(t), arg(t, 0) + 4, (uint32_t)E(t)->mouse_y);
    return 1;
}
API(u_SetCapture) { uint32_t o = E(t)->capture; E(t)->capture = arg(t, 0); return o; }
API(u_ReleaseCapture) { E(t)->capture = 0; return 1; }
API(u_GetSystemMetrics)
{
    switch (arg(t, 0)) {
    case 0: return 1024;
    case 1: return 768;
    default: return 0;
    }
}
API(u_EnumDisplaySettingsA)
{
    Emu *e = E(t);
    uint32_t mode = arg(t, 1), p = arg(t, 2);
    if (mode != 0xFFFFFFFFu && mode != 0xFFFFFFFEu && mode > 0) return 0;
    memset(e->mem + p + 32, 0, 124 - 32);
    g_wr32(e, p + 104, 32);
    g_wr32(e, p + 108, 1024);
    g_wr32(e, p + 112, 768);
    g_wr32(e, p + 120, 60);
    g_wr32(e, p + 40, 0x5C0000);
    return 1;
}

/* Tastaturkuerzel aus der Ressource (RT_ACCELERATOR) */
API(u_LoadAcceleratorsA) { return emu_find_resource(E(t), arg(t, 1), 9); }
API(u_TranslateAcceleratorA)
{
    Emu *e = E(t);
    uint32_t ent = arg(t, 1), m = arg(t, 2), msg = g_rd32(e, m + 4), vk = g_rd32(e, m + 8), p, n, k;
    int shift = (e->keys[0x10] & 0x80) != 0, ctrl = (e->keys[0x11] & 0x80) != 0, alt = (e->keys[0x12] & 0x80) != 0;
    if (!ent || (msg != 0x100 && msg != 0x104)) return 0;
    p = EMU_IMAGE_BASE + g_rd32(e, ent);
    n = g_rd32(e, ent + 4) / 8;
    for (k = 0; k < n; k++, p += 8) {
        uint16_t fl = g_rd16(e, p), key = g_rd16(e, p + 2), cmd = g_rd16(e, p + 4);
        if (!(fl & 1) || key != vk) continue;
        if (((fl & 4) != 0) != shift || ((fl & 8) != 0) != ctrl || ((fl & 0x10) != 0) != alt) continue;
        send(t, g_rd32(e, m), 0x111, 0x10000u | cmd, 0);
        return 1;
    }
    return 0;
}

API(u_MessageBoxA)
{
    Emu *e = E(t);
    uint32_t type = arg(t, 3) & 0xF;
    emu_log(e, "MessageBox \"%s\": %s", arg(t, 2) ? gstr(e, arg(t, 2)) : "", arg(t, 1) ? gstr(e, arg(t, 1)) : "");
    return type == 3 || type == 4 ? 6 : 1;
}
API(u_DialogBoxParamA)
{
    emu_log(E(t), "DialogBoxParamA(%u) - nicht umgesetzt", arg(t, 1));
    return 2;
}
API(u_LoadStringA)
{
    Emu *e = E(t);
    uint32_t id = arg(t, 1), buf = arg(t, 2), max = arg(t, 3), ent, p, k, n;
    ent = emu_find_resource(e, id / 16 + 1, 6);
    if (!ent || !max) return 0;
    p = EMU_IMAGE_BASE + g_rd32(e, ent);
    for (k = 0; k < id % 16; k++) p += 2 + 2u * g_rd16(e, p);
    n = g_rd16(e, p);
    if (n >= max) n = max - 1;
    for (k = 0; k < n; k++) e->mem[buf + k] = (uint8_t)g_rd16(e, p + 2 + 2 * k);
    e->mem[buf + n] = 0;
    return n;
}

/* wsprintf: %[-][0][breite][l|h]d/i/u/x/X/c/s */
static uint32_t do_wsprintf(Emu *e, uint32_t buf, const char *fmt, uint32_t ap)
{
    char out[1100];
    size_t o = 0;
    while (*fmt && o < 1024) {
        char spec[16], tmp[300];
        int k = 0;
        if (*fmt != '%') {
            out[o++] = *fmt++;
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            out[o++] = *fmt++;
            continue;
        }
        spec[k++] = '%';
        while ((*fmt == '-' || *fmt == '0' || *fmt == '#') && k < 6) spec[k++] = *fmt++;
        while (*fmt >= '0' && *fmt <= '9' && k < 10) spec[k++] = *fmt++;
        if (*fmt == '.') {
            spec[k++] = *fmt++;
            while (*fmt >= '0' && *fmt <= '9' && k < 13) spec[k++] = *fmt++;
        }
        if (*fmt == 'l' || *fmt == 'h') fmt++;
        spec[k++] = *fmt == 'i' ? 'd' : *fmt;
        spec[k] = 0;
        switch (*fmt) {
        case 'd': case 'i': snprintf(tmp, sizeof tmp, spec, (int)g_rd32(e, ap)); ap += 4; break;
        case 'u': case 'x': case 'X': snprintf(tmp, sizeof tmp, spec, g_rd32(e, ap)); ap += 4; break;
        case 'c': snprintf(tmp, sizeof tmp, spec, (int)g_rd32(e, ap)); ap += 4; break;
        case 's': {
            uint32_t s = g_rd32(e, ap);
            ap += 4;
            snprintf(tmp, sizeof tmp, spec, s ? gstr(e, s) : "(null)");
            break;
        }
        default: tmp[0] = 0; break;
        }
        if (*fmt) fmt++;
        {
            size_t n = strlen(tmp);
            if (o + n > 1024) n = 1024 - o;
            memcpy(out + o, tmp, n);
            o += n;
        }
    }
    out[o] = 0;
    memcpy(e->mem + buf, out, o + 1);
    return (uint32_t)o;
}
API(u_wsprintfA) { return do_wsprintf(E(t), arg(t, 0), gstr(E(t), arg(t, 1)), t->cpu.r[ESP] + 12); }
API(u_wvsprintfA) { return do_wsprintf(E(t), arg(t, 0), gstr(E(t), arg(t, 1)), arg(t, 2)); }

/* Menues, Symbole, Zwischenablage: nur Platzhalter */
static uint32_t next_handle = 0x00080000u;
API(u_new_handle) { (void)t; return next_handle++; }
API(u_one) { (void)t; return 1; }
API(u_zero) { (void)t; return 0; }
/* ---- Menues: einfache Baumstruktur, damit das Spiel sie durchlaufen kann ---- */

#define MENU_BASE 0x000A0000u
#define MAX_MENUS 64
#define MAX_ITEMS 48
typedef struct MenuItem {
    uint32_t flags, id, sub;
    char text[64];
} MenuItem;
typedef struct Menu {
    int used, n;
    MenuItem it[MAX_ITEMS];
} Menu;
static Menu menus[MAX_MENUS];

static Menu *menu_of(uint32_t h)
{
    uint32_t i = h - MENU_BASE;
    return h >= MENU_BASE && i < MAX_MENUS && menus[i].used ? &menus[i] : NULL;
}
static uint32_t menu_new(void)
{
    int i;
    for (i = 1; i < MAX_MENUS && menus[i].used; i++) {}
    if (i == MAX_MENUS) return 0;
    memset(&menus[i], 0, sizeof menus[i]);
    menus[i].used = 1;
    return MENU_BASE + (uint32_t)i;
}
static MenuItem *menu_insert(uint32_t h, int pos)
{
    Menu *m = menu_of(h);
    int k;
    if (!m || m->n >= MAX_ITEMS) return NULL;
    if (pos < 0 || pos > m->n) pos = m->n;
    for (k = m->n; k > pos; k--) m->it[k] = m->it[k - 1];
    m->n++;
    memset(&m->it[pos], 0, sizeof m->it[pos]);
    return &m->it[pos];
}
static MenuItem *menu_find(uint32_t h, uint32_t id, int depth)
{
    Menu *m = menu_of(h);
    int k;
    if (!m || depth > 8) return NULL;
    for (k = 0; k < m->n; k++) {
        MenuItem *r;
        if (!m->it[k].sub && m->it[k].id == id) return &m->it[k];
        if (m->it[k].sub && (r = menu_find(m->it[k].sub, id, depth + 1)) != NULL) return r;
    }
    return NULL;
}

/* MENU-Ressource (Version 0) einlesen */
static uint32_t parse_menu(Emu *e, uint32_t *p, int depth)
{
    uint32_t h = menu_new();
    for (;;) {
        uint16_t fl = g_rd16(e, *p);
        uint16_t id = 0;
        MenuItem *it;
        int k = 0;
        *p += 2;
        if (!(fl & 0x10)) {
            id = g_rd16(e, *p);
            *p += 2;
        }
        it = menu_insert(h, -1);
        for (;;) {
            uint16_t c = g_rd16(e, *p);
            *p += 2;
            if (!c) break;
            if (it && k < 63) it->text[k++] = (char)(c < 256 ? c : '?');
        }
        if (it) {
            it->text[k] = 0;
            it->flags = fl & ~0x80u;
            it->id = id;
        }
        if ((fl & 0x10) && depth < 6) {
            uint32_t sub = parse_menu(e, p, depth + 1);
            if (it) it->sub = sub;
        }
        if (fl & 0x80) break;
    }
    return h;
}

API(u_LoadMenuA)
{
    Emu *e = E(t);
    uint32_t ent = emu_find_resource(e, arg(t, 1), 4), p;
    if (!ent) return menu_new();
    p = EMU_IMAGE_BASE + g_rd32(e, ent);
    p += 4 + g_rd16(e, p + 2);
    return parse_menu(e, &p, 0);
}
API(u_CreateMenu) { (void)t; return menu_new(); }
API(u_GetSubMenu)
{
    Menu *m = menu_of(arg(t, 0));
    int32_t pos = (int32_t)arg(t, 1);
    if (!m || pos < 0 || pos >= m->n) return 0;
    return m->it[pos].sub;
}
API(u_AppendMenuA)
{
    Emu *e = E(t);
    uint32_t fl = arg(t, 1);
    MenuItem *it = menu_insert(arg(t, 0), -1);
    if (!it) return 0;
    it->flags = fl;
    if (fl & 0x10) it->sub = arg(t, 2);
    else it->id = arg(t, 2);
    if (!(fl & 0x900) && arg(t, 3)) SDL_strlcpy(it->text, gstr(e, arg(t, 3)), sizeof it->text);
    return 1;
}
API(u_InsertMenuItemA)
{
    Emu *e = E(t);
    uint32_t mii = arg(t, 3), mask = g_rd32(e, mii + 4);
    int pos = -1;
    MenuItem *it;
    if (arg(t, 2)) pos = (int)arg(t, 1);
    else {
        Menu *m = menu_of(arg(t, 0));
        int k;
        for (k = 0; m && k < m->n; k++)
            if (m->it[k].id == arg(t, 1)) pos = k;
    }
    it = menu_insert(arg(t, 0), pos);
    if (!it) return 0;
    if (mask & 0x110) it->flags = g_rd32(e, mii + 8);
    if (mask & 1) it->flags |= g_rd32(e, mii + 12) & 8;
    if (mask & 2) it->id = g_rd32(e, mii + 16);
    if (mask & 4) it->sub = g_rd32(e, mii + 20);
    if ((mask & 0x50) && !(it->flags & 0x800) && g_rd32(e, mii + 36))
        SDL_strlcpy(it->text, gstr(e, g_rd32(e, mii + 36)), sizeof it->text);
    return 1;
}
API(u_CheckMenuItem)
{
    uint32_t fl = arg(t, 2), old;
    MenuItem *it = NULL;
    if (fl & 0x400) {
        Menu *m = menu_of(arg(t, 0));
        if (m && arg(t, 1) < (uint32_t)m->n) it = &m->it[arg(t, 1)];
    } else it = menu_find(arg(t, 0), arg(t, 1), 0);
    if (!it) return 0xFFFFFFFFu;
    old = it->flags & 8;
    it->flags = (it->flags & ~8u) | (fl & 8);
    return old;
}
API(u_SetMenu)
{
    Window *w = win(E(t), arg(t, 0));
    if (w) w->menu = arg(t, 1);
    return 1;
}
API(u_GetMenu)
{
    Window *w = win(E(t), arg(t, 0));
    return w ? w->menu : 0;
}
API(u_SetFocus) { (void)t; return 0; }
API(u_GetSysColorBrush) { return 0x00050000u | (arg(t, 0) & 0xFF); }

/* ---- GDI ---- */

API(g_GetStockObject) { return 0x00060000u | (arg(t, 0) & 0xFF); }
API(g_GetDeviceCaps)
{
    switch (arg(t, 1)) {
    case 8: return 1024;
    case 10: return 768;
    case 12: return 32;
    case 14: return 1;
    case 24: return 0xFFFFFFFFu;
    case 38: return 0x7E99;
    case 0x58: case 0x5A: return 96;
    default: return 0;
    }
}
API(g_CreatePalette)
{
    Emu *e = E(t);
    uint32_t lp = arg(t, 0), n = g_rd16(e, lp + 2), i;
    int k;
    for (k = 1; k < MAX_PAL && palettes[k].used; k++) {}
    if (k == MAX_PAL) return 0;
    palettes[k].used = 1;
    memset(palettes[k].rgb, 0, sizeof palettes[k].rgb);
    for (i = 0; i < n && i < 256; i++) {
        const uint8_t *pe = e->mem + lp + 4 + 4 * i;
        palettes[k].rgb[i] = (uint32_t)pe[0] << 16 | (uint32_t)pe[1] << 8 | pe[2];
    }
    return HPAL_BASE + (uint32_t)k;
}
API(g_SelectPalette)
{
    uint32_t dc = arg(t, 0) - HDC_BASE, old;
    if (dc > MAX_WINDOWS) return 0;
    old = dc_palette[dc];
    dc_palette[dc] = arg(t, 1);
    return old ? old : HPAL_BASE;
}
API(g_DeleteObject)
{
    uint32_t h = arg(t, 0);
    if (h > HPAL_BASE && h < HPAL_BASE + MAX_PAL) palettes[h - HPAL_BASE].used = 0;
    return 1;
}

API(g_StretchDIBits)
{
    Emu *e = E(t);
    uint32_t dc = arg(t, 0) - HDC_BASE;
    int xs = (int)arg(t, 5), ys = (int)arg(t, 6), ws = (int)arg(t, 7), hs = (int)arg(t, 8);
    uint32_t bits = arg(t, 9), bmi = arg(t, 10), usage = arg(t, 11);
    int bw = (int)g_rd32(e, bmi + 4), bh = (int)g_rd32(e, bmi + 8), bpp = g_rd16(e, bmi + 14);
    uint32_t hdr = g_rd32(e, bmi), ncol = g_rd32(e, bmi + 32), pal[256], hp;
    int topdown = bh < 0, stride, y, i;
    if (bh < 0) bh = -bh;
    if (bpp != 8 || bw <= 0) {
        emu_log(e, "StretchDIBits: %d Bit nicht unterstuetzt", bpp);
        return 0;
    }
    if (!ncol || ncol > 256) ncol = 256;
    memset(pal, 0, sizeof pal);
    hp = dc <= MAX_WINDOWS ? dc_palette[dc] : 0;
    for (i = 0; i < (int)ncol; i++) {
        if (usage == 1) {
            uint16_t idx = g_rd16(e, bmi + hdr + 2u * (uint32_t)i);
            if (hp > HPAL_BASE && hp < HPAL_BASE + MAX_PAL) pal[i] = palettes[hp - HPAL_BASE].rgb[idx & 0xFF];
        } else {
            const uint8_t *q = e->mem + bmi + hdr + 4u * (uint32_t)i;
            pal[i] = (uint32_t)q[2] << 16 | (uint32_t)q[1] << 8 | q[0];
        }
    }
    stride = (bw + 3) & ~3;
    if (xs < 0) xs = 0;
    if (ys < 0) ys = 0;
    if (xs + ws > bw) ws = bw - xs;
    if (ys + hs > bh) hs = bh - ys;
    if (ws > 640 - xs) ws = 640 - xs;
    if (hs > 480 - ys) hs = 480 - ys;
    if (ws <= 0 || hs <= 0) return 0;
    SDL_LockMutex(e->frame_lock);
    for (y = ys; y < ys + hs; y++) {
        int row = topdown ? y : bh - 1 - y;
        uint32_t src = bits + (uint32_t)(row * stride + xs);
        if (src + (uint32_t)ws > EMU_MEM_SIZE) break;
        memcpy(e->frame + y * 640 + xs, e->mem + src, (size_t)ws);
    }
    if (topdown && !xs && !ys && ws == 640 && hs >= 348) hle_frame(e, bits);
    memcpy(e->palette, pal, sizeof pal);
    e->frame_w = bw > 640 ? 640 : bw;
    e->frame_h = bh > 480 ? 480 : bh;
    e->frame_serial++;
    SDL_UnlockMutex(e->frame_lock);
    return (uint32_t)hs;
}

/* ---- kleinere DLLs ---- */

API(w_timeGetTime) { return emu_ticks(E(t)); }
API(w_waveOutGetDevCapsA)
{
    Emu *e = E(t);
    memset(e->mem + arg(t, 1), 0, arg(t, 2));
    g_strcpy(e, arg(t, 1) + 8, "Wave", 32);
    return 0;
}
API(s_ShellExecuteA)
{
    emu_log(E(t), "ShellExecuteA(%s) ignoriert", arg(t, 2) ? gstr(E(t), arg(t, 2)) : "");
    return 33;
}
API(s_SHGetFolderPathA)
{
    g_strcpy(E(t), arg(t, 4), "C:\\GAME\\Daten", 260);
    return 0;
}
API(v_GetFileVersionInfoSizeA) { if (arg(t, 1)) g_wr32(E(t), arg(t, 1), 0); return 0x100; }
API(v_GetFileVersionInfoA)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 3);
    memset(e->mem + p, 0, 0x100);
    g_wr32(e, p + 0x28, 0xFEEF04BDu);
    g_wr32(e, p + 0x2C, 0x00010000u);
    g_wr32(e, p + 0x30, 0x00050003u);           /* 5.3.2600.5512 */
    g_wr32(e, p + 0x34, 0x0A281588u);
    g_wr32(e, p + 0x38, 0x00050003u);
    g_wr32(e, p + 0x3C, 0x0A281588u);
    return 1;
}
API(v_VerQueryValueA)
{
    Emu *e = E(t);
    const char *sub = gstr(e, arg(t, 1));
    if (strcmp(sub, "\\")) return 0;
    g_wr32(e, arg(t, 2), arg(t, 0) + 0x28);
    g_wr32(e, arg(t, 3), 52);
    return 1;
}
API(o_CoCreateInstance) { (void)t; return 0x80040154u; }

const ApiDef api_user32[] = {
    {"CloseClipboard", 0, u_one}, {"SetClipboardData", 2, u_zero}, {"GetWindowTextA", 3, u_GetWindowTextA},
    {"EmptyClipboard", 0, u_one}, {"OpenClipboard", 1, u_zero}, {"GetWindowTextLengthA", 1, u_GetWindowTextLengthA},
    {"LoadStringA", 4, u_LoadStringA}, {"GetDlgItem", 2, u_zero}, {"EnumDisplaySettingsA", 3, u_EnumDisplaySettingsA},
    {"GetWindowRect", 2, u_GetWindowRect}, {"GetKeyState", 1, u_GetKeyState}, {"SendDlgItemMessageA", 5, u_zero},
    {"wvsprintfA", 3, u_wvsprintfA}, {"LoadAcceleratorsA", 2, u_LoadAcceleratorsA}, {"PeekMessageA", 5, u_PeekMessageA},
    {"GetMessageA", 4, u_GetMessageA}, {"TranslateAcceleratorA", 3, u_TranslateAcceleratorA},
    {"TranslateMessage", 1, u_TranslateMessage}, {"DispatchMessageA", 1, u_DispatchMessageA},
    {"CreateWindowExA", 12, u_CreateWindowExA}, {"LoadCursorA", 2, u_new_handle},
    {"DialogBoxParamA", 5, u_DialogBoxParamA}, {"EndDialog", 2, u_one}, {"PostMessageA", 4, u_PostMessageA},
    {"SendMessageA", 4, u_SendMessageA}, {"InvalidateRect", 3, u_InvalidateRect},
    {"RegisterClassExA", 1, u_RegisterClassExA}, {"SetWindowLongA", 3, u_SetWindowLongA}, {"GetDC", 1, u_GetDC},
    {"ReleaseDC", 2, u_ReleaseDC}, {"SetFocus", 1, u_SetFocus}, {"GetWindowLongA", 2, u_GetWindowLongA},
    {"SetTimer", 4, u_SetTimer}, {"KillTimer", 2, u_KillTimer}, {"EndPaint", 2, u_EndPaint},
    {"BeginPaint", 2, u_BeginPaint}, {"GetClientRect", 2, u_GetClientRect}, {"SetWindowPos", 7, u_SetWindowPos},
    {"DestroyIcon", 1, u_one}, {"InsertMenuItemA", 4, u_InsertMenuItemA}, {"PostQuitMessage", 1, u_PostQuitMessage},
    {"FillRect", 3, u_one}, {"GetAsyncKeyState", 1, u_GetAsyncKeyState}, {"SetCapture", 1, u_SetCapture},
    {"ReleaseCapture", 0, u_ReleaseCapture}, {"IsIconic", 1, u_zero}, {"UpdateWindow", 1, u_UpdateWindow},
    {"MessageBoxA", 4, u_MessageBoxA}, {"LoadImageA", 6, u_new_handle}, {"DrawMenuBar", 1, u_one},
    {"DefWindowProcA", 4, u_DefWindowProcA}, {"GetSysColorBrush", 1, u_GetSysColorBrush}, {"SetMenuInfo", 2, u_one},
    {"GetMenu", 1, u_GetMenu}, {"MoveWindow", 6, u_MoveWindow}, {"CheckMenuItem", 3, u_CheckMenuItem},
    {"GetSystemMetrics", 1, u_GetSystemMetrics}, {"LoadMenuA", 2, u_LoadMenuA}, {"GetSubMenu", 2, u_GetSubMenu},
    {"CreateMenu", 0, u_CreateMenu}, {"wsprintfA", -1, u_wsprintfA}, {"AppendMenuA", 4, u_AppendMenuA},
    {"SetMenu", 2, u_SetMenu}, {"CreatePopupMenu", 0, u_CreateMenu}, {"GetCursorPos", 1, u_GetCursorPos},
    {"SetForegroundWindow", 1, u_one}, {"TrackPopupMenu", 7, u_zero}, {"ShowWindow", 2, u_ShowWindow},
    {"DestroyMenu", 1, u_one}, {"GetSystemMenu", 2, u_CreateMenu},
    {NULL, 0, NULL},
};

const ApiDef api_gdi32[] = {
    {"UpdateColors", 1, u_one}, {"GetStockObject", 1, g_GetStockObject}, {"GetDeviceCaps", 2, g_GetDeviceCaps},
    {"CreateFontA", 14, u_new_handle}, {"RealizePalette", 1, u_zero}, {"SelectPalette", 3, g_SelectPalette},
    {"StretchDIBits", 13, g_StretchDIBits}, {"CreatePalette", 1, g_CreatePalette}, {"DeleteObject", 1, g_DeleteObject},
    {NULL, 0, NULL},
};

const ApiDef api_shell32[] = {
    {"Shell_NotifyIconA", 2, u_one}, {"ShellExecuteA", 6, s_ShellExecuteA},
    {"SHGetFolderPathA", 5, s_SHGetFolderPathA}, {NULL, 0, NULL},
};
const ApiDef api_winmm[] = {
    {"timeGetTime", 0, w_timeGetTime}, {"waveOutGetDevCapsA", 3, w_waveOutGetDevCapsA}, {NULL, 0, NULL},
};
const ApiDef api_version[] = {
    {"VerQueryValueA", 4, v_VerQueryValueA}, {"GetFileVersionInfoSizeA", 2, v_GetFileVersionInfoSizeA},
    {"GetFileVersionInfoA", 4, v_GetFileVersionInfoA}, {NULL, 0, NULL},
};
const ApiDef api_ole32[] = {
    {"CoInitialize", 1, u_zero}, {"CoUninitialize", 0, u_zero}, {"CoCreateInstance", 5, o_CoCreateInstance},
    {NULL, 0, NULL},
};
const ApiDef api_comctl32[] = {
    {"#17", 0, u_zero}, {"InitCommonControls", 0, u_zero}, {NULL, 0, NULL},
};

/* Schnellspeichern: Fensterklassen, Paletten, DC-Paletten, Menues */
void user_snap(Snap *s)
{
    snap_io(s, classes, sizeof classes);
    snap_io(s, &nclasses, sizeof nclasses);
    snap_io(s, palettes, sizeof palettes);
    snap_io(s, dc_palette, sizeof dc_palette);
    snap_io(s, &next_handle, sizeof next_handle);
    snap_io(s, menus, sizeof menus);
}

/* Maus aus dem Frontend: Position in Bildpixeln (frame_w x frame_h).
 * Das Spiel rechnet Fensterkoordinaten mit Bild = Fenster * 640 / Breite
 * zurueck (0x4011b0); hier die Umkehrung, aufgerundet, damit dieselbe
 * Bildposition herauskommt. button: -1 nur bewegen, 1 links druecken,
 * 0 links loslassen. */
void user_mouse(Emu *e, int ix, int iy, int button)
{
    uint32_t hwnd, lp, wp;
    Window *w;
    int cx, cy, fw, fh;
    SDL_LockMutex(e->obj_lock);
    hwnd = user_main_window(e);
    if (!hwnd) {
        SDL_UnlockMutex(e->obj_lock);
        return;
    }
    w = &e->windows[hwnd & 0xFF];
    fw = e->frame_w > 0 ? e->frame_w : 640;
    fh = e->frame_h > 0 ? e->frame_h : 348;
    if (ix < 0) ix = 0;
    if (iy < 0) iy = 0;
    if (ix >= fw) ix = fw - 1;
    if (iy >= fh) iy = fh - 1;
    cx = w->w > 0 ? (ix * w->w + fw - 1) / fw : ix;
    cy = w->h > 0 ? (iy * w->h + fh - 1) / fh : iy;
    e->mouse_x = w->x + cx;
    e->mouse_y = w->y + cy;
    if (button == 1) e->keys[1] |= 0x80;
    if (button == 0) e->keys[1] &= 0x7F;
    wp = (e->keys[1] & 0x80) ? 1u : 0u;
    lp = ((uint32_t)cy << 16) | (uint32_t)cx;
    user_post(e, hwnd, 0x200, wp, lp);
    if (button == 1) user_post(e, hwnd, 0x201, 1, lp);
    if (button == 0) user_post(e, hwnd, 0x202, 0, lp);
    SDL_UnlockMutex(e->obj_lock);
}

/* Text aus dem Frontend (UTF-8, z. B. PS5-Bildschirmtastatur): jedes Zeichen
 * als WM_CHAR im Windows-1252-Zeichensatz, wie es eine Tastatur liefern
 * wuerde. Zeichen ausserhalb von Latin-1 entfallen. */
void user_text(Emu *e, const char *utf8)
{
    const unsigned char *p = (const unsigned char *)utf8;
    uint32_t hwnd;
    SDL_LockMutex(e->obj_lock);
    hwnd = user_main_window(e);
    while (hwnd && *p) {
        uint32_t c = *p++;
        if (c >= 0xC0 && c < 0xE0 && (*p & 0xC0) == 0x80) c = ((c & 0x1F) << 6) | (*p++ & 0x3F);
        else if (c >= 0x80) {
            while ((*p & 0xC0) == 0x80) p++;    /* laengere Folgen ueberspringen */
            continue;
        }
        if (c < 0x20 || c > 0xFF) continue;
        user_post(e, hwnd, 0x102, c, 1);
    }
    SDL_UnlockMutex(e->obj_lock);
}
