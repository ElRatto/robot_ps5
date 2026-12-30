/* Trainer-Menue fuer die emulierte Original-EXE.
 *
 * Uebernimmt die Funktionen des Cheat-Engine-Trainers des Nutzers
 * ("robotrainer", superSchinken): Leben +1, Gold +10, Gegenstand in den
 * Rucksack, Tempo 1..8 (Alt+1..8), Teleport (Ziel mit Cursor auf dem Spielfeld). Die Adressen gelten fuer die
 * Windows-Version 2018 (Abbild ab 0x400000, wie im Emulator):
 *   0x4FE30D  Leben (Byte)            0x4FE30E  Gold (Byte)
 *   0x4FE2F0  Punkte (4 Bytes)        0x4FE0C2  Rucksack, 60 Plaetze zu
 *                                               2 Bytes (Klasse | Anzahl-1 << 8)
 *   [0x53E9AC] Objekt des Helden (0x54 Bytes, 0x44d180): +9 X, +0x0A Y
 *              (Felder), +0x1C X*16, +0x20 Y*12 (Pixel, 0x447680)
 * Geschrieben wird nur mit dem Staffelstab, damit kein Gast-Thread
 * gleichzeitig rechnet. Gezeichnet wird mit der 8x8-Schrift des Spiels
 * (0x481170, CP437) direkt in das ARGB-Bild des Frontends. */
#include "trainer.h"
#include "map.h"

#include <stdio.h>
#include <string.h>

#define FONT_VA 0x481170u
#define ADDR_LIFE 0x4FE30Du
#define ADDR_GOLD 0x4FE30Eu
#define ADDR_SCORE 0x4FE2F0u
#define ADDR_INV 0x4FE0C2u
/* Buchstaben A-Z: Anzahl je 2 Bytes; Aufsammeln +1 (FUN_00410200),
 * Buchstabenfeld verbraucht einen (FUN_0040e950) */
#define ADDR_LETTERS 0x4FE2B6u
#define INV_SLOTS 60
#define ADDR_HERO_PTR 0x53E9ACu
#define MAX_LIFE 9
#define MAP_W 40                        /* Raum: 40 x 29 Felder zu 16 x 12 Pixeln */
#define MAP_H 29
#define TILE_W 16
#define TILE_H 12

typedef struct Item {
    const char *name;           /* CP437, hoechstens 17 Zeichen */
    uint16_t value;             /* Klasse | Zustand (oder Anzahl-1) << 8 */
    uint8_t group;              /* L1/R1 springen zur naechsten Gruppe */
} Item;

/* Die Klassennummern gelten in allen Episoden; angeboten wird nur, was die
 * Ereignistabelle der laufenden Episode kennt (item_ok). Klasse 0x4C sind die
 * Logikgatter (Zustand 0..9) und ihre Kabel (10..14), Reihenfolge nach den
 * Sprites und Beschreibungstexten; 0x3C die dicken Kabel (Zustand 0..7). */
static const Item items[] = {
    {"Kabel waagerecht", 0x0A4C, 0}, {"Kabel senkrecht", 0x0B4C, 0},
    {"Kabel Ecke \xBF", 0x0C4C, 0}, {"Kabel Ecke \xD9", 0x0D4C, 0},
    {"Kabel doppelt", 0x0E4C, 0},
    {"Gatter ODER", 0x004C, 1}, {"Gatter UND", 0x014C, 1},
    {"Gatter NICHTODER", 0x024C, 1}, {"Gatter NICHTUND", 0x034C, 1},
    {"Gatter EXKL.ODER", 0x044C, 1}, {"ODER, A invert.", 0x054C, 1},
    {"ODER, B invert.", 0x064C, 1}, {"UND, A invert.", 0x074C, 1},
    {"UND, B invert.", 0x084C, 1}, {"Gatter NICHT", 0x094C, 1},
    {"Dickes Kabel 1", 0x003C, 2}, {"Dickes Kabel 2", 0x013C, 2},
    {"Dickes Kabel 3", 0x023C, 2}, {"Dickes Kabel 4", 0x033C, 2},
    {"Dickes Kabel 5", 0x043C, 2}, {"Dickes Kabel 6", 0x053C, 2},
    {"Dickes Kabel 7", 0x063C, 2}, {"Dickes Kabel 8", 0x073C, 2},
    /* Schluessel: Zustand = Nummer im Spiel, Farbe = 15 - Nummer */
    {"Schl. gelb", 0x0115, 3},
    {"Schl. dunkelgr\x81n", 0x0215, 3},
    {"Schl. grau", 0x0315, 3},
    {"Schl. violett", 0x0415, 3},
    {"Schl. dunkelrot", 0x0515, 3},
    {"Schl. rot", 0x0615, 3},
    {"Schl. orange", 0x0715, 3},
    {"Schl. gr\x81n", 0x0815, 3},
    {"Schl. hellgr\x81n", 0x0915, 3},
    {"Schl. t\x81rkis", 0x0A15, 3},
    {"Schl. blau", 0x0B15, 3},
    {"Schl. hellblau", 0x0C15, 3},
    /* ab hier aus der Tabelle des Trainers (geprueft fuer ROBOT Junior) */
    {"Speicheruhr", 0x0029, 4}, {"Schleuder", 0x0020, 4}, {"Kugel x6", 0x0521, 4},
    {"Ausrufezeichen", 0x0024, 4}, {"Lebenstrank", 0x0025, 4}, {"Blauer Anzug", 0x0028, 4},
    {"Magnet", 0x001D, 4}, {"Pille", 0x004F, 4}, {"Lampe", 0x0138, 4},
    {"Schlingpflanze", 0x0D3E, 4}, {"Platin", 0x002E, 4}, {"S\x84ure", 0x001E, 4},
    {"Knoblauch", 0x001F, 4}, {"Sichel", 0x003F, 4}, {"Wanderschuhe", 0x0086, 4},
    {"Zauberstab", 0x0048, 4}, {"Duplikator", 0x0049, 4}, {"Amulett 1/4", 0x015E, 4},
    {"Amulett 2/4", 0x0C5E, 4},
    {"Stift", 0x003D, 4}, {"Barriere", 0x0040, 4}, {"Diamant", 0x0030, 4},
};
#define N_ITEMS ((int)(sizeof items / sizeof items[0]))

