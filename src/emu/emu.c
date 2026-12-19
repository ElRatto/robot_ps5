/* Lader, Speicher, Threads und Thunk-Verteilung der Win32-Nachbildung. */
#include "emu.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- Protokoll ---- */

void emu_log(Emu *e, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    if (e && e->log) {
        va_start(ap, fmt);
        vfprintf(e->log, fmt, ap);
        va_end(ap);
        fputc('\n', e->log);
        fflush(e->log);
    }
}

/* ---- Gastspeicher ---- */

uint32_t g_rd32(Emu *e, uint32_t a)
{
    uint32_t v;
    if (a >= EMU_MEM_SIZE - 3) return 0;
    memcpy(&v, e->mem + a, 4);
    return v;
}
void g_wr32(Emu *e, uint32_t a, uint32_t v)
{
    if (a >= EMU_MEM_SIZE - 3) return;
    memcpy(e->mem + a, &v, 4);
}
uint16_t g_rd16(Emu *e, uint32_t a)
{
    uint16_t v;
    if (a >= EMU_MEM_SIZE - 1) return 0;
    memcpy(&v, e->mem + a, 2);
    return v;
}
void g_wr16(Emu *e, uint32_t a, uint16_t v)
{
    if (a >= EMU_MEM_SIZE - 1) return;
    memcpy(e->mem + a, &v, 2);
}
void g_strcpy(Emu *e, uint32_t dst, const char *src, uint32_t max)
{
    uint32_t n = (uint32_t)strlen(src);
    if (!dst || !max) return;
    if (n >= max) n = max - 1;
    memcpy(e->mem + dst, src, n);
    e->mem[dst + n] = 0;
}

uint32_t emu_low_alloc(Emu *e, uint32_t size)
{
    uint32_t a = (e->low_next + 15) & ~15u;
    if (a + size > EMU_IMAGE_BASE) {
        emu_log(e, "low_alloc: kein Platz");
        return 0;
    }
    e->low_next = a + size;
    memset(e->mem + a, 0, size);
    return a;
}

/* Freiliste: sortierte Bereiche [start, start+len) */
static void free_insert(Emu *e, uint32_t start, uint32_t len)
{
    int i = 0, j;
    while (i < e->nfree && e->free_start[i] < start) i++;
    /* mit Vorgaenger verschmelzen */
    if (i > 0 && e->free_start[i - 1] + e->free_len[i - 1] == start) {
        e->free_len[i - 1] += len;
        if (i < e->nfree && start + len == e->free_start[i]) {
            e->free_len[i - 1] += e->free_len[i];
            for (j = i; j < e->nfree - 1; j++) {
                e->free_start[j] = e->free_start[j + 1];
                e->free_len[j] = e->free_len[j + 1];
            }
            e->nfree--;
        }
        return;
    }
    if (i < e->nfree && start + len == e->free_start[i]) {
        e->free_start[i] = start;
        e->free_len[i] += len;
        return;
    }
    if (e->nfree >= 4096) {
        emu_log(e, "Freiliste voll, Speicher geht verloren");
        return;
    }
    for (j = e->nfree; j > i; j--) {
        e->free_start[j] = e->free_start[j - 1];
        e->free_len[j] = e->free_len[j - 1];
    }
    e->free_start[i] = start;
    e->free_len[i] = len;
    e->nfree++;
}

#define HDR_MAGIC 0x4D454D45u

static uint32_t alloc_aligned(Emu *e, uint32_t size, uint32_t align)
{
    uint32_t need = ((size + 15) & ~15u) + 16 + (align > 16 ? align : 0);
    int i, j;
    if (size > EMU_HEAP_END - EMU_HEAP_BASE) return 0;
    for (i = 0; i < e->nfree; i++) {
        if (e->free_len[i] >= need) {
            uint32_t start = e->free_start[i], user;
            e->free_start[i] += need;
            e->free_len[i] -= need;
            if (!e->free_len[i]) {
                for (j = i; j < e->nfree - 1; j++) {
                    e->free_start[j] = e->free_start[j + 1];
                    e->free_len[j] = e->free_len[j + 1];
                }
                e->nfree--;
            }
            user = start + 16;
            if (align > 16) user = (user + align - 1) & ~(align - 1);
            memset(e->mem + start, 0, need);
            g_wr32(e, user - 16, start);
            g_wr32(e, user - 12, need);
            g_wr32(e, user - 8, size);
            g_wr32(e, user - 4, HDR_MAGIC);
            return user;
        }
    }
    emu_log(e, "Gastspeicher erschoepft (%u Bytes)", size);
    return 0;
}

