/* KERNEL32: Speicher, Dateien, Threads, Synchronisation, Zeichensaetze. */
#include "emu.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

#define E(t) ((t)->emu)
#define API(n) static uint32_t n(Thread *t)
#define INVALID 0xFFFFFFFFu
#define MODULE_FAKE 0x7F000000u

static const char *GUEST_EXE = "C:\\GAME\\GameOfRobot.exe";

static uint32_t static_str(Emu *e, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1, a = emu_low_alloc(e, n);
    memcpy(e->mem + a, s, n);
    return a;
}

/* ---- Speicher ---- */

API(k_HeapCreate) { (void)t; return 0x00A00000u; }
API(k_HeapDestroy) { (void)t; return 1; }
API(k_HeapAlloc) { return emu_alloc(E(t), arg(t, 2)); }
API(k_HeapFree) { emu_free(E(t), arg(t, 2)); return 1; }
API(k_HeapReAlloc)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 2), n = arg(t, 3), old = emu_alloc_size(e, p), q;
    if (arg(t, 1) & 0x10) return n <= old ? p : 0;      /* nur an Ort und Stelle */
    if (!p) return emu_alloc(e, n);
    q = emu_alloc(e, n);
    if (!q) return 0;
    memcpy(e->mem + q, e->mem + p, old < n ? old : n);
    emu_free(e, p);
    return q;
}
API(k_GlobalAlloc) { return emu_alloc(E(t), arg(t, 1)); }
API(k_GlobalLock) { return arg(t, 0); }
API(k_GlobalUnlock) { (void)t; return 1; }
API(k_LocalAlloc) { return emu_alloc(E(t), arg(t, 1)); }
API(k_LocalFree) { emu_free(E(t), arg(t, 0)); return 0; }
API(k_VirtualAlloc)
{
    Emu *e = E(t);
    uint32_t a = arg(t, 0), n = arg(t, 1);
    if (a) return a & ~0xFFFu;                  /* Festlegen in reserviertem Bereich */
    return emu_alloc_page(e, (n + 0xFFF) & ~0xFFFu);
}
API(k_VirtualFree)
{
    Emu *e = E(t);
    uint32_t a = arg(t, 0), n = arg(t, 1), type = arg(t, 2);
    if (type & 0x8000) emu_free(e, a);
    else if (a + n <= EMU_MEM_SIZE) memset(e->mem + a, 0, n);
    return 1;
}
API(k_IsBadPtr) { return !cpu_ok(&t->cpu, arg(t, 0), arg(t, 1)); }
API(k_IsBadCodePtr) { return arg(t, 0) >= EMU_MEM_SIZE; }
API(k_GlobalMemoryStatus)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 0);
    g_wr32(e, p, 32);
    g_wr32(e, p + 4, 20);
    g_wr32(e, p + 8, 512u << 20);
    g_wr32(e, p + 12, 400u << 20);
    g_wr32(e, p + 16, 1024u << 20);
    g_wr32(e, p + 20, 900u << 20);
    g_wr32(e, p + 24, 2047u << 20);
    g_wr32(e, p + 28, 1800u << 20);
    return 0;
}

/* ---- Zeichenketten ---- */

API(k_lstrlenA) { return arg(t, 0) ? (uint32_t)strlen(gstr(E(t), arg(t, 0))) : 0; }
API(k_lstrcpyA) { strcpy(gstr(E(t), arg(t, 0)), gstr(E(t), arg(t, 1))); return arg(t, 0); }
API(k_lstrcpynA)
{
    uint32_t n = arg(t, 2);
    if (n) g_strcpy(E(t), arg(t, 0), gstr(E(t), arg(t, 1)), n);
    return arg(t, 0);
}

static uint32_t ctype1(unsigned c)
{
    uint32_t f = 0;
    if (c < 0x80) {
        if (isupper((int)c)) f |= 0x1 | 0x100;
        if (islower((int)c)) f |= 0x2 | 0x100;
        if (isdigit((int)c)) f |= 0x4;
        if (isspace((int)c)) f |= 0x8;
        if (ispunct((int)c)) f |= 0x10;
        if (iscntrl((int)c)) f |= 0x20;
        if (c == ' ' || c == '\t') f |= 0x40;
        if (isxdigit((int)c)) f |= 0x80;
    } else if (c >= 0xC0 && c <= 0xDE && c != 0xD7) f = 0x101;
    else if (c >= 0xDF && c <= 0xFF && c != 0xF7) f = 0x102;
    else if (c == 0xA0) f = 0x48;
    else if (c >= 0x80 && c < 0xA0) f = 0x20;
    else f = 0x10;
    return f;
}