enum { ROW_LIFE, ROW_GOLD, ROW_ITEM, ROW_LETTER, ROW_SPEED, ROW_JUMP, ROW_MAP, ROW_QSAVE, ROW_QLOAD, ROW_RESTART, ROW_TEXT, ROW_OSK, ROW_KBD, ROW_VIEW, ROW_KEYS, N_ROWS };

int trainer_text_request;               /* Menue: Texteingabe gewuenscht */
int trainer_speed_request;              /* Menue: Tempo 1..8 gewuenscht (0 = nichts) */

/* Tempo des Spiels: Wort 0x481990 = Alt-Ziffer - 1 (Alt+5 normal = 4) */
#define ADDR_SPEED 0x481990u
static int speed_now(Emu *e)
{
    int v = trainer_speed_request ? trainer_speed_request : e->mem[ADDR_SPEED] + 1;
    return v < 1 ? 1 : v > 8 ? 8 : v;
}

int game_episode(Emu *e)
{
    uint32_t p, v;
    memcpy(&p, e->mem + 0x51BB18u, 4);
    if (p < 0x10000u || p > EMU_MEM_SIZE - 8) return -1;
    memcpy(&v, e->mem + p + 4, 4);
    return v <= 4 ? (int)v : -1;
}

int game_has_letters(Emu *e)
{
    int ep = game_episode(e);
    return ep == 1 || ep == 2;
}

/* Zeile waehlbar? (Buchstaben nur in ROBOT I/II) */
static int row_ok(Emu *e, int r) { return r != ROW_LETTER || game_has_letters(e); }

static int keys_page;                   /* Tastenuebersicht offen */

int view_stretch = 1;
int kbd_own;
static char view_path[600];

void view_load(const char *data_dir)
{
    FILE *f;
    int v;
    snprintf(view_path, sizeof view_path, "%s/anzeige.txt", data_dir);
    f = fopen(view_path, "r");
    if (!f) return;
    if (fscanf(f, "strecken=%d", &v) == 1) view_stretch = v != 0;
    if (fscanf(f, " tastatur=%d", &v) == 1) kbd_own = v != 0;
    fclose(f);
}

static void view_save(void)
{
    FILE *f;
    if (view_path[0] && (f = fopen(view_path, "w")) != NULL) {
        fprintf(f, "strecken=%d\ntastatur=%d\n", view_stretch, kbd_own);
        fclose(f);
    }
}

void view_toggle(void)
{
    view_stretch = !view_stretch;
    view_save();
}

static void kbd_toggle(void)
{
    kbd_own = !kbd_own;
    view_save();
}

static int open_, row, item, letter;
static int aim, tx, ty;                 /* Zielwahl fuer den Sprung */
static int held_vk;                     /* gehaltene Pfeiltaste (Wiederholung) */
static uint32_t now, held_next;
static char status[48];

int trainer_is_open(void) { return open_; }

static int osk_open_;

int trainer_overlay_active(Emu *e)
{
    return open_ || osk_open_ || (e->qs_msg[0] && (int32_t)(e->qs_msg_until - now) > 0);
}

static uint32_t hero(Emu *e)
{
    uint32_t p;
    memcpy(&p, e->mem + ADDR_HERO_PTR, 4);
    return p >= 0x10000u && p < EMU_MEM_SIZE - 0x60 ? p : 0;
}

static int map_direct;                  /* Karte direkt geoeffnet (Touchpad/F9) */

void trainer_toggle(Emu *e)
{
    (void)e;
    open_ = !open_;
    keys_page = 0;
    aim = 0;
    held_vk = 0;
    status[0] = 0;
    map_direct = 0;
    map_close();
}

