/* Karte der besuchten Raeume, siehe map.h.
 *
 * Adressen (Windows-Version 2018):
 *   0x4FE2FC  u16 aktueller Raum (Skriptvariable "Room")
 *   0x519804  Raumkarte des aktuellen Raums, 40 x 29 u16; Low-Byte = Klasse
 *             (beim Laden aus der Kachelart der Datei uebersetzt,
 *             0x43a5f0: Methode 0 des Klassenobjekts)
 *   [0x51BB18] Episodenobjekt: +0x14 Raumtabelle (u32 Anzahl, dann je Raum
 *              0x28 Bytes: +0 u16 Nummer, +4 Bit 2 = schon gesehen),
 *              +0x28 Klassentabelle (8 Bytes je Kachelart, +0 Objekt,
 *              [Objekt] = Vtable: +0x0C Beruehren, +0x10 Ankunft, ueber
 *              einen Verteiler nach Akteursart, Eintrag 0 = Held),
 *              +0x1CC Ereignistabelle (je Kachelart 12 Bytes: +0 Klasse,
 *              +4 Punkte beim ersten Aufheben)
 *   Gegenstand = Punkte > 0, Ankunft 0x41EF00 (aufheben) oder Beruehren
 *   0x4272E0 (Gold). */
#include "map.h"
#include "heft.h"
#include "trainer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

#define ADDR_ROOM 0x4FE2FCu
#define ADDR_LASTROOM 0x4FE2F8u   /* Raum davor (Script-Variable Lastroom) */
/* Raumwechsel wie der Konsolenbefehl des Spiels (0x43c620): NxtRoom und die
 * Startposition des Helden setzen, die Hauptschleife (0x402740) laedt den
 * Raum dann ueber 0x4391e0 */
#define ADDR_NXTROOM 0x4FE2F6u
#define ADDR_START_X 0x4FE309u
#define ADDR_START_Y 0x4FE30Au
#define MAX_PICS 32                /* Bildschirmfotos je Raum */
#define ADDR_MAP 0x519804u
#define ADDR_EPISODE 0x51BB18u
#define ADDR_HERO_PTR 0x53E9ACu
#define ARRIVE_TAKE 0x41EF00u
#define TOUCH_GOLD 0x4272E0u
#define CELLS_W 40
#define CELLS_H 29
#define TILE_W 16
#define TILE_H 12
#define ICON_PX (TILE_W * TILE_H)
#define MAX_ROOM 1000
#define MAX_ITEMS 24
#define MAX_LINKS 256              /* Durchgaenge zwischen Bereichen je Episode */
#define PIC_MAX_W 640
#define PIC_MAX_H 480

/* push ebp; mov ebp,esp; mov eax,[ebp+8]; push eax; mov edx,[eax];
 * call [edx*4 + Tabelle] */
static const uint8_t DISPATCH[12] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x50, 0x8B, 0x10, 0xFF, 0x14, 0x95};

typedef struct MapItem {
    uint8_t type;
    uint16_t count;
} MapItem;

/* Verkleinertes Bild (Mittelwert), zwischengespeichert fuer eine Groesse */
typedef struct Scaled {
    uint32_t *px;
    int w, h, ver;
} Scaled;

typedef struct MapRoom {
    int tried;                  /* Datei schon gesucht */
    int dirty;                  /* seit dem Schreiben geaendert */
    int pw, ph;                 /* Bild (0 = keins), volle Aufloesung */
    int ver;                    /* zaehlt bei jeder Aufnahme hoch */
    uint32_t pal[256];
    uint8_t *pic;               /* pw * ph Palettenindizes */
    int n_items;
    MapItem items[MAX_ITEMS];
    Scaled thumb, big, mini;    /* Raster, Auswahl, Ebenen-Leiste */
    int pics_known, n_pics;     /* Bildschirmfotos (Notizen) */
} MapRoom;

typedef struct EpMap {
    MapRoom *room[MAX_ROOM];
    int kind_known;
    uint8_t is_item[256];               /* je Klasse (Low-Byte der Raumkarte) */
    uint8_t icon_have[256];
    uint32_t icon[256][ICON_PX];
    int icons_tried, icons_dirty;
    /* Durchgaenge (Haustueren, Treppen): Raumpaare aus verschiedenen
     * Bereichen, beim Raumwechsel aufgezeichnet */
    uint16_t link_a[MAX_LINKS], link_b[MAX_LINKS];
    int n_links, links_tried, links_dirty;
} EpMap;

/* Auf dem Heap, je Episode bei Bedarf */
static EpMap *eps_p[5];

static EpMap *epm(int ep)
{
    if (ep < 0 || ep > 4) return NULL;
    if (!eps_p[ep]) eps_p[ep] = (EpMap *)calloc(1, sizeof *eps_p[ep]);
    return eps_p[ep];
}
static int cur_ep = -1, cur_room = -1, last_serial = -1;
static uint32_t room_since, last_cap, last_save;

static int open_, area, sel = -1;
static char msg[48];
static char note[64];                   /* Hinweis unten in der Karte */
static uint32_t note_until;
static int busy_now;                    /* Spiel zeigt ein Fenster */
static int confirm = -1;                /* Teleport: Raum der ersten Bestaetigung */
static int ported = -1;                 /* Teleportziel: kein Durchgang */
static NumIn num;                       /* Raumnummer eingeben (L2) */
static int viewing = -1, del_confirm;   /* Bildbetrachter: Nummer */
static int view_all;                    /* alle Bilder der Episode durchschalten */
/* geladenes Foto fuer den Betrachter */
static int view_w, view_h, view_ep = -1, view_room = -1, view_idx = -1;
static uint32_t view_pal[256];
static uint8_t *view_pic;

/* ---- Gastspeicher ---- */

static uint32_t rd32(Emu *e, uint32_t a)
{
    uint32_t v;
    if (a > EMU_MEM_SIZE - 4) return 0;
    memcpy(&v, e->mem + a, 4);
    return v;
}

static unsigned rd16(Emu *e, uint32_t a)
{
    uint16_t v;
    if (a > EMU_MEM_SIZE - 2) return 0;
    memcpy(&v, e->mem + a, 2);
    return v;
}

static int ptr_ok(uint32_t p) { return p >= 0x10000u && p < EMU_MEM_SIZE - 0x200; }

/* Methode einer Klasse fuer den Helden (Verteiler aufloesen) */
static uint32_t hero_method(Emu *e, uint32_t f)
{
    if (f >= 0x400000u && f < 0x480000u && !memcmp(e->mem + f, DISPATCH, sizeof DISPATCH))
        return rd32(e, rd32(e, f + 12));
    return f;
}