API(k_GetStringTypeA)
{
    Emu *e = E(t);
    uint32_t type = arg(t, 1), s = arg(t, 2), out = arg(t, 4);
    int n = (int)arg(t, 3), i;
    if (n < 0) n = (int)strlen(gstr(e, s)) + 1;
    for (i = 0; i < n; i++) g_wr16(e, out + 2u * (uint32_t)i, (uint16_t)(type == 1 ? ctype1(e->mem[s + (uint32_t)i]) : 0));
    return 1;
}
API(k_GetStringTypeW)
{
    Emu *e = E(t);
    uint32_t type = arg(t, 0), s = arg(t, 1), out = arg(t, 3);
    int n = (int)arg(t, 2), i;
    if (n < 0) for (n = 0; g_rd16(e, s + 2u * (uint32_t)n); n++) {}
    for (i = 0; i < n; i++) {
        uint16_t c = g_rd16(e, s + 2u * (uint32_t)i);
        g_wr16(e, out + 2u * (uint32_t)i, (uint16_t)(type == 1 && c < 256 ? ctype1(c) : 0));
    }
    return 1;
}

static unsigned map_case(unsigned c, uint32_t flags)
{
    if (flags & 0x100) {
        if (c < 0x80) return (unsigned)tolower((int)c);
        if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 0x20;
    } else if (flags & 0x200) {
        if (c < 0x80) return (unsigned)toupper((int)c);
        if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 0x20;
    }
    return c;
}

API(k_LCMapStringA)
{
    Emu *e = E(t);
    uint32_t flags = arg(t, 1), s = arg(t, 2), d = arg(t, 4), dn = arg(t, 5);
    int n = (int)arg(t, 3), i;
    if (n < 0) n = (int)strlen(gstr(e, s)) + 1;
    if (!dn) return (uint32_t)n;
    if ((uint32_t)n > dn) return 0;
    for (i = 0; i < n; i++) e->mem[d + (uint32_t)i] = (uint8_t)map_case(e->mem[s + (uint32_t)i], flags);
    return (uint32_t)n;
}
API(k_LCMapStringW)
{
    Emu *e = E(t);
    uint32_t flags = arg(t, 1), s = arg(t, 2), d = arg(t, 4), dn = arg(t, 5);
    int n = (int)arg(t, 3), i;
    if (n < 0) {
        for (n = 0; g_rd16(e, s + 2u * (uint32_t)n); n++) {}
        n++;
    }
    if (!dn) return (uint32_t)n;
    if ((uint32_t)n > dn) return 0;
    for (i = 0; i < n; i++) {
        uint16_t c = g_rd16(e, s + 2u * (uint32_t)i);
        g_wr16(e, d + 2u * (uint32_t)i, (uint16_t)(c < 256 ? map_case(c, flags) : c));
    }
    return (uint32_t)n;
}
API(k_MultiByteToWideChar)
{
    Emu *e = E(t);
    uint32_t s = arg(t, 2), d = arg(t, 4), dn = arg(t, 5);
    int n = (int)arg(t, 3), i;
    if (n < 0) n = (int)strlen(gstr(e, s)) + 1;
    if (!dn) return (uint32_t)n;
    if ((uint32_t)n > dn) n = (int)dn;
    for (i = 0; i < n; i++) g_wr16(e, d + 2u * (uint32_t)i, e->mem[s + (uint32_t)i]);
    return (uint32_t)n;
}
API(k_WideCharToMultiByte)
{
    Emu *e = E(t);
    uint32_t s = arg(t, 2), d = arg(t, 4), dn = arg(t, 5);
    int n = (int)arg(t, 3), i;
    if (n < 0) {
        for (n = 0; g_rd16(e, s + 2u * (uint32_t)n); n++) {}
        n++;
    }
    if (!dn) return (uint32_t)n;
    if ((uint32_t)n > dn) n = (int)dn;
    for (i = 0; i < n; i++) {
        uint16_t c = g_rd16(e, s + 2u * (uint32_t)i);
        e->mem[d + (uint32_t)i] = (uint8_t)(c < 256 ? c : '?');
    }
    return (uint32_t)n;
}
API(k_GetACP) { (void)t; return 1252; }
API(k_GetOEMCP) { (void)t; return 437; }
API(k_GetCPInfo)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 1);
    memset(e->mem + p, 0, 20);
    g_wr32(e, p, 1);
    e->mem[p + 4] = '?';
    return 1;
}

/* ---- Prozess und Umgebung ---- */