/* Touchpad/F9: Karte direkt auf und zu, ohne Umweg ueber das Cheat-Menue */
void trainer_map_toggle(Emu *e)
{
    if (open_ && map_is_open()) {
        trainer_toggle(e);
        open_ = 0;
        return;
    }
    if (!open_) trainer_toggle(e);
    keys_page = 0;
    aim = 0;
    map_open(e);
    map_direct = 1;
}

static void add_life(Emu *e)
{
    if (e->mem[ADDR_LIFE] < MAX_LIFE) {
        e->mem[ADDR_LIFE]++;
        snprintf(status, sizeof status, "Leben: %d", e->mem[ADDR_LIFE]);
    } else {
        snprintf(status, sizeof status, "Leben schon %d", MAX_LIFE);
    }
}

static void add_gold(Emu *e)
{
    if (e->mem[ADDR_GOLD] <= 245) {
        e->mem[ADDR_GOLD] = (uint8_t)(e->mem[ADDR_GOLD] + 10);
        snprintf(status, sizeof status, "Gold: %d", e->mem[ADDR_GOLD]);
    } else {
        snprintf(status, sizeof status, "Gold voll (255)");
    }
}

static void add_letter(Emu *e)
{
    uint16_t n;
    memcpy(&n, e->mem + ADDR_LETTERS + 2u * (unsigned)letter, 2);
    if (n < 99) n++;
    memcpy(e->mem + ADDR_LETTERS + 2u * (unsigned)letter, &n, 2);
    snprintf(status, sizeof status, "Buchstabe %c: %u", 'A' + letter, (unsigned)n);
}

/* Kennt die laufende Episode den Gegenstand? Ereignistabelle: Zeiger bei
 * Episode +0x1CC, 128 Eintraege zu 12 Bytes, erstes Byte = Klasse */
static int item_ok(Emu *e, int k)
{
    uint32_t p, t;
    if (game_episode(e) < 0) return 0;
    memcpy(&p, e->mem + 0x51BB18u, 4);
    if (p > EMU_MEM_SIZE - 0x1D0) return 0;
    memcpy(&t, e->mem + p + 0x1CC, 4);
    if (t < 0x10000u || t > EMU_MEM_SIZE - 128 * 12) return 0;
    for (p = 0; p < 128; p++)
        if (e->mem[t + 12 * p] == (items[k].value & 0xFF)) return 1;
    return 0;
}

/* Auswahl weiterschieben (dir +1/-1), group: bis zur naechsten Gruppe */
static void item_step(Emu *e, int dir, int group)
{
    int from = items[item].group, k = item, n;
    for (n = 0; n < N_ITEMS; n++) {
        k = (k + dir + N_ITEMS) % N_ITEMS;
        if (!item_ok(e, k) || (group && items[k].group == from)) continue;
        if (group && dir < 0) {         /* rueckwaerts: an den Anfang der Gruppe */
            int j;
            for (j = 0; j < k; j++)
                if (items[j].group == items[k].group && item_ok(e, j)) k = j;
        }
        item = k;
        return;
    }
}

/* Plaetze des Rucksacks: feste Groesse je Episode (0x4FE0C0, setzt nur der
 * Konstruktor der Episode); dahinter sieht das Spiel nichts mehr */
static int inv_slots(Emu *e)
{
    uint16_t n;
    memcpy(&n, e->mem + ADDR_INV - 2, 2);
    return n < INV_SLOTS ? n : INV_SLOTS;
}

static int item_count(Emu *e)
{
    int i, n = 0;
    for (i = 0; i < inv_slots(e); i++) {
        uint16_t v;
        memcpy(&v, e->mem + ADDR_INV + 2 * (uint32_t)i, 2);
        if (v == items[item].value) n++;
    }
    return n;
}

static void add_item(Emu *e)
{
    int i, n = inv_slots(e);
    if (!item_ok(e, item)) {
        snprintf(status, sizeof status, "gibt es hier nicht");
        return;
    }
    for (i = 0; i < n; i++) {
        uint8_t *p = e->mem + ADDR_INV + 2 * (uint32_t)i;
        if (p[0] == 0 && p[1] == 0) {
            p[0] = (uint8_t)items[item].value;
            p[1] = (uint8_t)(items[item].value >> 8);
            break;
        }
    }
    snprintf(status, sizeof status, i < n ? "eingepackt" : "Rucksack voll");
}

/* Held auf das Zielfeld setzen: Feld (+9/+0x0A) und Pixel (+0x1C/+0x20) */
static void jump(Emu *e)
{
    uint32_t h = hero(e), px = (uint32_t)tx * TILE_W, py = (uint32_t)ty * TILE_H, zero = 0;
    if (!h) {
        snprintf(status, sizeof status, "kein Held");
        return;
    }
    e->mem[h + 9] = (uint8_t)tx;
    e->mem[h + 10] = (uint8_t)ty;
    memcpy(e->mem + h + 0x1C, &px, 4);
    memcpy(e->mem + h + 0x20, &py, 4);
    memcpy(e->mem + h + 0x28, &zero, 4);        /* laufende Bewegung beenden */
    memcpy(e->mem + h + 0x2C, &zero, 4);
    e->host_redraw = 1;                         /* altes Bild des Helden entfernen */
    snprintf(status, sizeof status, "Held auf %d/%d", tx, ty);
}

