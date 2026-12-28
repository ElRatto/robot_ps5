# robot_ps5 – Emulator für The Game of Robot (Windows und PS5)

Ein kleiner x86-Interpreter mit Nachbildung der benötigten Windows-API
(Fenster, GDI, DirectSound, Registry …) auf SDL2. Er führt die
Windows-Version von **The Game of Robot** (TOM Productions, 2018) aus:
am PC und auf einer gejailbreakten PS5 als Homebrew für den
Launcher von [ps5-payload-websrv](https://github.com/ps5-payload-dev/websrv).

Dazu kommen Controller-Bedienung, ein Cheat-Menü, Schnellspeichern, eine
Karte der besuchten Räume (mit Bild und Gegenständen) und ein paar
Komfort-Makros.

> **Keine Spieldaten enthalten.** Das Spiel ist urheberrechtlich geschützt
> (© TOM Productions). Dieses Repo enthält nur eigenen Code. Du brauchst
> deine eigene `GameOfRobot.exe` (Windows-Version 2018) von
> [tom-games.de](http://www.tom-games.de). Bitte die EXE nicht weitergeben
> und nicht in Forks oder Releases packen.
>
> Dieses Projekt steht in keiner Verbindung zu TOM Productions.

## PS5

Voraussetzung: gejailbreakte PS5 mit laufendem websrv (Homebrew Launcher).

1. Unter [Releases](https://github.com/ElRatto/robot_ps5/releases) die
   neueste `GameOfRobot-ps5-*.zip` laden und entpacken. Darin steckt der
   Ordner `GameOfRobot/` mit fertiger `eboot.elf` und Symbol. Oder selbst
   bauen (siehe unten).
2. Deine `GameOfRobot.exe` in diesen Ordner legen, neben `eboot.elf`.
3. Den Ordner nach `/data/homebrew/GameOfRobot/` kopieren (FTP, ps5upload …)
   oder nach `/homebrew/GameOfRobot/` auf einem USB-Stick.
4. Im Homebrew Launcher „GameOfRobot“ starten.

Fehlt die EXE, meldet sich das Programm mit einer Systembenachrichtigung.
Spielstände, Einstellungen und `emu_log.txt` liegen im selben Ordner.

## Windows

```
build\robot_emu.exe GameOfRobot.exe --data emu_data
```

`--data` ist der Ordner für Spielstände, Einstellungen und Protokoll.

## Bedienung

| Controller | Tastatur | Wirkung |
|---|---|---|
| Steuerkreuz / linker Stick | Pfeile | laufen |
| Kreuz | Enter | Rucksack / OK |
| Kreis, Options | Esc | zurück, Spielmenü |
| Viereck, rechter Stick | Maus | Klick, Mauszeiger |
| Dreieck | – | Buchstabe legen (ROBOT I und II) |
| R1 / L1 | – | Schleuder / alle Munition ablegen |
| R2 / L2 | Alt+8 / Alt+5 | Tempo schnell / normal |
| L3+R2 / L3+L2 | F6 / F8 | schnell speichern / laden |
| L3+R3 | F11 | Cheat-Menü (Leben, Gold, Gegenstände samt Kabeln, Gattern und Schlüsseln – dort L1/R1: nächste Sorte –, Tempo 1..8, Teleport, Karte …) |
| L3+Dreieck | F1 | Hilfe |
| L3+L1 / L3+R1 | Bild hoch / runter | |
| L3+Kreuz | – | Texteingabe (Systemtastatur oder eigene Bildschirmtastatur, wählbar im Cheat-Menü) |
| Touchpad | F9 | Karte der besuchten Räume (dort Dreieck: in den Raum teleportieren, Viereck: Fotos des Raums, R2 (PC: Tab): alle Fotos nacheinander, L1/R1: Bereich wechseln) |
| L3+Viereck | F7 | Foto des Bildschirms (z. B. einer Notiz) zum aktuellen Raum legen |
| Create / L3+Kreis | Tab / Pause | |
| – | F12 | Bild gestreckt / Original |

## Bauen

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

## Aufbau

- `src/emu/` – x86-Interpreter (`cpu.c`), PE-Lader und Threads (`emu.c`),
  Win32-Nachbildung (`w32_*.c`), Zustand speichern/laden (`snap.c`),
  native Nachbildung heißer Spielfunktionen: Synthesizer,
  Bitmap-Blit, Beleuchtung (`hle.c`)
- `src/frontend/` – SDL2-Frontend (`emu_main.c`), Cheat-Menü und
  Bildschirmtastatur (`trainer.c`)
- `tools/` – Bauskripte und Symbol

## Lizenz

Der Code steht unter der MIT-Lizenz (siehe `LICENSE`). Sie gilt nicht für
das Spiel selbst.
