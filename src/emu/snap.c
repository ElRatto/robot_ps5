/* Schnellspeichern / Schnellladen: Abbild des ganzen Emulators.
 *
 * Gesichert werden der Gastspeicher (nur Seiten, die nicht leer sind), die
 * Register aller Gast-Threads und der Zustand der Win32-Nachbildung
 * (Handles, Fenster, Timer, Ton-Puffer, Bild, Menues, Paletten ...).
 * Die Registry bleibt aussen vor: sie enthaelt Einstellungen.
 *
 * Sicherer Zeitpunkt: Der Hauptthread erledigt Wuensche des Frontends in
 * Peek-/GetMessage (Verschachtelung 1, also nicht in einer Fensterprozedur)
 * und haelt dabei den Staffelstab; kein anderer Thread rechnet. Jeder andere
 * Thread steht dann entweder in der Rechenschleife oder wartet in einer
 * API-Funktion (Wait*, Sleep, kritischer Abschnitt). Beides ist mit
 * Verschachtelung 1 erlaubt. Waehrend einer API steht EIP auf dem Thunk und
 * ESP auf der Ruecksprungadresse: das gespeicherte Abbild ruft die API nach
 * dem Laden einfach noch einmal auf. Threads, die gerade in einer API warten,
 * bekommen abort_api: die API kehrt sofort zurueck, dispatch laesst die
 * geladenen Register unberuehrt.
 *
 * Offene Dateien gibt es zum Sicherungszeitpunkt nicht (sonst wird gewartet).
 * Das Abbild liegt im Speicher und in <Datenordner>/quicksave.bin, so dass
 * es auch nach einem Neustart geladen werden kann, sobald das Spiel wieder
 * dieselben Threads hat. */
#include "emu.h"

#include <stdlib.h>
#include <string.h>

#define SNAP_MAGIC 0x32535152u          /* "RQS2" */
#define PAGE 4096u
#define GIVE_UP_MS 3000u

void snap_io(Snap *s, void *p, size_t n)
{
    if (s->err) return;
    if (s->load) {
        if (s->pos + n > s->len) {
            s->err = 1;
            return;
        }
        memcpy(p, s->buf + s->pos, n);
        s->pos += n;
        return;
    }
    if (s->len + n > s->cap) {
        size_t nc = s->cap ? s->cap : (size_t)16 << 20;
        uint8_t *nb;
        while (nc < s->len + n) nc *= 2;
        nb = (uint8_t *)realloc(s->buf, nc);
        if (!nb) {
            s->err = 1;
            return;
        }
        s->buf = nb;
        s->cap = nc;
    }
    memcpy(s->buf + s->len, p, n);
    s->len += n;
}

static void io32(Snap *s, uint32_t *v) { snap_io(s, v, 4); }

/* Gast-Threads: Register und Verwaltungsdaten, ohne Host-Zeiger */
typedef struct ThreadRec {
    uint32_t present, id, finished, depth, last_error, exit_code;
    Cpu cpu;
} ThreadRec;

static int threads_ready(Emu *e)
{
    int i;
    for (i = 0; i < MAX_THREADS; i++) {
        Thread *th = e->threads[i];
        if (th && !th->finished && th->depth != 1) return 0;
    }
    return 1;
}

static int files_open(Emu *e)
{
    int i;
    for (i = 0; i < MAX_HANDLES; i++)
        if (e->handles[i].type == OBJ_FILE || e->handles[i].type == OBJ_FIND) return 1;
    return 0;
}

static int thread_index(Emu *e, Thread *th)
{
    int i;
    for (i = 0; i < MAX_THREADS; i++)
        if (th && e->threads[i] == th) return i;
    return -1;
}