static void move_aim(int vk)
{
    int step = 1;
    switch (vk) {
    case 0x25: tx -= step; break;
    case 0x27: tx += step; break;
    case 0x26: ty -= step; break;
    case 0x28: ty += step; break;
    case 0x21: tx -= 5; break;          /* L1: 5 Felder nach links */
    case 0x22: tx += 5; break;          /* R1: 5 Felder nach rechts */
    default: break;
    }
    if (tx < 0) tx = 0;
    if (tx > MAP_W - 1) tx = MAP_W - 1;
    if (ty < 0) ty = 0;
    if (ty > MAP_H - 1) ty = MAP_H - 1;
}

static int is_move(int vk) { return (vk >= 0x25 && vk <= 0x28) || vk == 0x21 || vk == 0x22; }

int trainer_key(Emu *e, int vk)
{
    if (!open_) return 0;
    if (map_is_open()) {
        if (map_key(e, vk) == 2) open_ = 0;     /* F11: alles zu */
        /* direkt geoeffnet: Esc/Kreis schliesst ganz statt ins Cheat-Menue */
        if (!map_is_open() && map_direct) open_ = 0;
        return 1;
    }
    if (keys_page) {
        if (vk == 0x7A) open_ = 0;
        keys_page = 0;
        return 1;
    }
    if (aim) {
        if (is_move(vk)) {
            move_aim(vk);
            held_vk = vk;
            held_next = now + 300;
        } else if (vk == 0x0D || vk == 0x20) {
            emu_baton_lock(e);
            jump(e);
            emu_baton_unlock(e);
            aim = 0;
            open_ = 0;                  /* nach dem Sprung gleich weiterspielen */
        } else if (vk == 0x1B) {
            aim = 0;
        } else if (vk == 0x7A) {
            aim = 0;
            open_ = 0;
        }
        return 1;
    }
    switch (vk) {
    case 0x26:
        do row = (row + N_ROWS - 1) % N_ROWS; while (!row_ok(e, row));
        break;
    case 0x28:
        do row = (row + 1) % N_ROWS; while (!row_ok(e, row));
        break;
    case 0x25: case 0x27:
        if (row == ROW_ITEM) item_step(e, vk == 0x25 ? -1 : 1, 0);
        if (row == ROW_LETTER && game_has_letters(e)) letter = (letter + (vk == 0x25 ? 25 : 1)) % 26;
        if (row == ROW_SPEED) {
            int v = speed_now(e) + (vk == 0x25 ? -1 : 1);
            if (v >= 1 && v <= 8) trainer_speed_request = v;
        }
        if (row == ROW_VIEW) view_toggle();
        if (row == ROW_KBD) kbd_toggle();
        break;
    case 0x21: case 0x22:               /* L1/R1: naechste Gruppe */
        if (row == ROW_ITEM) {
            item_step(e, vk == 0x21 ? -1 : 1, 1);
            status[0] = 0;
        }
        break;
    case 0x0D: case 0x20:
        if (row == ROW_KEYS) {
            keys_page = 1;
            break;
        }
        if (row == ROW_MAP) {
            map_open(e);
            map_direct = 0;
            break;
        }
        if (row == ROW_TEXT) {
            trainer_text_request = 1;
            open_ = 0;
            break;
        }
        if (row == ROW_OSK) {           /* immer die eigene; Enter nur auf Wunsch */
            osk_open(e);
            break;
        }
        if (row == ROW_KBD) {
            kbd_toggle();
            break;
        }
        if (row == ROW_QSAVE || row == ROW_QLOAD || row == ROW_RESTART) {
            emu_snap_request(e, row == ROW_QSAVE ? 1 : row == ROW_QLOAD ? 2 : 3);
            open_ = 0;                  /* das Spiel muss weiterlaufen, um es zu erledigen */
            break;
        }
        if (row == ROW_VIEW) {
            view_toggle();
            break;
        }
        if (row == ROW_JUMP) {
            uint32_t h = hero(e);
            if (h) {
                tx = e->mem[h + 9];
                ty = e->mem[h + 10];
                move_aim(0);
                aim = 1;
                status[0] = 0;
            } else {
                snprintf(status, sizeof status, "kein Held");
            }
            break;
        }
        emu_baton_lock(e);
        if (row == ROW_LIFE) add_life(e);
        else if (row == ROW_GOLD) add_gold(e);
        else if (row == ROW_LETTER) { if (game_has_letters(e)) add_letter(e); }
        else add_item(e);
        emu_baton_unlock(e);
        break;
    case 0x1B: case 0x7A: open_ = 0; break;
    default: break;
    }
    return 1;
}

void trainer_key_up(int vk)
{
    if (vk == held_vk) held_vk = 0;
}

static void osk_move(int vk);

/* Gehaltene Pfeile (auch Steuerkreuz) wiederholen im Zielmodus */
void trainer_tick(uint32_t ms)
{
    now = ms;
    if (open_ && aim && held_vk && (int32_t)(now - held_next) >= 0) {
        move_aim(held_vk);
        held_next = now + 70;
    }
    if (osk_open_ && held_vk && (int32_t)(now - held_next) >= 0) {
        osk_move(held_vk);
        held_next = now + 110;
    }
}