/* Welche Klassen sind Gegenstaende? Einmal je Episode bestimmen. */
static void learn_kinds(Emu *e, int ep)
{
    EpMap *m = epm(ep);
    uint32_t epo = rd32(e, ADDR_EPISODE), ev, ct;
    int t;
    if (!m || m->kind_known || !ptr_ok(epo)) return;
    ev = rd32(e, epo + 0x1CC);
    ct = rd32(e, epo + 0x28);
    if (!ptr_ok(ev) || !ptr_ok(ct)) return;
    memset(m->is_item, 0, sizeof m->is_item);
    for (t = 0; t < 128; t++) {
        uint32_t obj = rd32(e, ct + 8u * (uint32_t)t), vt;
        unsigned cls = rd32(e, ev + 12u * (uint32_t)t) & 0xFFu;
        int item = rd32(e, ev + 12u * (uint32_t)t + 4) > 0;
        if (ptr_ok(obj) && (vt = rd32(e, obj)) >= 0x466000u && vt < 0x480000u) {
            if (hero_method(e, rd32(e, vt + 0x10)) == ARRIVE_TAKE) item = 1;
            if (hero_method(e, rd32(e, vt + 0x0C)) == TOUCH_GOLD) item = 1;
        }
        if (item && cls) m->is_item[cls] = 1;
    }
    m->kind_known = 1;
}

/* Raumtabelle: gesehene Raeume in seen[] (Nummer < MAX_ROOM) */
static int seen_rooms(Emu *e, uint8_t *seen)
{
    uint32_t epo = rd32(e, ADDR_EPISODE), tab, n, i;
    int k = 0;
    memset(seen, 0, MAX_ROOM);
    if (!ptr_ok(epo) || !ptr_ok(tab = rd32(e, epo + 0x14))) return 0;
    n = rd32(e, tab);
    if (n > 400) return 0;
    for (i = 0; i < n; i++) {
        uint32_t r = tab + 4 + 0x28 * i;
        unsigned id = rd16(e, r);
        if (id < MAX_ROOM && (e->mem[r + 4] & 4)) {
            seen[id] = 1;
            k++;
        }
    }
    return k;
}

/* Gibt es den Raum in dieser Episode (auch noch nicht besucht)? */
static int room_exists(Emu *e, int id)
{
    uint32_t epo = rd32(e, ADDR_EPISODE), tab, n, i;
    if (!ptr_ok(epo) || !ptr_ok(tab = rd32(e, epo + 0x14))) return 0;
    n = rd32(e, tab);
    if (n > 400) return 0;
    for (i = 0; i < n; i++)
        if (rd16(e, tab + 4 + 0x28 * i) == (unsigned)id) return id > 0;
    return 0;
}

/* ---- Dateien ---- */

static void room_path(Emu *e, char *p, size_t n, int ep, int id)
{
    snprintf(p, n, "%s/karte/e%d_%03d.bin", e->data_dir, ep, id);
}

static void make_dir(Emu *e)
{
    char p[600];
    snprintf(p, sizeof p, "%s/karte", e->data_dir);
    MKDIR(p);
}

static void save_room(Emu *e, int ep, int id)
{
    MapRoom *r = epm(ep) ? epm(ep)->room[id] : NULL;
    char p[600];
    FILE *f;
    if (!r || !r->dirty || !r->pic || r->pw <= 0 || r->ph <= 0 || r->pw > PIC_MAX_W ||
        r->ph > PIC_MAX_H || r->n_items < 0 || r->n_items > MAX_ITEMS)
        return;
    make_dir(e);
    room_path(e, p, sizeof p, ep, id);
    if ((f = fopen(p, "wb")) == NULL) return;
    fwrite("RKM1", 1, 4, f);
    fwrite(&r->pw, sizeof r->pw, 1, f);
    fwrite(&r->ph, sizeof r->ph, 1, f);
    fwrite(r->pal, sizeof r->pal, 1, f);
    fwrite(r->pic, 1, (size_t)(r->pw * r->ph), f);
    fwrite(&r->n_items, sizeof r->n_items, 1, f);
    fwrite(r->items, sizeof r->items[0], (size_t)r->n_items, f);
    fclose(f);
    r->dirty = 0;
}

/* Raum holen; beim ersten Mal aus der Datei laden (falls vorhanden) */
static MapRoom *get_room(Emu *e, int ep, int id)
{
    MapRoom **slot;
    char p[600], mg[4];
    FILE *f;
    if (!epm(ep)) return NULL;
    slot = &epm(ep)->room[id];
    if (!*slot && (*slot = (MapRoom *)calloc(1, sizeof **slot)) == NULL) return NULL;
    if (!(*slot)->tried) {
        MapRoom *r = *slot;
        r->tried = 1;
        room_path(e, p, sizeof p, ep, id);
        if ((f = fopen(p, "rb")) != NULL) {
            int pw = 0, ph = 0, n = 0;
            if (fread(mg, 1, 4, f) == 4 && !memcmp(mg, "RKM1", 4) &&
                fread(&pw, sizeof pw, 1, f) == 1 && fread(&ph, sizeof ph, 1, f) == 1 &&
                pw > 0 && ph > 0 && pw <= PIC_MAX_W && ph <= PIC_MAX_H &&
                fread(r->pal, sizeof r->pal, 1, f) == 1 &&
                (r->pic = (uint8_t *)malloc((size_t)(pw * ph))) != NULL &&
                fread(r->pic, 1, (size_t)(pw * ph), f) == (size_t)(pw * ph) &&
                fread(&n, sizeof n, 1, f) == 1 && n >= 0 && n <= MAX_ITEMS &&
                fread(r->items, sizeof r->items[0], (size_t)n, f) == (size_t)n) {
                r->pw = pw;
                r->ph = ph;
                r->n_items = n;
                r->ver++;
            } else {
                free(r->pic);
                r->pic = NULL;
            }
            fclose(f);
        }
    }
    return *slot;
}

static void icons_io(Emu *e, int ep, int write)
{
    EpMap *m = epm(ep);
    char p[600];
    FILE *f;
    if (!m) return;
    snprintf(p, sizeof p, "%s/karte/e%d_symbole.bin", e->data_dir, ep);
    if (write) {
        if (!m->icons_dirty) return;
        make_dir(e);
        if ((f = fopen(p, "wb")) == NULL) return;
        fwrite(m->icon_have, 1, sizeof m->icon_have, f);
        fwrite(m->icon, 1, sizeof m->icon, f);
        fclose(f);
        m->icons_dirty = 0;
    } else {
        if (m->icons_tried) return;
        m->icons_tried = 1;
        if ((f = fopen(p, "rb")) == NULL) return;
        if (fread(m->icon_have, 1, sizeof m->icon_have, f) != sizeof m->icon_have ||
            fread(m->icon, 1, sizeof m->icon, f) != sizeof m->icon)
            memset(m->icon_have, 0, sizeof m->icon_have);
        fclose(f);
    }
}

static void links_io(Emu *e, int ep, int write)
{
    EpMap *m = epm(ep);
    char p[600], mg[4];
    FILE *f;
    int n = 0, i;
    if (!m) return;
    snprintf(p, sizeof p, "%s/karte/e%d_tueren.bin", e->data_dir, ep);
    if (write) {
        if (!m->links_dirty) return;
        make_dir(e);
        if ((f = fopen(p, "wb")) == NULL) return;
        fwrite("RKT1", 1, 4, f);
        fwrite(&m->n_links, sizeof m->n_links, 1, f);
        for (i = 0; i < m->n_links; i++) {
            fwrite(&m->link_a[i], 2, 1, f);
            fwrite(&m->link_b[i], 2, 1, f);
        }
        fclose(f);
        m->links_dirty = 0;
        return;
    }
    if (m->links_tried) return;
    m->links_tried = 1;
    if ((f = fopen(p, "rb")) == NULL) return;
    if (fread(mg, 1, 4, f) == 4 && !memcmp(mg, "RKT1", 4) && fread(&n, sizeof n, 1, f) == 1 &&
        n >= 0 && n <= MAX_LINKS) {
        for (i = 0; i < n; i++) {
            uint16_t a, b;
            if (fread(&a, 2, 1, f) != 1 || fread(&b, 2, 1, f) != 1) break;
            if (a < MAX_ROOM && b < MAX_ROOM) {
                m->link_a[m->n_links] = a;
                m->link_b[m->n_links++] = b;
            }
        }
    }
    fclose(f);
}

