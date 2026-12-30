/* Infohefte zum Spiel (Seiten als PNG, erzeugt mit tools/hefte.py), aus der
 * Raumuebersicht heraus. Dateien im Datenordner unter hefte/robotN/. */
#ifndef ROBOT_HEFT_H
#define ROBOT_HEFT_H

#include "emu.h"
#include <SDL.h>

/* Gedruckte Seite mit der Beschreibung des Raums; 0 = Heft da, aber Raum
 * nicht beschrieben, -1 = kein Heft vorhanden */
int heft_page_of(Emu *e, int ep, int room);
/* Heft der Episode beim Raum oeffnen (sonst Inhaltsverzeichnis); 0 = kein Heft */
int heft_open(Emu *e, int ep, int room);
int heft_is_open(void);
void heft_close(void);
void heft_key(int vk, int down);
/* Rollen: gehaltene Pfeile und rechter Stick (-32768..32767) */
void heft_tick(uint32_t ms, int stick_y);
/* Ganze Ausgabe zeichnen (volle Bildschirmaufloesung) */
void heft_draw(Emu *e, SDL_Renderer *ren, int ww, int wh);

#endif