void ui_text(Emu *e, uint32_t *pix, int pitch, int w, int h, int x0, int y0, const char *s, uint32_t col)
{
    const uint8_t *font = e->mem + FONT_VA;
    for (; *s; s++, x0 += 8) {
        unsigned ch = (unsigned char)*s;
        int r, x;
        for (r = 0; r < 8; r++) {
            unsigned bits = font[ch * 8 + (unsigned)r];
            if (y0 + r < 0 || y0 + r >= h) continue;
            for (x = 0; x < 8; x++)
                if ((bits & (0x80u >> x)) && x0 + x >= 0 && x0 + x < w)
                    pix[(y0 + r) * pitch + x0 + x] = col;
        }
    }
}

void ui_rect(uint32_t *pix, int pitch, int w, int h, int x0, int y0, int rw, int rh, uint32_t col, int fill)
{
    int x, y;
    for (y = y0; y < y0 + rh; y++)
        for (x = x0; x < x0 + rw; x++)
            if (x >= 0 && y >= 0 && x < w && y < h &&
                (fill || y == y0 || y == y0 + rh - 1 || x == x0 || x == x0 + rw - 1))
                pix[y * pitch + x] = col;
}

void num_open(NumIn *n, int val)
{
    n->open = 1;
    n->val = val < 0 ? 0 : val % 1000;
    n->pos = 2;
    n->typed = 0;
}

int num_key(NumIn *n, int vk)
{
    static const int unit[3] = {100, 10, 1};
    int u = unit[n->pos], d = n->val / u % 10;
    if (vk >= 0x60 && vk <= 0x69) vk -= 0x30;
    if (vk >= '0' && vk <= '9') {
        n->val = (n->typed ? n->val * 10 % 1000 : 0) + vk - '0';
        n->typed = 1;
        n->pos = 2;
        return 0;
    }
    switch (vk) {
    case 0x26: n->val += ((d + 1) % 10 - d) * u; break;
    case 0x28: n->val += ((d + 9) % 10 - d) * u; break;
    case 0x25: n->pos = (n->pos + 2) % 3; break;
    case 0x27: n->pos = (n->pos + 1) % 3; break;
    case 0x08: n->val /= 10; break;
    case 0x0D: n->open = 0; return 1;
    case 0x1B: case 0x2D: n->open = 0; return -1;
    default: break;
    }
    return 0;
}

void num_draw(Emu *e, uint32_t *pix, int pitch, int w, int h, const char *label, const NumIn *n)
{
    static const uint32_t bg = 0xFF0000AAu, fg = 0xFFFFFFFFu, hi = 0xFFFFFF55u, dim = 0xFF55FFFFu;
    const uint8_t *font = e->mem + FONT_VA;
    int bw = 264, bh = 88, x0 = (w - bw) / 2, y0 = (h - bh) / 2, i, r, x;
    ui_rect(pix, pitch, w, h, x0, y0, bw, bh, bg, 1);
    ui_rect(pix, pitch, w, h, x0, y0, bw, bh, dim, 0);
    ui_text(e, pix, pitch, w, h, x0 + 12, y0 + 8, label, dim);
    for (i = 0; i < 3; i++) {           /* Ziffern in dreifacher Groesse */
        int cx = x0 + 84 + 34 * i, cy = y0 + 26;
        unsigned ch = '0' + (unsigned)(n->val / (i == 0 ? 100 : i == 1 ? 10 : 1) % 10);
        for (r = 0; r < 8; r++)
            for (x = 0; x < 8; x++)
                if (font[ch * 8 + (unsigned)r] & (0x80u >> x))
                    ui_rect(pix, pitch, w, h, cx + 3 * x, cy + 3 * r, 3, 3, i == n->pos ? hi : fg, 1);
        if (i == n->pos) ui_rect(pix, pitch, w, h, cx - 4, cy - 4, 32, 32, hi, 0);
    }
    ui_text(e, pix, pitch, w, h, x0 + 12, y0 + 62, "Pfeile oder Zifferntasten", fg);
    ui_text(e, pix, pitch, w, h, x0 + 12, y0 + 74, "Kreuz/Enter: los  Kreis: zur\x81" "ck", fg);
}

