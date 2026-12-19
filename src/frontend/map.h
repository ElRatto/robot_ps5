/* Karte der besuchten Raeume (aus dem Cheat-Menue).
 *
 * Raumnummern liegen im Spiel auf einem Raster: Zehner = Zeile, Einer =
 * Spalte (Norden -10, Sueden +10, Westen -1, Osten +1); jeder Hunderter
 * ist ein eigener Bereich (Haeuser, Untergrund ...). Welche Raeume besucht
 * sind, merkt sich das Spiel selbst (Bit 2 im Raumdatensatz, Skriptbefehl
 * HaveSeen). Das Bild eines Raums nehmen wir vom Bildschirm, solange der
 * Held darin ist, dazu die Gegenstaende aus der Raumkarte und je Art ein
 * Symbol (16 x 12 Pixel aus dem Bild). Gespeichert im Datenordner unter
 * karte/ (je Raum eine Datei). */
#ifndef ROBOT_MAP_H
#define ROBOT_MAP_H

#include "emu.h"

/* Jeden Durchlauf: Raumwechsel erkennen, Bild und Gegenstaende aufnehmen.
 * busy = Spiel zeigt ein Fenster oder Menue (dann kein Bild). */
void map_tick(Emu *e, int busy, uint32_t now);
/* Geaenderte Raeume schreiben (beim Beenden) */
void map_save_all(Emu *e);

int map_is_open(void);
void map_close(void);
void map_open(Emu *e);
/* Taste an die offene Karte; 1 = verbraucht. Esc schliesst die Karte,
 * F11 (Rueckgabe 2) auch das Cheat-Menue. */
int map_key(Emu *e, int vk);
void map_draw(Emu *e, uint32_t *pix, int pitch, int w, int h);
/* Bildschirmfoto (z. B. einer Notiz) dem aktuellen Raum zuordnen;
 * liefert die Nummer des Bildes (ab 1), 0 bei Fehler, -1 ohne Spiel */
int map_snapshot(Emu *e, int *room);

#endif
