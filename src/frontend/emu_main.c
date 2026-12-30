/* SDL2-Frontend fuer die emulierte Original-EXE.
 *
 * Aufruf: robot_emu GameOfRobot.exe [--data ordner] [--trace]
 *         [--screenshot datei.bmp --after ms] [--input "w500,k27,..."]
 * --wav datei.wav: Spielton mitschneiden. --input: Testablauf; wN = N ms warten, kVK = Taste druecken und loslassen
 * (VK dezimal), dVK/uVK = nur druecken/loslassen, sN = Bild nach test_N.bmp,
 * mN = Datenbereich der EXE (0x400000, 2 MB) nach mem_N.bin, bN/nN = Controller-
 * Knopf N (SDL) druecken/loslassen, aA:W = Achse A auf W, cX:Y = Klick auf Bildpixel,
 * pX:Y/r = Maustaste druecken/loslassen, xText = Text eingeben (UTF-8).
 * Tasten: F6/F8 schnell speichern/laden, F11 Trainer, F12 Bild strecken. */
#include "emu.h"
#include "trainer.h"
#include "map.h"
#include "heft.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
#endif

#ifdef __PROSPERO__
/* SDL2main des PS5-Ports ruft SDL_main auf und kehrt danach ins Menue zurueck */
#define main SDL_main
int SDL_main(int argc, char **argv);
#endif

static Emu emu;
static SDL_AudioDeviceID audio_dev;
static SDL_AudioStream *audio_stream;
static FILE *wav_fp;                    /* --wav: Spielton mitschneiden (Test) */
static uint32_t wav_bytes;

/* Ton: das Spiel liefert S16 stereo in seiner Rate (32000 Hz), das Geraet
 * bekommt sein bevorzugtes Format; SDL_AudioStream wandelt um. */
static void audio_cb(void *ud, Uint8 *stream, int len)
{
    int16_t buf[512 * 2];
    (void)ud;
    while (SDL_AudioStreamAvailable(audio_stream) < len) {
        dx_audio_mix(&emu, buf, 512, emu.audio_rate);
        if (wav_fp) wav_bytes += (uint32_t)fwrite(buf, 1, sizeof buf, wav_fp);
        SDL_AudioStreamPut(audio_stream, buf, sizeof buf);
    }
    SDL_AudioStreamGet(audio_stream, stream, len);
}

static void open_audio(void)
{
    SDL_AudioSpec want, have;
    SDL_zero(want);
#ifdef __PROSPERO__
    want.freq = 48000;
#else
    want.freq = emu.audio_rate;
#endif
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_cb;
    audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have,
                                    SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_FORMAT_CHANGE | SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
    if (!audio_dev) {
        emu_log(&emu, "Audio: %s", SDL_GetError());
        return;
    }
    audio_stream = SDL_NewAudioStream(AUDIO_S16SYS, 2, emu.audio_rate, have.format, have.channels, have.freq);
    if (!audio_stream) {
        emu_log(&emu, "Audio-Wandlung: %s", SDL_GetError());
        SDL_CloseAudioDevice(audio_dev);
        audio_dev = 0;
        return;
    }
    emu_log(&emu, "Audio: %s, %d Hz, Format %04X, %d Kanaele, %d Samples (Spiel %d Hz)",
            SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?", have.freq, have.format,
            have.channels, have.samples, emu.audio_rate);
    SDL_PauseAudioDevice(audio_dev, 0);
}

#ifdef __PROSPERO__
/* EXE-Suche: Ordner des Programms (argv[0]), dann die Homebrew-Ordner.
 * Der Fundort ist auch der Datenordner (Spielstaende, Einstellungen, Protokoll). */
static int find_exe_ps5(const char *argv0, char *exe, size_t exesz, char *dir, size_t dirsz)
{
    static const char *const dirs[] = {
        "/data/homebrew/GameOfRobot", "/mnt/usb0/homebrew/GameOfRobot",
        "/mnt/usb1/homebrew/GameOfRobot", "/mnt/ext0/homebrew/GameOfRobot", "/data/robot",
    };
    char cand[512];
    size_t i;
    FILE *f;
    if (argv0 && strrchr(argv0, '/')) {
        size_t n = (size_t)(strrchr(argv0, '/') - argv0);
        if (n < sizeof cand - 32) {
            memcpy(cand, argv0, n);
            cand[n] = 0;
            snprintf(exe, exesz, "%s/GameOfRobot.exe", cand);
            if ((f = fopen(exe, "rb")) != NULL) {
                fclose(f);
                snprintf(dir, dirsz, "%s", cand);
                return 1;
            }
        }
    }
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        snprintf(exe, exesz, "%s/GameOfRobot.exe", dirs[i]);
        if ((f = fopen(exe, "rb")) != NULL) {
            fclose(f);
            snprintf(dir, dirsz, "%s", dirs[i]);
            return 1;
        }
    }
    return 0;
}

/* Systembenachrichtigung oben rechts (wie bei Payloads ueblich). Die
 * Anfrage ist ein 0xC30 Bytes grosser Block, der Text steht ab Byte 45. */
