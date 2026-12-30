/* Native Nachbildung heisser Spielfunktionen (High-Level-Emulation).
 *
 * Der Musik-Synthesizer des Spiels (FUN_00445420, FM-Synthese in x87-
 * Gleitkomma) kostet im Interpreter etwa einen halben PC-Kern; auf der PS5
 * reicht das nicht, Ton und Spiel stocken (viele Roboter im Raum). Die
 * Schleife je Sample (0x4457F7 .. 0x445A3E) rechnen wir deshalb hier in C,
 * Schritt fuer Schritt wie der Interpreter: x87-Werte als double, Speicher-
 * operanden float, __ftol abschneidend. Sie greift nur, wenn die Codebytes
 * exakt stimmen (Pruefwert), sonst laeuft alles wie bisher im Interpreter.
 *
 * Bitmap-Blit (FUN_00401F10): die innere Schleife (0x402022 .. 0x402030)
 * kopiert jeden Bildpunkt einzeln, 6-7 Gastbefehle je Punkt; im
 * Auswahlbildschirm sind das rund 65 % aller Gastbefehle. Sie laeuft
 * deshalb nativ: Bytes kleiner als die Transparenzschwelle [ebp-1]
 * kopieren, von hinten nach vorn wie das Original.
 *
 * Beleuchtung dunkler Raeume: bei jedem Schritt des Helden zeichnet das Spiel
 * alle Lichtkreise neu (FUN_004296C0, je Randpunkt eine bitweise Wurzel) und
 * setzt die Bildteile neu zusammen (FUN_00429F50, FUN_0042A100). Mit mehreren
 * Lampen lief der Held dadurch auf der PS5 sichtbar langsamer. Diese drei
 * Funktionen laufen ganz nativ, angehalten wird nur beim Aufruf. */
#include "emu.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SYN_LOOP 0x4457F7u              /* Anfang der Sample-Schleife */
#define SYN_END 0x445A3Eu               /* erster Befehl nach der Schleife */
#define SYN_HASH 0xDF879A66u            /* FNV-1a ueber SYN_LOOP .. SYN_END */
#define SYN_NOISE 0x443440u             /* FUN_00443440: Geraeusche je Sample (int) */
#define BLIT_LOOP 0x402022u             /* dec ecx / mov al,[esi+ecx] / cmp al,[ebp-1] ... */
#define BLIT_END 0x402032u              /* pop ecx nach der Schleife */
#define BLIT_HASH 0x652872CCu           /* FNV-1a ueber BLIT_LOOP .. BLIT_END (hle_init) */

#define LIGHT_FN 0x4296C0u              /* Lichtkreis in den Helligkeitspuffer */
#define PLANES_FN 0x429F50u             /* 4 Bitebenen des Raumbilds ausschneiden */
#define PIXELS_FN 0x42A100u             /* Bitebenen + Helligkeit -> Bildpunkte */