/* Zustand ausserhalb des Gastspeichers (beide Richtungen) */
static void host_state(Emu *e, Snap *s)
{
    int i;
    uint32_t ticks = emu_ticks(e);
    uint64_t perf = emu_perf(e);
    io32(s, &ticks);
    snap_io(s, &perf, 8);
    if (s->load) {
        e->time_ms_off = ticks - SDL_GetTicks();
        e->time_pc_off = perf - SDL_GetPerformanceCounter();
    }
    io32(s, &e->low_next);
    snap_io(s, e->free_start, sizeof e->free_start);
    snap_io(s, e->free_len, sizeof e->free_len);
    snap_io(s, &e->nfree, sizeof e->nfree);
    io32(s, &e->stack_next);
    io32(s, &e->next_tid);
    for (i = 0; i < MAX_HANDLES; i++) {
        Handle *h = &e->handles[i];
        int32_t ti = s->load ? 0 : thread_index(e, h->thread);
        snap_io(s, &h->type, sizeof h->type);
        snap_io(s, &h->manual, sizeof h->manual);
        snap_io(s, &h->signaled, sizeof h->signaled);
        snap_io(s, &ti, 4);
        if (s->load) {
            h->thread = ti >= 0 && ti < MAX_THREADS ? e->threads[ti] : NULL;
            h->fp = NULL;
            h->find_list = NULL;
            h->find_dir[0] = 0;
            h->find_pos = 0;
            h->audio = 0;
        }
    }
    snap_io(s, e->windows, sizeof e->windows);
    snap_io(s, e->timers, sizeof e->timers);
    snap_io(s, e->msgq, sizeof e->msgq);
    snap_io(s, &e->msg_head, sizeof e->msg_head);
    snap_io(s, &e->msg_count, sizeof e->msg_count);
    snap_io(s, &e->quit_posted, sizeof e->quit_posted);
    io32(s, &e->quit_code);
    io32(s, &e->capture);
    io32(s, &e->user_alloc);
    snap_io(s, e->dsbuf, sizeof e->dsbuf);
    snap_io(s, e->frame, sizeof e->frame);
    snap_io(s, e->palette, sizeof e->palette);
    snap_io(s, &e->frame_w, sizeof e->frame_w);
    snap_io(s, &e->frame_h, sizeof e->frame_h);
    user_snap(s);
    reg_snap(s);
    dx_snap(s);
}

/* Gastspeicher: Seitennummer + 4 KB fuer jede nicht leere Seite */
static void save_mem(Emu *e, Snap *s)
{
    uint32_t p, end = 0xFFFFFFFFu;
    for (p = 0; p < EMU_MEM_SIZE / PAGE; p++) {
        const uint64_t *q = (const uint64_t *)(e->mem + (size_t)p * PAGE);
        uint32_t k;
        for (k = 0; k < PAGE / 8 && !q[k]; k++) {}
        if (k == PAGE / 8) continue;
        io32(s, &p);
        snap_io(s, e->mem + (size_t)p * PAGE, PAGE);
    }
    io32(s, &end);
}

static void load_mem(Emu *e, Snap *s)
{
    uint32_t next = 0, p;
    for (;;) {
        io32(s, &p);
        if (s->err) return;
        if (p != 0xFFFFFFFFu && p >= EMU_MEM_SIZE / PAGE) {
            s->err = 1;
            return;
        }
        /* Luecke: Seiten dazwischen leeren */
        for (; next < (p == 0xFFFFFFFFu ? EMU_MEM_SIZE / PAGE : p); next++) {
            uint64_t *q = (uint64_t *)(e->mem + (size_t)next * PAGE);
            uint32_t k;
            for (k = 0; k < PAGE / 8 && !q[k]; k++) {}
            if (k < PAGE / 8) memset(q, 0, PAGE);
        }
        if (p == 0xFFFFFFFFu) return;
        snap_io(s, e->mem + (size_t)p * PAGE, PAGE);
        next = p + 1;
    }
}

static void header(Emu *e, Snap *s, uint32_t *ok)
{
    uint32_t magic = SNAP_MAGIC, nth = (uint32_t)e->nthunks, entry = e->entry;
    uint32_t m = magic, n = nth, en = entry;
    io32(s, &m);
    io32(s, &n);
    io32(s, &en);
    *ok = m == magic && n == nth && en == entry;
}

static void set_msg(Emu *e, const char *msg)
{
    snprintf(e->qs_msg, sizeof e->qs_msg, "%s", msg);
    e->qs_msg_until = SDL_GetTicks() + 2000;
    emu_log(e, "Schnellspeicher: %s", msg);
}

