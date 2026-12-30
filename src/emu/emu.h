/* Win32-Nachbildung fuer die Original-EXE.
 *
 * Die EXE laeuft im x86-Interpreter (cpu.h) in einem flachen Gastspeicher.
 * Importierte Funktionen zeigen auf Thunk-Adressen; springt der Gast dorthin,
 * ruft emu_thread_run die passende Host-Funktion (Tabelle in den w32_*.c).
 *
 * Threads: jeder Gast-Thread ist ein SDL-Thread mit eigener Cpu. Gastcode
 * laeuft immer nur in einem Thread zugleich ("Staffelstab", emu_baton_*);
 * blockierende Aufrufe und regelmaessige Pausen geben ihn ab.
 * Kernel-Objekte (Events, Threads, Nachrichten) schuetzt der Mutex obj_lock;
 * Aenderungen erhoehen obj_gen und wecken Wartende per obj_cond. */
#ifndef EMU_H
#define EMU_H

#include <stdint.h>
#include <stdio.h>

#include <SDL.h>

#include "cpu.h"

#define EMU_MEM_SIZE   0x10000000u      /* 256 MB Gastspeicher */
#define EMU_IMAGE_BASE 0x00400000u
#define EMU_LOW_BASE   0x00010000u      /* Umgebung, TEBs, feste Strukturen */
#define EMU_HEAP_BASE  0x01000000u
#define EMU_HEAP_END   0x0E000000u
#define EMU_STACK_TOP  0x0FFF0000u      /* Stacks wachsen von hier abwaerts */
#define EMU_STACK_SIZE 0x00100000u

#define MAX_THREADS 16
#define MAX_HANDLES 256
#define MAX_WINDOWS 16
#define MAX_TIMERS 16
#define MSGQ_SIZE 512

typedef struct Emu Emu;

typedef struct Thread {
    Emu *emu;
    Cpu cpu;
    int index;
    uint32_t id;
    uint32_t teb;
    uint32_t handle;
    uint32_t last_error;
    SDL_Thread *host;
    uint32_t start, param;
    int finished;
    uint32_t exit_code;
    int depth;                          /* Verschachtelung von Rueckrufen */
    int in_api;                         /* steckt in einer Host-API-Funktion */
    volatile int abort_api;             /* Schnellladen: API sofort verlassen */
    int prio;                           /* von einer Ton-Benachrichtigung geweckt: gibt den
                                           Staffelstab erst beim naechsten Warten ab */
} Thread;

enum { OBJ_FREE = 0, OBJ_EVENT, OBJ_MUTEX, OBJ_THREAD, OBJ_FILE, OBJ_FIND, OBJ_MISC };

typedef struct Handle {
    int type;
    int manual, signaled;               /* Event */
    int audio;                          /* Event einer DirectSound-Benachrichtigung */
    Thread *thread;                     /* Thread */
    FILE *fp;                           /* Datei */
    char *find_list;                    /* FindFirstFile: Namen, durch \0 getrennt */
    char find_dir[512];
    int find_pos;
} Handle;

typedef struct Msg {
    uint32_t hwnd, msg, wparam, lparam, time;
} Msg;

typedef struct Window {
    int used;
    uint32_t wndproc;
    uint32_t userdata;
    uint32_t style, exstyle;
    int x, y, w, h;
    char title[128];
    int dirty;
    uint32_t menu;
} Window;

typedef struct Timer {
    int used;
    uint32_t hwnd, id, interval, next;
} Timer;

typedef struct ApiDef {
    const char *name;
    int nargs;                          /* -1: cdecl, Aufrufer raeumt auf */
    uint32_t (*fn)(Thread *t);
} ApiDef;

typedef struct ApiThunk {
    const char *dll, *name;
    const ApiDef *def;
} ApiThunk;

/* DirectSound-Puffer, den der Audio-Rueckruf abspielt */
typedef struct DsBuffer {
    int used, primary;
    uint32_t obj;                       /* Gastadresse des COM-Objekts */
    uint32_t data;                      /* Gastadresse der Sampledaten */
    uint32_t size;
    int rate, channels, bits;
    int playing, looping;
    uint32_t play_pos;
    int volume;                         /* in 1/100 dB, 0 = voll */
    int nnotify;
    uint32_t notify_off[8];
    uint32_t notify_event[8];
} DsBuffer;

