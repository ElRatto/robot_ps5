# The Game of Robot auf der PS5

Mit diesem Programm läuft die Windows-Version von **The Game of Robot**
(TOM Productions, 2018) auf einer gejailbreakten PS5, mit Controller statt
Tastatur. Es läuft auch unter Windows.

> **Das Spiel ist nicht dabei.** Du brauchst deine eigene `GameOfRobot.exe`
> (Windows-Version 2018) von [tom-games.de](http://www.tom-games.de). Das
> Spiel ist urheberrechtlich geschützt (© TOM Productions): Bitte gib die EXE
> nicht weiter und packe sie nicht in Forks oder Releases. Dieses Projekt
> steht in keiner Verbindung zu TOM Productions.

**Das kommt zum Spiel dazu:**

- **Karte** aller besuchten Räume mit Bild und Gegenständen, auch für Häuser
  und Keller
- **Teleport** in jeden Raum, über die Karte oder per Raumnummer
- **Schnell speichern und laden**, jederzeit
- **Fotos** von Notizen und Rätseln, dem Raum zugeordnet
- **Infohefte** direkt im Spiel lesen, gleich auf der passenden Seite
- **Cheat-Menü** mit Leben, Gold, Gegenständen und Spieltempo

## Installation auf der PS5

Du brauchst eine gejailbreakte PS5, auf der der Homebrew Launcher
([websrv](https://github.com/ps5-payload-dev/websrv)) läuft.

1. Lade unter [Releases](https://github.com/ElRatto/robot_ps5/releases) die
   neueste `GameOfRobot-ps5-….zip` und entpacke sie. Du bekommst den Ordner
   `GameOfRobot`.
2. Lege deine `GameOfRobot.exe` in diesen Ordner, direkt neben `eboot.elf`.
3. Kopiere den ganzen Ordner auf die PS5 nach `/data/homebrew/`, zum Beispiel
   per FTP oder ps5upload. Alternativ geht ein USB-Stick mit dem Ordner
   `homebrew/GameOfRobot`.
4. Starte „GameOfRobot“ im Homebrew Launcher.

So sieht es danach auf der PS5 aus:

```
/data/homebrew/GameOfRobot/
    eboot.elf
    GameOfRobot.exe      <- deine eigene
    sce_sys/icon0.png
```

**Update:** Ersetze nur die `eboot.elf`. Spielstände, Karte und Fotos liegen
im selben Ordner und bleiben erhalten.

**Es klappt nicht?** Erscheint beim Start eine Systembenachrichtigung, fehlt
meist die `GameOfRobot.exe` neben der `eboot.elf`. Bei anderen Problemen hilft
die Datei `emu_log.txt` im selben Ordner; häng sie am besten an, wenn du ein
[Issue](https://github.com/ElRatto/robot_ps5/issues) aufmachst.

## Steuerung

„L3+…“ heißt: linken Stick gedrückt halten und die andere Taste dazu. Die
Übersicht gibt es auch im Spiel, im Cheat-Menü.

### Spielen

| Controller | Tastatur | Wirkung |
|---|---|---|
| Steuerkreuz / linker Stick | Pfeile | laufen |
| Kreuz | Enter | Rucksack, OK |
| Kreis oder Options | Esc | zurück, Spielmenü |
| rechter Stick, Viereck | Maus | Mauszeiger, Klick |
| Dreieck | – | Buchstaben legen (ROBOT I und II) |
| R1 / L1 | – | Schleuder / alle Munition ablegen |
| L3+Kreuz | – | Text eingeben |
| L3+Kreis | Pause | Pause |
| Create | Tab | Tab-Taste des Spiels |
| L3+Dreieck | F1 | Hilfe des Spiels |
| L3+L1 / L3+R1 | Bild hoch / runter | blättern |

### Extras

| Controller | Tastatur | Wirkung |
|---|---|---|
| Touchpad | F9 | Karte öffnen |
| L3+R3 | F11 | Cheat-Menü |
| L3+R2 / L3+L2 | F6 / F8 | schnell speichern / laden |
| R2 / L2 | Alt+8 / Alt+5 | Tempo schnell / normal |
| L3+Viereck | F7 | Foto des Bildschirms zum aktuellen Raum |
| – | F12 | Bild gestreckt / Originalformat |

### In der Karte

| Controller | Tastatur | Wirkung |
|---|---|---|
| Steuerkreuz | Pfeile | Raum auswählen |
| L1 / R1 | Bild hoch / runter | Ebene wechseln: draußen, Haus, Keller |
| Kreuz | Enter | durch eine Haustür wechseln |
| 2× Dreieck | 2× F1 | in den gewählten Raum teleportieren |
| L2 | Ziffern | Raumnummer eingeben und dorthin teleportieren |
| Viereck | F7 | Fotos des Raums |
| R2 | Tab | alle Fotos nacheinander |
| Options | H | Infoheft beim gewählten Raum |

Der Teleport per Raumnummer geht auch in Räume, in denen du noch nie warst,
und zwar ohne Rückfrage. Speichere vorher am besten schnell ab.

## Infohefte (optional)

Zu ROBOT I bis IV gibt es Infohefte mit Hinweisen zu den Räumen. Du kannst
sie in der Karte lesen. Bei ROBOT I, II und IV öffnet sich gleich die Seite
zum gewählten Raum, bei ROBOT III das Inhaltsverzeichnis.

Die Hefte sind urheberrechtlich geschützt und deshalb nicht dabei. Es gibt sie
kostenlos auf [game-of-robot.de](https://www.game-of-robot.de/infohefte.htm).
Ein Skript lädt sie von dort und bereitet sie für die PS5 vor. Dafür brauchst
du einmalig einen Windows-PC mit [Python 3](https://www.python.org/downloads/)
und [Git für Windows](https://git-scm.com/download/win).

1. Lade dieses Repo herunter („Code“ → „Download ZIP“) und entpacke es.
2. Öffne in dem entpackten Ordner ein Terminal und starte:

   ```
   py -I tools/hefte.py --laden
   ```

   Hast du die vier PDFs schon, gib stattdessen ihren Ordner an:
   `py -I tools/hefte.py C:\Pfad\zu\den\PDFs`
3. Kopiere den Ordner `build/hefte` (rund 100 MB) auf die PS5 nach
   `/data/homebrew/GameOfRobot/hefte`. Unter Windows gehört er in den
   `--data`-Ordner.

## Unter Windows spielen

Für Windows gibt es keinen fertigen Download, du musst das Programm selbst
bauen (siehe unten). Danach startest du es so:

```
build\robot_emu.exe GameOfRobot.exe --data emu_data
```

Im Ordner hinter `--data` landen Spielstände, Karte und Einstellungen.

## Selbst bauen

### Windows

Visual Studio 2026 (18) Community mit C++ und vcpkg; SDL2 kommt über
`vcpkg.json`.

```
tools\build_msvc.bat
```

Ergebnis: `build\robot_emu.exe`.

### PS5 (unter Windows, ohne WSL)

Benötigt:

- `ps5-payload-dev.tar.gz` aus dem
  [pacbrew-repo](https://github.com/ps5-payload-dev/pacbrew-repo/releases)
  (SDK mit SDL2), entpackt; Pfad zu `opt/ps5-payload-sdk` in
  `PS5_PAYLOAD_SDK`
- LLVM 18 (`clang.exe`, `ld.lld.exe`); Ordner `bin` in `LLVM_BIN`
- Python 3

```
py -I tools/build_ps5.py --ohne-exe
```

Ergebnis: `build/ps5/GameOfRobot/` mit `eboot.elf` und
`sce_sys/icon0.png`. Mit `--exe pfad\GameOfRobot.exe` statt `--ohne-exe`
wird deine EXE gleich mit hineinkopiert (nur für dich selbst).

## Technik

Das Programm ist ein kleiner x86-Interpreter mit Nachbildung der benötigten
Windows-API (Fenster, GDI, DirectSound, Registry …) auf SDL2. Es führt die
originale EXE aus, die Datei selbst wird nicht verändert.

- `src/emu/` – x86-Interpreter (`cpu.c`), PE-Lader und Threads (`emu.c`),
  Win32-Nachbildung (`w32_*.c`), Zustand speichern/laden (`snap.c`),
  native Nachbildung heißer Spielfunktionen: Synthesizer,
  Bitmap-Blit, Beleuchtung (`hle.c`)
- `src/frontend/` – SDL2-Frontend (`emu_main.c`), Cheat-Menü und
  Bildschirmtastatur (`trainer.c`), Karte (`map.c`), Heftleser (`heft.c`)
- `tools/` – Bauskripte und Symbol

## Lizenz

Der Code steht unter der MIT-Lizenz (siehe `LICENSE`). Sie gilt nicht für
das Spiel selbst.
