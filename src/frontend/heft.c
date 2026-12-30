/* Heftleser, siehe heft.h. Zeichnet am Spielbild (640 Pixel) vorbei direkt in
 * voller Aufloesung, sonst waere der Text nicht lesbar. */
#include "heft.h"
#include "trainer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROOM 1000
#define OVL_W 640
#define OVL_H 360
#define BAR 14                          /* Fusszeile im 640er-Raster */

typedef struct Heft {
    int tried, pages, toc, offset;
    uint16_t page[MAX_ROOM];            /* PDF-Seite ab 1, 0 = keine */
    uint8_t col[MAX_ROOM];              /* 0 links, 1 rechts, 2 ganze Breite */
    uint16_t y[MAX_ROOM];               /* Promille */
} Heft;

static Heft hefte[5];
static char base[512];
static int open_, ep_, page, zoom = 1, col, back_page, back_col;
static double top, back_top;            /* oberer Rand, Anteil der Seitenhoehe */
static double view_part = 0.4;          /* sichtbarer Anteil der Seitenhoehe */
static int held;
static uint32_t last_ms;
static NumIn num;
static SDL_Texture *tex, *ovl;
static int tex_ep = -1, tex_page = -1, tex_w, tex_h, tex_ok;

/* ---- PNG (8 Bit mit Palette, ohne Interlace), eigenes Inflate ---- */

typedef struct Bits {
    const uint8_t *p, *end;
    uint64_t buf;
    int n, over;
} Bits;

typedef struct Huff {
    uint16_t fast[1024];                /* Laenge << 12 | Symbol, 0 = langsam */
    uint16_t count[16], sym[288];
} Huff;

static void refill(Bits *b)
{
    while (b->n <= 48) {
        if (b->p < b->end) b->buf |= (uint64_t)*b->p++ << b->n;
        else if (++b->over > 16) return;
        b->n += 8;
    }
}

static unsigned getbits(Bits *b, int n)
{
    unsigned v;
    if (b->n < n) refill(b);
    v = (unsigned)(b->buf & ((1u << n) - 1));
    b->buf >>= n;
    b->n -= n;
    return v;
}

