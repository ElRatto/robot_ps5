/* Trainer-Menue (Leben, Gold, Gegenstaende, Position) fuer robot_emu */
#ifndef TRAINER_H
#define TRAINER_H

#include "emu.h"

/* Anzeige: 1 = Bild auf den ganzen Bildschirm strecken, 0 = Seitenverhaeltnis
 * des Originalfensters (schwarze Balken). Gespeichert in <data>/anzeige.txt. */
extern int view_stretch;
void view_load(const char *data_dir);
void view_toggle(void);

int trainer_is_open(void);
/* Trainer offen oder Meldung sichtbar: Bild jeden Durchlauf neu aufbauen */
int trainer_overlay_active(Emu *e);
void trainer_toggle(Emu *e);
void trainer_map_toggle(Emu *e);
/* Taste (VK) an das offene Menue; 1 = verbraucht */
int trainer_key(Emu *e, int vk);
void trainer_key_up(int vk);
/* Jeden Durchlauf aufrufen (ms seit Start): Tastenwiederholung, Blinken */
void trainer_tick(uint32_t ms);
/* Zeichnet das Menue in ein ARGB-Bild (pitch in Pixeln) */
void trainer_draw(Emu *e, uint32_t *pix, int pitch, int w, int h);

/* Zeichenhilfen (8x8-Schrift des Spiels, Rechteck) fuer weitere Seiten */
void ui_text(Emu *e, uint32_t *pix, int pitch, int w, int h, int x0, int y0, const char *s, uint32_t col);
void ui_rect(uint32_t *pix, int pitch, int w, int h, int x0, int y0, int rw, int rh, uint32_t col, int fill);

/* Zahlenfeld (0..999): Pfeile hoch/runter aendern die Stelle, links/rechts
 * wechseln sie, am PC gehen auch Zifferntasten */
typedef struct NumIn {
    int open, val, pos, typed;
} NumIn;
void num_open(NumIn *n, int val);
/* 1 = bestaetigt (Zahl in val), -1 = abgebrochen, 0 = noch offen */
int num_key(NumIn *n, int vk);
void num_draw(Emu *e, uint32_t *pix, int pitch, int w, int h, const char *label, const NumIn *n);

/* Laufende Episode: 0 Junior, 1..4 ROBOT I..IV, -1 unbekannt
 * (Episodenobjekt [0x51BB18], Wort +4) */
int game_episode(Emu *e);
/* Buchstaben gibt es nur in ROBOT I und II */
int game_has_letters(Emu *e);

/* Menuezeile "Text eingeben" gewaehlt; das Frontend setzt es zurueck */
extern int trainer_text_request;
/* Menuezeile "Tempo": gewuenschte Stufe 1..8 (Alt+Ziffer); das Frontend
 * drueckt die Tasten und setzt es zurueck */
extern int trainer_speed_request;

/* Bildschirmtastatur (eigene, falls die Konsole keine bietet) */
int osk_is_open(void);
void osk_open(Emu *e);
extern int kbd_own;                     /* L3+Kreuz: 1 = eigene Tastatur, 0 = die der Konsole */
/* Taste an die offene Tastatur; Rueckgabe: VK, die das Frontend druecken soll (0 = keine) */
int osk_key(Emu *e, int vk);
void osk_draw(Emu *e, uint32_t *pix, int pitch, int w, int h);

#endif