static double rdf(Emu *e, uint32_t a)
{
    uint32_t v = g_rd32(e, a);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

static void wrf(Emu *e, uint32_t a, double d)
{
    float f = (float)d;
    uint32_t v;
    memcpy(&v, &f, 4);
    g_wr32(e, a, v);
}

/* __ftol: abschneiden nach int64, Ueberlauf -> 0x8000000000000000 */
static int64_t ftol(double v)
{
    double t = v < 0 ? ceil(v) : floor(v);
    if (isnan(t) || t >= 9223372036854775808.0 || t < -9223372036854775808.0) return INT64_MIN;
    return (int64_t)t;
}

static int16_t clamp16(int64_t v)
{
    int32_t x = (int32_t)(uint32_t)v;  /* der Gast vergleicht nur EAX */
    if (x > 0x7FFF) x = 0x7FFF;
    else if (x < -0x7FFF) x = -0x7FFF;
    return (int16_t)x;
}

static uint32_t fnv(Emu *e, uint32_t lo, uint32_t hi)
{
    uint32_t h = 2166136261u, a;
    for (a = lo; a < hi; a++) h = (h ^ e->mem[a]) * 16777619u;
    return h;
}

/* ---- Doppelte Figur beim Raumwechsel ----
 *
 * Fehler im Original: beim Raumwechsel (FUN_004391E0) malt das Spiel den
 * Helden sofort an der neuen Stelle ins alte Bild; der alte Held verschwindet
 * erst, wenn die Ueberblendung (FUN_00401880, sechs Arten) dort ankommt. Wir
 * aendern nur das angezeigte Bild: solange die Stelle noch nicht ueberblendet
 * ist, steht dort der Boden, wie er vorher ohne Held aussah. */
#define FADE_FN 0x401880u
#define FADE_END 0x401A50u
#define FADE_HASH 0xC468039Au
#define GAME_BITS 0x487528u             /* Bildpuffer des Spiels, 640 breit */
#define GAME_H 348
#define CELLS_X 40
#define CELLS_Y 29

static struct {
    int on;                             /* EXE passt */
    int have_hero, hx, hy, hw, hh;      /* Held im letzten normalen Bild */
    uint16_t hcell;                     /* Kachel unter ihm */
    uint16_t room;
    uint8_t clean[640 * GAME_H];        /* Raum ohne Held */
    uint8_t valid[CELLS_X * CELLS_Y];
    uint16_t cell[CELLS_X * CELLS_Y];   /* Kachel zum Zeitpunkt der Aufnahme */
} fig;

/* Hat die Ueberblendung diesen Punkt schon neu gezeichnet? */
static int fade_done(uint32_t kind, int p, int x, int y)
{
    switch (kind % 6) {
    case 1: return y < p || y >= 0x163 - p;
    case 2: return y % 12 < p;
    case 3: return y >= 0x15C - p;
    case 4: return x < p;
    case 5: return x >= 0x280 - p;
    default: return y < p;
    }
}

static uint16_t map_cell(Emu *e, int i) { return g_rd16(e, 0x519804u + 2u * (uint32_t)i); }

/* Dauer jeder Ueberblendung ins Protokoll (Soll: 147 Schritte je Sekunde). */
static void fade_log(Emu *e, uint32_t kind, int p)
{
    static uint32_t t0, k0, tlast;
    static int frames, worst;
    static const int step[6] = {12, 6, 1, 12, 16, 16}, full[6] = {29, 30, 12, 29, 40, 40};
    uint32_t now = SDL_GetTicks();
    if (kind) {
        if (!k0) t0 = tlast = now, frames = worst = 0;
        k0 = kind;
        frames++;
        if ((int)(now - tlast) > worst) worst = (int)(now - tlast);
        tlast = now;
    } else if (k0) {
        emu_log(e, "Ueberblendung Art %u: %u ms, Soll %d ms, %d Bilder, laengste Pause %d ms, Schrittweite %d", k0 % 6,
                now - t0, full[k0 % 6] * 1000 / 147, frames, worst, step[k0 % 6]);
        k0 = 0;
    }
    (void)p;
}

/* Nach StretchDIBits, frame_lock gehalten: e->frame ist das neue Bild. */
void hle_frame(Emu *e, uint32_t bits)
{
    uint32_t win = g_rd32(e, 0x4C5D90u), kind, hero = g_rd32(e, 0x53E9ACu);
    int x = 0, y = 0, w = 0, h = 0, i, k, best = -1, bestd = 1 << 30, c;
    if (!fig.on || bits != GAME_BITS || win < 0x14 || win > EMU_MEM_SIZE - 0x1000) return;
    kind = g_rd32(e, win - 0x14 + 0x6B0);
    fade_log(e, kind, 0);
    if (hero && hero < EMU_MEM_SIZE - 0x100) {
        x = (int)g_rd32(e, hero + 0x1C);
        y = (int)g_rd32(e, hero + 0x20);
        w = e->mem[hero + 0x0C];
        h = e->mem[hero + 0x0D];
        if (x < 0 || y < 0 || !w || !h || x + w > 640 || y + h > GAME_H) hero = 0;
    } else {
        hero = 0;
    }
    if (!kind) {                        /* normales Bild: Boden merken */
        uint16_t room = g_rd16(e, 0x4FE2FCu);
        if (room != fig.room) {
            memset(fig.valid, 0, sizeof fig.valid);
            fig.room = room;
        }
        for (i = 0; i < CELLS_X * CELLS_Y; i++) {
            int cx = i % CELLS_X * 16, cy = i / CELLS_X * 12;
            if (hero && cx < x + w && x < cx + 16 && cy < y + h && y < cy + 12) continue;
            for (k = 0; k < 12; k++) memcpy(fig.clean + (cy + k) * 640 + cx, e->frame + (cy + k) * 640 + cx, 16);
            fig.valid[i] = 1;
            fig.cell[i] = map_cell(e, i);
        }
        fig.have_hero = hero && e->mem[hero + 8];
        fig.hx = x;
        fig.hy = y;
        fig.hw = w;
        fig.hh = h;
        if (fig.have_hero) fig.hcell = map_cell(e, y / 12 * CELLS_X + x / 16);
        return;
    }
    /* Ueberblendung. Gleiche Stelle (Treppe): es gibt nur eine Figur. */
    if (!fig.have_hero || (kind & 0x200)) return;
    if (fig.hx % 16 || fig.hy % 12 || fig.hw > 16 || fig.hh > 12) return;
    if (hero && x < fig.hx + fig.hw && fig.hx < x + w && y < fig.hy + fig.hh && fig.hy < y + h) return;
    c = fig.hy / 12 * CELLS_X + fig.hx / 16;
    for (i = 0; i < CELLS_X * CELLS_Y; i++) {   /* eigenes Feld, sonst naechstes mit gleicher Kachel */
        int dx = i % CELLS_X - c % CELLS_X, dy = i / CELLS_X - c / CELLS_X, d = dx * dx + dy * dy;
        if (fig.valid[i] && fig.cell[i] == fig.hcell && d < bestd) {
            best = i;
            bestd = d;
        }
    }
    if (best < 0) return;
    k = (int)g_rd32(e, win - 0x14 + 0x6AC);
    for (i = 0; i < 16 * 12; i++) {
        int px = fig.hx + i % 16, py = fig.hy + i / 16;
        if (!fade_done(kind, k, px, py))
            e->frame[py * 640 + px] = fig.clean[(best / CELLS_X * 12 + i / 16) * 640 + best % CELLS_X * 16 + i % 16];
    }
}

/* Schnellladen: das gemerkte Bild gehoert zu einem anderen Spielstand. */
void hle_frame_reset(void)
{
    fig.have_hero = 0;
    memset(fig.valid, 0, sizeof fig.valid);
}

void hle_init(Emu *e)
{
    uint32_t h = 2166136261u, a;
    cpu_hook_addr = 0;
    cpu_hook_addr2 = 0;
    if (fnv(e, BLIT_LOOP, BLIT_END) == BLIT_HASH) {
        cpu_hook_addr2 = BLIT_LOOP;
        emu_log(e, "Bitmap-Blit bei %08X: nativ", BLIT_LOOP);
    }
    cpu_call_hook[0] = cpu_call_hook[1] = cpu_call_hook[2] = 0;
    if (fnv(e, LIGHT_FN, 0x42999Fu) == 0x0FA5F492u && fnv(e, 0x429690u, 0x4296BAu) == 0x244780B0u &&
        fnv(e, 0x42B060u, 0x42B0ACu) == 0xD4C5E9C2u)
        cpu_call_hook[0] = LIGHT_FN;
    if (fnv(e, PLANES_FN, 0x429FCCu) == 0xB072A8FBu) cpu_call_hook[1] = PLANES_FN;
    if (fnv(e, PIXELS_FN, 0x42A234u) == 0xE9AC072Du) cpu_call_hook[2] = PIXELS_FN;
    emu_log(e, "Beleuchtung: %d von 3 Funktionen nativ",
            !!cpu_call_hook[0] + !!cpu_call_hook[1] + !!cpu_call_hook[2]);
    hle_frame_reset();
    fig.on = fnv(e, FADE_FN, FADE_END) == FADE_HASH;
    emu_log(e, "Raumwechsel ohne doppelte Figur: %s", fig.on ? "ja" : "nein (andere EXE)");
    if (cpu_ftol_addr != 0x4571F0u) return;
    for (a = SYN_LOOP; a < SYN_END; a++) h = (h ^ e->mem[a]) * 16777619u;
    if (h != SYN_HASH) return;
    cpu_hook_addr = SYN_LOOP;
    emu_log(e, "Synthesizer-Schleife bei %08X: nativ", SYN_LOOP);
}

/* Sample-Schleife. Eingang: EBX = Synthesizer, EBP = Rahmen von
 * FUN_00445420, EDI = 0; [ebp+0xC] Ausgabezeiger (S16 stereo), [ebp-8]
 * Restzahl. Liefert 0, wenn die Annahmen nicht stimmen (dann interpretieren). */
static int synth_loop(Thread *t)
{
    Emu *e = t->emu;
    Cpu *c = &t->cpu;
    uint32_t ebp = c->r[EBP], ebx = c->r[EBX], esi = 0, n = 0;
    int32_t cnt;
    if (c->r[EDI] != 0 || ebx != g_rd32(e, ebp + 8)) return 0;
    do {
        double a, b, x;
        uint32_t out, i;
        x = (double)(int32_t)emu_call(t, SYN_NOISE, 0, NULL);
        if (e->exiting) return 1;
        wrf(e, ebp + 0x10, x);          /* FST float [ebp+10] */
        a = b = x;                      /* ST0 = a (rechts), ST1 = b (links) */
        n = g_rd32(e, ebx + 0x17C);
        esi = g_rd32(e, ebx + 0x180);
        g_wr32(e, ebp - 4, 0);
        if ((int32_t)n > 0) {
            for (i = 0; i < n; i++, esi += 0xE8) {
                uint32_t ph, ecx, cur, k, ebx2, edi, tab2, eax2, edx2;
                double tv, top, u, v;
                g_wr32(e, ebp - 4, i + 1);
                if (g_rd32(e, esi + 0x18) == 0) continue;
                ph = g_rd32(e, esi + 0x44) >> 12;
                ecx = g_rd32(e, esi + 0x38);
                if (ecx) ph += (uint32_t)((int32_t)(g_rd32(e, esi + 4) + g_rd32(e, esi)) >> (ecx & 31));
                cur = g_rd32(e, esi);
                ph &= 0x1FFF;
                g_wr32(e, ebp - 0x1C, 0);
                tv = rdf(e, g_rd32(e, esi + 0x64) + ph * 4) * rdf(e, esi + 0x84);
                g_wr32(e, esi + 4, cur);
                k = g_rd32(e, 0x482FA4);
                g_wr32(e, ebp - 0x20, k);
                g_wr32(e, esi, (uint32_t)ftol((double)k * tv));
                ebx2 = g_rd32(e, esi + 0x98);
                edi = (ebx2 >> 12) & 0x1FFF;
                if (g_rd32(e, esi + 0x3C) == 0) {
                    edi += (uint32_t)ftol(rdf(e, 0x482FA0) * tv);
                    top = rdf(e, 0x46D0D8);
                } else {
                    top = tv;
                }
                edi &= 0x1FFF;
                tab2 = g_rd32(e, esi + 0xB8);
                edx2 = g_rd32(e, esi + 0x40);
                eax2 = g_rd32(e, esi + 0x94);
                u = rdf(e, tab2 + edi * 4) * rdf(e, esi + 0xD8);
                eax2 += ebx2;
                edx2 += g_rd32(e, esi + 0x44);
                v = top + u;
                wrf(e, esi + 0x84, rdf(e, esi + 0x88) + rdf(e, esi + 0x84));
                g_wr32(e, esi + 0x44, edx2);
                g_wr32(e, esi + 0x98, eax2);
                wrf(e, esi + 0xD8, rdf(e, esi + 0xDC) + rdf(e, esi + 0xD8));
                v *= rdf(e, 0x46D128);
                b = b + v * rdf(e, esi + 0x10);
                a = a + v * rdf(e, esi + 0x14);
            }
            wrf(e, ebp + 0x10, a);      /* FSTP float [ebp+10] */
        }
        out = g_rd32(e, ebp + 0xC);
        g_wr16(e, out, (uint16_t)clamp16(ftol(b)));
        g_wr16(e, out + 2, (uint16_t)clamp16(ftol(rdf(e, ebp + 0x10))));
        g_wr32(e, ebp + 0xC, out + 4);
        cnt = (int32_t)g_rd32(e, ebp - 8) - 1;
        g_wr32(e, ebp - 8, (uint32_t)cnt);
    } while (cnt > 0);
    /* Register wie nach dem letzten Durchlauf des Originals */
    c->r[EAX] = (uint32_t)cnt;
    c->r[ESI] = g_rd32(e, ebp + 0xC);
    c->r[EBX] = ebx;
    c->r[EDI] = 0;
    c->r[ECX] = n;
    c->eip = SYN_END;
    return 1;
}

/* Pruefmodus (--hle-check ms, ab diesem Zeitpunkt): jede Schleife erst nativ, dann im Interpreter
 * rechnen und Speicher/Register vergleichen. Nur zum Testen. */
int hle_check;
int light_check_on;                     /* --light-check ms: ebenso fuer die Beleuchtung */
#define CHK_LO 0x00010000u
#define CHK_HI 0x03000000u              /* Abbild und vordere Halde */
#define CHK_STK 0x8000u                 /* Stack um ESP */
static uint8_t *chk_mem0, *chk_mem1, chk_stk0[2 * CHK_STK], chk_stk1[2 * CHK_STK];
static Cpu chk_cpu0, chk_cpu1;
static uint32_t chk_sp;
static int chk_busy, chk_runs, chk_bad;

static void chk_cmp(Emu *e, const uint8_t *want, const uint8_t *have, uint32_t base, uint32_t len, int *diffs)
{
    uint32_t i;
    for (i = 0; i < len; i++)
        if (want[i] != have[i]) {
            if (*diffs < 8) emu_log(e, "HLE-Pruefung: Abweichung bei %08X: nativ %02X, Interpreter %02X", base + i, want[i], have[i]);
            (*diffs)++;
        }
}

static int check_run(Thread *t)
{
    Emu *e = t->emu;
    Cpu *c = &t->cpu;
    if (!chk_busy) {
        if (chk_runs >= 700) {
            hle_check = 0;
            emu_log(e, "HLE-Pruefung: %d Laeufe, %d mit Abweichung", chk_runs, chk_bad);
            return synth_loop(t);
        }
        if (!chk_mem0) chk_mem0 = (uint8_t *)malloc(CHK_HI - CHK_LO);
        if (!chk_mem1) chk_mem1 = (uint8_t *)malloc(CHK_HI - CHK_LO);
        if (!chk_mem0 || !chk_mem1) return 0;
        chk_sp = (c->r[ESP] & ~0xFFFu) - CHK_STK;
        memcpy(chk_mem0, e->mem + CHK_LO, CHK_HI - CHK_LO);
        memcpy(chk_stk0, e->mem + chk_sp, sizeof chk_stk0);
        chk_cpu0 = *c;
        if (!synth_loop(t)) return 0;
        memcpy(chk_mem1, e->mem + CHK_LO, CHK_HI - CHK_LO);
        memcpy(chk_stk1, e->mem + chk_sp, sizeof chk_stk1);
        chk_cpu1 = *c;
        memcpy(e->mem + CHK_LO, chk_mem0, CHK_HI - CHK_LO);
        memcpy(e->mem + chk_sp, chk_stk0, sizeof chk_stk0);
        *c = chk_cpu0;
        chk_busy = 1;
        cpu_hook_addr = SYN_END;        /* Interpreter bis zum Schleifenende */
        return 1;
    } else {
        int d = 0, k;
        chk_cmp(e, chk_mem1, e->mem + CHK_LO, CHK_LO, CHK_HI - CHK_LO, &d);
        {
            /* unterhalb von ESP liegt nur Muell der Unterprogramme */
            uint32_t o = chk_cpu0.r[ESP] - chk_sp;
            chk_cmp(e, chk_stk1 + o, e->mem + chk_sp + o, chk_sp + o, (uint32_t)sizeof chk_stk1 - o, &d);
        }
        for (k = 0; k < 8; k++)
            if (k != EDX && chk_cpu1.r[k] != c->r[k]) {
                emu_log(e, "HLE-Pruefung: Register %d nativ %08X, Interpreter %08X", k, chk_cpu1.r[k], c->r[k]);
                d++;
            }
        if (chk_cpu1.ftop != c->ftop) {
            emu_log(e, "HLE-Pruefung: FPU-Stapel nativ %d, Interpreter %d", chk_cpu1.ftop, c->ftop);
            d++;
        }
        chk_runs++;
        if (d) chk_bad++;
        chk_busy = 0;
        cpu_hook_addr = SYN_LOOP;
        return 1;                       /* weiter ab SYN_END mit dem Interpreter-Ergebnis */
    }
}

/* Innere Schleife des Blits. Eingang: ESI = Quelle, EDI = Ziel, ECX =
 * Laenge (> 0), [ebp-1] = Transparenzschwelle. Ausgang wie das Original:
 * ECX = 0, AL = letztes gelesenes Byte, weiter bei BLIT_END (die Flags
 * ueberschreibt der Code danach, bevor er sie prueft). */
static int blit_loop(Thread *t)
{
    Emu *e = t->emu;
    Cpu *c = &t->cpu;
    uint32_t src = c->r[ESI], dst = c->r[EDI], n = c->r[ECX], key_at = c->r[EBP] - 1;
    uint8_t key, v = 0;
    if (n == 0 || !cpu_ok(c, key_at, 1) || !cpu_ok(c, src, n) || !cpu_ok(c, dst, n)) return 0;
    key = e->mem[key_at];
    while (n--) {
        v = e->mem[src + n];
        if (v < key) e->mem[dst + n] = v;
    }
    c->r[ECX] = 0;
    c->r[EAX] = (c->r[EAX] & ~0xFFu) | v;
    c->eip = BLIT_END;
    return 1;
}

/* ---- Beleuchtung (cdecl, ohne Rueckgabewert) ---- */

static uint32_t farg(Thread *t, int n) { return g_rd32(t->emu, t->cpu.r[ESP] + 4u * (uint32_t)n); }

static void fn_return(Thread *t)
{
    Cpu *c = &t->cpu;
    c->eip = g_rd32(t->emu, c->r[ESP]);
    c->r[ESP] += 4;
}

/* FUN_0042B060: abgerundete Wurzel (Argument hier immer >= 0 und klein) */
static int32_t isqrt(int32_t v) { return v > 0 ? (int32_t)sqrt((double)v) : 0; }

/* FUN_00429690: dst = min(dst, src), dst im Gast */
static void light_row(Emu *e, uint32_t dst, const uint8_t *src, int32_t n)
{
    uint8_t *d = e->mem + dst;
    int32_t i;
    for (i = 0; i < n; i++)
        if (src[i] < d[i]) d[i] = src[i];
}

/* FUN_004296C0(Puffer, Zeilenlaenge, x, y, Radius, Kern in %, Helligkeits-
 * tabelle, Stufen): Kreis, im Kern Tabelle[aussen .. innen], Rand mit
 * Fehlerverteilung. Rechnet erst alles durch, was die Annahmen prueft. */
static int light_circle(Thread *t)
{
    Emu *e = t->emu;
    Cpu *c = &t->cpu;
    uint32_t buf = farg(t, 1), pitch = farg(t, 2), tab = farg(t, 7), div = g_rd32(e, 0x474DA4u), step, slope, up, down;
    int32_t x = (int32_t)farg(t, 3), y = (int32_t)farg(t, 4), rows = (int32_t)farg(t, 5), levels = (int32_t)farg(t, 8);
    int32_t r, inner, outer2, inner2, err[201], carry = x, k, fy = 0, yu = y, yd = y;
    uint8_t line[2 * 201 + 1], *mid = line + 201;
    if (div == 0) return 0;
    step = (g_rd32(e, 0x474DA8u) << 16) / div;
    r = (int32_t)(step * (uint32_t)rows) >> 16;
    if (r < 0 || r > 200) return 0;     /* passt nicht in die Felder des Originals */
    inner = (int32_t)((uint32_t)r * farg(t, 6) / 100u);
    if (inner == r || inner < 0 || inner > 0x7FFF || levels < 1 || levels > 256 || !cpu_ok(c, tab, (uint32_t)levels)) return 0;
    if (pitch > 4096 || x < -1000 || x > 2000 || y < -1000 || y > 2000 || !cpu_ok(c, buf, 348u * pitch + 640u)) return 0;
    outer2 = r * r;
    inner2 = inner * inner;
    slope = ((uint32_t)(levels - 1) << 16) / (uint32_t)(r - inner);
    memset(line, e->mem[tab + (uint32_t)levels - 1], sizeof line);
    for (k = 0; k < 201; k++) err[k] = 0x8000;
    up = down = buf + pitch * (uint32_t)y + (uint32_t)x;
    for (k = 0; k < rows; k++) {
        int32_t dy = fy >> 16, dy2 = dy * dy, n = isqrt(outer2 - dy2), left = n - 1, right = n, i;
        if (n != 0 && x - left < 640 && x + n >= 0) {
            if (x - left < 0) left = x;
            if (x + n > 640) right = 640 - x;
            i = 0;
            if (inner2 - dy2 > 0) {
                i = isqrt(inner2 - dy2);
                carry = 0;
            }
            for (; i < n; i++) {
                int32_t v = (int32_t)((uint32_t)(r - isqrt(i * i + dy2)) * slope + (uint32_t)((err[i] + carry) >> 1));
                uint32_t ta = tab + (uint32_t)(v >> 16);
                uint8_t b = ta < EMU_MEM_SIZE ? e->mem[ta] : 0;
                carry = v & 0xFFFF;
                err[i] = carry;
                mid[i] = mid[-i] = b;
            }
            if (yu > 0 && yu < 348) light_row(e, up - (uint32_t)left, mid - left, right + left);
            if (yd > 0 && yd < 348) light_row(e, down - (uint32_t)left, mid - left, right + left);
        }
        fy += (int32_t)step;
        yu--;
        yd++;
        up -= pitch;
        down += pitch;
    }
    fn_return(t);
    return 1;
}

/* FUN_00429F50(Ziel, x in Bytes, y, Breite in Bytes, Hoehe): 4 Ebenen des
 * Raumbilds (0x4FE4F0, je 0x6CC0 Bytes, 80 je Zeile) hintereinander */
static int light_planes(Thread *t)
{
    Emu *e = t->emu;
    uint32_t dst = farg(t, 1), bx = farg(t, 2), y = farg(t, 3), w = farg(t, 4), h = farg(t, 5), p, k;
    if (bx > 80 || y > 348 || w > 80 || h > 348 || !cpu_ok(&t->cpu, dst, 4 * w * h + 1)) return 0;
    for (p = 0; p < 4; p++)
        for (k = 0; k < h; k++)
            memmove(e->mem + dst + (p * h + k) * w, e->mem + 0x4FE4F0u + p * 0x6CC0u + (y + k) * 80u + bx, w);
    fn_return(t);
    return 1;
}

/* FUN_0042A100(Ziel, Zeilenlaenge, Helligkeit, Zeilenlaenge, Ebenen, Breite
 * der Ebenen, Breite in Bytes, Hoehe): Bildpunkt = Farbe (4 Bit aus den
 * Ebenen) + Helligkeit; das Original addiert je zwei Punkte als 16 Bit. */
static int light_pixels(Thread *t)
{
    Emu *e = t->emu;
    Cpu *c = &t->cpu;
    uint32_t dst = farg(t, 1), dp = farg(t, 2), li = farg(t, 3), lp = farg(t, 4), pl = farg(t, 5), pw = farg(t, 6),
             w = farg(t, 7), h = farg(t, 8), size, x, y;
    int k;
    if (w < 1 || w > 80 || h < 1 || h > 1000 || dp > 8192 || lp > 8192 || pw < w || pw > 8192) return 0;
    size = pw * h;
    if (!cpu_ok(c, dst, (h - 1) * dp + 8 * w) || !cpu_ok(c, li, (h - 1) * lp + 8 * w) || !cpu_ok(c, pl, 4 * size)) return 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            const uint8_t *s = e->mem + pl + y * pw + x, *l = e->mem + li + y * lp + 8 * x;
            uint8_t *d = e->mem + dst + y * dp + 8 * x;
            unsigned p0 = s[0], p1 = s[size], p2 = s[2 * size], p3 = s[3 * size];
            for (k = 0; k < 8; k += 2) {
                int a = 7 - k, b = 6 - k;
                unsigned v = (p0 >> a & 1) | (p1 >> a & 1) << 1 | (p2 >> a & 1) << 2 | (p3 >> a & 1) << 3 |
                             (p0 >> b & 1) << 8 | (p1 >> b & 1) << 9 | (p2 >> b & 1) << 10 | (p3 >> b & 1) << 11;
                v += l[k] | (unsigned)l[k + 1] << 8;
                d[k] = (uint8_t)v;
                d[k + 1] = (uint8_t)(v >> 8);
            }
        }
    fn_return(t);
    return 1;
}