API(k_GetVersion) { (void)t; return 0x0A280105u; }
API(k_GetVersionExA)
{
    Emu *e = E(t);
    uint32_t p = arg(t, 0);
    g_wr32(e, p + 4, 5);
    g_wr32(e, p + 8, 1);
    g_wr32(e, p + 12, 2600);
    g_wr32(e, p + 16, 2);
    g_strcpy(e, p + 20, "Service Pack 3", 128);
    return 1;
}
API(k_GetCommandLineA)
{
    static uint32_t s;
    if (!s) s = static_str(E(t), "\"C:\\GAME\\GameOfRobot.exe\"");
    return s;
}
API(k_GetEnvironmentStrings)
{
    static uint32_t s;
    if (!s) s = emu_low_alloc(E(t), 16);
    return s;
}
API(k_FreeEnv) { (void)t; return 1; }
API(k_GetEnvironmentVariableA) { t->last_error = 203; return 0; }
API(k_GetStartupInfoA)
{
    uint32_t p = arg(t, 0);
    memset(E(t)->mem + p, 0, 68);
    g_wr32(E(t), p, 68);
    return 0;
}
API(k_GetStdHandle) { return 0xFFFF0000u | (arg(t, 0) & 0xFF); }
API(k_SetStdHandle) { (void)t; return 1; }
API(k_SetHandleCount) { return arg(t, 0); }
API(k_GetFileType)
{
    uint32_t h = arg(t, 0);
    if ((h & 0xFFFF0000u) == 0xFFFF0000u) return 2;
    return emu_handle(E(t), h) ? 1 : 0;
}
API(k_GetModuleFileNameA)
{
    uint32_t n = arg(t, 2);
    g_strcpy(E(t), arg(t, 1), GUEST_EXE, n);
    return (uint32_t)strlen(GUEST_EXE) < n ? (uint32_t)strlen(GUEST_EXE) : n;
}
API(k_GetSystemDirectoryA)
{
    g_strcpy(E(t), arg(t, 0), "C:\\WINDOWS\\SYSTEM32", arg(t, 1));
    return 19;
}
API(k_GetCurrentDirectoryA)
{
    if (arg(t, 0) < 8) return 8;
    g_strcpy(E(t), arg(t, 1), "C:\\GAME", arg(t, 0));
    return 7;
}
API(k_GetCurrentProcess) { (void)t; return 0xFFFFFFFFu; }
API(k_GetCurrentThread) { (void)t; return 0xFFFFFFFEu; }
API(k_GetCurrentThreadId) { return t->id; }
API(k_SetThreadPriority) { (void)t; return 1; }
API(k_ExitProcess)
{
    Emu *e = E(t);
    emu_log(e, "ExitProcess(%u)", arg(t, 0));
    e->exit_code = (int)arg(t, 0);
    e->exiting = 1;
    return 0;
}
API(k_TerminateProcess)
{
    Emu *e = E(t);
    emu_log(e, "TerminateProcess(%u)", arg(t, 1));
    e->exit_code = (int)arg(t, 1);
    e->exiting = 1;
    return 1;
}
API(k_SetUnhandledExceptionFilter) { (void)t; return 0; }
API(k_UnhandledExceptionFilter) { (void)t; return 1; }
API(k_RaiseException)
{
    Emu *e = E(t);
    emu_log(e, "RaiseException(%08X) von %08X - nicht unterstuetzt", arg(t, 0), g_rd32(e, t->cpu.r[ESP]));
    e->exiting = 1;
    e->exit_code = 4;
    return 0;
}
API(k_RtlUnwind)
{
    /* Handler der uebersprungenen Rahmen werden nicht aufgerufen */
    uint32_t frame = arg(t, 0);
    g_wr32(E(t), t->teb, frame ? frame : 0xFFFFFFFFu);
    return 0;
}
API(k_GetLastError) { return t->last_error; }
API(k_SetLastError) { t->last_error = arg(t, 0); return 0; }
API(k_GetTickCount) { return emu_ticks(E(t)); }

API(k_QueryPerformanceCounter)
{
    uint64_t v = emu_perf(E(t));
    g_wr32(E(t), arg(t, 0), (uint32_t)v);
    g_wr32(E(t), arg(t, 0) + 4, (uint32_t)(v >> 32));
    return 1;
}
API(k_QueryPerformanceFrequency)
{
    uint64_t v = SDL_GetPerformanceFrequency();
    g_wr32(E(t), arg(t, 0), (uint32_t)v);
    g_wr32(E(t), arg(t, 0) + 4, (uint32_t)(v >> 32));
    return 1;
}

static void write_systime(Emu *e, uint32_t p, const struct tm *tm, int ms)
{
    g_wr16(e, p, (uint16_t)(tm->tm_year + 1900));
    g_wr16(e, p + 2, (uint16_t)(tm->tm_mon + 1));
    g_wr16(e, p + 4, (uint16_t)tm->tm_wday);
    g_wr16(e, p + 6, (uint16_t)tm->tm_mday);
    g_wr16(e, p + 8, (uint16_t)tm->tm_hour);
    g_wr16(e, p + 10, (uint16_t)tm->tm_min);
    g_wr16(e, p + 12, (uint16_t)tm->tm_sec);
    g_wr16(e, p + 14, (uint16_t)ms);
}

API(k_GetLocalTime)
{
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    write_systime(E(t), arg(t, 0), tm, 0);
    return 0;
}

