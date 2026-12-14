/* ADVAPI32: Registry im Speicher, gesichert als Textdatei registry.txt im Datenordner. */
#include "emu.h"

#include <stdlib.h>
#include <string.h>

#define E(t) ((t)->emu)
#define API(n) static uint32_t n(Thread *t)
#define HKEY_BASE 0x00090000u
#define MAX_KEYS 64

typedef struct RegVal {
    struct RegVal *next;
    char key[256];                      /* z.B. HKCU\SOFTWARE\... (Grossbuchstaben) */
    char name[128];                     /* leer: Standardwert; "\x01": nur Schluessel */
    uint32_t type, len;
    uint8_t data[1];
} RegVal;

static char open_keys[MAX_KEYS][256];
static int dirty;

static const char *root_name(uint32_t h)
{
    switch (h) {
    case 0x80000000u: return "HKCR";
    case 0x80000001u: return "HKCU";
    case 0x80000002u: return "HKLM";
    case 0x80000003u: return "HKU";
    default: return NULL;
    }
}

static int key_path(uint32_t h, const char *sub, char *out)
{
    const char *base = root_name(h);
    size_t i;
    if (!base) {
        uint32_t k = h - HKEY_BASE;
        if (h < HKEY_BASE || k >= MAX_KEYS || !open_keys[k][0]) return 0;
        base = open_keys[k];
    }
    if (sub && *sub) snprintf(out, 256, "%s\\%s", base, sub);
    else snprintf(out, 256, "%s", base);
    for (i = 0; out[i]; i++) {
        if (out[i] >= 'a' && out[i] <= 'z') out[i] = (char)(out[i] - 32);
    }
    i = strlen(out);
    while (i && out[i - 1] == '\\') out[--i] = 0;
    return 1;
}

static RegVal *find(Emu *e, const char *key, const char *name)
{
    RegVal *v;
    for (v = e->reg; v; v = v->next)
        if (!strcmp(v->key, key) && !SDL_strcasecmp(v->name, name)) return v;
    return NULL;
}

static int key_exists(Emu *e, const char *key)
{
    RegVal *v;
    size_t n = strlen(key);
    for (v = e->reg; v; v = v->next)
        if (!strncmp(v->key, key, n) && (v->key[n] == 0 || v->key[n] == '\\')) return 1;
    return 0;
}

static void set_val(Emu *e, const char *key, const char *name, uint32_t type, const uint8_t *data, uint32_t len)
{
    RegVal *v = find(e, key, name), **pp;
    if (v) {
        for (pp = &e->reg; *pp != v; pp = &(*pp)->next) {}
        *pp = v->next;
        free(v);
    }
    v = (RegVal *)calloc(1, sizeof *v + len);
    if (!v) return;
    SDL_strlcpy(v->key, key, sizeof v->key);
    SDL_strlcpy(v->name, name, sizeof v->name);
    v->type = type;
    v->len = len;
    if (len) memcpy(v->data, data, len);
    v->next = e->reg;
    e->reg = v;
}

static uint32_t open_handle(const char *path)
{
    int i;
    for (i = 0; i < MAX_KEYS; i++) {
        if (!open_keys[i][0]) {
            SDL_strlcpy(open_keys[i], path, sizeof open_keys[i]);
            return HKEY_BASE + (uint32_t)i;
        }
    }
    return 0;
}