void trainer_draw(Emu *e, uint32_t *pix, int pitch, int w, int h)
{
    static const uint32_t bg = 0xFF0000AAu, fg = 0xFFFFFFFFu, hi = 0xFFFFFF55u, dim = 0xFF55FFFFu;
    char line[N_ROWS][48];
    uint32_t hp = hero(e), score;
    int bx = 8, by = 8, bw = 8 * 40, bh = 8 * 19 + 44, i;
    if (e->qs_msg[0] && (int32_t)(e->qs_msg_until - now) > 0) {
        /* Hinweis am oberen Rand (ueber der Statuszeile); steht der Held in
         * den obersten Feldreihen, am unteren Rand, damit er sichtbar bleibt */
        int mw = 8 * ((int)strlen(e->qs_msg) + 2), my = 0;
        if (hp && e->mem[hp + 10] <= 2) my = h - 14;
        ui_rect(pix, pitch, w, h, (w - mw) / 2, my, mw, 14, bg, 1);
        ui_rect(pix, pitch, w, h, (w - mw) / 2, my, mw, 14, dim, 0);
        ui_text(e, pix, pitch, w, h, (w - mw) / 2 + 8, my + 3, e->qs_msg, hi);
    }
    if (!open_) return;
    if (map_is_open()) {
        map_draw(e, pix, pitch, w, h);
        return;
    }
    if (aim) {
        /* Zielcursor: blinkender Doppelrahmen auf dem Feld, Fadenkreuz-Linien
         * am Rand, Hinweiszeile unten */
        int x0 = tx * TILE_W, y0 = ty * TILE_H, on = (now / 250) & 1;
        uint32_t c1 = on ? hi : fg, c2 = 0xFF000000u;
        char s[64];
        for (i = 0; i < w; i += 4) ui_rect(pix, pitch, w, h, i, y0 + TILE_H / 2, 2, 1, dim, 1);
        for (i = 0; i < h; i += 4) ui_rect(pix, pitch, w, h, x0 + TILE_W / 2, i, 1, 2, dim, 1);
        ui_rect(pix, pitch, w, h, x0 - 3, y0 - 3, TILE_W + 6, TILE_H + 6, c2, 0);
        ui_rect(pix, pitch, w, h, x0 - 2, y0 - 2, TILE_W + 4, TILE_H + 4, c1, 0);
        ui_rect(pix, pitch, w, h, x0 - 1, y0 - 1, TILE_W + 2, TILE_H + 2, c1, 0);
        ui_rect(pix, pitch, w, h, x0, y0, TILE_W, TILE_H, c2, 0);
        snprintf(s, sizeof s, " Ziel %d/%d  Enter/X teleportieren  Esc/O zur" "\x81" "ck ", tx, ty);
        ui_rect(pix, pitch, w, h, 0, h - 11, w, 11, bg, 1);
        ui_text(e, pix, pitch, w, h, (w - 8 * (int)strlen(s)) / 2, h - 9, s, hi);
        return;
    }
    if (keys_page) {
        static const char *const keys[] = {
            "Tastenbelegung (Controller / Tastatur)",
            "",
            "Laufen          Steuerkreuz, l. Stick / Pfeile",
            "Rucksack, OK    Kreuz / Enter",
            "Text zu, Men\x81   Kreis, Options / Esc",
            "Hilfe           L3+Dreieck / F1",
            "Buchstabe legen Dreieck (nur ROBOT I, II)",
            "Mauszeiger      rechter Stick / Maus",
            "Mausklick       Viereck / linke Maustaste",
            "Bild hoch/runt. L3+L1, L3+R1 / Bild auf, ab",
            "Schleuder legen R1",
            "Munition legen  L1 (alle Stapel)",
            "Tempo schnell   R2 / Alt+8",
            "Tempo normal    L2 / Alt+5",
            "Tempo 1..8      Cheat-Men\x81 / Alt+1..8",
            "Schnell sichern L3+R2 / F6",
            "Schnell laden   L3+L2 / F8",
            "Cheat-Men\x81      L3+R3 / F11",
            "Text eingeben   L3+Kreuz / Tastatur",
            "Karte           Touchpad / F9",
            "  dort: Dreieck Teleport, Viereck/R2 Bilder",
            "  L2 Raumnummer, Options/H Infoheft",
            "Foto zum Raum   L3+Viereck / F7",
            "Tab, Pause      Create, L3+Kreis",
            "Bild strecken   Cheat-Men\x81 / F12",
            "",
            "Spielmen\x81 (Esc): Story, Sichern, Laden ...",
            "Diagonal laufen (ROBOT IV): Mausklick",
            "",
            "Beliebige Taste: zur" "\x81" "ck",
        };
        int n = (int)(sizeof keys / sizeof keys[0]), kw = 8 * 50, kh = 10 * n + 14;
        int kx = (w - kw) / 2, ky = (h - kh) / 2;
        ui_rect(pix, pitch, w, h, kx, ky, kw, kh, bg, 1);
        ui_rect(pix, pitch, w, h, kx, ky, kw, kh, dim, 0);
        for (i = 0; i < n; i++)
            ui_text(e, pix, pitch, w, h, kx + 8, ky + 8 + 10 * i, keys[i], i == 0 ? dim : i == n - 1 ? hi : fg);
        return;
    }
    memcpy(&score, e->mem + ADDR_SCORE, 4);
    ui_rect(pix, pitch, w, h, bx, by, bw, bh, bg, 1);
    ui_rect(pix, pitch, w, h, bx, by, bw, bh, dim, 0);
    ui_text(e, pix, pitch, w, h, bx + 8, by + 6, "Cheat-Men\x81 (F11 / L3+R3)", dim);
    snprintf(line[ROW_LIFE], 48, "Leben +1       (%d)", e->mem[ADDR_LIFE]);
    snprintf(line[ROW_GOLD], 48, "Gold +10       (%d)", e->mem[ADDR_GOLD]);
    if (!item_ok(e, item)) item_step(e, 1, 0);
    if (item_ok(e, item)) snprintf(line[ROW_ITEM], 48, "Einpacken: < %s > (%d)", items[item].name, item_count(e));
    else snprintf(line[ROW_ITEM], 48, "Einpacken: erst im Spiel");
    if (!game_has_letters(e)) {
        snprintf(line[ROW_LETTER], 48, "Buchstaben: nur ROBOT I und II");
    } else {
        uint16_t n;
        memcpy(&n, e->mem + ADDR_LETTERS + 2u * (unsigned)letter, 2);
        snprintf(line[ROW_LETTER], 48, "Buchstabe:  < %c >  (hast %u)", 'A' + letter, (unsigned)n);
    }
    snprintf(line[ROW_SPEED], 48, "Tempo:      < %d >  (5 = normal)", speed_now(e));
    if (hp) snprintf(line[ROW_JUMP], 48, "Teleport ...   (jetzt %d/%d)", e->mem[hp + 9], e->mem[hp + 10]);
    else snprintf(line[ROW_JUMP], 48, "Teleport ...   (kein Held)");
    snprintf(line[ROW_MAP], 48, "Karte ...");
    snprintf(line[ROW_QSAVE], 48, "Schnell speichern  (F6 / L3+R2)");
    snprintf(line[ROW_QLOAD], 48, "Schnell laden      (F8 / L3+L2)");
    snprintf(line[ROW_RESTART], 48, "Neustart (Hauptmen\x81)");
    snprintf(line[ROW_KEYS], 48, "Tastenbelegung ...");
    snprintf(line[ROW_TEXT], 48, "Text eingeben ...  (L3+Kreuz)");
    snprintf(line[ROW_OSK], 48, "Eigene Tastatur ...");
    snprintf(line[ROW_KBD], 48, "L3+Kreuz:   < %s >", kbd_own ? "eigene Tastatur" : "PS5-Tastatur");
    snprintf(line[ROW_VIEW], 48, "Bild:       < %s >", view_stretch ? "gestreckt" : "Original");
    for (i = 0; i < N_ROWS; i++)
        ui_text(e, pix, pitch, w, h, bx + 20, by + 20 + 10 * i, line[i], i == row ? hi : fg);
    ui_text(e, pix, pitch, w, h, bx + 8, by + 20 + 10 * row, "\x10", hi);
    {
        char s[48];
        snprintf(s, sizeof s, "Punkte %u  %s", (unsigned)score,
                 row == ROW_ITEM && !status[0] ? "L1/R1: andere Sorte" : status);
        ui_text(e, pix, pitch, w, h, bx + 8, by + bh - 14, s, dim);
    }
}