#define MAX_DSBUF 8

struct Emu {
    uint8_t *mem;
    char exe_path[512];
    char data_dir[512];                 /* Spielstaende, Registry-Datei */

    /* Speicherverwaltung (nur unter dem Staffelstab) */
    uint32_t low_next;
    uint32_t free_start[4096], free_len[4096];
    int nfree;
    uint32_t stack_next;

    /* Importe */
    ApiThunk thunks[512];
    int nthunks;
    uint32_t resource_rva, resource_size;

    /* Staffelstab */
    SDL_mutex *baton_m;
    SDL_cond *baton_c;
    uint32_t baton_next, baton_serving;
    int baton_waiting;

    /* Kernel-Objekte */
    SDL_mutex *obj_lock;
    SDL_cond *obj_cond;
    uint32_t obj_gen;
    Handle handles[MAX_HANDLES];
    Thread *threads[MAX_THREADS];
    uint32_t next_tid;

    /* Fenster und Nachrichten (unter obj_lock) */
    Window windows[MAX_WINDOWS];
    Msg msgq[MSGQ_SIZE];
    int msg_head, msg_count;
    Timer timers[MAX_TIMERS];
    int quit_posted;
    uint32_t quit_code;
    uint8_t keys[256];                  /* Tastenzustand, Bit 7 = gedrueckt */
    uint32_t capture;
    int mouse_x, mouse_y;
    uint32_t user_alloc;                /* Gastpuffer fuer kleine Hilfsstrukturen */

    /* Bild (unter frame_lock): letzter StretchDIBits-Inhalt */
    SDL_mutex *frame_lock;
    uint8_t frame[640 * 480];
    uint32_t palette[256];              /* 0x00RRGGBB */
    int frame_w, frame_h;
    int frame_serial;

    /* Ton (unter obj_lock) */
    DsBuffer dsbuf[MAX_DSBUF];
    int audio_rate;
    int audio_open_request;
    int cs_waiters;                     /* Threads vor einem kritischen Abschnitt (obj_lock) */
    volatile int audio_late;            /* Benachrichtigung kam, bevor die vorige abgeholt war */
    /* Wunsch des Frontends (Trainer): Spielfeld neu zeichnen lassen; erledigt
     * der Hauptthread in Peek-/GetMessage ueber die Spielfunktion 0x42ac10 */
    volatile int host_redraw;

    /* Gastuhr = Hostuhr + Versatz; Schnellladen setzt den Versatz so, dass die
     * Zeit des Spiels dort weiterlaeuft, wo sie beim Sichern stand */
    uint32_t time_ms_off;
    uint64_t time_pc_off;

    /* Schnellspeichern (snap.c): Wunsch 1 = sichern, 2 = laden */
    volatile int qs_request;
    uint32_t qs_request_time;
    uint8_t *qs_buf;
    size_t qs_len;
    uint8_t *boot_buf;                  /* Startabbild fuer "Neustart" (Wunsch 3) */
    size_t boot_len;
    uint32_t boot_first;
    int boot_done;
    char qs_msg[48];                    /* Meldung fuer das Frontend */
    uint32_t qs_msg_until;

    /* COM-Thunks */
    uint32_t entry;                     /* Einsprungpunkt der EXE */

    /* Registry */
    struct RegVal *reg;

    volatile int exiting;
    int exit_code;
    int trace;
    FILE *log;
};