typedef struct { char res[45]; char text[3075]; } NotifyReq;
int sceKernelSendNotificationRequest(int dev, NotifyReq *req, size_t size, int flags);
static void ps5_notify(const char *text)
{
    NotifyReq req;
    memset(&req, 0, sizeof req);
    snprintf(req.text, sizeof req.text, "%s", text);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

/* Ohne Konsole: Fehler als einfarbiger Bildschirm (10 s), dann Ende. */
static void fail_screen(uint8_t r, uint8_t g, uint8_t b)
{
    SDL_Window *w = SDL_CreateWindow("Game of Robot", 0, 0, 1920, 1080, SDL_WINDOW_FULLSCREEN);
    SDL_Renderer *ren = w ? SDL_CreateRenderer(w, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    int i;
    for (i = 0; ren && i < 600; i++) {
        SDL_SetRenderDrawColor(ren, r, g, b, 255);
        SDL_RenderClear(ren);
        SDL_RenderPresent(ren);
    }
    if (ren) SDL_DestroyRenderer(ren);
    if (w) SDL_DestroyWindow(w);
}
#endif

static int vk_of(SDL_Keycode k)
{
    if (k >= SDLK_a && k <= SDLK_z) return 'A' + (int)(k - SDLK_a);
    if (k >= SDLK_0 && k <= SDLK_9) return '0' + (int)(k - SDLK_0);
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70 + (int)(k - SDLK_F1);
    switch (k) {
    case SDLK_LEFT: return 0x25;
    case SDLK_UP: return 0x26;
    case SDLK_RIGHT: return 0x27;
    case SDLK_DOWN: return 0x28;
    case SDLK_SPACE: return 0x20;
    case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0D;
    case SDLK_ESCAPE: return 0x1B;
    case SDLK_TAB: return 0x09;
    case SDLK_BACKSPACE: return 0x08;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10;
    case SDLK_LCTRL: case SDLK_RCTRL: return 0x11;
    case SDLK_LALT: case SDLK_RALT: return 0x12;
    case SDLK_INSERT: return 0x2D;
    case SDLK_DELETE: return 0x2E;
    case SDLK_HOME: return 0x24;
    case SDLK_END: return 0x23;
    case SDLK_PAGEUP: return 0x21;
    case SDLK_PAGEDOWN: return 0x22;
    case SDLK_PAUSE: return 0x13;
    case SDLK_KP_PLUS: return 0x6B;
    case SDLK_KP_MINUS: return 0x6D;
    case SDLK_MINUS: return 0xBD;
    case SDLK_EQUALS: case SDLK_PLUS: return 0xBB;
    case SDLK_PERIOD: return 0xBE;
    case SDLK_COMMA: return 0xBC;
    default:
        if (k >= SDLK_KP_1 && k <= SDLK_KP_9) return 0x61 + (int)(k - SDLK_KP_1);
        if (k == SDLK_KP_0) return 0x60;
        return 0;
    }
}

static void key_event(int vk, int down, int repeat)
{
    uint32_t hwnd, msg, lp;
    int alt;
    if (!vk) return;
    SDL_LockMutex(emu.obj_lock);
    if (down) emu.keys[vk] |= 0x80;
    else emu.keys[vk] &= 0x7F;
    if (!down) emu.keys[vk] ^= 1;
    if (vk == 0x10) { emu.keys[0xA0] = emu.keys[0x10]; }
    if (vk == 0x11) { emu.keys[0xA2] = emu.keys[0x11]; }
    hwnd = user_main_window(&emu);
    alt = (emu.keys[0x12] & 0x80) != 0;
    if (hwnd) {
        msg = (alt || vk == 0x12 || vk == 0x79) ? (down ? 0x104u : 0x105u) : (down ? 0x100u : 0x101u);
        lp = 1;
        if (repeat) lp |= 0x40000000u;
        if (!down) lp |= 0xC0000000u;
        if (alt) lp |= 0x20000000u;
        user_post(&emu, hwnd, msg, (uint32_t)vk, lp);
    }
    SDL_UnlockMutex(emu.obj_lock);
}

/* Eingabe-Weiche: F11 (Controller L3/R3) oeffnet den Trainer; solange er
 * offen ist, gehen gedrueckte Tasten an ihn, losgelassene weiter ans Spiel
 * (damit keine Taste haengen bleibt). */
static void snapshot(void);
static void input_vk(int vk, int down, int repeat)
{
    if (!vk) return;
    if (vk == 0x7A) {
        if (down && !repeat) trainer_toggle(&emu);
        return;
    }
    if (heft_is_open() && vk != 0x78 && vk != 0x75 && vk != 0x77 && vk != 0x7B) {
        if (!repeat) heft_key(vk, down);
        if (!down) {
            trainer_key_up(vk);
            key_event(vk, 0, 0);
        }
        return;
    }
    if (vk == 0x76 && !trainer_is_open() && !osk_is_open()) {   /* F7: Foto zum Raum */
        if (down && !repeat) snapshot();
        return;
    }
    if (vk == 0x78) {                   /* F9 (Touchpad): Karte */
        if (down && !repeat && !osk_is_open()) trainer_map_toggle(&emu);
        return;
    }
    if (vk == 0x75 || vk == 0x77) {     /* F6 schnell speichern, F8 schnell laden */
        if (down && !repeat) emu_snap_request(&emu, vk == 0x75 ? 1 : 2);
        return;
    }
    if (vk == 0x7B) {                   /* F12: Bild strecken / Original */
        if (down && !repeat) view_toggle();
        return;
    }
    if (osk_is_open()) {
        if (down && !repeat) {
            int press = osk_key(&emu, vk);
            if (press) {
                key_event(press, 1, 0);
                key_event(press, 0, 0);
            }
        } else if (!down) trainer_key_up(vk);
        return;
    }
    if (trainer_is_open()) {
        if (down && !repeat) trainer_key(&emu, vk);
        else if (!down) {
            trainer_key_up(vk);
            key_event(vk, 0, 0);
        }
        return;
    }
    key_event(vk, down, repeat);
}

/* Controller -> Tasten des Originals:
 * Steuerkreuz/linker Stick = Pfeile, Kreuz = Enter (Rucksack/OK),
 * Kreis und Options = Esc (Text zu, Spielmenue), L3+Dreieck = F1 (Hilfe),
 * L3+L1/L3+R1 = Bild hoch/runter, Create = Tab, L3+Kreis = Pause
 * (L3+Options belegt der Homebrew-Launcher),
 * Touchpad = Karte (F9).
 * Sonderfunktionen (pad_button, pad_trigger): L3+R3 Cheat-Menue,
 * R2/L2 Spieltempo schnell/normal (Alt+8/Alt+5), L3+R2/L3+L2 schnell
 * speichern/laden, rechter Stick Mauszeiger, Viereck linker Mausklick,
 * L3+Kreuz Texteingabe (Namen), Dreieck ersten Buchstaben schreiben,
 * R1 Schleuder ablegen, L1 alle Munition ablegen. */
static int pad_vk(int button)
{
    switch (button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return 0x26;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return 0x28;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return 0x25;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return 0x27;
    case SDL_CONTROLLER_BUTTON_A: return 0x0D;
    case SDL_CONTROLLER_BUTTON_B: return 0x1B;
    case SDL_CONTROLLER_BUTTON_START: return 0x1B;
    case SDL_CONTROLLER_BUTTON_BACK: return 0x09;
    case SDL_CONTROLLER_BUTTON_TOUCHPAD: return 0x78;
    default: return 0;
    }
}

/* Mauszeiger (Bildpixel), gesteuert mit dem rechten Stick; sichtbar bis
 * cursor_until. Am PC kommt die echte Maus dazu (ohne eigenen Zeiger). */
static double cur_x = 320, cur_y = 174;
static int cur_ix = -1, cur_iy = -1;
static uint32_t cursor_until;
static int rstick_x, rstick_y;
static SDL_Rect view_dst = {0, 0, 640, 348};

static void mouse_to(int ix, int iy, int button)
{
    cur_ix = ix;
    cur_iy = iy;
    user_mouse(&emu, ix, iy, button);
}

static void osd(const char *msg)
{
    snprintf(emu.qs_msg, sizeof emu.qs_msg, "%s", msg);
    emu.qs_msg_until = SDL_GetTicks() + 1500;
}

/* L3+Viereck / F7: Bildschirmfoto dem Raum zuordnen (Notizen abheften) */
static void snapshot(void)
{
    char t[64];
    int room = 0, k = map_snapshot(&emu, &room);
    if (k > 0) snprintf(t, sizeof t, "Bild %d zu Raum %d gelegt", k, room);
    else snprintf(t, sizeof t, k < 0 ? "Kein Spiel" : "Bild nicht gespeichert");
    osd(t);
}

/* Spieltempo wie Alt+5 (normal) / Alt+8 (schnell). Alt bleibt kurz
 * gedrueckt, weil das Spiel GetKeyState(Alt) erst beim Verarbeiten der
 * Nachricht abfragt. */
static int speed_vk;
static uint32_t speed_release;
/* Tempo 1..8 = Alt+1..8 (Alt+5 normal, Alt+8 ganz schnell) */
static int speed_set(int n)
{
    if (speed_vk || n < 1 || n > 8) return 0;
    speed_vk = '0' + n;
    key_event(0x12, 1, 0);
    key_event(speed_vk, 1, 0);
    speed_release = SDL_GetTicks() + 150;
    return 1;
}
static int speed_sent, speed_tries;
static uint32_t speed_sent_at;
static void game_speed(int fast)
{
    if (speed_set(fast ? 8 : 5)) osd(fast ? "Tempo: schnell" : "Tempo: normal");
}
static void speed_tick(void)
{
    if (speed_vk && (int32_t)(SDL_GetTicks() - speed_release) >= 0) {
        key_event(speed_vk, 0, 0);
        key_event(0x12, 0, 0);
        speed_vk = 0;
    }
    /* Cheat-Menue: Tempo-Zeile; Anfrage bleibt stehen, bis das Spiel den
     * Wert uebernommen hat (Anzeige im Menue) */
    if (trainer_speed_request && !speed_vk) {
        if (emu.mem[0x481990u] + 1 == trainer_speed_request || speed_tries >= 3) {
            trainer_speed_request = 0;  /* uebernommen oder Spiel nimmt es nicht */
            speed_sent = speed_tries = 0;
        } else if (speed_sent != trainer_speed_request || (int32_t)(SDL_GetTicks() - speed_sent_at) > 1000) {
            if (speed_sent != trainer_speed_request) speed_tries = 0;
            if (speed_set(trainer_speed_request)) {
                speed_sent = trainer_speed_request;
                speed_sent_at = SDL_GetTicks();
                speed_tries++;
            }
        }
    }
}

/* Texteingabe (Namen): Bildschirmtastatur der Konsole, wenn SDL eine kennt
 * (PS5: Systemdialog), sonst die eigene aus trainer.c. Der Text der
 * Systemtastatur kommt als SDL_TEXTINPUT; danach folgt Enter. SDL auf der PS5
 * schickt dieses Enter schon selbst (PS5_Keyboard_PumpEvents), dann kommt von
 * hier keines mehr, sonst waeren es zwei. Zeigt sich die
 * Systemtastatur nicht innerhalb von 1,5 s, kommt die eigene. */
static SDL_Window *main_win;
static int sys_kbd, sys_kbd_seen, sys_kbd_text, sys_kbd_enter;
static uint32_t sys_kbd_since, sys_kbd_hidden;

static void text_input_start(void)
{
    if (sys_kbd || osk_is_open()) return;
    if (!kbd_own && SDL_HasScreenKeyboardSupport()) {
        sys_kbd = 1;
        sys_kbd_seen = sys_kbd_text = sys_kbd_enter = 0;
        sys_kbd_hidden = 0;
        sys_kbd_since = SDL_GetTicks();
        SDL_StartTextInput();
        emu_log(&emu, "Texteingabe: Systemtastatur");
    } else {
        osk_open(&emu);
    }
}

static void text_input_tick(void)
{
    uint32_t now = SDL_GetTicks();
    if (trainer_text_request) {
        trainer_text_request = 0;
        text_input_start();
    }
    if (!sys_kbd) return;
    if (SDL_IsScreenKeyboardShown(main_win)) {
        sys_kbd_seen = 1;
        sys_kbd_hidden = 0;
        return;
    }
    if (!sys_kbd_seen && now - sys_kbd_since < 1500) return;
    if (sys_kbd_seen && !sys_kbd_hidden) {     /* Text kann noch nachkommen */
        sys_kbd_hidden = now;
        return;
    }
    if (sys_kbd_seen && now - sys_kbd_hidden < 300) return;
    SDL_StopTextInput();
    sys_kbd = 0;
    if (sys_kbd_text) {
        if (!sys_kbd_enter) {
            key_event(0x0D, 1, 0);
            key_event(0x0D, 0, 0);
        }
    } else if (!sys_kbd_seen) {
        emu_log(&emu, "Texteingabe: Systemtastatur erschien nicht, eigene Tastatur");
        osk_open(&emu);
    }
}

/* Dreieck: ersten Buchstaben aus dem Rucksack auf den Boden schreiben.
 * Das Spiel stellt im Rucksack alle Buchstaben als ersten Eintrag zusammen
 * (FUN_0042dda0, Code 0x3F3B); darin stehen sie von A bis Z. Wir setzen die
 * gemerkte Auswahl (0x51BB68) auf den ersten Eintrag und druecken dann
 * Enter (Rucksack), Enter (Buchstaben), waehlen "Benutzen" und Enter.
 * Nach einem Enter, das etwas oeffnet, wird gewartet, bis das Menue da ist
 * (0x51BB60 neu, bis 1,5 s).
 *
 * Menueobjekt (FUN_00441830): +0x104 Auswahl (ab 1), +0x108 Anzahl,
 * ab +0x10C je 12 Bytes Text, Kennung, Aktion. Die Eintraege haengen vom
 * Rucksack ab ("N Stueck" als Kopfzeile mit Kennung 32, "Ablegen" nicht bei
 * Buchstaben, Zusatzeintraege wie "Anschauen" mit Gegenstand 0x24/0x49),
 * daher faehrt ein Waehl-Schritt (MACRO_SEL + Aktion) den Cursor gezielt auf
 * den Eintrag mit der Aktion: 0 Benutzen, 1 Ablegen. */
#define MACRO_SEL 0x1000
#define ACT_USE 0
#define ACT_DROP 1
#define ADDR_LETTERS 0x4FE2B6u
#define ADDR_PACK_SEL 0x51BB68u
static int macro_vk[8], macro_wait[8], macro_n, macro_pos;
#define ADDR_PACK_MENU 0x51BB60u      /* offenes Rucksack-Menue, sonst 0 */
static uint32_t macro_prev, macro_wait_until, macro_up_at;
static int macro_waiting, macro_up;      /* gehaltene Taste, losgelassen bei macro_up_at */
static int ammo_run;                    /* L1: Munition ablegen, bis keine mehr da ist */
static uint32_t macro_next;
static int macro_moves;                 /* Cursorschritte im laufenden Waehl-Schritt */

/* Zeile (ab 1) des Eintrags mit Aktion `act` im offenen Menue, 0 = keiner */
static int menu_find(uint32_t m, int act, int *sel)
{
    uint32_t cnt, k, v;
    memcpy(&v, emu.mem + m + 0x104, 4);
    *sel = (int)v;
    memcpy(&cnt, emu.mem + m + 0x108, 4);
    for (k = 0; k < cnt && k < 16; k++) {
        uint32_t id, ar;
        memcpy(&id, emu.mem + m + 0x110 + 12 * k, 4);
        memcpy(&ar, emu.mem + m + 0x114 + 12 * k, 4);
        if (id != 32 && ar == (uint32_t)act) return (int)k + 1;
    }
    return 0;
}

/* Spiel gerade nicht im freien Laufen: Rucksack-Menue offen oder ein
 * Hinweis/Dialog (Fensterliste 0x51BFF8, Flag 0x10 ohne 0x20, wie
 * FUN_0043f0c0). Dann starten Makros nicht. Unter dem Staffelstab aufrufen. */
static int game_busy(void)
{
    uint32_t m, w;
    int n;
    memcpy(&m, emu.mem + ADDR_PACK_MENU, 4);
    if (m) return 1;
    memcpy(&w, emu.mem + 0x51BFF8u, 4);
    for (n = 0; w && n < 64; n++) {
        uint32_t fl;
        if (w > EMU_MEM_SIZE - 0x40) break;
        memcpy(&fl, emu.mem + w + 0x34, 4);
        if ((fl & 0x10) && !(fl & 0x20)) return 1;
        memcpy(&w, emu.mem + w + 4, 4);
    }
    return 0;
}

/* Schritt anhaengen; wait = danach warten, bis ein neues Menue offen ist */
static void macro_add(int vk, int wait)
{
    macro_vk[macro_n] = vk;
    macro_wait[macro_n] = wait;
    macro_n++;
}

static void letter_macro(void)
{
    int i, first = -1;
    uint16_t cnt = 0;
    uint32_t zero = 0;
    if (macro_pos < macro_n || macro_waiting || macro_up || ammo_run) return;
    emu_baton_lock(&emu);
    if (!game_has_letters(&emu) || game_busy()) {
        int busy = game_has_letters(&emu);
        emu_baton_unlock(&emu);
        osd(busy ? "Erst Fenster schliessen" : "Keine Buchstaben");
        return;
    }
    for (i = 0; i < 26 && first < 0; i++) {
        memcpy(&cnt, emu.mem + ADDR_LETTERS + 2u * (unsigned)i, 2);
        if (cnt) first = i;
    }
    if (first >= 0) memcpy(emu.mem + ADDR_PACK_SEL, &zero, 4);
    emu_baton_unlock(&emu);
    if (first < 0) {
        osd("Keine Buchstaben");
        return;
    }
    macro_n = macro_pos = 0;
    macro_add(0x0D, 1);                 /* Rucksack: "Auswaehlen" */
    macro_add(0x0D, 1);                 /* Buchstaben, Menue des ersten */
    macro_add(MACRO_SEL + ACT_USE, 0);
    macro_add(0x0D, 0);
    macro_next = SDL_GetTicks();
    /* Welcher Buchstabe es wird, entscheidet das Spiel: es merkt sich die
     * Stelle in der Buchstabenliste. */
    osd("Buchstabe legen");
}

/* Gegenstaende ablegen (R1 Schleuder, L1 alle Munition), ebenfalls ueber
 * den Rucksack. Nachgerechnet aus FUN_0042dda0/FUN_0042e000:
 * - Hauptliste: Buchstaben (falls vorhanden), dann jede Klasse 0..0xEF mit
 *   mindestens einem Eintrag (0x9E nur, wenn das Wort 0x4FE3C6 > 0x13).
 * - Gibt es von einer Klasse verschieden grosse Stapel, steht dort
 *   "Auswaehlen"; Enter zeigt die Stapel aufsteigend nach Groesse.
 * - Menue eines Eintrags: ["N Stueck" bei mehreren gleichen], "Benutzen",
 *   "Ablegen" (fehlt, wenn auf dem Feld des Helden ein '{' steht). */
#define ADDR_INV_N 0x4FE0C0u
#define ADDR_HERO 0x53E9ACu
#define ADDR_FLOOR 0x519804u
#define CLASS_SLING 0x20
#define CLASS_AMMO 0x21

static int inv_n(void)
{
    uint16_t n;
    memcpy(&n, emu.mem + ADDR_INV_N, 2);
    return n > 60 ? 60 : n;
}
static uint16_t inv_at(int i)
{
    uint16_t v;
    memcpy(&v, emu.mem + ADDR_INV_N + 2 + 2u * (unsigned)i, 2);
    return v;
}
static int class_count(int cls)
{
    int i, c = 0;
    for (i = 0; i < inv_n(); i++)
        if (inv_at(i) && (inv_at(i) & 0xFF) == cls) c++;
    return c;
}
static int has_letters(void)
{
    int i;
    uint16_t v;
    for (i = 0; i < 26; i++) {
        memcpy(&v, emu.mem + ADDR_LETTERS + 2u * (unsigned)i, 2);
        if (v) return 1;
    }
    return 0;
}

/* Kann der Held hier etwas ablegen? */
static int floor_free(void)
{
    uint32_t h;
    memcpy(&h, emu.mem + ADDR_HERO, 4);
    if (h < 0x10000u || h >= EMU_MEM_SIZE - 0x60) return 0;
    return emu.mem[ADDR_FLOOR + (uint32_t)((int8_t)emu.mem[h + 9] + (int8_t)emu.mem[h + 10] * 40)] != '{';
}

/* Tastenfolge fuer "Ablegen" eines Stapels der Klasse cls; 0 = nichts da */
static int queue_drop(int cls)
{
    int i, idx = has_letters(), variants = 0;
    uint16_t w;
    uint32_t sel;
    if (!class_count(cls) || !floor_free()) return 0;
    for (i = 0; i < 0xF0 && i < cls; i++) {
        if (i == 0x3B) continue;
        if (i == 0x9E) {
            memcpy(&w, emu.mem + 0x4FE3C6u, 2);
            if (w > 0x13) idx++;
            continue;
        }
        if (class_count(i)) idx++;
    }
    {   /* verschiedene Groessen? */
        uint16_t seen[60];
        int k, ns = 0;
        for (i = 0; i < inv_n(); i++) {
            uint16_t v = inv_at(i);
            if (!v || (v & 0xFF) != cls) continue;
            for (k = 0; k < ns && seen[k] != v; k++) {}
            if (k == ns) seen[ns++] = v;
        }
        variants = ns;
    }
    sel = (uint32_t)idx;
    memcpy(emu.mem + ADDR_PACK_SEL, &sel, 4);
    macro_n = macro_pos = 0;
    macro_add(0x0D, 1);                         /* Rucksack + Menue */
    if (variants > 1) macro_add(0x0D, 1);       /* "Auswaehlen" -> Stapel */
    macro_add(MACRO_SEL + ACT_DROP, 0);         /* auf "Ablegen" */
    macro_add(0x0D, 0);
    macro_next = SDL_GetTicks();
    return 1;
}

/* ammo_run oben bei den Makros */
static uint32_t ammo_next;

static void drop_sling(void)
{
    int ok;
    if (macro_pos < macro_n || macro_waiting || macro_up || ammo_run) return;
    emu_baton_lock(&emu);
    if (game_busy()) ok = -2;
    else ok = class_count(CLASS_SLING) ? (floor_free() ? queue_drop(CLASS_SLING) : -1) : 0;
    emu_baton_unlock(&emu);
    osd(ok > 0 ? "Schleuder ablegen" : ok == -2 ? "Erst Fenster schliessen" : ok < 0 ? "Hier kann nichts hin" : "Keine Schleuder");
}

static void drop_ammo(void)
{
    if (macro_pos < macro_n || macro_waiting || macro_up || ammo_run) return;
    emu_baton_lock(&emu);
    if (game_busy()) ammo_run = -2;
    else ammo_run = class_count(CLASS_AMMO) ? (floor_free() ? 1 : -1) : 0;
    emu_baton_unlock(&emu);
    osd(ammo_run > 0 ? "Munition ablegen" : ammo_run == -2 ? "Erst Fenster schliessen" : ammo_run < 0 ? "Hier kann nichts hin" : "Keine Munition");
    if (ammo_run < 0) ammo_run = 0;
    ammo_next = SDL_GetTicks();
}

static void macro_tick(void)
{
    uint32_t now = SDL_GetTicks();
    if (macro_up) {                     /* Taste kurz halten: das Spiel fragt
                                         * im Menue den Tastenzustand ab */
        if ((int32_t)(now - macro_up_at) < 0) return;
        key_event(macro_up, 0, 0);
        macro_up = 0;
    }
    if (macro_waiting) {                /* bis das Spiel das Menue zeigt */
        uint32_t m;
        memcpy(&m, emu.mem + ADDR_PACK_MENU, 4);
        if (m && m != macro_prev) {
            macro_waiting = 0;
            macro_next = now + 60;
        } else if ((int32_t)(now - macro_wait_until) >= 0) {
            /* Menue kam nicht (Hinweis dazwischen o. Ae.): nicht blind weitertippen */
            macro_waiting = 0;
            macro_n = macro_pos = 0;
            ammo_run = 0;
            osd("Abgebrochen");
        }
        return;
    }
    if (macro_pos < macro_n && macro_vk[macro_pos] >= MACRO_SEL) {
        uint32_t m;
        int sel = 0, want = 0;
        if ((int32_t)(now - macro_next) < 0) return;
        emu_baton_lock(&emu);
        memcpy(&m, emu.mem + ADDR_PACK_MENU, 4);
        if (m) want = menu_find(m, macro_vk[macro_pos] - MACRO_SEL, &sel);
        emu_baton_unlock(&emu);
        if (!want || macro_moves > 12) {
            /* Eintrag fehlt: Menue schliessen, Makro abbrechen */
            macro_n = macro_pos = 0;
            macro_moves = 0;
            ammo_run = 0;
            if (m) {
                key_event(0x1B, 1, 0);
                macro_up = 0x1B;
                macro_up_at = now + 80;
            }
            osd("Geht hier nicht");
            return;
        }
        if (sel == want) {
            macro_pos++;
            macro_moves = 0;
            return;
        }
        key_event(sel < want ? 0x28 : 0x26, 1, 0);
        macro_up = sel < want ? 0x28 : 0x26;
        macro_up_at = now + 80;
        macro_next = now + 140;
        macro_moves++;
        return;
    }
    if (macro_pos < macro_n) {
        if ((int32_t)(now - macro_next) < 0) return;
        memcpy(&macro_prev, emu.mem + ADDR_PACK_MENU, 4);
        key_event(macro_vk[macro_pos], 1, 0);
        macro_up = macro_vk[macro_pos];
        macro_up_at = now + 80;
        if (macro_wait[macro_pos]) {
            macro_waiting = 1;
            macro_wait_until = now + 1500;
        }
        macro_pos++;
        macro_next = now + 140;
        ammo_next = now + 400;          /* Spiel das Ablegen erledigen lassen */
        return;
    }
    if (ammo_run && !macro_up && (int32_t)(now - ammo_next) >= 0 && !emu.mem[ADDR_PACK_MENU] &&
        !emu.mem[ADDR_PACK_MENU + 1] && !emu.mem[ADDR_PACK_MENU + 2]) {
        emu_baton_lock(&emu);
        if (game_busy() || !queue_drop(CLASS_AMMO)) ammo_run = 0;
        emu_baton_unlock(&emu);
    }
}

static int pad_l3, pad_r3;
static void pad_button(int button, int down)
{
    switch (button) {
    case SDL_CONTROLLER_BUTTON_LEFTSTICK:
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
        if (button == SDL_CONTROLLER_BUTTON_LEFTSTICK) pad_l3 = down;
        else pad_r3 = down;
        if (down && pad_l3 && pad_r3) trainer_toggle(&emu);
        return;
    case SDL_CONTROLLER_BUTTON_A:       /* L3+Kreuz: Text eingeben, sonst Enter */
        if (down && pad_l3 && !trainer_is_open() && !osk_is_open()) {
            text_input_start();
            return;
        }
        input_vk(0x0D, down, 0);
        return;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:    /* L1: Munition ablegen, L3+L1 Bild hoch */
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:   /* R1: Schleuder ablegen, L3+R1 Bild runter */
        if (osk_is_open() || trainer_is_open() || pad_l3) {
            input_vk(button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER ? 0x21 : 0x22, down, 0);
            return;
        }
        if (down) {
            if (button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) drop_ammo();
            else drop_sling();
        }
        return;
    case SDL_CONTROLLER_BUTTON_Y:       /* Dreieck: Buchstabe schreiben, L3+Dreieck Hilfe */
        if (osk_is_open() || trainer_is_open() || pad_l3) {
            input_vk(0x70, down, 0);
            return;
        }
        if (down) letter_macro();
        return;
    case SDL_CONTROLLER_BUTTON_B:       /* Kreis: Esc, L3+Kreis Pause */
        if (pad_l3 && !trainer_is_open() && !osk_is_open()) {
            input_vk(0x13, down, 0);
            return;
        }
        input_vk(0x1B, down, 0);
        return;
    case SDL_CONTROLLER_BUTTON_X:       /* Viereck: linker Mausklick am Zeiger */
        if (osk_is_open()) {            /* in der Tastatur: loeschen */
            input_vk(0x08, down, 0);
            return;
        }
        if (trainer_is_open() || pad_l3) {  /* Karte: Bilder; L3+Viereck: Foto */
            input_vk(0x76, down, 0);
            return;
        }
        cursor_until = SDL_GetTicks() + 4000;
        mouse_to((int)cur_x, (int)cur_y, down ? 1 : 0);
        return;
    case SDL_CONTROLLER_BUTTON_START:   /* Options: Spielmenue, in der Karte Infoheft */
        input_vk(trainer_is_open() && map_is_open() ? 'H' : 0x1B, down, 0);
        return;
    default:
        input_vk(pad_vk(button), down, 0);
    }
}

/* R2/L2: Tempo; mit gehaltenem L3 schnell speichern/laden */
static void pad_trigger(int right)
{
    if (pad_l3) emu_snap_request(&emu, right ? 1 : 2);
    else if (trainer_is_open()) {       /* Karte: R2 alle Bilder (Tab), L2 Nummer (Einfg) */
        input_vk(right ? 0x09 : 0x2D, 1, 0);
        input_vk(right ? 0x09 : 0x2D, 0, 0);
    } else if (!osk_is_open()) game_speed(right);
}

/* Rechter Stick: Zeiger mit Totzone und Beschleunigung bewegen */
static void cursor_tick(uint32_t dt)
{
    double vx = 0, vy = 0, m;
    int ax = rstick_x < 0 ? -rstick_x : rstick_x, ay = rstick_y < 0 ? -rstick_y : rstick_y;
    if (ax < 7000 && ay < 7000) return;
    if (ax >= 7000) vx = (ax - 7000) / 25767.0;
    if (ay >= 7000) vy = (ay - 7000) / 25767.0;
    m = 0.4 * dt;                       /* volle Auslenkung: 400 Bildpixel/s */
    cur_x += (rstick_x < 0 ? -1 : 1) * vx * vx * m * 1.0 + (rstick_x < 0 ? -1 : 1) * vx * m * 0.25;
    cur_y += (rstick_y < 0 ? -1 : 1) * vy * vy * m * 1.0 + (rstick_y < 0 ? -1 : 1) * vy * m * 0.25;
    if (cur_x < 0) cur_x = 0;
    if (cur_y < 0) cur_y = 0;
    if (cur_x > emu.frame_w - 1) cur_x = emu.frame_w - 1;
    if (cur_y > emu.frame_h - 1) cur_y = emu.frame_h - 1;
    cursor_until = SDL_GetTicks() + 4000;
    if ((int)cur_x != cur_ix || (int)cur_y != cur_iy) mouse_to((int)cur_x, (int)cur_y, -1);
}

/* Pfeil-Zeiger, 1 = schwarz, 2 = weiss */
static void draw_cursor(uint32_t *pix, int pitch, int w, int h)
{
    static const char *const shape[] = {
        "1", "11", "121", "1221", "12221", "122221", "1222221", "12222221",
        "122222221", "1222221111", "1221221", "121 1221", "11  1221", "1    1221",
        "     1221", "      11",
    };
    int x0 = (int)cur_x, y0 = (int)cur_y, y, x;
    if ((int32_t)(cursor_until - SDL_GetTicks()) <= 0) return;
    for (y = 0; y < 16; y++)
        for (x = 0; shape[y][x]; x++) {
            int px = x0 + x, py = y0 + y;
            if (shape[y][x] == ' ' || px >= w || py >= h) continue;
            pix[py * pitch + px] = shape[y][x] == '1' ? 0xFF000000u : 0xFFFFFFFFu;
        }
}

/* Linker Stick als Pfeiltasten mit Hysterese */
static int stick_dir[4];                /* links, rechts, hoch, runter */
static void stick_axis(int axis, int value)
{
    /* Schultertasten L2/R2 (analog) */
    if (axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
        static int trig[2];
        int k = axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
        if (!trig[k] && value > 24000) {
            trig[k] = 1;
            pad_trigger(k);
        } else if (trig[k] && value < 8000) {
            trig[k] = 0;
        }
        return;
    }
    if (axis == SDL_CONTROLLER_AXIS_RIGHTX) {
        rstick_x = value;
        return;
    }
    if (axis == SDL_CONTROLLER_AXIS_RIGHTY) {
        rstick_y = value;
        return;
    }
    static const int vk[4] = {0x25, 0x27, 0x26, 0x28};
    int k0 = axis == SDL_CONTROLLER_AXIS_LEFTX ? 0 : 2, k;
    if (axis != SDL_CONTROLLER_AXIS_LEFTX && axis != SDL_CONTROLLER_AXIS_LEFTY) return;
    for (k = k0; k < k0 + 2; k++) {
        int want = k == k0 ? value < -16000 : value > 16000;
        int keep = k == k0 ? value < -9000 : value > 9000;
        if (!stick_dir[k] && want) {
            stick_dir[k] = 1;
            input_vk(vk[k], 1, 0);
        } else if (stick_dir[k] && !keep) {
            stick_dir[k] = 0;
            input_vk(vk[k], 0, 0);
        }
    }
}

static void save_bmp(const char *path)
{
    if (heft_is_open()) {               /* Heft: volle Aufloesung aus dem Renderer */
        SDL_Renderer *r = SDL_GetRenderer(main_win);
        SDL_Surface *f;
        int ww, wh;
        SDL_GetRendererOutputSize(r, &ww, &wh);
        f = SDL_CreateRGBSurfaceWithFormat(0, ww, wh, 32, SDL_PIXELFORMAT_ARGB8888);
        if (!f) return;
        heft_draw(&emu, r, ww, wh);
        SDL_RenderReadPixels(r, NULL, SDL_PIXELFORMAT_ARGB8888, f->pixels, f->pitch);
        SDL_SaveBMP(f, path);
        SDL_FreeSurface(f);
        return;
    }
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, emu.frame_w, emu.frame_h, 32, SDL_PIXELFORMAT_ARGB8888);
    int x, y;
    if (!s) return;
    SDL_LockMutex(emu.frame_lock);
    for (y = 0; y < emu.frame_h; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)s->pixels + y * s->pitch);
        for (x = 0; x < emu.frame_w; x++) row[x] = 0xFF000000u | emu.palette[emu.frame[y * 640 + x]];
    }
    trainer_draw(&emu, (uint32_t *)s->pixels, s->pitch / 4, emu.frame_w, emu.frame_h);
    osk_draw(&emu, (uint32_t *)s->pixels, s->pitch / 4, emu.frame_w, emu.frame_h);
    SDL_UnlockMutex(emu.frame_lock);
    SDL_SaveBMP(s, path);
    SDL_FreeSurface(s);
}