/* Durchgang merken, wenn zwei Raeume in verschiedenen Bereichen liegen */
static void add_link(Emu *e, int ep, int a, int b)
{
    EpMap *m = epm(ep);
    int i;
    if (!m || a <= 0 || b <= 0 || a >= MAX_ROOM || b >= MAX_ROOM || a / 100 == b / 100) return;
    links_io(e, ep, 0);
    for (i = 0; i < m->n_links; i++)
        if ((m->link_a[i] == a && m->link_b[i] == b) || (m->link_a[i] == b && m->link_b[i] == a)) return;
    if (m->n_links >= MAX_LINKS) return;
    m->link_a[m->n_links] = (uint16_t)a;
    m->link_b[m->n_links++] = (uint16_t)b;
    m->links_dirty = 1;
}

/* Andere Enden der Durchgaenge eines Raums */
static int links_of(Emu *e, int ep, int id, int *out, int max)
{
    EpMap *m = epm(ep);
    int i, n = 0;
    if (!m) return 0;
    links_io(e, ep, 0);
    for (i = 0; i < m->n_links && n < max; i++) {
        if (m->link_a[i] == id) out[n++] = m->link_b[i];
        else if (m->link_b[i] == id) out[n++] = m->link_a[i];
    }
    return n;
}

/* Ebenen: Bereiche, die durch einen Durchgang an derselben Stelle (gleiche
 * Zehner und Einer, z. B. 42 - 142 - 242: Haus, innen, Keller) verbunden
 * sind, liegen uebereinander. Liefert sie als Bitmaske, samt `a` selbst. */
static unsigned level_group(Emu *e, int ep, int a)
{
    EpMap *m = epm(ep);
    unsigned g = 1u << a, old = 0;
    int i;
    if (!m) return g;
    links_io(e, ep, 0);
    while (g != old) {
        old = g;
        for (i = 0; i < m->n_links; i++) {
            int x = m->link_a[i], y = m->link_b[i];
            if (x % 100 == y % 100 && (g & (1u << x / 100 | 1u << y / 100))) g |= 1u << x / 100 | 1u << y / 100;
        }
    }
    return g;
}

/* Gesehene Raeume uebereinander an der Stelle von id, von oben nach unten */
static int levels_at(const uint8_t *seen, unsigned group, int id, int *out)
{
    int a, n = 0;
    for (a = 0; a < 10; a++)
        if ((group & 1u << a) && seen[a * 100 + id % 100]) out[n++] = a * 100 + id % 100;
    return n;
}

/* Naechsthoehere Ebene ueber Bereich a an Stelle p, 0 = keine */
static int level_above(const uint8_t *seen, unsigned group, int a, int p)
{
    while (--a >= 0)
        if ((group & 1u << a) && seen[a * 100 + p]) return a * 100 + p;
    return 0;
}

/* ---- Bildschirmfotos ---- */

static void pic_path(Emu *e, char *p, size_t n, int ep, int id, int k)
{
    snprintf(p, n, "%s/karte/e%d_%03d_bild%02d.bin", e->data_dir, ep, id, k + 1);
}

static int pics_count(Emu *e, int ep, int id)
{
    MapRoom *r = get_room(e, ep, id);
    char p[600];
    FILE *f;
    if (!r) return 0;
    if (!r->pics_known) {
        r->pics_known = 1;
        for (r->n_pics = 0; r->n_pics < MAX_PICS; r->n_pics++) {
            pic_path(e, p, sizeof p, ep, id, r->n_pics);
            if ((f = fopen(p, "rb")) == NULL) break;
            fclose(f);
        }
    }
    return r->n_pics;
}

int map_snapshot(Emu *e, int *room)
{
    int ep = game_episode(e), id = (int)rd16(e, ADDR_ROOM), k, fw, fh, y;
    char p[600];
    FILE *f;
    if (room) *room = id;
    if (ep < 0 || id <= 0 || id >= MAX_ROOM) return -1;
    k = pics_count(e, ep, id);
    if (k >= MAX_PICS) return 0;
    make_dir(e);
    pic_path(e, p, sizeof p, ep, id, k);
    if ((f = fopen(p, "wb")) == NULL) return 0;
    SDL_LockMutex(e->frame_lock);
    fw = e->frame_w > 640 ? 640 : e->frame_w;
    fh = e->frame_h > 480 ? 480 : e->frame_h;
    fwrite("RKB1", 1, 4, f);
    fwrite(&fw, sizeof fw, 1, f);
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(e->palette, sizeof e->palette[0], 256, f);
    for (y = 0; y < fh; y++) fwrite(e->frame + y * 640, 1, (size_t)fw, f);
    SDL_UnlockMutex(e->frame_lock);
    if (fclose(f) != 0) return 0;
    get_room(e, ep, id)->n_pics = k + 1;
    return k + 1;
}

static int photo_load(Emu *e, int ep, int id, int k)
{
    char p[600], mg[4];
    FILE *f;
    int w = 0, h = 0, ok = 0;
    if (view_pic && view_ep == ep && view_room == id && view_idx == k) return 1;
    free(view_pic);
    view_pic = NULL;
    view_idx = -1;
    pic_path(e, p, sizeof p, ep, id, k);
    if ((f = fopen(p, "rb")) == NULL) return 0;
    if (fread(mg, 1, 4, f) == 4 && !memcmp(mg, "RKB1", 4) && fread(&w, sizeof w, 1, f) == 1 &&
        fread(&h, sizeof h, 1, f) == 1 && w > 0 && h > 0 && w <= 640 && h <= 480 &&
        fread(view_pal, sizeof view_pal, 1, f) == 1 &&
        (view_pic = (uint8_t *)malloc((size_t)(w * h))) != NULL &&
        fread(view_pic, 1, (size_t)(w * h), f) == (size_t)(w * h))
        ok = 1;
    fclose(f);
    if (!ok) {
        free(view_pic);
        view_pic = NULL;
        return 0;
    }
    view_w = w;
    view_h = h;
    view_ep = ep;
    view_room = id;
    view_idx = k;
    return 1;
}

/* Foto k loeschen, die folgenden ruecken nach */
static void pic_delete(Emu *e, int ep, int id, int k)
{
    MapRoom *r = get_room(e, ep, id);
    char a[600], b[600];
    int n = pics_count(e, ep, id), i;
    if (!r || k < 0 || k >= n) return;
    pic_path(e, a, sizeof a, ep, id, k);
    remove(a);
    for (i = k + 1; i < n; i++) {
        pic_path(e, a, sizeof a, ep, id, i);
        pic_path(e, b, sizeof b, ep, id, i - 1);
        rename(a, b);
    }
    r->n_pics = n - 1;
    free(view_pic);
    view_pic = NULL;
    view_idx = -1;
}

