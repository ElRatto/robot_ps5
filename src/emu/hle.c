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
 * kopieren, von hinten nach vorn wie das Original. */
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

void hle_init(Emu *e)
{
    uint32_t h = 2166136261u, a;
    cpu_hook_addr = 0;
    cpu_hook_addr2 = 0;
    if (fnv(e, BLIT_LOOP, BLIT_END) == BLIT_HASH) {
        cpu_hook_addr2 = BLIT_LOOP;
        emu_log(e, "Bitmap-Blit bei %08X: nativ", BLIT_LOOP);
    }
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

int hle_run(Thread *t)
{
    if (t->cpu.eip == BLIT_LOOP && cpu_hook_addr2 == BLIT_LOOP) return blit_loop(t);
    if (hle_check && (chk_busy || (t->cpu.eip == SYN_LOOP && SDL_GetTicks() >= (uint32_t)hle_check)))
        return check_run(t);
    if (t->cpu.eip == SYN_LOOP) return synth_loop(t);
    return 0;
}