/* emu.c */
int emu_init(Emu *e, const char *exe_path, const char *data_dir);
void emu_shutdown(Emu *e);
int emu_start(Emu *e);                      /* startet den Hauptthread des Gastes */
void emu_log(Emu *e, const char *fmt, ...);
void emu_baton_lock(Emu *e);
void emu_baton_unlock(Emu *e);
/* hle.c: native Nachbildung heisser Spielfunktionen */
void hle_init(Emu *e);
int hle_run(Thread *t);
void hle_frame(Emu *e, uint32_t bits);      /* angezeigtes Bild nachbessern; frame_lock gehalten */
void hle_frame_reset(void);
extern int light_check_on;
extern int hle_check;
void emu_signal(Emu *e);                    /* obj_gen++ und wecken; obj_lock gehalten */
uint32_t emu_call(Thread *t, uint32_t addr, int nargs, const uint32_t *args);
Thread *emu_create_thread(Emu *e, uint32_t start, uint32_t param, uint32_t *tid);
uint32_t emu_alloc(Emu *e, uint32_t size);  /* genullt, 16-Byte-ausgerichtet */
void emu_free(Emu *e, uint32_t addr);
uint32_t emu_alloc_size(Emu *e, uint32_t addr);
uint32_t emu_alloc_page(Emu *e, uint32_t size);  /* 64K-ausgerichtet */
uint32_t emu_low_alloc(Emu *e, uint32_t size);
uint32_t emu_thunk_for(Emu *e, const char *dll, const char *name);
uint32_t emu_new_handle(Emu *e, int type);
Handle *emu_handle(Emu *e, uint32_t h);
int emu_wait(Thread *t, int n, const uint32_t *hs, int all, uint32_t timeout_ms);

/* Zeit, wie der Gast sie sieht (GetTickCount, timeGetTime, QPC) */
static inline uint32_t emu_ticks(Emu *e) { return SDL_GetTicks() + e->time_ms_off; }
static inline uint64_t emu_perf(Emu *e) { return SDL_GetPerformanceCounter() + e->time_pc_off; }

/* Hilfen fuer API-Funktionen */
static inline uint32_t arg(Thread *t, int i) { return cpu_rd32(&t->cpu, t->cpu.r[ESP] + 4 + 4 * (uint32_t)i); }
static inline uint8_t *gptr(Emu *e, uint32_t a) { return a ? e->mem + a : NULL; }
static inline char *gstr(Emu *e, uint32_t a) { return a ? (char *)e->mem + a : NULL; }
uint32_t g_rd32(Emu *e, uint32_t a);
void g_wr32(Emu *e, uint32_t a, uint32_t v);
void g_wr16(Emu *e, uint32_t a, uint16_t v);
uint16_t g_rd16(Emu *e, uint32_t a);
void g_strcpy(Emu *e, uint32_t dst, const char *src, uint32_t max);

/* Pfade: Gastpfad -> Hostpfad */
void emu_host_path(Emu *e, const char *guest, char *out, size_t outsz);

/* Ressourcen im geladenen Bild: liefert Adresse des Datensatzeintrags */
uint32_t emu_find_resource(Emu *e, uint32_t name, uint32_t type);

/* snap.c: Schnellspeichern/-laden */
typedef struct Snap {
    uint8_t *buf;
    size_t len, cap, pos;
    int load, err;
} Snap;
void snap_io(Snap *s, void *p, size_t n);   /* sichern oder laden, je nach s->load */
void emu_snap_request(Emu *e, int what);    /* 1 = sichern, 2 = laden, 3 = Neustart */
void emu_snap_boot(Thread *t);              /* Hauptthread: Startabbild anlegen */
int emu_snap_poll(Thread *t);               /* Hauptthread in Peek/GetMessage; 1 = geladen */
void user_snap(Snap *s);
void reg_snap(Snap *s);
void dx_snap(Snap *s);

/* w32_*.c: Funktionstabellen */
extern const ApiDef api_kernel32[], api_user32[], api_gdi32[], api_advapi32[], api_shell32[],
    api_winmm[], api_ddraw[], api_dsound[], api_version[], api_ole32[], api_comctl32[], api_com[];

/* w32_dx.c */
void dx_audio_mix(Emu *e, int16_t *out, int frames, int rate);

/* w32_reg.c */
void reg_load(Emu *e);
void reg_save(Emu *e);

/* w32_user.c */
void user_post(Emu *e, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
uint32_t user_main_window(Emu *e);
void user_mouse(Emu *e, int ix, int iy, int button);  /* Bildpixel; -1 bewegen, 1/0 links */
void user_text(Emu *e, const char *utf8);              /* Zeichen als WM_CHAR */

#endif