/* Held in Raum id bringen (gleiche Feldposition wie jetzt) */
static int teleport_room(Emu *e, int id)
{
    uint32_t hp = rd32(e, ADDR_HERO_PTR);
    uint16_t r = (uint16_t)id;
    if (!ptr_ok(hp)) return 0;
    emu_baton_lock(e);
    e->mem[ADDR_START_X] = e->mem[hp + 9];
    e->mem[ADDR_START_Y] = e->mem[hp + 10];
    memcpy(e->mem + ADDR_NXTROOM, &r, 2);
    ported = id;
    emu_baton_unlock(e);
    return 1;
}

static void set_note(const char *s)
{
    snprintf(note, sizeof note, "%s", s);
    note_until = SDL_GetTicks() + 3000;
}

void map_save_all(Emu *e)
{
    int ep, id;
    for (ep = 0; ep < 5; ep++) {
        if (!eps_p[ep]) continue;
        for (id = 0; id < MAX_ROOM; id++)
            if (eps_p[ep]->room[id] && eps_p[ep]->room[id]->dirty) save_room(e, ep, id);
        icons_io(e, ep, 1);
        links_io(e, ep, 1);
    }
}

/* ---- Aufnahme ---- */

static void capture(Emu *e, int ep, int id)
{
    EpMap *m = epm(ep);
    MapRoom *r = get_room(e, ep, id);
    uint32_t hp = rd32(e, ADDR_HERO_PTR);
    int hx = -1, hy = -1, y, i, fw, fh;
    int count[256];
    if (!r) return;
    if (ptr_ok(hp)) {
        hx = e->mem[hp + 9];
        hy = e->mem[hp + 10];
    }
    learn_kinds(e, ep);
    icons_io(e, ep, 0);
    memset(count, 0, sizeof count);
    SDL_LockMutex(e->frame_lock);
    fw = e->frame_w;
    fh = e->frame_h;
    if (e->frame_serial == last_serial || fw < CELLS_W * TILE_W || fh < (CELLS_H - 1) * TILE_H) {
        SDL_UnlockMutex(e->frame_lock);
        return;
    }
    last_serial = e->frame_serial;
    if (fw > PIC_MAX_W) fw = PIC_MAX_W;
    if (fh > PIC_MAX_H) fh = PIC_MAX_H;
    if (!r->pic || r->pw * r->ph != fw * fh) {
        free(r->pic);
        r->pw = r->ph = 0;
        if ((r->pic = (uint8_t *)malloc((size_t)(fw * fh))) == NULL) {
            SDL_UnlockMutex(e->frame_lock);
            return;
        }
    }
    r->pw = fw;
    r->ph = fh;
    for (y = 0; y < fh; y++) memcpy(r->pic + y * fw, e->frame + y * 640, (size_t)fw);
    memcpy(r->pal, e->palette, sizeof r->pal);
    r->ver++;
    /* Gegenstaende zaehlen, fehlende Symbole aus dem Bild schneiden
     * (Zeile 0 liegt unter der Statuszeile) */
    for (i = 0; i < CELLS_W * CELLS_H; i++) {
        unsigned t = rd16(e, ADDR_MAP + 2u * (uint32_t)i) & 0xFFu;
        int cx = i % CELLS_W, cy = i / CELLS_W;
        if (!m->is_item[t] || cy == 0) continue;
        count[t]++;
        if (!m->icon_have[t] && !(cx == hx && cy == hy) && (cy + 1) * TILE_H <= fh) {
            int px, py;
            for (py = 0; py < TILE_H; py++)
                for (px = 0; px < TILE_W; px++)
                    m->icon[t][py * TILE_W + px] =
                        0xFF000000u | e->palette[e->frame[(cy * TILE_H + py) * 640 + cx * TILE_W + px]];
            m->icon_have[t] = 1;
            m->icons_dirty = 1;
        }
    }
    SDL_UnlockMutex(e->frame_lock);
    r->n_items = 0;
    for (i = 0; i < 256 && r->n_items < MAX_ITEMS; i++) {
        if (!count[i]) continue;
        r->items[r->n_items].type = (uint8_t)i;
        r->items[r->n_items].count = (uint16_t)count[i];
        r->n_items++;
    }
    r->tried = 1;
    r->dirty = 1;
}

void map_tick(Emu *e, int busy, uint32_t now)
{
    busy_now = busy;
    int ep = game_episode(e), id = (int)rd16(e, ADDR_ROOM);
    if (ep < 0 || id <= 0 || id >= MAX_ROOM || !ptr_ok(rd32(e, ADDR_HERO_PTR))) return;
    if (ep != cur_ep || id != cur_room) {
        int last = (int)rd16(e, ADDR_LASTROOM);
        if (cur_ep >= 0 && cur_room > 0) {
            save_room(e, cur_ep, cur_room);
            icons_io(e, cur_ep, 1);
        }
        /* Bereichswechsel = Durchgang (auch nach Schnellladen ueber Lastroom) */
        if (id != ported) {
            if (cur_ep == ep) add_link(e, ep, cur_room, id);
            if (last != id) add_link(e, ep, last, id);
            links_io(e, ep, 1);
        }
        ported = -1;
        cur_ep = ep;
        cur_room = id;
        room_since = now;
        return;
    }
    /* Raumname-Banner und Einblendungen abwarten, dann jede Sekunde */
    if (busy || open_ || (int32_t)(now - room_since) < 1500 || (int32_t)(now - last_cap) < 1000) return;
    last_cap = now;
    capture(e, ep, id);
    if ((int32_t)(now - last_save) > 30000) {
        last_save = now;
        save_room(e, ep, id);
        icons_io(e, ep, 1);
    }
}

/* ---- Anzeige ---- */

int map_is_open(void) { return open_; }
void map_close(void) { open_ = 0; viewing = -1; view_all = 0; confirm = -1; num.open = 0; heft_close(); }

/* Bereiche (Hunderter) mit gesehenen Raeumen */
static int areas(const uint8_t *seen, int *list)
{
    int a, id, n = 0;
    for (a = 0; a < 10; a++) {
        for (id = a * 100; id < a * 100 + 100; id++)
            if (seen[id]) break;
        if (id < a * 100 + 100) list[n++] = a;
    }
    return n;
}

void map_open(Emu *e)
{
    uint8_t seen[MAX_ROOM];
    int ep = game_episode(e);
    open_ = 1;
    msg[0] = 0;
    viewing = -1;
    confirm = -1;
    num.open = 0;
    note[0] = 0;
    if (ep < 0) {
        snprintf(msg, sizeof msg, "Kein Spiel geladen");
        sel = -1;
        return;
    }
    seen_rooms(e, seen);
    sel = cur_ep == ep && cur_room > 0 ? cur_room : -1;
    if (sel < 0) {
        int id;
        for (id = 0; id < MAX_ROOM && !seen[id]; id++) {}
        sel = id < MAX_ROOM ? id : -1;
    }
    area = sel >= 0 ? sel / 100 : 0;
    if (cur_ep == ep && cur_room > 0) save_room(e, ep, cur_room);
}