uint32_t emu_alloc(Emu *e, uint32_t size)
{
    return alloc_aligned(e, size ? size : 1, 16);
}

uint32_t emu_alloc_page(Emu *e, uint32_t size)
{
    return alloc_aligned(e, size ? size : 1, 0x10000);
}

uint32_t emu_alloc_size(Emu *e, uint32_t addr)
{
    if (addr < EMU_HEAP_BASE + 16 || addr >= EMU_HEAP_END) return 0;
    if (g_rd32(e, addr - 4) != HDR_MAGIC) return 0;
    return g_rd32(e, addr - 8);
}

void emu_free(Emu *e, uint32_t addr)
{
    uint32_t start, len;
    if (!emu_alloc_size(e, addr) && g_rd32(e, addr - 4) != HDR_MAGIC) return;
    start = g_rd32(e, addr - 16);
    len = g_rd32(e, addr - 12);
    g_wr32(e, addr - 4, 0);
    free_insert(e, start, len);
}

/* ---- Handles ---- */

uint32_t emu_new_handle(Emu *e, int type)
{
    int i;
    for (i = 1; i < MAX_HANDLES; i++) {
        if (e->handles[i].type == OBJ_FREE) {
            memset(&e->handles[i], 0, sizeof e->handles[i]);
            e->handles[i].type = type;
            return 0x1000u + (uint32_t)i * 4;
        }
    }
    emu_log(e, "keine freien Handles");
    return 0;
}

Handle *emu_handle(Emu *e, uint32_t h)
{
    uint32_t i;
    if (h < 0x1000 || ((h - 0x1000) & 3)) return NULL;
    i = (h - 0x1000) / 4;
    if (i == 0 || i >= MAX_HANDLES || e->handles[i].type == OBJ_FREE) return NULL;
    return &e->handles[i];
}

/* ---- Staffelstab ---- */

void emu_baton_lock(Emu *e)
{
    uint32_t my;
    SDL_LockMutex(e->baton_m);
    my = e->baton_next++;
    while (e->baton_serving != my) SDL_CondWait(e->baton_c, e->baton_m);
    SDL_UnlockMutex(e->baton_m);
}

void emu_baton_unlock(Emu *e)
{
    SDL_LockMutex(e->baton_m);
    e->baton_serving++;
    SDL_CondBroadcast(e->baton_c);
    SDL_UnlockMutex(e->baton_m);
}

static int baton_contended(Emu *e)
{
    int r;
    SDL_LockMutex(e->baton_m);
    r = e->baton_next != e->baton_serving + 1;
    SDL_UnlockMutex(e->baton_m);
    return r;
}

void emu_signal(Emu *e)
{
    e->obj_gen++;
    SDL_CondBroadcast(e->obj_cond);
}

/* Wartet auf Kernel-Objekte; Staffelstab wird gehalten und zwischendurch abgegeben.
 * Liefert den Index (WAIT_OBJECT_0 + i) oder 0x102 bei Zeitablauf. */