/* FILETIME: 100 ns seit 1601 */
static void write_filetime(Emu *e, uint32_t p, time_t tt)
{
    uint64_t v = ((uint64_t)tt + 11644473600ull) * 10000000ull;
    if (!p) return;
    g_wr32(e, p, (uint32_t)v);
    g_wr32(e, p + 4, (uint32_t)(v >> 32));
}
API(k_FileTimeToLocalFileTime)
{
    g_wr32(E(t), arg(t, 1), g_rd32(E(t), arg(t, 0)));
    g_wr32(E(t), arg(t, 1) + 4, g_rd32(E(t), arg(t, 0) + 4));
    return 1;
}
API(k_FileTimeToSystemTime)
{
    Emu *e = E(t);
    uint64_t v = g_rd32(e, arg(t, 0)) | (uint64_t)g_rd32(e, arg(t, 0) + 4) << 32;
    time_t tt = (time_t)(v / 10000000ull - 11644473600ull);
    struct tm *tm = gmtime(&tt);
    if (!tm) return 0;
    write_systime(e, arg(t, 1), tm, (int)(v / 10000 % 1000));
    return 1;
}

/* ---- Module und Ressourcen ---- */

static const char *MODULES[] = {"KERNEL32.DLL", "USER32.DLL", "GDI32.DLL", "ADVAPI32.DLL", "SHELL32.DLL",
                                "WINMM.DLL", "DDRAW.DLL", "DSOUND.DLL", "VERSION.DLL", "OLE32.DLL",
                                "COMCTL32.DLL", NULL};

static int module_index(const char *name)
{
    char buf[64];
    const char *p = strrchr(name, '\\');
    int i;
    SDL_strlcpy(buf, p ? p + 1 : name, sizeof buf);
    if (!strchr(buf, '.')) SDL_strlcat(buf, ".DLL", sizeof buf);
    for (i = 0; MODULES[i]; i++)
        if (!SDL_strcasecmp(MODULES[i], buf)) return i;
    return -1;
}

API(k_GetModuleHandleA)
{
    int i;
    if (!arg(t, 0)) return EMU_IMAGE_BASE;
    i = module_index(gstr(E(t), arg(t, 0)));
    if (i < 0) {
        t->last_error = 126;
        return 0;
    }
    return MODULE_FAKE + ((uint32_t)i << 16);
}
API(k_LoadLibraryA)
{
    int i = module_index(gstr(E(t), arg(t, 0)));
    emu_log(E(t), "LoadLibraryA(%s)%s", gstr(E(t), arg(t, 0)), i < 0 ? " - unbekannt" : "");
    if (i < 0) {
        t->last_error = 126;
        return 0;
    }
    return MODULE_FAKE + ((uint32_t)i << 16);
}
API(k_FreeLibrary) { (void)t; return 1; }
API(k_GetProcAddress)
{
    Emu *e = E(t);
    uint32_t m = arg(t, 0), n = arg(t, 1), th;
    char name[64];
    int idx = (int)((m - MODULE_FAKE) >> 16);
    if (m < MODULE_FAKE || idx > 10) return 0;
    if (n < 0x10000) snprintf(name, sizeof name, "#%u", n);
    else SDL_strlcpy(name, gstr(e, n), sizeof name);
    th = emu_thunk_for(e, MODULES[idx], name);
    if (!e->thunks[(th - CPU_THUNK_BASE) / 4].def) {
        emu_log(e, "GetProcAddress(%s, %s) - nicht vorhanden", MODULES[idx], name);
        return 0;
    }
    return th;
}
API(k_FindResourceA) { return emu_find_resource(E(t), arg(t, 1), arg(t, 2)); }
API(k_LoadResource) { return arg(t, 1) ? EMU_IMAGE_BASE + g_rd32(E(t), arg(t, 1)) : 0; }
API(k_SizeofResource) { return arg(t, 1) ? g_rd32(E(t), arg(t, 1) + 4) : 0; }
API(k_LockResource) { return arg(t, 0); }

/* ---- Synchronisation und Threads ---- */

API(k_InitializeCriticalSection)
{
    memset(E(t)->mem + arg(t, 0), 0, 24);
    g_wr32(E(t), arg(t, 0) + 4, 0xFFFFFFFFu);
    return 0;
}
API(k_DeleteCriticalSection) { (void)t; return 0; }
API(k_EnterCriticalSection)
{
    Emu *e = E(t);
    uint32_t cs = arg(t, 0);
    for (;;) {
        uint32_t owner = g_rd32(e, cs + 12);
        if (owner == 0 || owner == t->id) {
            g_wr32(e, cs + 12, t->id);
            g_wr32(e, cs + 8, g_rd32(e, cs + 8) + 1);
            return 0;
        }
        /* Warten, bis der Besitzer freigibt (LeaveCriticalSection weckt).
         * Frueher SDL_Delay(1) im Kreis: auf der PS5 zu grob, das Spiel stand
         * dann oft, waehrend der Musik-Thread den Abschnitt hielt. */
        {
            uint32_t g;
            SDL_LockMutex(e->obj_lock);
            g = e->obj_gen;
            e->cs_waiters++;
            emu_baton_unlock(e);
            while (e->obj_gen == g && !e->exiting && !t->abort_api)
                if (SDL_CondWaitTimeout(e->obj_cond, e->obj_lock, 10) == SDL_MUTEX_TIMEDOUT) break;
            e->cs_waiters--;
            SDL_UnlockMutex(e->obj_lock);
        }
        emu_baton_lock(e);
        if (e->exiting || t->abort_api) return 0;
    }
}
API(k_LeaveCriticalSection)
{
    Emu *e = E(t);
    uint32_t cs = arg(t, 0), n = g_rd32(e, cs + 8);
    if (n > 0) n--;
    g_wr32(e, cs + 8, n);
    if (!n) {
        g_wr32(e, cs + 12, 0);
        SDL_LockMutex(e->obj_lock);
        if (e->cs_waiters) emu_signal(e);
        SDL_UnlockMutex(e->obj_lock);
    }
    return 0;
}