static int huff_make(Huff *h, const uint8_t *len, int n)
{
    uint16_t offs[16];
    int i, l, left = 1, code = 0, k = 0;
    memset(h, 0, sizeof *h);
    for (i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    for (l = 1; l < 16; l++) {
        left = left * 2 - h->count[l];
        if (left < 0) return 0;
    }
    offs[1] = 0;
    for (l = 1; l < 15; l++) offs[l + 1] = (uint16_t)(offs[l] + h->count[l]);
    for (i = 0; i < n; i++)
        if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    for (l = 1; l <= 10; l++) {
        for (i = 0; i < h->count[l]; i++, code++, k++) {
            int r = 0, b;
            for (b = 0; b < l; b++)
                if (code & (1 << b)) r |= 1 << (l - 1 - b);
            for (; r < 1024; r += 1 << l) h->fast[r] = (uint16_t)(l << 12 | h->sym[k]);
        }
        code <<= 1;
    }
    return 1;
}

static int huff_get(Bits *b, const Huff *h)
{
    int l, code = 0, first = 0, index = 0;
    unsigned f;
    if (b->n < 16) refill(b);
    f = h->fast[b->buf & 1023];
    if (f) {
        b->buf >>= f >> 12;
        b->n -= (int)(f >> 12);
        return (int)(f & 0xFFF);
    }
    for (l = 1; l < 16; l++) {
        code |= (int)(b->buf & 1);
        b->buf >>= 1;
        b->n--;
        if (code - h->count[l] < first) return h->sym[index + (code - first)];
        index += h->count[l];
        first = (first + h->count[l]) << 1;
        code <<= 1;
    }
    return -1;
}

/* zlib-Strom entpacken; liefert 1, wenn genau `size` Bytes herauskamen */
static int unzip(const uint8_t *in, size_t in_n, uint8_t *out, size_t size)
{
    static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    static Huff hl, hd;
    Bits b;
    size_t o = 0;
    int last = 0;
    if (in_n < 6) return 0;
    memset(&b, 0, sizeof b);
    b.p = in + 2;
    b.end = in + in_n;
    while (!last) {
        int type;
        last = (int)getbits(&b, 1);
        type = (int)getbits(&b, 2);
        if (type == 0) {
            unsigned len;
            getbits(&b, b.n & 7);
            len = getbits(&b, 16);
            getbits(&b, 16);
            if (len > size - o) return 0;
            while (len--) out[o++] = (uint8_t)getbits(&b, 8);
        } else if (type < 3) {
            uint8_t len[320];
            int nl = 288, nd = 30, i;
            if (type == 1) {
                for (i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                for (i = 0; i < 30; i++) len[288 + i] = 5;
            } else {
                int nc;
                memset(len, 0, sizeof len);
                nl = (int)getbits(&b, 5) + 257;
                nd = (int)getbits(&b, 5) + 1;
                nc = (int)getbits(&b, 4) + 4;
                if (nl > 286 || nd > 30) return 0;
                for (i = 0; i < nc; i++) len[order[i]] = (uint8_t)getbits(&b, 3);
                if (!huff_make(&hl, len, 19)) return 0;
                memset(len, 0, sizeof len);
                for (i = 0; i < nl + nd;) {
                    int s = huff_get(&b, &hl), rep, v = 0;
                    if (s < 0) return 0;
                    if (s < 16) {
                        len[i++] = (uint8_t)s;
                        continue;
                    }
                    if (s == 16) {
                        if (!i) return 0;
                        v = len[i - 1];
                        rep = 3 + (int)getbits(&b, 2);
                    } else rep = s == 17 ? 3 + (int)getbits(&b, 3) : 11 + (int)getbits(&b, 7);
                    if (i + rep > nl + nd) return 0;
                    while (rep--) len[i++] = (uint8_t)v;
                }
            }
            if (!huff_make(&hl, len, nl) || !huff_make(&hd, len + nl, nd)) return 0;
            for (;;) {
                int s = huff_get(&b, &hl), n;
                size_t d;
                if (s < 0 || b.over > 16) return 0;
                if (s < 256) {
                    if (o >= size) return 0;
                    out[o++] = (uint8_t)s;
                    continue;
                }
                if (s == 256) break;
                s -= 257;
                if (s >= 29) return 0;
                n = lbase[s] + (int)getbits(&b, lext[s]);
                s = huff_get(&b, &hd);
                if (s < 0 || s >= 30) return 0;
                d = dbase[s] + getbits(&b, dext[s]);
                if (d > o || (size_t)n > size - o) return 0;
                for (; n; n--, o++) out[o] = out[o - d];
            }
        } else
            return 0;
        if (b.over > 16) return 0;
    }
    return o == size;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Liefert w * h ARGB-Pixel (free durch den Aufrufer) oder NULL */
static uint32_t *png_load(const char *path, int *pw, int *ph)
{
    static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    FILE *f = fopen(path, "rb");
    uint8_t *d = NULL, *z = NULL, *raw = NULL;
    uint32_t *out = NULL, pal[256], w = 0, h = 0;
    long n = 0;
    size_t at, zn = 0, y, x;
    int bad = 1;
    if (!f) return NULL;
    memset(pal, 0, sizeof pal);
    if (!fseek(f, 0, SEEK_END)) n = ftell(f);
    rewind(f);
    if (n > 57 && n < 32 * 1024 * 1024) {
        d = (uint8_t *)malloc((size_t)n);
        z = (uint8_t *)malloc((size_t)n);
        if (d && z && fread(d, 1, (size_t)n, f) == (size_t)n && !memcmp(d, magic, 8)) bad = 0;
    }
    fclose(f);
    for (at = 8; !bad && at + 12 <= (size_t)n;) {
        uint32_t len = be32(d + at);
        const uint8_t *t = d + at + 4, *c = d + at + 8;
        if (len > (size_t)n - at - 12) {
            bad = 1;
            break;
        }
        if (!memcmp(t, "IHDR", 4) && len >= 13) {
            w = be32(c);
            h = be32(c + 4);
            /* 8 Bit, Palette, kein Interlace */
            if (c[8] != 8 || c[9] != 3 || c[12] || !w || !h || w > 4096 || h > 8192) bad = 1;
        } else if (!memcmp(t, "PLTE", 4)) {
            for (x = 0; x < len / 3 && x < 256; x++)
                pal[x] = 0xFF000000u | (uint32_t)c[3 * x] << 16 | (uint32_t)c[3 * x + 1] << 8 | c[3 * x + 2];
        } else if (!memcmp(t, "IDAT", 4)) {
            memcpy(z + zn, c, len);
            zn += len;
        } else if (!memcmp(t, "IEND", 4))
            break;
        at += len + 12;
    }
    if (!bad && w && h) {
        raw = (uint8_t *)malloc((size_t)(w + 1) * h);
        out = (uint32_t *)malloc((size_t)w * h * 4);
        if (!raw || !out || !unzip(z, zn, raw, (size_t)(w + 1) * h)) bad = 1;
        for (y = 0; !bad && y < h; y++) {
            uint8_t *r = raw + y * (w + 1) + 1;
            const uint8_t *u = y ? r - (w + 1) : NULL;
            int type = r[-1];
            if (type > 4) bad = 1;
            for (x = 0; x < w; x++) {
                int a = x ? r[x - 1] : 0, b = u ? u[x] : 0, c = x && u ? u[x - 1] : 0, v = 0;
                if (type == 1) v = a;
                else if (type == 2) v = b;
                else if (type == 3) v = (a + b) / 2;
                else if (type == 4) {
                    int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
                    v = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                }
                r[x] = (uint8_t)(r[x] + v);
                out[y * w + x] = pal[r[x]];
            }
        }
    } else
        bad = 1;
    free(d);
    free(z);
    free(raw);
    if (bad) {
        free(out);
        return NULL;
    }
    *pw = (int)w;
    *ph = (int)h;
    return out;
}

/* ---- Verzeichnis ---- */

static Heft *heft_of(Emu *e, int ep)
{
    Heft *k;
    char p[600], l[80];
    FILE *f;
    int a, b, c, d;
    if (ep < 1 || ep > 4) return NULL;
    k = &hefte[ep];
    if (!k->tried) {
        k->tried = 1;
        snprintf(base, sizeof base, "%s", e->data_dir);
        snprintf(p, sizeof p, "%s/hefte/robot%d/index.txt", base, ep);
        f = fopen(p, "r");
        if (f) {
            while (fgets(l, sizeof l, f)) {
                if (sscanf(l, "seiten %d", &a) == 1 && a > 0 && a < 1000) k->pages = a;
                else if (sscanf(l, "inhalt %d", &a) == 1) k->toc = a;
                else if (sscanf(l, "versatz %d", &a) == 1) k->offset = a;
                else if (sscanf(l, "raum %d %d %d %d", &a, &b, &c, &d) == 4 && a > 0 && a < MAX_ROOM && b > 0 &&
                         b <= k->pages && c >= 0 && c <= 2 && d >= 0 && d <= 1000) {
                    k->page[a] = (uint16_t)b;
                    k->col[a] = (uint8_t)c;
                    k->y[a] = (uint16_t)d;
                }
            }
            fclose(f);
        }
        if (k->toc < 1 || k->toc > k->pages) k->toc = 1;
        if (k->offset < 0 || k->offset >= k->pages) k->offset = 0;
        emu_log(e, "Infoheft ROBOT %d: %d Seiten", ep, k->pages);
    }
    return k->pages ? k : NULL;
}

int heft_page_of(Emu *e, int ep, int room)
{
    Heft *k = heft_of(e, ep);
    if (!k) return -1;
    if (room < 1 || room >= MAX_ROOM || !k->page[room]) return 0;
    return k->page[room] - k->offset;
}

/* ---- Bedienung ---- */

static int zoom_now(void);

static void clamp_top(void)
{
    if (top > 1.0 - view_part) top = 1.0 - view_part;
    if (top < 0) top = 0;
}

static void go(int p, double y)
{
    Heft *k = &hefte[ep_];
    if (p < 1 || p > k->pages) return;
    page = p;
    top = y;
}

int heft_open(Emu *e, int ep, int room)
{
    Heft *k = heft_of(e, ep);
    if (!k) return 0;
    ep_ = ep;
    open_ = 1;
    held = 0;
    num.open = 0;
    back_page = 0;
    col = 0;
    page = k->toc;
    top = 0;
    if (zoom == 0) zoom = 1;
    if (room > 0 && room < MAX_ROOM && k->page[room]) {
        page = k->page[room];
        col = k->col[room] == 1;
        /* Heft I und IV: Bild ueber der Ueberschrift, Heft II: daneben */
        top = k->y[room] / 1000.0 - (k->col[room] == 2 ? 0.03 : 0.18);
    }
    return 1;
}

int heft_is_open(void) { return open_; }

void heft_close(void)
{
    open_ = 0;
    held = 0;
    num.open = 0;
}

/* Eine Ansicht weiter (dir = 1) oder zurueck: in der Spaltenansicht erst die
 * andere Spalte, dann die naechste Seite */
static void step(int dir)
{
    if (zoom_now() == 2 && col == (dir < 0)) {
        col = dir > 0;
        top = dir > 0 ? 0 : 1;
        return;
    }
    if (page + dir < 1 || page + dir > hefte[ep_].pages) return;
    col = dir < 0;
    go(page + dir, dir > 0 ? 0 : 1);
}

void heft_key(int vk, int down)
{
    Heft *k = &hefte[ep_];
    if (!down) {
        if (vk == held) held = 0;
        return;
    }
    if (num.open) {
        int r = num_key(&num, vk);
        if (r > 0) {
            int p = num.val + k->offset;
            go(p < 1 ? 1 : p > k->pages ? k->pages : p, 0);
            col = 0;
        }
        return;
    }
    switch (vk) {
    case 0x25: case 0x27:               /* links/rechts: Spalte, sonst Seite */
        if (zoom_now() == 2 && col == (vk == 0x25)) {
            col = !col;
            break;
        }
        if (page + (vk == 0x27 ? 1 : -1) >= 1 && page + (vk == 0x27 ? 1 : -1) <= k->pages) col = vk == 0x25;
        go(page + (vk == 0x27 ? 1 : -1), 0);
        break;
    case 0x21: case 0x22:               /* L1/R1, Bild auf/ab: Seite */
        col = 0;
        go(page + (vk == 0x22 ? 1 : -1), 0);
        break;
    case 0x26:
        if (top <= 0.001) step(-1);
        else held = vk;
        break;
    case 0x28:
        if (top >= 1.0 - view_part - 0.001) step(1);
        else held = vk;
        break;
    case 0x0D: zoom = (zoom_now() + 1) % (ep_ == 2 || page <= k->toc ? 2 : 3); break;
    case 0x70:                          /* Dreieck/F1: Inhaltsverzeichnis und zurueck */
        if (page != k->toc) {
            back_page = page;
            back_top = top;
            back_col = col;
            go(k->toc, 0);
        } else if (back_page) {
            go(back_page, back_top);
            col = back_col;
        }
        break;
    case 0x2D:                          /* L2/Einfg: Seite eingeben */
        num_open(&num, page > k->offset ? page - k->offset : 0);
        break;
    case 0x1B: case 'H': heft_close(); break;
    default:
        if ((vk >= '0' && vk <= '9') || (vk >= 0x60 && vk <= 0x69)) {
            num_open(&num, 0);
            num_key(&num, vk);
        }
    }
}

void heft_tick(uint32_t ms, int stick_y)
{
    double dt = last_ms && ms - last_ms < 200 ? (ms - last_ms) / 1000.0 : 0;
    last_ms = ms;
    if (!open_ || num.open) return;
    if (held == 0x26) top -= 0.9 * view_part * dt;
    if (held == 0x28) top += 0.9 * view_part * dt;
    if (stick_y > 7000 || stick_y < -7000) top += 1.8 * view_part * dt * stick_y / 32768.0;
    clamp_top();
}

/* Spaltenansicht nur, wo es Spalten gibt: nicht im Inhaltsverzeichnis und
 * nicht in Heft II (Text ueber die ganze Breite) */
static int zoom_now(void)
{
    return zoom == 2 && (ep_ == 2 || page <= hefte[ep_].toc) ? 1 : zoom;
}

/* ---- Zeichnen ---- */

static void load_page(Emu *e, SDL_Renderer *ren)
{
    char p[600];
    uint32_t *px, t0 = SDL_GetTicks();
    int w, h;
    if (tex_ep == ep_ && tex_page == page) return;
    tex_ep = ep_;
    tex_page = page;
    tex_ok = 0;
    snprintf(p, sizeof p, "%s/hefte/robot%d/%03d.png", base, ep_, page);
    px = png_load(p, &w, &h);
    if (!px) {
        emu_log(e, "Infoheft: %s nicht lesbar", p);
        return;
    }
    if (!tex || w != tex_w || h != tex_h) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
        tex_w = w;
        tex_h = h;
        if (tex) SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    }
    if (tex && !SDL_UpdateTexture(tex, NULL, px, w * 4)) tex_ok = 1;
    else emu_log(e, "Infoheft: %s", SDL_GetError());
    free(px);
    emu_log(e, "Infoheft ROBOT %d: PDF-Seite %d in %u ms", ep_, page, (unsigned)(SDL_GetTicks() - t0));
}

void heft_draw(Emu *e, SDL_Renderer *ren, int ww, int wh)
{
    static uint32_t pix[OVL_W * OVL_H];
    static const uint32_t bg = 0xFF0000AAu, hi = 0xFFFFFF55u, fg = 0xFFFFFFFFu;
    Heft *k = &hefte[ep_];
    int z = zoom_now(), vh = wh - wh * BAR / OVL_H, printed = page - k->offset;
    char s[96], nr[24];
    load_page(e, ren);
    SDL_SetRenderDrawColor(ren, 60, 60, 60, 255);
    SDL_RenderClear(ren);
    if (tex_ok) {
        double sc = z == 0 ? (double)vh / tex_h : (double)ww / tex_w * (z == 2 ? 2.0 : 1.0);
        SDL_Rect dst;
        dst.w = (int)(tex_w * sc);
        dst.h = (int)(tex_h * sc);
        view_part = (double)vh / dst.h;
        if (view_part > 1) view_part = 1;
        clamp_top();
        dst.y = -(int)(top * dst.h);
        /* Spaltenansicht: Mitte der linken/rechten Spalte in die Bildmitte;
         * gerade PDF-Seiten haben den Bund auf der anderen Seite */
        if (z == 2) dst.x = ww / 2 - (int)(dst.w * ((col ? 0.71 : 0.29) + (page & 1 ? 0.015 : -0.015)));
        else dst.x = (ww - dst.w) / 2;
        SDL_RenderCopy(ren, tex, NULL, &dst);
    }
    memset(pix, 0, sizeof pix);
    ui_rect(pix, OVL_W, OVL_W, OVL_H, 0, OVL_H - BAR, OVL_W, BAR, bg, 1);
    if (printed > 0) snprintf(nr, sizeof nr, "S. %d/%d", printed, k->pages - k->offset);
    else snprintf(nr, sizeof nr, "Umschlag");
    ui_text(e, pix, OVL_W, OVL_W, OVL_H, 4, OVL_H - BAR + 3, nr, hi);
    snprintf(s, sizeof s, "L1/R1: Seite  Kreuz: Zoom  L2: Seitenzahl  Dreieck: %s  Kreis: zu",
             page == k->toc && back_page ? "zur\x81" "ck" : "Inhalt");
    ui_text(e, pix, OVL_W, OVL_W, OVL_H, 84, OVL_H - BAR + 3, s, fg);
    if (!tex_ok) {
        ui_rect(pix, OVL_W, OVL_W, OVL_H, 200, 160, 240, 24, bg, 1);
        ui_text(e, pix, OVL_W, OVL_W, OVL_H, 216, 168, "Seite nicht lesbar", hi);
    }
    if (num.open) num_draw(e, pix, OVL_W, OVL_W, OVL_H, "Seite", &num);
    if (!ovl) {
        ovl = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, OVL_W, OVL_H);
        if (ovl) SDL_SetTextureBlendMode(ovl, SDL_BLENDMODE_BLEND);
    }
    if (ovl && !SDL_UpdateTexture(ovl, NULL, pix, OVL_W * 4)) SDL_RenderCopy(ren, ovl, NULL, NULL);
}