/* ---------------------------------------------------------------------------
 * Bildschirmtastatur fuer Namen (Bestenliste, Lizenz), falls die Konsole
 * keine eigene anbietet. Die Zeichen gehen sofort als WM_CHAR ans Spiel;
 * das Eingabefeld des Spiels zeigt sie also gleich an.
 * Zeichen in Windows-1252 (so liefert sie auch eine echte Tastatur).
 * ------------------------------------------------------------------------- */
#define OSK_COLS 13
#define OSK_ROWS 7                      /* letzte Zeile: 4 Sondertasten */
static const char *const osk_chars[OSK_ROWS - 1] = {
    "ABCDEFGHIJKLM", "NOPQRSTUVWXYZ", "abcdefghijklm", "nopqrstuvwxyz",
    "0123456789-.'", ("\xC4\xD6\xDC\xE4\xF6\xFC\xDF" ",!?&/+"),
};
static const char *const osk_special[4] = {"Leer", "L\x94schen", "Enter", "Fertig"};
static int osk_r, osk_c;

int osk_is_open(void) { return osk_open_; }

void osk_open(Emu *e)
{
    emu_log(e, "Eigene Tastatur: offen (%u ms)", (unsigned)now);
    open_ = 0;
    osk_open_ = 1;
    held_vk = 0;
}

static void osk_move(int vk)
{
    if (vk == 0x25) osk_c = (osk_c + OSK_COLS - 1) % OSK_COLS;
    if (vk == 0x27) osk_c = (osk_c + 1) % OSK_COLS;
    if (vk == 0x26) osk_r = (osk_r + OSK_ROWS - 1) % OSK_ROWS;
    if (vk == 0x28) osk_r = (osk_r + 1) % OSK_ROWS;
}

/* Windows-1252 -> CP437 (Schrift des Spiels) fuer die Umlaute */
static unsigned char osk_cp437(unsigned char c)
{
    switch (c) {
    case 0xC4: return 0x8E; case 0xD6: return 0x99; case 0xDC: return 0x9A;
    case 0xE4: return 0x84; case 0xF6: return 0x94; case 0xFC: return 0x81;
    case 0xDF: return 0xE1; default: return c;
    }
}