API(r_RegOpenKeyExA)
{
    Emu *e = E(t);
    char path[256];
    if (!key_path(arg(t, 0), arg(t, 1) ? gstr(e, arg(t, 1)) : NULL, path)) return 6;
    if (!key_exists(e, path)) return 2;
    g_wr32(e, arg(t, 4), open_handle(path));
    return 0;
}
API(r_RegCreateKeyExA)
{
    Emu *e = E(t);
    char path[256];
    int existed;
    if (!key_path(arg(t, 0), arg(t, 1) ? gstr(e, arg(t, 1)) : NULL, path)) return 6;
    existed = key_exists(e, path);
    if (!existed) {
        set_val(e, path, "\x01", 0, NULL, 0);
        dirty = 1;
    }
    g_wr32(e, arg(t, 7), open_handle(path));
    if (arg(t, 8)) g_wr32(e, arg(t, 8), existed ? 2 : 1);
    return 0;
}
API(r_RegCloseKey)
{
    uint32_t k = arg(t, 0) - HKEY_BASE;
    if (k < MAX_KEYS) open_keys[k][0] = 0;
    if (dirty) {
        reg_save(E(t));
        dirty = 0;
    }
    return 0;
}
API(r_RegQueryValueExA)
{
    Emu *e = E(t);
    char path[256];
    RegVal *v;
    uint32_t data = arg(t, 4), lenp = arg(t, 5), cap;
    if (!key_path(arg(t, 0), NULL, path)) return 6;
    v = find(e, path, arg(t, 1) ? gstr(e, arg(t, 1)) : "");
    if (!v) return 2;
    if (arg(t, 3)) g_wr32(e, arg(t, 3), v->type);
    cap = lenp ? g_rd32(e, lenp) : 0;
    if (lenp) g_wr32(e, lenp, v->len);
    if (!data) return 0;
    if (cap < v->len) return 234;
    memcpy(e->mem + data, v->data, v->len);
    return 0;
}
API(r_RegSetValueExA)
{
    Emu *e = E(t);
    char path[256];
    if (!key_path(arg(t, 0), NULL, path)) return 6;
    set_val(e, path, arg(t, 1) ? gstr(e, arg(t, 1)) : "", arg(t, 3), e->mem + arg(t, 4), arg(t, 5));
    dirty = 1;
    return 0;
}

const ApiDef api_advapi32[] = {
    {"RegCreateKeyExA", 9, r_RegCreateKeyExA}, {"RegOpenKeyExA", 5, r_RegOpenKeyExA},
    {"RegQueryValueExA", 6, r_RegQueryValueExA}, {"RegCloseKey", 1, r_RegCloseKey},
    {"RegSetValueExA", 6, r_RegSetValueExA}, {NULL, 0, NULL},
};

/* ---- Datei ---- */

void reg_load(Emu *e)
{
    char path[600], line[2048];
    FILE *f;
    /* Wie ein langsamer PC: das Spiel waehlt dann selbst 32000 Hz statt 44100 Hz
     * und sein OPL-Synthesizer braucht deutlich weniger Rechenzeit. */
    uint32_t mhz = 600;
    set_val(e, "HKLM\\HARDWARE\\DESCRIPTION\\SYSTEM\\CENTRALPROCESSOR\\0", "~MHz", 4, (const uint8_t *)&mhz, 4);
    snprintf(path, sizeof path, "%s/registry.txt", e->data_dir);
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *k = line, *n, *ty, *hex;
        uint8_t buf[512];
        uint32_t len = 0;
        n = strchr(k, '\t');
        if (!n) continue;
        *n++ = 0;
        ty = strchr(n, '\t');
        if (!ty) continue;
        *ty++ = 0;
        hex = strchr(ty, '\t');
        if (!hex) continue;
        *hex++ = 0;
        while (hex[0] && hex[1] && hex[0] != '\n' && len < sizeof buf) {
            unsigned b;
            if (sscanf(hex, "%2x", &b) != 1) break;
            buf[len++] = (uint8_t)b;
            hex += 2;
        }
        set_val(e, k, n, (uint32_t)strtoul(ty, NULL, 10), buf, len);
    }
    fclose(f);
}

void reg_save(Emu *e)
{
    char path[600];
    FILE *f;
    RegVal *v;
    snprintf(path, sizeof path, "%s/registry.txt", e->data_dir);
    f = fopen(path, "w");
    if (!f) return;
    for (v = e->reg; v; v = v->next) {
        uint32_t i;
        if (!strncmp(v->key, "HKLM\\HARDWARE", 13)) continue;
        fprintf(f, "%s\t%s\t%u\t", v->key, v->name, v->type);
        for (i = 0; i < v->len; i++) fprintf(f, "%02X", v->data[i]);
        fputc('\n', f);
    }
    fclose(f);
}

/* Schnellspeichern: offene Schluessel (die Werte selbst bleiben) */
void reg_snap(Snap *s)
{
    snap_io(s, open_keys, sizeof open_keys);
}