/* Absturz-Protokoll: was die Hauptschleife gerade tat und wo die
 * Gast-Threads stehen, damit Abstuerze auf der Konsole eine Spur haben. */
static volatile const char *main_phase = "Start";
#ifndef _WIN32
static void crash_handler(int sig, siginfo_t *si, void *uc)
{
    int i;
    (void)uc;
    emu_log(&emu, "ABSTURZ: Signal %d, Adresse %p, Hauptschleife: %s", sig,
            si ? si->si_addr : NULL, (const char *)main_phase);
    for (i = 0; i < MAX_THREADS; i++) {
        Thread *th = emu.threads[i];
        if (!th || th->finished) continue;
        emu_log(&emu, "  Thread %u: EIP %08X, Tiefe %d, API %d", (unsigned)th->id,
                (unsigned)th->cpu.eip, th->depth, th->in_api);
    }
    _exit(128 + sig);                   /* nicht haengen bleiben */
}
#endif
static void crash_log_install(void)
{
#ifndef _WIN32
    static const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    struct sigaction sa;
    size_t i;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    for (i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, NULL);
#endif
}

int main(int argc, char **argv)
{
    const char *exe = NULL, *data = "emu_data", *shot = NULL, *input = NULL;
    uint32_t after = 5000, start, next_input = 0;
    int i, last_serial = -1, quit = 0, trace = 0, pending_up = 0;
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc) data = argv[++i];
        else if (!strcmp(argv[i], "--screenshot") && i + 1 < argc) shot = argv[++i];
        else if (!strcmp(argv[i], "--after") && i + 1 < argc) after = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input = argv[++i];
        else if (!strcmp(argv[i], "--trace")) trace = 1;
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) {
            wav_fp = fopen(argv[++i], "wb");
            if (wav_fp) fseek(wav_fp, 44, SEEK_SET);
        }
        else if (!strcmp(argv[i], "--hle-check") && i + 1 < argc) hle_check = atoi(argv[++i]) > 0 ? atoi(argv[i]) : 1;
        else if (!strcmp(argv[i], "--light-check") && i + 1 < argc) light_check_on = atoi(argv[++i]) > 0 ? atoi(argv[i]) : 1;
        else if (!strcmp(argv[i], "--profile")) cpu_prof = (uint32_t *)calloc(0x70000, 4);
        else exe = argv[i];
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
#ifdef __PROSPERO__
    {
        static char exe_buf[512], dir_buf[512];
        if (!exe) {
            if (!find_exe_ps5(argc > 0 ? argv[0] : NULL, exe_buf, sizeof exe_buf, dir_buf, sizeof dir_buf)) {
                ps5_notify("Game of Robot: GameOfRobot.exe fehlt.\n"
                           "Bitte die eigene EXE neben eboot.elf legen\n"
                           "(/data/homebrew/GameOfRobot/).");
                fail_screen(200, 0, 0);
                SDL_Quit();
                return 1;
            }
            exe = exe_buf;
            data = dir_buf;
        }
    }