int emu_wait(Thread *t, int n, const uint32_t *hs, int all, uint32_t timeout_ms)
{
    Emu *e = t->emu;
    uint32_t deadline = SDL_GetTicks() + timeout_ms;
    t->prio = 0;
    for (;;) {
        int i, ok = 0, idx = -1;
        uint32_t g, now;
        SDL_LockMutex(e->obj_lock);
        for (i = 0; i < n; i++) {
            Handle *h = emu_handle(e, hs[i]);
            int sig = 0;
            if (!h) sig = 1;
            else if (h->type == OBJ_EVENT) sig = h->signaled;
            else if (h->type == OBJ_THREAD) sig = h->thread ? h->thread->finished : 1;
            else sig = 1;
            if (sig) {
                ok++;
                if (idx < 0) idx = i;
            }
        }
        if ((all && ok == n) || (!all && ok > 0)) {
            for (i = 0; i < n; i++) {
                Handle *h = emu_handle(e, hs[i]);
                if (h && h->type == OBJ_EVENT && (all || i == idx)) {
                    if (h->audio) t->prio = 1;
                    if (!h->manual) h->signaled = 0;
                }
            }
            SDL_UnlockMutex(e->obj_lock);
            return all ? 0 : idx;
        }
        g = e->obj_gen;
        now = SDL_GetTicks();
        if (timeout_ms == 0 || (timeout_ms != 0xFFFFFFFFu && (int32_t)(deadline - now) <= 0) || e->exiting) {
            SDL_UnlockMutex(e->obj_lock);
            return 0x102;
        }
        emu_baton_unlock(e);
        while (e->obj_gen == g && !e->exiting) {
            uint32_t wait = 100;
            if (timeout_ms != 0xFFFFFFFFu) {
                int32_t rest = (int32_t)(deadline - SDL_GetTicks());
                if (rest <= 0) break;
                if ((uint32_t)rest < wait) wait = (uint32_t)rest;
            }
            SDL_CondWaitTimeout(e->obj_cond, e->obj_lock, wait);
        }
        SDL_UnlockMutex(e->obj_lock);
        emu_baton_lock(e);
        if (t->abort_api) return 0;
    }
}

/* ---- Thunks ---- */

static const struct { const char *dll; const ApiDef *tab; } DLLS[] = {
    {"KERNEL32.DLL", api_kernel32}, {"USER32.DLL", api_user32}, {"GDI32.DLL", api_gdi32},
    {"ADVAPI32.DLL", api_advapi32}, {"SHELL32.DLL", api_shell32}, {"WINMM.DLL", api_winmm},
    {"DDRAW.DLL", api_ddraw}, {"DSOUND.DLL", api_dsound}, {"VERSION.DLL", api_version},
    {"OLE32.DLL", api_ole32}, {"COMCTL32.DLL", api_comctl32}, {"COM", api_com},
};

static int stricmp_(const char *a, const char *b)
{
    while (*a && *b) {
        int d = toupper((unsigned char)*a) - toupper((unsigned char)*b);
        if (d) return d;
        a++;
        b++;
    }
    return toupper((unsigned char)*a) - toupper((unsigned char)*b);
}

uint32_t emu_thunk_for(Emu *e, const char *dll, const char *name)
{
    const ApiDef *def = NULL;
    size_t k;
    int i;
    for (i = 0; i < e->nthunks; i++)
        if (!stricmp_(e->thunks[i].dll, dll) && !strcmp(e->thunks[i].name, name))
            return CPU_THUNK_BASE + (uint32_t)i * 4;
    for (k = 0; k < sizeof DLLS / sizeof DLLS[0]; k++) {
        if (!stricmp_(DLLS[k].dll, dll)) {
            const ApiDef *d;
            for (d = DLLS[k].tab; d->name; d++)
                if (!strcmp(d->name, name)) def = d;
        }
    }
    if (e->nthunks >= (int)(sizeof e->thunks / sizeof e->thunks[0])) return 0;
    i = e->nthunks++;
    e->thunks[i].dll = SDL_strdup(dll);
    e->thunks[i].name = SDL_strdup(name);
    e->thunks[i].def = def;
    return CPU_THUNK_BASE + (uint32_t)i * 4;
}