API(k_CreateEventA)
{
    Emu *e = E(t);
    uint32_t h;
    SDL_LockMutex(e->obj_lock);
    h = emu_new_handle(e, OBJ_EVENT);
    emu_handle(e, h)->manual = arg(t, 1) != 0;
    emu_handle(e, h)->signaled = arg(t, 2) != 0;
    SDL_UnlockMutex(e->obj_lock);
    t->last_error = 0;
    return h;
}
API(k_CreateMutexA)
{
    Emu *e = E(t);
    uint32_t h;
    SDL_LockMutex(e->obj_lock);
    h = emu_new_handle(e, OBJ_MUTEX);
    SDL_UnlockMutex(e->obj_lock);
    t->last_error = 0;
    return h;
}
static uint32_t set_event(Thread *t, int v)
{
    Emu *e = E(t);
    Handle *h;
    SDL_LockMutex(e->obj_lock);
    h = emu_handle(e, arg(t, 0));
    if (h && h->type == OBJ_EVENT) {
        h->signaled = v;
        if (v) emu_signal(e);
    }
    SDL_UnlockMutex(e->obj_lock);
    return h != NULL;
}
API(k_SetEvent) { return set_event(t, 1); }
API(k_ResetEvent) { return set_event(t, 0); }
API(k_WaitForSingleObject)
{
    uint32_t h = arg(t, 0);
    return (uint32_t)emu_wait(t, 1, &h, 0, arg(t, 1));
}
API(k_WaitForMultipleObjects)
{
    Emu *e = E(t);
    uint32_t hs[64], n = arg(t, 0), i;
    if (n > 64) n = 64;
    for (i = 0; i < n; i++) hs[i] = g_rd32(e, arg(t, 1) + 4 * i);
    return (uint32_t)emu_wait(t, (int)n, hs, arg(t, 2) != 0, arg(t, 3));
}
API(k_CreateThread)
{
    Emu *e = E(t);
    uint32_t tid = 0;
    Thread *nt;
    SDL_LockMutex(e->obj_lock);
    nt = emu_create_thread(e, arg(t, 2), arg(t, 3), &tid);
    SDL_UnlockMutex(e->obj_lock);
    if (!nt) return 0;
    if (arg(t, 5)) g_wr32(e, arg(t, 5), tid);
    emu_log(e, "CreateThread(%08X) -> Thread %u", arg(t, 2), tid);
    return nt->handle;
}
API(k_Sleep)
{
    Emu *e = E(t);
    emu_baton_unlock(e);
    SDL_Delay(arg(t, 0));
    emu_baton_lock(e);
    return 0;                           /* bei abort_api ebenso: nichts mehr anfassen */
}

/* ---- Dateien ---- */

