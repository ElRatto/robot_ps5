/* x86-32-Interpreter (Ring 3, flacher Speicher) fuer die Original-EXE.
 *
 * Der Gast-Adressraum ist ein zusammenhaengender Host-Puffer (0 .. size).
 * Adressen ab CPU_THUNK_BASE sind keine Speicher, sondern Einsprungpunkte
 * in die Win32-Schicht: Springt der Gast dorthin, kehrt cpu_run mit
 * CPU_STOP_THUNK zurueck. CPU_RETURN_MAGIC beendet einen Rueckruf
 * (Host ruft Gast-Funktion auf). Portabel, ohne SDL. */
#ifndef ROBOT_CPU_H
#define ROBOT_CPU_H

#include <stdint.h>

#define CPU_THUNK_BASE 0xFFF00000u
#define CPU_RETURN_MAGIC 0xFFFFFFF0u

enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
enum { SEG_ES, SEG_CS, SEG_SS, SEG_DS, SEG_FS, SEG_GS };

enum {
    CPU_STOP_NONE = 0,      /* Befehlsbudget aufgebraucht */
    CPU_STOP_THUNK,         /* eip >= CPU_THUNK_BASE */
    CPU_STOP_RETURN,        /* eip == CPU_RETURN_MAGIC */
    CPU_STOP_FAULT,         /* Speicherzugriff ausserhalb */
    CPU_STOP_UNDEF,         /* unbekannter Befehl */
    CPU_STOP_HLT,
    CPU_STOP_INT,           /* int n / int3 */
    CPU_STOP_DIV0,
    CPU_STOP_HOOK           /* eip == cpu_hook_addr (native Nachbildung) */
};

#define F_CF 0x001u
#define F_PF 0x004u
#define F_AF 0x010u
#define F_ZF 0x040u
#define F_SF 0x080u
#define F_TF 0x100u
#define F_IF 0x200u
#define F_DF 0x400u
#define F_OF 0x800u
#define F_ARITH (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF)

typedef struct Cpu {
    uint32_t r[8];
    uint32_t eip;
    uint32_t flags;             /* gueltig, wenn lop == 0 */
    int lop, lsz;               /* verzoegerte Flags */
    uint32_t la, lb, lr, lcf;
    uint32_t seg_base[6];
    uint16_t seg_sel[6];

    /* x87 */
    double fpr[8];
    uint8_t ftag[8];            /* 1 = leer */
    int ftop;
    uint16_t fcw, fsw;

    uint8_t *mem;
    uint32_t mem_size;

    int stop;
    uint32_t fault_addr;
    uint32_t start_eip;         /* Anfang des laufenden Befehls */
    uint64_t icount;
    void *user;
} Cpu;

void cpu_init(Cpu *c, uint8_t *mem, uint32_t size);
/* Bis zu `budget` Befehle; liefert den Stopgrund (c->stop) */
int cpu_run(Cpu *c, uint32_t budget);
/* Profil: Zaehler je Befehlsadresse 0x400000..0x470000 (nur zur Analyse) */
extern uint32_t *cpu_prof;
/* Adresse der MSVC-Laufzeitfunktion __ftol (0 = keine): wird nativ ausgefuehrt,
 * der Musik-Synthesizer des Spiels ruft sie mehrmals je Sample auf */
extern uint32_t cpu_ftol_addr;
/* Adresse, an der cpu_run mit CPU_STOP_HOOK anhaelt (0 = keine), siehe hle.c */
extern uint32_t cpu_hook_addr;
/* zweiter Haken (Bitmap-Blit), unabhaengig vom Synthesizer */
extern uint32_t cpu_hook_addr2;
/* Haken an Funktionsanfaengen (0 = keiner): nur `call rel32` prueft sie, sie
 * kosten also je Befehl nichts */
#define CPU_CALL_HOOKS 3
extern uint32_t cpu_call_hook[CPU_CALL_HOOKS];
uint32_t cpu_get_flags(Cpu *c);
void cpu_set_flags(Cpu *c, uint32_t f);

/* Speicherzugriff fuer die Win32-Schicht (ohne Pruefung ueber Grenzen hinaus = 0) */
static inline int cpu_ok(const Cpu *c, uint32_t a, uint32_t n)
{
    return a < c->mem_size && n <= c->mem_size - a;
}
static inline uint32_t cpu_rd32(const Cpu *c, uint32_t a)
{
    const uint8_t *p;
    if (!cpu_ok(c, a, 4)) return 0;
    p = c->mem + a;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void cpu_wr32(Cpu *c, uint32_t a, uint32_t v)
{
    uint8_t *p;
    if (!cpu_ok(c, a, 4)) return;
    p = c->mem + a;
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void cpu_push(Cpu *c, uint32_t v)
{
    c->r[ESP] -= 4;
    cpu_wr32(c, c->r[ESP], v);
}
static inline uint32_t cpu_pop(Cpu *c)
{
    uint32_t v = cpu_rd32(c, c->r[ESP]);
    c->r[ESP] += 4;
    return v;
}

#endif