static void dump_cpu(Emu *e, Cpu *c, const char *why)
{
    int k;
    emu_log(e, "%s bei EIP=%08X (Befehl ab %08X), Fehleradresse %08X", why, c->eip, c->start_eip, c->fault_addr);
    emu_log(e, "EAX=%08X ECX=%08X EDX=%08X EBX=%08X ESP=%08X EBP=%08X ESI=%08X EDI=%08X",
            c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7]);
    if (c->start_eip < EMU_MEM_SIZE - 16) {
        char buf[80];
        int p = 0;
        for (k = 0; k < 12; k++) p += snprintf(buf + p, sizeof buf - (size_t)p, "%02X ", e->mem[c->start_eip + (uint32_t)k]);
        emu_log(e, "Bytes: %s", buf);
    }
    for (k = 0; k < 8; k++) emu_log(e, "  [ESP+%02X] %08X", k * 4, g_rd32(e, c->r[ESP] + (uint32_t)k * 4));
}

static void dispatch(Thread *t)
{
    Emu *e = t->emu;
    Cpu *c = &t->cpu;
    uint32_t idx = (c->eip - CPU_THUNK_BASE) / 4, ret, res;
    const ApiThunk *th;
    if (idx >= (uint32_t)e->nthunks) {
        dump_cpu(e, c, "Sprung ins Leere");
        e->exiting = 1;
        return;
    }
    th = &e->thunks[idx];
    if (!th->def) {
        emu_log(e, "FEHLT: %s!%s (Ruecksprung %08X)", th->dll, th->name, g_rd32(e, c->r[ESP]));
        e->exiting = 1;
        return;
    }
    if (e->trace) emu_log(e, "[%u] %s(%08X, %08X, %08X, %08X)", t->id, th->name, arg(t, 0), arg(t, 1), arg(t, 2), arg(t, 3));
    {
        int prev = t->in_api;
        t->in_api = 1;
        res = th->def->fn(t);
        t->in_api = prev;
    }
    if (t->abort_api) {
        /* Schnellladen: Register stammen aus dem Abbild, nicht anfassen */
        t->abort_api = 0;
        return;
    }
    ret = cpu_pop(c);
    if (th->def->nargs > 0) c->r[ESP] += 4u * (uint32_t)th->def->nargs;
    c->r[EAX] = res;
    c->eip = ret;
}

/* Laesst den Gast laufen, bis er zu CPU_RETURN_MAGIC zurueckkehrt */
static void run(Thread *t)
{
    Emu *e = t->emu;
    while (!e->exiting) {
        int r = cpu_run(&t->cpu, 50000);
        if (r == CPU_STOP_NONE) {
            /* Der Musik-Thread des Spiels erzeugt den Ton in Software; abwechselnd
             * mit dem Hauptthread kaeme er auf langsamen Rechnern (PS5) nicht
             * rechtzeitig nach. Nach einer Ton-Benachrichtigung rechnet er daher
             * ohne Abgabe durch, bis er wieder wartet. */
            if (!t->prio && baton_contended(e)) {
                emu_baton_unlock(e);
                emu_baton_lock(e);
            }
            continue;
        }
        if (r == CPU_STOP_THUNK) {
            dispatch(t);
            continue;
        }
        if (r == CPU_STOP_HOOK) {
            if (!hle_run(t)) {
                /* Annahmen verletzt: diesen Befehl normal ausfuehren (unter dem
                 * Staffelstab laeuft nur dieser Thread) */
                uint32_t h = cpu_hook_addr, h2 = cpu_hook_addr2;
                cpu_hook_addr = cpu_hook_addr2 = 0;
                cpu_run(&t->cpu, 1);
                cpu_hook_addr = h;
                cpu_hook_addr2 = h2;
            }
            continue;
        }
        if (r == CPU_STOP_RETURN) return;
        dump_cpu(e, &t->cpu, r == CPU_STOP_FAULT ? "Speicherfehler" : r == CPU_STOP_UNDEF ? "Unbekannter Befehl"
                              : r == CPU_STOP_DIV0 ? "Division durch 0" : "Abbruch");
        e->exiting = 1;
        e->exit_code = 3;
    }
}