API(k_CreateFileA)
{
    Emu *e = E(t);
    const char *name = gstr(e, arg(t, 0));
    uint32_t access = arg(t, 1), disp = arg(t, 4), h;
    char path[600];
    FILE *fp = NULL;
    emu_host_path(e, name, path, sizeof path);
    if (!(access & 0x40000000u)) {
        if (disp == 3 || disp == 4) fp = fopen(path, "rb");
    } else {
        switch (disp) {
        case 1: fp = fopen(path, "rb"); if (fp) { fclose(fp); fp = NULL; t->last_error = 80; break; }
                fp = fopen(path, "w+b"); break;
        case 2: fp = fopen(path, "w+b"); break;
        case 3: fp = fopen(path, "r+b"); break;
        case 4: fp = fopen(path, "r+b"); if (!fp) fp = fopen(path, "w+b"); break;
        default: fp = fopen(path, "r+b"); if (fp) { fclose(fp); fp = fopen(path, "w+b"); } break;
        }
    }
    emu_log(e, "CreateFileA(%s -> %s, %08X, %u) %s", name, path, access, disp, fp ? "ok" : "FEHLER");
    if (!fp) {
        if (!t->last_error || t->last_error == 0) t->last_error = 2;
        return INVALID;
    }
    SDL_LockMutex(e->obj_lock);
    h = emu_new_handle(e, OBJ_FILE);
    emu_handle(e, h)->fp = fp;
    SDL_UnlockMutex(e->obj_lock);
    t->last_error = 0;
    return h;
}
static FILE *file_of(Thread *t, uint32_t h)
{
    Handle *hd = emu_handle(E(t), h);
    return hd && hd->type == OBJ_FILE ? hd->fp : NULL;
}
API(k_ReadFile)
{
    Emu *e = E(t);
    FILE *fp = file_of(t, arg(t, 0));
    uint32_t n = 0;
    if (fp && cpu_ok(&t->cpu, arg(t, 1), arg(t, 2))) n = (uint32_t)fread(e->mem + arg(t, 1), 1, arg(t, 2), fp);
    if (arg(t, 3)) g_wr32(e, arg(t, 3), n);
    return fp != NULL;
}
API(k_WriteFile)
{
    Emu *e = E(t);
    uint32_t h = arg(t, 0), n = 0;
    FILE *fp = file_of(t, h);
    if ((h & 0xFFFF0000u) == 0xFFFF0000u) {
        fwrite(e->mem + arg(t, 1), 1, arg(t, 2), stderr);
        n = arg(t, 2);
    } else if (fp && cpu_ok(&t->cpu, arg(t, 1), arg(t, 2))) {
        n = (uint32_t)fwrite(e->mem + arg(t, 1), 1, arg(t, 2), fp);
    }
    if (arg(t, 3)) g_wr32(e, arg(t, 3), n);
    return fp != NULL || (h & 0xFFFF0000u) == 0xFFFF0000u;
}
API(k_FlushFileBuffers)
{
    FILE *fp = file_of(t, arg(t, 0));
    if (fp) fflush(fp);
    return 1;
}
API(k_SetFilePointer)
{
    FILE *fp = file_of(t, arg(t, 0));
    int32_t off = (int32_t)arg(t, 1);
    int how = arg(t, 3) == 0 ? SEEK_SET : arg(t, 3) == 1 ? SEEK_CUR : SEEK_END;
    if (!fp) return INVALID;
    if (arg(t, 2)) g_wr32(E(t), arg(t, 2), 0);
    if (fseek(fp, off, how)) return INVALID;
    return (uint32_t)ftell(fp);
}
static long file_size(FILE *fp)
{
    long cur = ftell(fp), sz;
    fseek(fp, 0, SEEK_END);
    sz = ftell(fp);
    fseek(fp, cur, SEEK_SET);
    return sz;
}
API(k_GetFileInformationByHandle)
{
    Emu *e = E(t);
    FILE *fp = file_of(t, arg(t, 0));
    uint32_t p = arg(t, 1);
    if (!fp) return 0;
    memset(e->mem + p, 0, 52);
    g_wr32(e, p, 0x20);
    write_filetime(e, p + 4, time(NULL));
    write_filetime(e, p + 12, time(NULL));
    write_filetime(e, p + 20, time(NULL));
    g_wr32(e, p + 36, (uint32_t)file_size(fp));
    g_wr32(e, p + 40, 1);
    return 1;
}
API(k_GetFileTime)
{
    Emu *e = E(t);
    time_t now = time(NULL);
    write_filetime(e, arg(t, 1), now);
    write_filetime(e, arg(t, 2), now);
    write_filetime(e, arg(t, 3), now);
    return file_of(t, arg(t, 0)) != NULL;
}
API(k_CloseHandle)
{
    Emu *e = E(t);
    Handle *h;
    SDL_LockMutex(e->obj_lock);
    h = emu_handle(e, arg(t, 0));
    if (h) {
        /* Zeiger leeren: Schnellladen raeumt alle Handles noch einmal auf,
         * doppeltes fclose/free zerstoerte auf der PS5 den Heap */
        if (h->type == OBJ_FILE && h->fp) fclose(h->fp);
        if (h->type == OBJ_FIND) free(h->find_list);
        h->fp = NULL;
        h->find_list = NULL;
        if (h->type != OBJ_THREAD) h->type = OBJ_FREE;
    }
    SDL_UnlockMutex(e->obj_lock);
    return 1;
}
API(k_DeleteFileA)
{
    char path[600];
    emu_host_path(E(t), gstr(E(t), arg(t, 0)), path, sizeof path);
    emu_log(E(t), "DeleteFileA(%s)", path);
    return remove(path) == 0;
}
API(k_CreateDirectoryA)
{
    char path[600];
    int r;
    emu_host_path(E(t), gstr(E(t), arg(t, 0)), path, sizeof path);
#ifdef _WIN32
    r = _mkdir(path);
#else
    r = mkdir(path, 0777);
#endif
    if (r) t->last_error = 183;
    return r == 0;
}

static int wild_match(const char *p, const char *s)
{
    if (!*p) return !*s;
    if (*p == '*') {
        if (!strcmp(p, "*.*") || !strcmp(p, "*")) return 1;
        for (;; s++) {
            if (wild_match(p + 1, s)) return 1;
            if (!*s) return 0;
        }
    }
    if (!*s) return 0;
    if (*p != '?' && toupper((unsigned char)*p) != toupper((unsigned char)*s)) return 0;
    return wild_match(p + 1, s + 1);
}