static void osk_send(Emu *e, unsigned char c)
{
    char u[3] = {0, 0, 0};
    if (c < 0x80) u[0] = (char)c;
    else {
        u[0] = (char)(0xC0 | (c >> 6));
        u[1] = (char)(0x80 | (c & 0x3F));
    }
    user_text(e, u);
    emu_log(e, "Eigene Tastatur: Zeichen %02X geschickt (%u ms)", c, (unsigned)now);
}

static int osk_close(Emu *e, int vk)
{
    osk_open_ = 0;
    emu_log(e, "Eigene Tastatur: zu, %s (%u ms)", vk ? "mit Enter" : "ohne Enter", (unsigned)now);
    return vk;
}

int osk_key(Emu *e, int vk)
{
    if (vk >= 0x25 && vk <= 0x28) {
        osk_move(vk);
        held_vk = vk;
        held_next = now + 350;
        return 0;
    }
    switch (vk) {
    case 0x1B: case 0x7A: return osk_close(e, 0);     /* Kreis/Esc: zu */
    case 0x08: return 0x08;                             /* Viereck: loeschen */
    case 0x70: osk_send(e, ' '); return 0;              /* Dreieck: Leerzeichen */
    case 0x0D:                                          /* Kreuz: Taste */
        if (osk_r < OSK_ROWS - 1) {
            osk_send(e, (unsigned char)osk_chars[osk_r][osk_c]);
            return 0;
        }
        switch (osk_c * 4 / OSK_COLS) {
        case 0: osk_send(e, ' '); return 0;
        case 1: return 0x08;
        case 2: return osk_close(e, 0x0D);
        default: return osk_close(e, 0);
        }
    default: return 0;
    }
}

void osk_draw(Emu *e, uint32_t *pix, int pitch, int w, int h)
{
    static const uint32_t bg = 0xFF0000AAu, fg = 0xFFFFFFFFu, hi = 0xFFFFFF55u, dim = 0xFF55FFFFu;
    const int cw = 24, ch = 15;
    int bw = OSK_COLS * cw + 16, bh = OSK_ROWS * ch + 42, bx = (w - bw) / 2, by = 6, r, c;
    if (!osk_open_) return;
    ui_rect(pix, pitch, w, h, bx, by, bw, bh, bg, 1);
    ui_rect(pix, pitch, w, h, bx, by, bw, bh, dim, 0);
    ui_text(e, pix, pitch, w, h, bx + 8, by + 5, "Text eingeben", dim);
    for (r = 0; r < OSK_ROWS - 1; r++)
        for (c = 0; c < OSK_COLS; c++) {
            char s[2] = {(char)osk_cp437((unsigned char)osk_chars[r][c]), 0};
            int x = bx + 8 + c * cw, y = by + 18 + r * ch, sel = r == osk_r && c == osk_c;
            if (sel) ui_rect(pix, pitch, w, h, x, y, cw - 2, ch - 2, hi, 1);
            ui_text(e, pix, pitch, w, h, x + (cw - 2 - 8) / 2, y + 3, s, sel ? bg : fg);
        }
    for (c = 0; c < 4; c++) {
        int x0 = bx + 8 + (c * OSK_COLS + 3) / 4 * cw, x1 = bx + 8 + ((c + 1) * OSK_COLS + 3) / 4 * cw;
        int y = by + 18 + (OSK_ROWS - 1) * ch;
        int sel = osk_r == OSK_ROWS - 1 && osk_c * 4 / OSK_COLS == c;
        int len = (int)strlen(osk_special[c]) * 8;
        ui_rect(pix, pitch, w, h, x0, y, x1 - x0 - 2, ch - 2, sel ? hi : dim, sel);
        ui_text(e, pix, pitch, w, h, x0 + (x1 - x0 - 2 - len) / 2, y + 3, osk_special[c], sel ? bg : fg);
    }
    ui_text(e, pix, pitch, w, h, bx + 8, by + bh - 12,
         " Taste  L\x94schen  Leer  Ende", dim);
    /* Knopfsymbole selbst gezeichnet (die Spielschrift hat kein Dreieck):
     * Kreuz, Viereck, Dreieck, Kreis, je 7x7 Pixel */
    {
        static const char *const sym[4][7] = {
            {"#     #", " #   # ", "  # #  ", "   #   ", "  # #  ", " #   # ", "#     #"},
            {"#######", "#     #", "#     #", "#     #", "#     #", "#     #", "#######"},
            {"   #   ", "   #   ", "  # #  ", "  # #  ", " #   # ", " #   # ", "#######"},
            {"  ###  ", " #   # ", "#     #", "#     #", "#     #", " #   # ", "  ###  "},
        };
        static const int off[4] = {0, 7, 16, 22};
        int x, y;
        for (c = 0; c < 4; c++)
            for (y = 0; y < 7; y++)
                for (x = 0; x < 7; x++) {
                    int px = bx + 8 + off[c] * 8 + x, py = by + bh - 12 + y;
                    if (sym[c][y][x] == '#' && px < w && py < h) pix[py * pitch + px] = hi;
                }
    }
}