static int light_fn(Thread *t)
{
    uint32_t f = t->cpu.eip;
    return f == LIGHT_FN ? light_circle(t) : f == PLANES_FN ? light_planes(t) : light_pixels(t);
}

/* Pruefmodus wie check_run, aber in einem Zug: der Staffelstab bleibt hier */
static int light_check(Thread *t)
{
    static int runs[3], bad;
    Emu *e = t->emu;
    Cpu *c = &t->cpu, c0 = *c, c1;
    uint32_t f = c->eip, ret = g_rd32(e, c->r[ESP]), sp = c->r[ESP], a, hooks[CPU_CALL_HOOKS];
    int which = f == LIGHT_FN ? 0 : f == PLANES_FN ? 1 : 2, d = 0, k;
    if (runs[which] >= 60) return light_fn(t);
    if (!chk_mem0) chk_mem0 = (uint8_t *)malloc(CHK_HI - CHK_LO);
    if (!chk_mem1) chk_mem1 = (uint8_t *)malloc(CHK_HI - CHK_LO);
    if (!chk_mem0 || !chk_mem1) return 0;
    memcpy(chk_mem0, e->mem + CHK_LO, CHK_HI - CHK_LO);
    if (!light_fn(t)) {
        emu_log(e, "HLE-Pruefung: %08X nicht nativ (Annahmen)", f);
        runs[which]++;
        return 0;
    }
    memcpy(chk_mem1, e->mem + CHK_LO, CHK_HI - CHK_LO);
    c1 = *c;
    memcpy(e->mem + CHK_LO, chk_mem0, CHK_HI - CHK_LO);
    *c = c0;
    memcpy(hooks, cpu_call_hook, sizeof hooks);
    memset(cpu_call_hook, 0, sizeof hooks);
    while (c->eip != ret || c->r[ESP] != sp + 4) {
        int s = cpu_run(c, 1);
        if (s != CPU_STOP_NONE) break;
    }
    memcpy(cpu_call_hook, hooks, sizeof hooks);
    for (a = CHK_LO; a < CHK_HI; a++) {
        if (!(a & 0xFFF) && !memcmp(chk_mem1 + (a - CHK_LO), e->mem + a, 0x1000)) {
            a += 0xFFF;
            continue;
        }
        if (a >= sp - 0x1000 && a < sp + 0x24) continue;        /* Rahmen und Argumente */
        if (chk_mem1[a - CHK_LO] != e->mem[a]) {
            if (d++ < 4) emu_log(e, "HLE-Pruefung %08X: %08X nativ %02X, Interpreter %02X", f, a, chk_mem1[a - CHK_LO], e->mem[a]);
        }
    }
    for (k = 0; k < 8; k++)
        if (k != EAX && k != ECX && k != EDX && c1.r[k] != c->r[k]) d++;
    if (c1.eip != c->eip) d++;
    if (d) bad++;
    if (++runs[which] % 10 == 0 || d)
        emu_log(e, "HLE-Pruefung %08X: %d Laeufe, bisher %d Abweichungen (alle drei)", f, runs[which], bad);
    return 1;
}

int hle_run(Thread *t)
{
    uint32_t f = t->cpu.eip;
    if (f == LIGHT_FN || f == PLANES_FN || f == PIXELS_FN)
        return light_check_on && SDL_GetTicks() >= (uint32_t)light_check_on ? light_check(t) : light_fn(t);
    if (t->cpu.eip == BLIT_LOOP && cpu_hook_addr2 == BLIT_LOOP) return blit_loop(t);
    if (hle_check && (chk_busy || (t->cpu.eip == SYN_LOOP && SDL_GetTicks() >= (uint32_t)hle_check)))
        return check_run(t);
    if (t->cpu.eip == SYN_LOOP) return synth_loop(t);
    return 0;
}