static int find_fill(Emu *e, Handle *h, uint32_t out)
{
    while (h->find_list[h->find_pos]) {
        const char *name = h->find_list + h->find_pos;
        char full[1100];
        struct stat st;
        h->find_pos += (int)strlen(name) + 1;
        snprintf(full, sizeof full, "%s/%s", h->find_dir, name);
        memset(e->mem + out, 0, 320);
        if (stat(full, &st) == 0) {
            g_wr32(e, out, (st.st_mode & S_IFDIR) ? 0x10 : 0x20);
            write_filetime(e, out + 4, st.st_mtime);
            write_filetime(e, out + 12, st.st_mtime);
            write_filetime(e, out + 20, st.st_mtime);
            g_wr32(e, out + 32, (uint32_t)st.st_size);
        }
        g_strcpy(e, out + 44, name, 260);
        return 1;
    }
    return 0;
}

API(k_FindFirstFileA)
{
    Emu *e = E(t);
    char path[600], pat[260], *slash;
    size_t cap = 4096, len = 0;
    char *list = (char *)malloc(cap);
    uint32_t hnd;
    Handle *h;
    emu_host_path(e, gstr(e, arg(t, 0)), path, sizeof path);
    slash = strrchr(path, '/');
    if (!slash || !list) {
        free(list);
        return INVALID;
    }
    SDL_strlcpy(pat, slash + 1, sizeof pat);
    *slash = 0;
#ifdef _WIN32
    {
        struct _finddata_t fd;
        char q[620];
        intptr_t fh;
        snprintf(q, sizeof q, "%s/*", path);
        fh = _findfirst(q, &fd);
        if (fh != -1) {
            do {
                size_t n = strlen(fd.name) + 1;
                if (!wild_match(pat, fd.name)) continue;
                if (len + n + 1 > cap) { cap *= 2; list = (char *)realloc(list, cap); }
                memcpy(list + len, fd.name, n);
                len += n;
            } while (_findnext(fh, &fd) == 0);
            _findclose(fh);
        }
    }
#else
    {
        DIR *d = opendir(path);
        struct dirent *de;
        while (d && (de = readdir(d)) != NULL) {
            size_t n = strlen(de->d_name) + 1;
            if (!wild_match(pat, de->d_name)) continue;
            if (len + n + 1 > cap) { cap *= 2; list = (char *)realloc(list, cap); }
            memcpy(list + len, de->d_name, n);
            len += n;
        }
        if (d) closedir(d);
    }
#endif
    list[len] = 0;
    SDL_LockMutex(e->obj_lock);
    hnd = emu_new_handle(e, OBJ_FIND);
    h = emu_handle(e, hnd);
    h->find_list = list;
    SDL_strlcpy(h->find_dir, path, sizeof h->find_dir);
    SDL_UnlockMutex(e->obj_lock);
    if (!find_fill(e, h, arg(t, 1))) {
        free(list);
        h->find_list = NULL;
        h->type = OBJ_FREE;
        t->last_error = 2;
        return INVALID;
    }
    return hnd;
}
API(k_FindNextFileA)
{
    Handle *h = emu_handle(E(t), arg(t, 0));
    if (!h || h->type != OBJ_FIND) return 0;
    if (!find_fill(E(t), h, arg(t, 1))) {
        t->last_error = 18;
        return 0;
    }
    return 1;
}
API(k_FindClose) { return k_CloseHandle(t); }