uint32_t emu_call(Thread *t, uint32_t addr, int nargs, const uint32_t *args)
{
    Cpu *c = &t->cpu;
    uint32_t save[8], eip = c->eip, res;
    int i;
    memcpy(save, c->r, sizeof save);
    for (i = nargs - 1; i >= 0; i--) cpu_push(c, args[i]);
    cpu_push(c, CPU_RETURN_MAGIC);
    c->eip = addr;
    t->depth++;
    run(t);
    t->depth--;
    res = c->r[EAX];
    memcpy(c->r, save, sizeof save);
    c->eip = eip;
    return res;
}

/* ---- Threads ---- */

static int thread_main(void *p)
{
    Thread *t = (Thread *)p;
    Emu *e = t->emu;
    emu_baton_lock(e);
    if (!e->exiting) {
        uint32_t a = t->param;
        t->exit_code = emu_call(t, t->start, t->index == 0 ? 0 : 1, &a);
    }
    SDL_LockMutex(e->obj_lock);
    t->finished = 1;
    emu_signal(e);
    SDL_UnlockMutex(e->obj_lock);
    if (t->index == 0) e->exiting = 1;
    emu_baton_unlock(e);
    return 0;
}

Thread *emu_create_thread(Emu *e, uint32_t start, uint32_t param, uint32_t *tid)
{
    Thread *t;
    int i;
    uint32_t stack_top;
    for (i = 0; i < MAX_THREADS && e->threads[i]; i++) {}
    if (i == MAX_THREADS) return NULL;
    t = (Thread *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->emu = e;
    t->index = i;
    t->id = e->next_tid += 4;
    t->start = start;
    t->param = param;
    stack_top = e->stack_next;
    e->stack_next -= EMU_STACK_SIZE + 0x10000;
    t->teb = emu_low_alloc(e, 0x1000);
    g_wr32(e, t->teb + 0x00, 0xFFFFFFFFu);          /* SEH-Kette */
    g_wr32(e, t->teb + 0x04, stack_top);
    g_wr32(e, t->teb + 0x08, stack_top - EMU_STACK_SIZE);
    g_wr32(e, t->teb + 0x18, t->teb);
    g_wr32(e, t->teb + 0x20, 0x100);                /* Prozess-ID */
    g_wr32(e, t->teb + 0x24, t->id);
    cpu_init(&t->cpu, e->mem, EMU_MEM_SIZE);
    t->cpu.r[ESP] = stack_top - 16;
    t->cpu.seg_base[SEG_FS] = t->teb;
    t->cpu.user = t;
    t->handle = emu_new_handle(e, OBJ_THREAD);
    emu_handle(e, t->handle)->thread = t;
    e->threads[i] = t;
    if (tid) *tid = t->id;
    t->host = SDL_CreateThread(thread_main, "gast", t);
    return t;
}

/* ---- Ressourcen ---- */

static int res_name_eq(Emu *e, uint32_t ustr, const char *name)
{
    uint16_t n = g_rd16(e, ustr), k;
    if (strlen(name) != n) return 0;
    for (k = 0; k < n; k++)
        if (toupper(g_rd16(e, ustr + 2 + 2u * k) & 0xFF) != toupper((unsigned char)name[k])) return 0;
    return 1;
}

static uint32_t res_lookup(Emu *e, uint32_t dir, uint32_t key)
{
    uint32_t base = EMU_IMAGE_BASE + e->resource_rva;
    uint16_t nnamed = g_rd16(e, dir + 12), nid = g_rd16(e, dir + 14);
    uint32_t i, ent = dir + 16;
    const char *s = NULL;
    char tmp[64];
    if (key >= 0x10000 && key != 0xFFFFFFFFu) {
        s = gstr(e, key);
        if (s[0] == '#') key = (uint32_t)atoi(s + 1), s = NULL;
        else {
            SDL_strlcpy(tmp, s, sizeof tmp);
            s = tmp;
        }
    }
    for (i = 0; i < (uint32_t)nnamed + nid; i++, ent += 8) {
        uint32_t nm = g_rd32(e, ent), off = g_rd32(e, ent + 4);
        int hit;
        if (key == 0xFFFFFFFFu) hit = 1;             /* erster Eintrag */
        else if (s) hit = (nm & 0x80000000u) && res_name_eq(e, base + (nm & 0x7FFFFFFFu), s);
        else hit = !(nm & 0x80000000u) && nm == key;
        if (hit) return (off & 0x80000000u) ? (base + (off & 0x7FFFFFFFu)) | 1u : base + off;
    }
    return 0;
}

uint32_t emu_find_resource(Emu *e, uint32_t name, uint32_t type)
{
    uint32_t root = EMU_IMAGE_BASE + e->resource_rva, d;
    if (!e->resource_rva) return 0;
    d = res_lookup(e, root, type);
    if (!(d & 1)) return 0;
    d = res_lookup(e, d & ~1u, name);
    if (!(d & 1)) return 0;
    d = res_lookup(e, d & ~1u, 0xFFFFFFFFu);
    if (!d || (d & 1)) return 0;
    return d;
}

/* ---- Pfade ---- */

void emu_host_path(Emu *e, const char *guest, char *out, size_t outsz)
{
    const char *p = guest;
    char rel[512];
    size_t i;
    const char *base;
    if (p[0] && p[1] == ':') p += 2;
    while (*p == '\\' || *p == '/') p++;
    if (!SDL_strncasecmp(p, "GAME\\", 5) || !SDL_strncasecmp(p, "GAME/", 5)) p += 5;
    base = strrchr(e->exe_path, '/');
    if (!base) base = strrchr(e->exe_path, '\\');
    base = base ? base + 1 : e->exe_path;
    if (!SDL_strcasecmp(p, base) || !SDL_strcasecmp(p, "GameOfRobot.exe")) {
        SDL_strlcpy(out, e->exe_path, outsz);
        return;
    }
    SDL_strlcpy(rel, p, sizeof rel);
    for (i = 0; rel[i]; i++)
        if (rel[i] == '\\') rel[i] = '/';
    snprintf(out, outsz, "%s/%s", e->data_dir, rel);
}

/* ---- Laden ---- */

static uint32_t rd32le(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16le(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static int load_pe(Emu *e)
{
    FILE *f = fopen(e->exe_path, "rb");
    long sz;
    uint8_t *d;
    uint32_t pe, nsec, osz, opt, imgsz, hdrsz, i, imp;
    if (!f) {
        emu_log(e, "EXE nicht lesbar: %s", e->exe_path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    d = (uint8_t *)malloc((size_t)sz);
    if (!d || fread(d, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(d);
        return 0;
    }
    fclose(f);
    pe = rd32le(d + 0x3C);
    if (memcmp(d + pe, "PE\0\0", 4) || rd32le(d + pe + 24 + 28) != EMU_IMAGE_BASE) {
        emu_log(e, "keine passende PE32-Datei");
        free(d);
        return 0;
    }
    nsec = rd16le(d + pe + 6);
    osz = rd16le(d + pe + 20);
    opt = pe + 24;
    imgsz = rd32le(d + opt + 56);
    hdrsz = rd32le(d + opt + 60);
    memcpy(e->mem + EMU_IMAGE_BASE, d, hdrsz);
    for (i = 0; i < nsec; i++) {
        const uint8_t *s = d + opt + osz + 40 * i;
        uint32_t va = rd32le(s + 12), rs = rd32le(s + 16), ra = rd32le(s + 20);
        if (ra + rs > (uint32_t)sz) rs = (uint32_t)sz - ra;
        memcpy(e->mem + EMU_IMAGE_BASE + va, d + ra, rs);
    }
    e->resource_rva = rd32le(d + opt + 96 + 2 * 8);
    e->resource_size = rd32le(d + opt + 96 + 2 * 8 + 4);
    /* Importe */
    imp = rd32le(d + opt + 96 + 8);
    for (i = EMU_IMAGE_BASE + imp; g_rd32(e, i + 12); i += 20) {
        const char *dll = gstr(e, EMU_IMAGE_BASE + g_rd32(e, i + 12));
        uint32_t oft = g_rd32(e, i), ft = g_rd32(e, i + 16), k;
        for (k = 0;; k++) {
            uint32_t v = g_rd32(e, EMU_IMAGE_BASE + (oft ? oft : ft) + 4 * k), th;
            char nm[64];
            if (!v) break;
            if (v & 0x80000000u) snprintf(nm, sizeof nm, "#%u", v & 0xFFFF);
            else SDL_strlcpy(nm, gstr(e, EMU_IMAGE_BASE + v + 2), sizeof nm);
            th = emu_thunk_for(e, dll, nm);
            g_wr32(e, EMU_IMAGE_BASE + ft + 4 * k, th);
        }
    }
    e->entry = rd32le(d + opt + 16) + EMU_IMAGE_BASE;
    {
        /* MSVC-__ftol suchen (siehe cpu_ftol_addr) */
        static const uint8_t ftol[] = {0x55, 0x8B, 0xEC, 0x83, 0xC4, 0xF4, 0x9B, 0xD9, 0x7D, 0xFE, 0x9B, 0x66, 0x8B,
                                       0x45, 0xFE, 0x80, 0xCC, 0x0C, 0x66, 0x89, 0x45, 0xFC, 0xD9, 0x6D, 0xFC, 0xDF,
                                       0x7D, 0xF4, 0xD9, 0x6D, 0xFE, 0x8B, 0x45, 0xF4, 0x8B, 0x55, 0xF8, 0xC9, 0xC3};
        uint32_t a, end = EMU_IMAGE_BASE + imgsz;
        cpu_ftol_addr = 0;
        for (a = EMU_IMAGE_BASE; end <= EMU_MEM_SIZE && a + sizeof ftol <= end; a++)
            if (e->mem[a] == 0x55 && !memcmp(e->mem + a, ftol, sizeof ftol)) {
                cpu_ftol_addr = a;
                emu_log(e, "__ftol bei %08X: nativ", a);
                break;
            }
    }
    free(d);
    return 1;
}

int emu_init(Emu *e, const char *exe_path, const char *data_dir)
{
    char lp[600];
    memset(e, 0, sizeof *e);
    SDL_strlcpy(e->exe_path, exe_path, sizeof e->exe_path);
    SDL_strlcpy(e->data_dir, data_dir, sizeof e->data_dir);
    snprintf(lp, sizeof lp, "%s/emu_log.txt", data_dir);
    e->log = fopen(lp, "w");
    e->mem = (uint8_t *)calloc(1, EMU_MEM_SIZE);
    if (!e->mem) {
        emu_log(e, "kein Speicher fuer den Gast");
        return 0;
    }
    e->low_next = EMU_LOW_BASE;
    e->stack_next = EMU_STACK_TOP;
    e->nfree = 1;
    e->free_start[0] = EMU_HEAP_BASE;
    e->free_len[0] = EMU_HEAP_END - EMU_HEAP_BASE;
    e->next_tid = 0x100;
    e->baton_m = SDL_CreateMutex();
    e->baton_c = SDL_CreateCond();
    e->obj_lock = SDL_CreateMutex();
    e->obj_cond = SDL_CreateCond();
    e->frame_lock = SDL_CreateMutex();
    e->frame_w = 640;
    e->frame_h = 360;
    e->user_alloc = emu_low_alloc(e, 0x1000);
    if (!load_pe(e)) return 0;
    hle_init(e);
    reg_load(e);
    return 1;
}

int emu_start(Emu *e)
{
    Thread *t = emu_create_thread(e, e->entry, 0, NULL);
    return t != NULL;
}

void emu_shutdown(Emu *e)
{
    int i;
    e->exiting = 1;
    SDL_LockMutex(e->obj_lock);
    emu_signal(e);
    SDL_UnlockMutex(e->obj_lock);
    for (i = 0; i < MAX_THREADS; i++) {
        if (e->threads[i] && e->threads[i]->host) SDL_WaitThread(e->threads[i]->host, NULL);
        if (e->threads[i]) emu_log(e, "Thread %u: %llu Befehle", e->threads[i]->id, (unsigned long long)e->threads[i]->cpu.icount);
    }
    reg_save(e);
    if (e->log) fclose(e->log);
}