/* Abbild in einen neuen Puffer schreiben; 0 bei Fehler */
static int build(Emu *e, uint8_t **buf, size_t *len)
{
    Snap s;
    uint32_t ok, i;
    memset(&s, 0, sizeof s);
    header(e, &s, &ok);
    for (i = 0; i < MAX_THREADS; i++) {
        ThreadRec r;
        Thread *th = e->threads[i];
        memset(&r, 0, sizeof r);
        if (th) {
            r.present = 1;
            r.id = th->id;
            r.finished = (uint32_t)th->finished;
            r.depth = (uint32_t)th->depth;
            r.last_error = th->last_error;
            r.exit_code = th->exit_code;
            r.cpu = th->cpu;
        }
        snap_io(&s, &r, sizeof r);
    }
    SDL_LockMutex(e->obj_lock);
    SDL_LockMutex(e->frame_lock);
    host_state(e, &s);
    SDL_UnlockMutex(e->frame_lock);
    SDL_UnlockMutex(e->obj_lock);
    save_mem(e, &s);
    if (s.err) {
        free(s.buf);
        return 0;
    }
    *buf = s.buf;
    *len = s.len;
    return 1;
}

static void do_save(Emu *e)
{
    uint8_t *buf;
    size_t len;
    char path[600];
    FILE *f;
    if (!build(e, &buf, &len)) {
        set_msg(e, "Speichern fehlgeschlagen");
        return;
    }
    free(e->qs_buf);
    e->qs_buf = buf;
    e->qs_len = len;
    snprintf(path, sizeof path, "%s/quicksave.bin", e->data_dir);
    f = fopen(path, "wb");
    if (f) {
        fwrite(buf, 1, len, f);
        fclose(f);
    }
    emu_log(e, "Schnellspeicher: %u KB", (unsigned)(len >> 10));
    set_msg(e, "Gespeichert");
}