const ApiDef api_kernel32[] = {
    {"ResetEvent", 1, k_ResetEvent},
    {"QueryPerformanceFrequency", 1, k_QueryPerformanceFrequency},
    {"QueryPerformanceCounter", 1, k_QueryPerformanceCounter},
    {"FreeLibrary", 1, k_FreeLibrary},
    {"FlushFileBuffers", 1, k_FlushFileBuffers},
    {"WriteFile", 5, k_WriteFile},
    {"LocalAlloc", 2, k_LocalAlloc},
    {"LocalFree", 1, k_LocalFree},
    {"lstrcpyA", 2, k_lstrcpyA},
    {"GetVersionExA", 1, k_GetVersionExA},
    {"GetLocalTime", 1, k_GetLocalTime},
    {"GlobalMemoryStatus", 1, k_GlobalMemoryStatus},
    {"GlobalUnlock", 1, k_GlobalUnlock},
    {"GlobalLock", 1, k_GlobalLock},
    {"GlobalAlloc", 2, k_GlobalAlloc},
    {"GlobalFree", 1, k_LocalFree},
    {"ReadFile", 5, k_ReadFile},
    {"GetFileInformationByHandle", 2, k_GetFileInformationByHandle},
    {"LockResource", 1, k_LockResource},
    {"SizeofResource", 2, k_SizeofResource},
    {"LoadResource", 2, k_LoadResource},
    {"FileTimeToLocalFileTime", 2, k_FileTimeToLocalFileTime},
    {"FindClose", 1, k_FindClose},
    {"FindNextFileA", 2, k_FindNextFileA},
    {"FindFirstFileA", 2, k_FindFirstFileA},
    {"DeleteFileA", 1, k_DeleteFileA},
    {"CreateDirectoryA", 2, k_CreateDirectoryA},
    {"GetCurrentDirectoryA", 2, k_GetCurrentDirectoryA},
    {"WideCharToMultiByte", 8, k_WideCharToMultiByte},
    {"GetSystemDirectoryA", 2, k_GetSystemDirectoryA},
    {"WaitForMultipleObjects", 4, k_WaitForMultipleObjects},
    {"CreateThread", 6, k_CreateThread},
    {"SetStdHandle", 2, k_SetStdHandle},
    {"GetOEMCP", 0, k_GetOEMCP},
    {"GetCPInfo", 2, k_GetCPInfo},
    {"IsBadCodePtr", 1, k_IsBadCodePtr},
    {"IsBadReadPtr", 2, k_IsBadPtr},
    {"IsBadWritePtr", 2, k_IsBadPtr},
    {"SetUnhandledExceptionFilter", 1, k_SetUnhandledExceptionFilter},
    {"SetFilePointer", 4, k_SetFilePointer},
    {"GetFileType", 1, k_GetFileType},
    {"GetStdHandle", 1, k_GetStdHandle},
    {"SetHandleCount", 1, k_SetHandleCount},
    {"GetEnvironmentStringsW", 0, k_GetEnvironmentStrings},
    {"GetEnvironmentStrings", 0, k_GetEnvironmentStrings},
    {"FreeEnvironmentStringsW", 1, k_FreeEnv},
    {"FreeEnvironmentStringsA", 1, k_FreeEnv},
    {"UnhandledExceptionFilter", 1, k_UnhandledExceptionFilter},
    {"GetCurrentProcess", 0, k_GetCurrentProcess},
    {"TerminateProcess", 2, k_TerminateProcess},
    {"HeapReAlloc", 4, k_HeapReAlloc},
    {"VirtualAlloc", 4, k_VirtualAlloc},
    {"VirtualFree", 3, k_VirtualFree},
    {"HeapCreate", 3, k_HeapCreate},
    {"HeapDestroy", 1, k_HeapDestroy},
    {"GetEnvironmentVariableA", 3, k_GetEnvironmentVariableA},
    {"GetStringTypeW", 4, k_GetStringTypeW},
    {"GetStringTypeA", 5, k_GetStringTypeA},
    {"LCMapStringW", 6, k_LCMapStringW},
    {"LCMapStringA", 6, k_LCMapStringA},
    {"MultiByteToWideChar", 6, k_MultiByteToWideChar},
    {"ExitProcess", 1, k_ExitProcess},
    {"GetVersion", 0, k_GetVersion},
    {"GetCommandLineA", 0, k_GetCommandLineA},
    {"GetStartupInfoA", 1, k_GetStartupInfoA},
    {"HeapFree", 3, k_HeapFree},
    {"HeapAlloc", 3, k_HeapAlloc},
    {"RtlUnwind", 4, k_RtlUnwind},
    {"LeaveCriticalSection", 1, k_LeaveCriticalSection},
    {"EnterCriticalSection", 1, k_EnterCriticalSection},
    {"InitializeCriticalSection", 1, k_InitializeCriticalSection},
    {"DeleteCriticalSection", 1, k_DeleteCriticalSection},
    {"CreateEventA", 4, k_CreateEventA},
    {"GetLastError", 0, k_GetLastError},
    {"SetLastError", 1, k_SetLastError},
    {"SetEvent", 1, k_SetEvent},
    {"CreateMutexA", 3, k_CreateMutexA},
    {"GetCurrentThread", 0, k_GetCurrentThread},
    {"GetCurrentThreadId", 0, k_GetCurrentThreadId},
    {"GetTickCount", 0, k_GetTickCount},
    {"RaiseException", 4, k_RaiseException},
    {"SetThreadPriority", 2, k_SetThreadPriority},
    {"FindResourceA", 3, k_FindResourceA},
    {"GetModuleHandleA", 1, k_GetModuleHandleA},
    {"LoadLibraryA", 1, k_LoadLibraryA},
    {"GetProcAddress", 2, k_GetProcAddress},
    {"GetModuleFileNameA", 3, k_GetModuleFileNameA},
    {"CreateFileA", 7, k_CreateFileA},
    {"GetFileTime", 4, k_GetFileTime},
    {"FileTimeToSystemTime", 2, k_FileTimeToSystemTime},
    {"CloseHandle", 1, k_CloseHandle},
    {"WaitForSingleObject", 2, k_WaitForSingleObject},
    {"lstrlenA", 1, k_lstrlenA},
    {"lstrcpynA", 3, k_lstrcpynA},
    {"GetACP", 0, k_GetACP},
    {"Sleep", 1, k_Sleep},
    {NULL, 0, NULL},
};