/* Naechster gesehener Raum in Richtung (dx, dy) im selben Bereich */
static int step_sel(const uint8_t *seen, int from, int dx, int dy)
{
    int best = -1, bd = 1 << 30, id;
    int fx = from % 10, fy = (from % 100) / 10, base = from / 100 * 100;
    for (id = base; id < base + 100; id++) {
        int x = id % 10, y = (id % 100) / 10, along, side, d;
        if (!seen[id] || id == from) continue;
        along = dx ? (x - fx) * dx : (y - fy) * dy;
        side = dx ? abs(y - fy) : abs(x - fx);
        if (along <= 0) continue;
        d = along * along + 4 * side * side;
        if (d < bd) {
            bd = d;
            best = id;
        }
    }
    return best >= 0 ? best : from;
}

/* Raeume der Episode mit Fotos, aufsteigend; liefert die Anzahl */
static int pic_rooms(Emu *e, int ep, int *out)
{
    uint8_t seen[MAX_ROOM];
    int id, n = 0;
    seen_rooms(e, seen);
    if (cur_ep == ep && cur_room > 0 && cur_room < MAX_ROOM) seen[cur_room] = 1;
    for (id = 1; id < MAX_ROOM; id++)
        if (seen[id] && pics_count(e, ep, id)) out[n++] = id;
    return n;
}

/* Alle Bilder: Nummer des gezeigten Bildes (ab 1) und Gesamtzahl */
static int all_pos(Emu *e, int ep, int *total)
{
    int rooms[MAX_ROOM], n = pic_rooms(e, ep, rooms), i, k = 0, pos = 0;
    for (i = 0; i < n; i++) {
        if (rooms[i] == sel) pos = k + viewing + 1;
        k += pics_count(e, ep, rooms[i]);
    }
    *total = k;
    return pos;
}

/* Alle Bilder: ein Bild weiter (dir = +1/-1), ueber Raumgrenzen, im Kreis */
static void all_step(Emu *e, int ep, int dir)
{
    int rooms[MAX_ROOM], n = pic_rooms(e, ep, rooms), i;
    if (!n) {
        viewing = -1;
        view_all = 0;
        return;
    }
    if (sel >= 0 && viewing + dir >= 0 && viewing + dir < pics_count(e, ep, sel)) {
        viewing += dir;
        return;
    }
    for (i = 0; i < n && rooms[i] < sel; i++) {}
    if (dir > 0) {
        if (i < n && rooms[i] == sel) i++;
        i %= n;
        sel = rooms[i];
        viewing = 0;
    } else {
        i = (i + n - 1) % n;
        sel = rooms[i];
        viewing = pics_count(e, ep, sel) - 1;
    }
}

int map_key(Emu *e, int vk)
{
    uint8_t seen[MAX_ROOM];
    int list[10], n, i;
    if (!open_) return 0;
    if (viewing >= 0) {             /* Bildbetrachter */
        int ep = game_episode(e);
        n = sel >= 0 ? pics_count(e, ep, sel) : 0;
        if (view_all && (vk == 0x25 || vk == 0x27)) all_step(e, ep, vk == 0x27 ? 1 : -1);
        else if (vk == 0x25 && n) viewing = (viewing + n - 1) % n;
        else if (vk == 0x27 && n) viewing = (viewing + 1) % n;
        else if (vk == 0x70) {      /* Dreieck zweimal: loeschen */
            if (del_confirm) {
                pic_delete(e, ep, sel, viewing);
                del_confirm = 0;
                n = pics_count(e, ep, sel);
                if (viewing >= n) viewing = n - 1;
                if (view_all && !n) {
                    viewing = 0;            /* naechster Raum mit Bildern */
                    all_step(e, ep, 1);
                } else if (!n)
                    viewing = -1;
                return 1;
            }
            del_confirm = 1;
            return 1;
        } else if (vk == 0x1B || vk == 0x76 || (vk == 0x09 && view_all)) {
            viewing = -1;
            view_all = 0;
            if (sel >= 0) area = sel / 100;    /* Karte beim zuletzt gezeigten Raum */
        } else if (vk == 0x7A) {
            viewing = -1;
            view_all = 0;
            open_ = 0;
            return 2;
        }
        del_confirm = 0;
        return 1;
    }
    if (num.open) {                 /* Raumnummer: Enter teleportiert sofort */
        char t[64];
        if (vk == 0x7A) {
            map_close();
            return 2;
        }
        if (num_key(&num, vk) <= 0) return 1;
        if (cur_ep == game_episode(e) && num.val == cur_room) snprintf(t, sizeof t, "Du bist schon in diesem Raum");
        else if (!room_exists(e, num.val)) snprintf(t, sizeof t, "Raum %d gibt es hier nicht", num.val);
        else if (busy_now) snprintf(t, sizeof t, "Erst Fenster im Spiel schliessen");
        else if (!teleport_room(e, num.val)) snprintf(t, sizeof t, "Kein Held");
        else {
            open_ = 0;
            return 2;
        }
        set_note(t);
        return 1;
    }
    if (game_episode(e) >= 0 && (vk == 0x2D || (vk >= '0' && vk <= '9') || (vk >= 0x60 && vk <= 0x69))) {
        num_open(&num, vk == 0x2D && sel > 0 ? sel : 0);
        if (vk != 0x2D) num_key(&num, vk);
        confirm = -1;
        return 1;
    }
    if (vk != 0x70) confirm = -1;
    seen_rooms(e, seen);
    if (sel >= 0 && sel < MAX_ROOM && cur_ep == game_episode(e) && sel == cur_room) seen[sel] = 1;
    switch (vk) {
    case 0x25: case 0x27: case 0x26: case 0x28: {
        int dx = vk == 0x25 ? -1 : vk == 0x27, dy = vk == 0x26 ? -1 : vk == 0x28, to;
        if (sel < 0) break;
        to = step_sel(seen, sel, dx, dy);
        if (to == sel) {                /* sonst auf die abgedunkelte Ebene darueber */
            uint8_t up[MAX_ROOM];
            unsigned g = level_group(e, game_episode(e), sel / 100);
            int base = sel / 100 * 100;
            memset(up, 0, sizeof up);
            for (i = 0; i < 100; i++)
                if (!seen[base + i]) up[base + i] = level_above(seen, g, base / 100, i) != 0;
            to = step_sel(up, sel, dx, dy);
            if (to != sel) to = level_above(seen, g, base / 100, to % 100);
        }
        sel = to;
        break;
    }
    case 0x21: case 0x22:           /* Bild hoch/runter, L1/R1: Bereich wechseln */
        n = areas(seen, list);
        if (n < 2) break;
        for (i = 0; i < n && list[i] != area; i++) {}
        i = vk == 0x21 ? (i + n - 1) % n : (i + 1) % n;
        area = list[i];
        {   /* an derselben Stelle bleiben, sonst der naechstgelegene Raum */
            int id, best = -1, bd = 1 << 30, p = sel >= 0 ? sel % 100 : 0;
            for (id = area * 100; id < area * 100 + 100; id++) {
                int dx = id % 10 - p % 10, dy = id % 100 / 10 - p / 10, d = dx * dx + dy * dy;
                if (seen[id] && d < bd) {
                    bd = d;
                    best = id;
                }
            }
            if (bd && cur_ep == game_episode(e) && cur_room / 100 == area) best = cur_room;
            sel = best;
        }
        break;
    case 0x0D: {                    /* Kreuz/Enter: durch den Durchgang */
        static int turn;
        int to[8], k = sel >= 0 ? links_of(e, game_episode(e), sel, to, 8) : 0;
        if (k) sel = to[turn++ % k];
        break;
    }
    case 0x09: {                    /* R2/Tab: alle Bilder der Episode */
        int rooms[MAX_ROOM], ep = game_episode(e);
        if (ep < 0 || !pic_rooms(e, ep, rooms)) {
            set_note("Noch keine Bilder (L3+Viereck / F7)");
            break;
        }
        sel = rooms[0];
        viewing = 0;
        view_all = 1;
        del_confirm = 0;
        break;
    }
    case 0x76: {                    /* Viereck/F7: Fotos des Raums ansehen */
        int ep = game_episode(e);
        if (sel >= 0 && pics_count(e, ep, sel)) {
            viewing = 0;
            del_confirm = 0;
        } else
            set_note("Keine Bilder in diesem Raum (L3+Viereck / F7)");
        break;
    }
    case 0x70: {                    /* Dreieck/F1 zweimal: Teleport in den Raum */
        int ep = game_episode(e);
        char t[64];
        if (sel < 0 || ep < 0) break;
        if (cur_ep == ep && sel == cur_room) {
            set_note("Du bist schon in diesem Raum");
            break;
        }
        if (busy_now) {
            set_note("Erst Fenster im Spiel schliessen");
            break;
        }
        if (confirm != sel) {
            confirm = sel;
            snprintf(t, sizeof t, "Nochmal Dreieck: Teleport nach Raum %d", sel);
            set_note(t);
            break;
        }
        confirm = -1;
        if (!teleport_room(e, sel)) {
            set_note("Kein Held");
            break;
        }
        open_ = 0;
        return 2;                   /* alles zu, gleich weiterspielen */
    }
    case 'H':                       /* Options/H: Infoheft beim gewaehlten Raum */
        if (!heft_open(e, game_episode(e), sel)) set_note("Kein Infoheft vorhanden (Ordner hefte)");
        break;
    case 0x1B: open_ = 0; break;
    case 0x7A: open_ = 0; return 2;
    default: break;
    }
    if (sel >= 0) area = sel / 100;
    return 1;
}