#endif
    if (!exe) {
        fprintf(stderr, "Aufruf: robot_emu GameOfRobot.exe [--data ordner]\n");
        return 1;
    }
    if (!emu_init(&emu, exe, data)) {
#ifdef __PROSPERO__
        ps5_notify("Game of Robot: GameOfRobot.exe laesst sich nicht laden\n"
                   "(falsche Datei oder andere Version?).");
        fail_screen(0, 0, 200);
#endif
        SDL_Quit();
        return 1;
    }
    emu.trace = trace;
    crash_log_install();
    view_load(emu.data_dir);
    emu.audio_rate = 44100;

#ifdef __PROSPERO__
    win = SDL_CreateWindow("Game of Robot", 0, 0, 1920, 1080, SDL_WINDOW_FULLSCREEN);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_PRESENTVSYNC);
#else
    win = SDL_CreateWindow("Game of Robot", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                           SDL_WINDOW_RESIZABLE);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
#endif
    main_win = win;
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 640, 480);
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");

    if (!emu_start(&emu)) return 1;
    start = SDL_GetTicks();

    while (!quit && !emu.exiting) {
        static int trainer_was_open;
        SDL_Event ev;
        main_phase = "Eingabe";
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                uint32_t h;
                SDL_LockMutex(emu.obj_lock);
                h = user_main_window(&emu);
                if (h) user_post(&emu, h, 0x10, 0, 0);
                else quit = 1;
                SDL_UnlockMutex(emu.obj_lock);
            } else if (ev.type == SDL_CONTROLLERDEVICEADDED) {
                SDL_GameControllerOpen(ev.cdevice.which);
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN || ev.type == SDL_CONTROLLERBUTTONUP) {
                pad_button(ev.cbutton.button, ev.type == SDL_CONTROLLERBUTTONDOWN);
            } else if (ev.type == SDL_CONTROLLERAXISMOTION) {
                stick_axis(ev.caxis.axis, ev.caxis.value);
            } else if (ev.type == SDL_MOUSEMOTION || ev.type == SDL_MOUSEBUTTONDOWN || ev.type == SDL_MOUSEBUTTONUP) {
                /* echte Maus (PC): Fenster -> Bildpixel */
                int mx = ev.type == SDL_MOUSEMOTION ? ev.motion.x : ev.button.x;
                int my = ev.type == SDL_MOUSEMOTION ? ev.motion.y : ev.button.y;
                if (view_dst.w > 0 && view_dst.h > 0 && !trainer_is_open() && !osk_is_open()) {
                    int ix = (mx - view_dst.x) * emu.frame_w / view_dst.w;
                    int iy = (my - view_dst.y) * emu.frame_h / view_dst.h;
                    cur_x = ix;
                    cur_y = iy;
                    if (ev.type == SDL_MOUSEMOTION) mouse_to(ix, iy, -1);
                    else if (ev.button.button == SDL_BUTTON_LEFT) mouse_to(ix, iy, ev.type == SDL_MOUSEBUTTONDOWN);
                }
            } else if (ev.type == SDL_TEXTINPUT) {
                if (sys_kbd) {              /* nur Text der Systemtastatur */
                    user_text(&emu, ev.text.text);
                    sys_kbd_text = 1;
                }
            } else if (ev.type == SDL_KEYDOWN || ev.type == SDL_KEYUP) {
                if (sys_kbd && ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_RETURN)
                    sys_kbd_enter = 1;
                input_vk(vk_of(ev.key.keysym.sym), ev.type == SDL_KEYDOWN, ev.key.repeat);
            }
        }
        main_phase = "Makros";
        trainer_tick(SDL_GetTicks());
        heft_tick(SDL_GetTicks(), rstick_y);
        speed_tick();
        macro_tick();
        main_phase = "Karte";
        map_tick(&emu, game_busy(), SDL_GetTicks());
        main_phase = "Texteingabe";
        text_input_tick();
        main_phase = "Testablauf/Bild";
        {
            static uint32_t last_tick;
            uint32_t nowt = SDL_GetTicks();
            if (last_tick && !trainer_is_open() && !osk_is_open()) cursor_tick(nowt - last_tick > 100 ? 100 : nowt - last_tick);
            last_tick = nowt;
        }
        /* Testablauf */
        if (input && *input && SDL_GetTicks() - start >= next_input) {
            char c = *input++;
            int v = atoi(input);
            const char *tok = input, *colon = strchr(tok, ':');
            int v2 = colon && (!strchr(tok, ',') || colon < strchr(tok, ',')) ? atoi(colon + 1) : 0;
            while (*input && *input != ',') input++;
            if (*input == ',') input++;
            if (pending_up) {
                input_vk(pending_up, 0, 0);
                pending_up = 0;
            }
            if (c == 'w') next_input = SDL_GetTicks() - start + (uint32_t)v;
            else if (c == 'k') { input_vk(v, 1, 0); pending_up = v; next_input = SDL_GetTicks() - start + 80; }
            else if (c == 's') {
                char nm[600];
                snprintf(nm, sizeof nm, "%s/test_%d.bmp", emu.data_dir, v);
                save_bmp(nm);
            } else if (c == 'm') {          /* Test: Datenbereich der EXE sichern */
                char nm[600];
                FILE *mf;
                snprintf(nm, sizeof nm, "%s/mem_%d.bin", emu.data_dir, v);
                if ((mf = fopen(nm, "wb")) != NULL) {
                    fwrite(emu.mem + 0x400000, 1, 0x200000, mf);
                    fclose(mf);
                }
                /* dazu der Anfang des Heaps (Episodenobjekt, Raumtabelle) */
                snprintf(nm, sizeof nm, "%s/heap_%d.bin", emu.data_dir, v);
                if ((mf = fopen(nm, "wb")) != NULL) {
                    fwrite(emu.mem + 0x1000000, 1, 0x800000, mf);
                    fclose(mf);
                }
            } else if (c == 'b' || c == 'n') {  /* Test: Controller-Knopf N druecken/loslassen */
                pad_button(v, c == 'b');
            } else if (c == 'a') {          /* Test: Achse "aA:Wert" */
                stick_axis(v, v2);
            } else if (c == 'c') {          /* Test: Klick auf Bildpixel "cX:Y" */
                cur_x = v;
                cur_y = v2;
                cursor_until = SDL_GetTicks() + 4000;
                mouse_to(v, v2, 1);
                mouse_to(v, v2, 0);
            } else if (c == 'p' || c == 'r') {  /* Test: Maus "pX:Y" druecken, "r" loslassen */
                if (c == 'p') {
                    cur_x = v;
                    cur_y = v2;
                }
                cursor_until = SDL_GetTicks() + 4000;
                mouse_to((int)cur_x, (int)cur_y, c == 'p');
            } else if (c == 'x') {          /* Test: Text "xHans Mueller" (bis zum Komma) */
                char tbuf[128];
                size_t tl = (size_t)(strchr(tok, ',') ? strchr(tok, ',') - tok : (ptrdiff_t)strlen(tok));
                if (tl >= sizeof tbuf) tl = sizeof tbuf - 1;
                memcpy(tbuf, tok, tl);
                tbuf[tl] = 0;
                user_text(&emu, tbuf);
            } else if (c == 'd') input_vk(v, 1, 0);
            else if (c == 'u') input_vk(v, 0, 0);
        } else if (input && !*input && pending_up && SDL_GetTicks() - start >= next_input) {
            input_vk(pending_up, 0, 0);
            pending_up = 0;
        }
        /* Verspaetetes Nachfuellen des Tonpuffers protokollieren (Stottern) */
        {
            static int late_logged;
            static uint32_t late_at;
            if (emu.audio_late != late_logged && SDL_GetTicks() - late_at >= 5000) {
                emu_log(&emu, "Ton: %d Benachrichtigungen verspaetet (gesamt)", emu.audio_late);
                late_logged = emu.audio_late;
                late_at = SDL_GetTicks();
            }
        }
        /* Ton erst oeffnen, wenn das Spiel einen Puffer startet */
        if (emu.audio_open_request && !audio_dev) {
            emu.audio_open_request = 0;
            open_audio();
        }
        /* Bild */
        if (!heft_is_open() && (emu.frame_serial != last_serial || trainer_overlay_active(&emu) || trainer_was_open ||
            (int32_t)(cursor_until - SDL_GetTicks()) > -200)) {
            void *pix;
            int pitch, x, y;
            SDL_LockMutex(emu.frame_lock);
            last_serial = emu.frame_serial;
            if (SDL_LockTexture(tex, NULL, &pix, &pitch) == 0) {
                for (y = 0; y < emu.frame_h; y++) {
                    uint32_t *row = (uint32_t *)((uint8_t *)pix + y * pitch);
                    const uint8_t *src = emu.frame + y * 640;
                    for (x = 0; x < emu.frame_w; x++) row[x] = 0xFF000000u | emu.palette[src[x]];
                }
                trainer_draw(&emu, (uint32_t *)pix, pitch / 4, emu.frame_w, emu.frame_h);
                osk_draw(&emu, (uint32_t *)pix, pitch / 4, emu.frame_w, emu.frame_h);
                draw_cursor((uint32_t *)pix, pitch / 4, emu.frame_w, emu.frame_h);
                SDL_UnlockTexture(tex);
            }
            SDL_UnlockMutex(emu.frame_lock);
            trainer_was_open = trainer_overlay_active(&emu);
        }
        if (heft_is_open()) {
            int ww, wh;
            SDL_GetRendererOutputSize(ren, &ww, &wh);
            heft_draw(&emu, ren, ww, wh);
            SDL_RenderPresent(ren);
        } else {
            int ww, wh;
            SDL_Rect src = {0, 0, emu.frame_w, emu.frame_h}, dst;
            double sc, asp = 1.25;
            /* Seitenverhaeltnis wie im Original-Fenster: das Spiel waehlt seine
             * Fenstergroesse selbst (Skalierungstabelle), StretchDIBits dehnt darauf */
            uint32_t hw = user_main_window(&emu);
            if (hw) {
                Window *w = &emu.windows[hw & 0xFF];
                if (w->w > 0 && w->h > 0 && src.h > 0) asp = ((double)w->h / src.h) / ((double)w->w / src.w);
                if (asp < 0.8 || asp > 2.0) asp = 1.25;
            }
            SDL_GetRendererOutputSize(ren, &ww, &wh);
            sc = (double)ww / src.w < (double)wh / (src.h * asp) ? (double)ww / src.w : (double)wh / (src.h * asp);
            dst.w = (int)(src.w * sc);
            dst.h = (int)(src.h * asp * sc);
            dst.x = (ww - dst.w) / 2;
            dst.y = (wh - dst.h) / 2;
            if (view_stretch) {
                dst.x = dst.y = 0;
                dst.w = ww;
                dst.h = wh;
            }
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            view_dst = dst;
            SDL_RenderCopy(ren, tex, &src, &dst);
            SDL_RenderPresent(ren);
        }
        if (shot && SDL_GetTicks() - start >= after) {
            save_bmp(shot);
            emu_log(&emu, "Bildschirmfoto %s", shot);
            quit = 1;
        }
    }
    if (audio_dev) SDL_CloseAudioDevice(audio_dev);
    if (audio_stream) SDL_FreeAudioStream(audio_stream);
    if (wav_fp) {
        uint8_t h[44];
        uint32_t v[11];
        int k;
        v[0] = 0x46464952u; v[1] = 36 + wav_bytes; v[2] = 0x45564157u; v[3] = 0x20746D66u; v[4] = 16;
        v[5] = 0x00020001u; v[6] = (uint32_t)emu.audio_rate; v[7] = (uint32_t)emu.audio_rate * 4;
        v[8] = 0x00100004u; v[9] = 0x61746164u; v[10] = wav_bytes;
        for (k = 0; k < 44; k++) h[k] = (uint8_t)(v[k / 4] >> (8 * (k % 4)));
        fseek(wav_fp, 0, SEEK_SET);
        fwrite(h, 1, 44, wav_fp);
        fclose(wav_fp);
    }
    map_save_all(&emu);
    emu_shutdown(&emu);
    if (cpu_prof) {
        FILE *pf = fopen("emu_profile.bin", "wb");
        if (pf) {
            fwrite(cpu_prof, 4, 0x70000, pf);
            fclose(pf);
        }
    }
    SDL_Quit();
    return emu.exit_code;
}