/* Schnellspeicher aus der Datei holen, falls noch keiner im Speicher ist */
static int fetch_quicksave(Emu *e)
{
    char path[600];
    FILE *f;
    long n;
    if (e->qs_buf) return 1;
    snprintf(path, sizeof path, "%s/quicksave.bin", e->data_dir);
    f = fopen(path, "rb");
    if (!f) {
        set_msg(e, "Kein Spielstand");
        return 0;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    e->qs_buf = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
    if (!e->qs_buf || fread(e->qs_buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(e->qs_buf);
        e->qs_buf = NULL;
        set_msg(e, "Spielstand unlesbar");
        return 0;
    }
    fclose(f);
    e->qs_len = (size_t)n;
    return 1;
}

/* Liefert 1, wenn geladen wurde (der aufrufende Thread bricht seine API ab) */
static int do_load(Emu *e, Thread *self, uint8_t *buf, size_t len, const char *done)
{
    Snap s;
    ThreadRec r[MAX_THREADS];
    uint32_t ok, i;
    memset(&s, 0, sizeof s);
    s.buf = buf;
    s.len = len;
    s.load = 1;
    header(e, &s, &ok);
    if (!ok) {
        set_msg(e, "Spielstand passt nicht");
        return 0;
    }
    for (i = 0; i < MAX_THREADS; i++) snap_io(&s, &r[i], sizeof r[i]);
    if (s.err) {
        set_msg(e, "Spielstand defekt");
        return 0;
    }
    /* Dieselben Threads im selben Zustand? */
    for (i = 0; i < MAX_THREADS; i++) {
        Thread *th = e->threads[i];
        int alive_now = th && !th->finished, alive_then = r[i].present && !r[i].finished;
        if (alive_now != alive_then || (alive_now && (th->id != r[i].id || r[i].depth != 1))) {
            set_msg(e, "Laden jetzt nicht moeglich");
            return 0;
        }
    }
    /* Ab hier wird ueberschrieben */
    SDL_LockMutex(e->obj_lock);
    SDL_LockMutex(e->frame_lock);
    for (i = 0; i < MAX_HANDLES; i++) {
        Handle *h = &e->handles[i];
        if (h->type == OBJ_FILE && h->fp) fclose(h->fp);
        if (h->type == OBJ_FIND) free(h->find_list);
        h->fp = NULL;
        h->find_list = NULL;
    }
    host_state(e, &s);
    load_mem(e, &s);
    if (!s.err) {
        uint32_t now = SDL_GetTicks();
        int nn;
        /* Ton-Events wieder kennzeichnen (Vorrang des Musik-Threads) */
        for (i = 0; i < MAX_DSBUF; i++)
            for (nn = 0; nn < e->dsbuf[i].nnotify; nn++) {
                Handle *h = emu_handle(e, e->dsbuf[i].notify_event[nn]);
                if (h && h->type == OBJ_EVENT) h->audio = 1;
            }
        for (i = 0; i < MAX_TIMERS; i++)
            if (e->timers[i].used) e->timers[i].next = now + e->timers[i].interval;
        for (i = 0; i < MAX_WINDOWS; i++)
            if (e->windows[i].used) e->windows[i].dirty = 1;
        {
            /* gesicherte Nachrichten behalten, alte Tastendruecke verwerfen */
            Msg keep[MSGQ_SIZE];
            int n = 0, k;
            for (k = 0; k < e->msg_count; k++) {
                Msg *m = &e->msgq[(e->msg_head + k) % MSGQ_SIZE];
                if (m->msg < 0x100 || m->msg > 0x109) keep[n++] = *m;
            }
            memcpy(e->msgq, keep, sizeof keep[0] * (size_t)n);
            e->msg_head = 0;
            e->msg_count = n;
            emu_log(e, "Schnellspeicher: %d Nachrichten in der Schlange", n);
        }
        e->frame_serial++;
        hle_frame_reset();
        for (i = 0; i < MAX_THREADS; i++) {
            Thread *th = e->threads[i];
            Cpu c;
            if (!th || th->finished) continue;
            c = r[i].cpu;
            c.mem = th->cpu.mem;
            c.mem_size = th->cpu.mem_size;
            c.user = th->cpu.user;
            c.stop = 0;
            th->cpu = c;
            th->last_error = r[i].last_error;
            if (th == self || th->in_api) th->abort_api = 1;
        }
        emu_signal(e);                      /* Wartende wecken: sie brechen ab */
    }
    SDL_UnlockMutex(e->frame_lock);
    SDL_UnlockMutex(e->obj_lock);
    if (s.err) {
        /* Teilweise geladen: Zustand ist unbrauchbar */
        set_msg(e, "Spielstand defekt");
        emu_log(e, "Schnellspeicher: Laden mitten im Abbild abgebrochen");
        e->exiting = 1;
        return 0;
    }
    set_msg(e, done);
    return 1;
}

int emu_snap_poll(Thread *t)
{
    Emu *e = t->emu;
    int req = e->qs_request;
    if (!req) return 0;
    if (t->depth != 1 || !threads_ready(e) || files_open(e)) {
        if (SDL_GetTicks() - e->qs_request_time > GIVE_UP_MS) {
            e->qs_request = 0;
            set_msg(e, "Gerade nicht moeglich");
        }
        return 0;
    }
    e->qs_request = 0;
    if (req == 1) {
        do_save(e);
        return 0;
    }
    if (req == 3) {
        if (!e->boot_buf) {
            set_msg(e, "Neustart noch nicht bereit");
            return 0;
        }
        return do_load(e, t, e->boot_buf, e->boot_len, "Neustart");
    }
    if (!fetch_quicksave(e)) return 0;
    return do_load(e, t, e->qs_buf, e->qs_len, "Geladen");
}

/* Startabbild fuer "Neustart": einmal, sobald das Spiel in seiner Schleife
 * steht und der Ton laeuft (dann gibt es alle Threads; Tonthread spaetestens
 * nach 6 s angenommen). Laden setzt das Spiel auf den Startbildschirm. */
void emu_snap_boot(Thread *t)
{
    Emu *e = t->emu;
    uint32_t now = SDL_GetTicks();
    int playing = 0, i;
    if (e->boot_buf || e->boot_done || t->depth != 1) return;
    if (!e->boot_first) e->boot_first = now ? now : 1;
    for (i = 0; i < MAX_DSBUF; i++)
        if (e->dsbuf[i].used && !e->dsbuf[i].primary && e->dsbuf[i].playing) playing = 1;
    if (now - e->boot_first < 2500 || (!playing && now - e->boot_first < 6000)) return;
    if (!threads_ready(e) || files_open(e)) return;
    e->boot_done = 1;
    if (build(e, &e->boot_buf, &e->boot_len))
        emu_log(e, "Startabbild fuer Neustart: %u KB", (unsigned)(e->boot_len >> 10));
}

void emu_snap_request(Emu *e, int what)
{
    e->qs_request_time = SDL_GetTicks();
    e->qs_request = what;
}