/* Verkleinern: haeufigste Farbe im Quellrechteck jedes Zielpixels
 * (hoechstens 8 x 8 Stichproben). Ein Mittelwert machte die Pixelgrafik
 * matschig, die haeufigste Farbe bleibt kraeftig und ruhig. Ergebnis fuer
 * diese Groesse merken. */
static const uint32_t *scaled(MapRoom *r, Scaled *s, int dw, int dh)
{
    int x, y;
    if (s->px && s->w == dw && s->h == dh && s->ver == r->ver) return s->px;
    free(s->px);
    s->px = (uint32_t *)malloc(sizeof *s->px * (size_t)(dw * dh));
    if (!s->px) return NULL;
    s->w = dw;
    s->h = dh;
    s->ver = r->ver;
    for (y = 0; y < dh; y++) {
        int sy0 = y * r->ph / dh, sy1 = (y + 1) * r->ph / dh, ys;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        ys = (sy1 - sy0 + 7) / 8;
        for (x = 0; x < dw; x++) {
            int sx0 = x * r->pw / dw, sx1 = (x + 1) * r->pw / dw, xs, sx, sy, k, best = 0;
            uint8_t idx[64], cnt[64], n = 0;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            xs = (sx1 - sx0 + 7) / 8;
            for (sy = sy0; sy < sy1; sy += ys)
                for (sx = sx0; sx < sx1; sx += xs) {
                    uint8_t c = r->pic[sy * r->pw + sx];
                    for (k = 0; k < n && idx[k] != c; k++) {}
                    if (k == n) {
                        if (n == 64) continue;
                        idx[n] = c;
                        cnt[n++] = 0;
                    }
                    cnt[k]++;
                }
            for (k = 1; k < n; k++)
                if (cnt[k] > cnt[best]) best = k;
            s->px[y * dw + x] = 0xFF000000u | r->pal[idx[best]];
        }
    }
    return s->px;
}

/* Bild eines Raums verkleinert in ein Rechteck */
static void blit_room(MapRoom *r, Scaled *s, uint32_t *pix, int pitch, int w, int h, int x0, int y0, int dw, int dh)
{
    const uint32_t *src;
    int x, y;
    if (dw <= 0 || dh <= 0 || !(src = scaled(r, s, dw, dh))) return;
    for (y = 0; y < dh; y++) {
        if (y0 + y < 0 || y0 + y >= h) continue;
        for (x = 0; x < dw; x++)
            if (x0 + x >= 0 && x0 + x < w) pix[(y0 + y) * pitch + x0 + x] = src[y * dw + x];
    }
}

void map_draw(Emu *e, uint32_t *pix, int pitch, int w, int h)
{
    static const uint32_t bg = 0xFF0000AAu, fg = 0xFFFFFFFFu, hi = 0xFFFFFF55u, dim = 0xFF55FFFFu;
    static const uint32_t nopic = 0xFF555555u;
    static const char *const names[5] = {"ROBOT Junior", "ROBOT I", "ROBOT II", "ROBOT III", "ROBOT IV"};
    uint8_t seen[MAX_ROOM];
    char s[96];
    int ep = game_episode(e), id, minx = 9, maxx = 0, miny = 9, maxy = 0, cols, rows, cw, ch, gx, gy;
    unsigned group;
    int list[10], n_areas, k, i, gw = 372, gh = h - 60, px0 = 392;
    int cw_clip = 14 + gw, ch_clip = 26 + gh;   /* Raster nicht ueber den Rand */
    if (!open_) return;
    ui_rect(pix, pitch, w, h, 0, 0, w, h, bg, 1);
    ui_rect(pix, pitch, w, h, 2, 2, w - 4, h - 4, dim, 0);
    if (ep < 0 || msg[0]) {
        ui_text(e, pix, pitch, w, h, 16, 16, msg[0] ? msg : "Kein Spiel geladen", hi);
        ui_text(e, pix, pitch, w, h, 16, h - 16, "Esc/Kreis: zur\x81" "ck", dim);
        return;
    }
    if (viewing >= 0 && sel >= 0) {
        /* Foto ganz zeigen (verkleinert, falls groesser als die Flaeche) */
        int n = pics_count(e, ep, sel), dw, dh, x0, y0, x, y;
        if (viewing < n && photo_load(e, ep, sel, viewing)) {
            dw = view_w;
            dh = view_h;
            if (dw > w - 4 || dh > h - 16) {
                if ((w - 4) * view_h <= (h - 16) * view_w) {
                    dw = w - 4;
                    dh = view_h * dw / view_w;
                } else {
                    dh = h - 16;
                    dw = view_w * dh / view_h;
                }
            }
            x0 = (w - dw) / 2;
            y0 = (h - 14 - dh) / 2;
            for (y = 0; y < dh; y++)
                for (x = 0; x < dw; x++)
                    pix[(y0 + y) * pitch + x0 + x] =
                        0xFF000000u | view_pal[view_pic[(y * view_h / dh) * view_w + x * view_w / dw]];
        }
        ui_rect(pix, pitch, w, h, 0, h - 14, w, 14, bg, 1);
        if (view_all) {
            int total, pos = all_pos(e, ep, &total);
            snprintf(s, sizeof s, del_confirm ? "Alle %d/%d  Raum %d (%d/%d)  Nochmal Dreieck: l\x94schen"
                                              : "Alle %d/%d  Raum %d (%d/%d)  Pfeile  Dreieck: l\x94schen  Kreis: zur\x81" "ck",
                     pos, total, sel, viewing + 1, n);
        } else
            snprintf(s, sizeof s, del_confirm ? "Raum %d Bild %d/%d  Nochmal Dreieck: l\x94schen"
                                              : "Raum %d Bild %d/%d  Pfeile  Dreieck: l\x94schen  Kreis: zur\x81" "ck",
                     sel, viewing + 1, n);
        ui_text(e, pix, pitch, w, h, 6, h - 11, s, del_confirm ? hi : fg);
        return;
    }
    seen_rooms(e, seen);
    if (cur_ep == ep && cur_room > 0 && cur_room < MAX_ROOM) seen[cur_room] = 1;
    n_areas = areas(seen, list);
    for (k = 0; k < n_areas && list[k] != area; k++) {}
    snprintf(s, sizeof s, "Karte %s", names[ep]);
    ui_text(e, pix, pitch, w, h, 12, 8, s, dim);
    if (n_areas > 1) {
        snprintf(s, sizeof s, "Bereich %d/%d", k < n_areas ? k + 1 : 1, n_areas);
        ui_text(e, pix, pitch, w, h, 12 + 8 * 20, 8, s, fg);
    }
    /* Raster des Bereichs: nur so gross wie die gesehenen Raeume; Ebenen
     * uebereinander teilen sich ein Raster, damit nichts verrutscht */
    group = level_group(e, ep, area);
    for (id = 0; id < MAX_ROOM; id++) {
        int x = id % 10, y = (id % 100) / 10;
        if (!seen[id] || !(group & 1u << id / 100)) continue;
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
    }
    if (minx > maxx) {
        minx = maxx = 0;
        miny = maxy = 0;
    }
    cols = maxx - minx + 1;
    rows = maxy - miny + 1;
    cw = gw / cols;
    if (cw > 120) cw = 120;
    ch = cw * 348 / 640;              /* Raum: 640 x 348 Pixel */
    if (ch * rows > gh) {
        ch = gh / rows;
        cw = ch * 640 / 348;
    }
    /* Nicht kleiner als 72 Pixel: lieber scrollen, damit die Bilder
     * erkennbar bleiben; die Auswahl bleibt im Blick */
    if (cw < 72) {
        cw = 72;
        ch = cw * 348 / 640;
    }
    gx = 12 + (gw - cw * cols) / 2;
    gy = 24 + (gh - ch * rows) / 2;
    if (cw * cols > gw) {
        int sx = sel >= 0 && sel / 100 == area ? sel % 10 - minx : 0;
        gx = 12 + gw / 2 - sx * cw - cw / 2;
        if (gx > 12) gx = 12;
        if (gx + cw * cols < 12 + gw) gx = 12 + gw - cw * cols;
    }
    if (ch * rows > gh) {
        int sy = sel >= 0 && sel / 100 == area ? (sel % 100) / 10 - miny : 0;
        gy = 24 + gh / 2 - sy * ch - ch / 2;
        if (gy > 24) gy = 24;
        if (gy + ch * rows < 24 + gh) gy = 24 + gh - ch * rows;
    }
    for (id = area * 100; id < area * 100 + 100; id++) {
        int x = id % 10, y = (id % 100) / 10, cx, cy;
        MapRoom *r;
        if (x < minx || x > maxx || y < miny || y > maxy) continue;
        cx = gx + (x - minx) * cw;
        cy = gy + (y - miny) * ch;
        if (!seen[id]) {                /* Ebene darueber, abgedunkelt */
            int up = level_above(seen, group, area, id % 100), px, py;
            if (!up || cx + cw <= 10 || cx >= 14 + gw || cy + ch <= 22 || cy >= 26 + gh) continue;
            r = get_room(e, ep, up);
            if (r && r->pw) blit_room(r, &r->thumb, pix, pitch, cw_clip, ch_clip, cx + 1, cy + 1, cw - 2, ch - 2);
            else ui_rect(pix, pitch, cw_clip, ch_clip, cx + 1, cy + 1, cw - 2, ch - 2, nopic, 1);
            for (py = cy + 1 < 0 ? 0 : cy + 1; py < cy + ch - 1 && py < ch_clip; py++)
                for (px = cx + 1 < 0 ? 0 : cx + 1; px < cx + cw - 1 && px < cw_clip; px++) {
                    uint32_t c = pix[py * pitch + px];
                    pix[py * pitch + px] = 0xFF000000u | (c >> 2 & 0x3F3F3Fu);
                }
            continue;
        }
        r = get_room(e, ep, id);
        if (cx + cw <= 10 || cx >= 14 + gw || cy + ch <= 22 || cy >= 26 + gh) continue;
        if (r && r->pw) blit_room(r, &r->thumb, pix, pitch, cw_clip, ch_clip, cx + 1, cy + 1, cw - 2, ch - 2);
        else ui_rect(pix, pitch, cw_clip, ch_clip, cx + 1, cy + 1, cw - 2, ch - 2, nopic, 1);
        if (pics_count(e, ep, id)) {           /* Fotos: kleines weisses Blatt */
            ui_rect(pix, pitch, cw_clip, ch_clip, cx + 3, cy + 3, 9, 11, 0xFF000000u, 1);
            ui_rect(pix, pitch, cw_clip, ch_clip, cx + 4, cy + 4, 7, 9, fg, 1);
            ui_rect(pix, pitch, cw_clip, ch_clip, cx + 5, cy + 6, 5, 1, 0xFF000000u, 1);
            ui_rect(pix, pitch, cw_clip, ch_clip, cx + 5, cy + 8, 5, 1, 0xFF000000u, 1);
            ui_rect(pix, pitch, cw_clip, ch_clip, cx + 5, cy + 10, 3, 1, 0xFF000000u, 1);
        }
        {
            int to[1];
            if (links_of(e, ep, id, to, 1)) {   /* Durchgang: kleine Tuer */
                ui_rect(pix, pitch, cw_clip, ch_clip, cx + cw - 12, cy + 3, 9, 11, 0xFF000000u, 1);
                ui_rect(pix, pitch, cw_clip, ch_clip, cx + cw - 11, cy + 4, 7, 9, hi, 1);
                ui_rect(pix, pitch, cw_clip, ch_clip, cx + cw - 6, cy + 8, 1, 1, 0xFF000000u, 1);
            }
        }
        {
            int lv[10], nl = levels_at(seen, group, id, lv), j;
            if (nl > 1) {                       /* mehrere Ebenen: gestapelte Balken */
                int by = cy + ch - 5 - 4 * nl;
                ui_rect(pix, pitch, cw_clip, ch_clip, cx + 3, by, 14, 4 * nl + 1, 0xFF000000u, 1);
                for (j = 0; j < nl; j++)
                    ui_rect(pix, pitch, cw_clip, ch_clip, cx + 4, by + 1 + 4 * j, 12, 3, lv[j] == id ? hi : 0xFFAAAAAAu, 1);
            }
        }
        if (cur_ep == ep && id == cur_room) {
            ui_rect(pix, pitch, cw_clip, ch_clip, cx + 2, cy + 2, cw - 4, ch - 4, 0xFFFF5555u, 0);
            ui_rect(pix, pitch, cw_clip, ch_clip, cx + 3, cy + 3, cw - 6, ch - 6, 0xFFFF5555u, 0);
        }
        if (id == sel) {
            ui_rect(pix, pitch, cw_clip, ch_clip, cx, cy, cw, ch, hi, 0);
            ui_rect(pix, pitch, cw_clip, ch_clip, cx - 1, cy - 1, cw + 2, ch + 2, hi, 0);
        }
    }
    /* Gescrollt: Raender links/oben wieder freiraeumen, Titel neu */
    ui_rect(pix, pitch, w, h, 0, 0, cw_clip, 22, bg, 1);
    ui_rect(pix, pitch, w, h, 0, 0, 10, h, bg, 1);
    ui_rect(pix, pitch, w, h, 2, 2, w - 4, h - 4, dim, 0);
    snprintf(s, sizeof s, "Karte %s", names[ep]);
    ui_text(e, pix, pitch, w, h, 12, 8, s, dim);
    if (n_areas > 1) {
        snprintf(s, sizeof s, "Bereich %d/%d", k < n_areas ? k + 1 : 1, n_areas);
        ui_text(e, pix, pitch, w, h, 12 + 8 * 20, 8, s, fg);
    }
    if (cw * cols > gw || ch * rows > gh) ui_text(e, pix, pitch, w, h, 12 + 8 * 34, 8, "(scrollt)", dim);
    /* Rechts: gewaehlter Raum gross, darunter die Gegenstaende */
    if (sel >= 0 && sel < MAX_ROOM) {
        MapRoom *r = get_room(e, ep, sel);
        int pw = w - px0 - 12, ph = pw * 348 / 640, lx, ly;
        int to[8], nl = links_of(e, ep, sel, to, 8), j, o;
        int lv[10], n_lv = levels_at(seen, level_group(e, ep, sel / 100), sel, lv);
        snprintf(s, sizeof s, "Raum %d%s", sel, cur_ep == ep && sel == cur_room ? "  (hier)" : "");
        ui_text(e, pix, pitch, w, h, px0, 24, s, hi);
        if (r && r->pw) blit_room(r, &r->big, pix, pitch, w, h, px0, 36, pw, ph);
        else {
            ui_rect(pix, pitch, w, h, px0, 36, pw, ph, nopic, 1);
            ui_text(e, pix, pitch, w, h, px0 + 8, 36 + ph / 2 - 4, "noch kein Bild", fg);
        }
        ui_rect(pix, pitch, w, h, px0 - 1, 35, pw + 2, ph + 2, dim, 0);
        ly = 36 + ph + 8;
        if (pics_count(e, ep, sel)) {
            snprintf(s, sizeof s, "Bilder: %d (Viereck: ansehen)", pics_count(e, ep, sel));
            ui_text(e, pix, pitch, w, h, px0, ly, s, fg);
            ly += 14;
        }
        if (heft_page_of(e, ep, sel) > 0) {
            snprintf(s, sizeof s, "Infoheft: Seite %d (Options/H)", heft_page_of(e, ep, sel));
            ui_text(e, pix, pitch, w, h, px0, ly, s, fg);
            ly += 14;
        }
        if (nl) {
            o = snprintf(s, sizeof s, "Durchgang:");
            for (j = 0; j < nl && o < (int)sizeof s - 6; j++) o += snprintf(s + o, sizeof s - (size_t)o, " %d", to[j]);
            ui_text(e, pix, pitch, w, h, px0, ly, s, hi);
            ly += 14;
        }
        if (n_lv > 1) {                 /* Ebenen-Leiste, oben links beginnend */
            int tw = pw / (n_lv < 4 ? 4 : n_lv), th = (tw - 4) * 348 / 640;
            ui_text(e, pix, pitch, w, h, px0, ly, "Ebenen (L1/R1):", dim);
            ly += 12;
            for (j = 0; j < n_lv; j++) {
                MapRoom *q = get_room(e, ep, lv[j]);
                int x0 = px0 + j * tw;
                uint32_t c = lv[j] == sel ? hi : cur_ep == ep && lv[j] == cur_room ? 0xFFFF5555u : fg;
                if (q && q->pw) blit_room(q, &q->mini, pix, pitch, w, h, x0 + 1, ly + 1, tw - 6, th - 2);
                else ui_rect(pix, pitch, w, h, x0 + 1, ly + 1, tw - 6, th - 2, nopic, 1);
                ui_rect(pix, pitch, w, h, x0, ly, tw - 4, th, c, 0);
                snprintf(s, sizeof s, "%d", lv[j]);
                ui_text(e, pix, pitch, w, h, x0 + (tw - 4 - 8 * (int)strlen(s)) / 2, ly + th + 2, s, c);
            }
            ly += th + 14;
        }
        if (!r || !r->pw) {
            ui_text(e, pix, pitch, w, h, px0, ly, "Raum einmal betreten,", fg);
            ui_text(e, pix, pitch, w, h, px0, ly + 10, "dann gibt es ein Bild.", fg);
        } else if (!r->n_items) {
            ui_text(e, pix, pitch, w, h, px0, ly, "Keine Gegenst\x84nde", fg);
        } else {
            ui_text(e, pix, pitch, w, h, px0, ly, "Gegenst\x84nde (zuletzt gesehen):", dim);
            ly += 14;
            lx = px0;
            for (i = 0; i < r->n_items; i++) {
                int t = r->items[i].type, x, y;
                if (ly + TILE_H > h - 24) break;
                if (epm(ep)->icon_have[t]) {
                    for (y = 0; y < TILE_H; y++)
                        for (x = 0; x < TILE_W; x++)
                            if (lx + x < w && ly + y < h)
                                pix[(ly + y) * pitch + lx + x] = epm(ep)->icon[t][y * TILE_W + x];
                } else {
                    ui_rect(pix, pitch, w, h, lx, ly, TILE_W, TILE_H, nopic, 1);
                }
                snprintf(s, sizeof s, "x%u", (unsigned)r->items[i].count);
                ui_text(e, pix, pitch, w, h, lx + TILE_W + 4, ly + 2, s, fg);
                lx += 60;
                if (lx + 56 > w - 8) {
                    lx = px0;
                    ly += TILE_H + 6;
                }
            }
        }
    }
    if (note[0] && SDL_GetTicks() < note_until)
        ui_text(e, pix, pitch, w, h, 12, h - 26, note, hi);
    else
        ui_text(e, pix, pitch, w, h, 12, h - 26, "Dreieck: Teleport  L2: Raumnummer  Viereck/R2: Bilder  Options: Infoheft", dim);
    ui_text(e, pix, pitch, w, h, 12, h - 14,
            n_areas > 1 ? "Pfeile: Raum  L1/R1: Bereich  Kreuz: Durchgang  Esc/Kreis: zur\x81" "ck"
                        : "Pfeile: Raum  Esc/Kreis: zur\x81" "ck",
            dim);
    if (num.open) num_draw(e, pix, pitch, w, h, "Teleport nach Raum", &num);
}
