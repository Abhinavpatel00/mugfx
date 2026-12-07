#include "fallback_screen.h"

#include <string.h>

// 5x7 uppercase font: one byte per row, bit 4 = leftmost column.
typedef struct Glyph {
    char    ch;
    uint8_t rows[7];
} Glyph;

static const Glyph k_font[] = {
    { ' ', {  0,  0,  0,  0,  0,  0,  0 } },
    { '!', {  4,  4,  4,  4,  4,  0,  4 } },
    { '"', { 10, 10,  0,  0,  0,  0,  0 } },
    { '#', { 10, 10, 31, 10, 31, 10, 10 } },
    { '%', { 24, 25,  2,  4,  8, 19,  3 } },
    { '&', { 12, 18, 20,  8, 21, 18, 13 } },
    { '\'',{  4,  4,  0,  0,  0,  0,  0 } },
    { '(', {  2,  4,  8,  8,  8,  4,  2 } },
    { ')', {  8,  4,  2,  2,  2,  4,  8 } },
    { '*', {  0, 10,  4, 31,  4, 10,  0 } },
    { '+', {  0,  4,  4, 31,  4,  4,  0 } },
    { ',', {  0,  0,  0,  0,  0,  4,  8 } },
    { '-', {  0,  0,  0, 31,  0,  0,  0 } },
    { '.', {  0,  0,  0,  0,  0,  0,  4 } },
    { '/', {  1,  1,  2,  4,  8, 16, 16 } },
    { '0', { 14, 17, 19, 21, 25, 17, 14 } },
    { '1', {  4, 12,  4,  4,  4,  4, 14 } },
    { '2', { 14, 17,  1,  2,  4,  8, 31 } },
    { '3', { 31,  2,  4,  2,  1, 17, 14 } },
    { '4', {  2,  6, 10, 18, 31,  2,  2 } },
    { '5', { 31, 16, 30,  1,  1, 17, 14 } },
    { '6', {  6,  8, 16, 30, 17, 17, 14 } },
    { '7', { 31,  1,  2,  4,  8,  8,  8 } },
    { '8', { 14, 17, 17, 14, 17, 17, 14 } },
    { '9', { 14, 17, 17, 15,  1,  2, 12 } },
    { ':', {  0,  4,  0,  0,  0,  4,  0 } },
    { ';', {  0,  4,  0,  0,  4,  4,  8 } },
    { '<', {  2,  4,  8, 16,  8,  4,  2 } },
    { '=', {  0,  0, 31,  0, 31,  0,  0 } },
    { '>', {  8,  4,  2,  1,  2,  4,  8 } },
    { '?', { 14, 17,  1,  2,  4,  0,  4 } },
    { '@', { 14, 17,  1, 13, 21, 21, 14 } },
    { 'A', { 14, 17, 17, 31, 17, 17, 17 } },
    { 'B', { 30, 17, 17, 30, 17, 17, 30 } },
    { 'C', { 14, 17, 16, 16, 16, 17, 14 } },
    { 'D', { 30, 17, 17, 17, 17, 17, 30 } },
    { 'E', { 31, 16, 16, 30, 16, 16, 31 } },
    { 'F', { 31, 16, 16, 30, 16, 16, 16 } },
    { 'G', { 14, 17, 16, 23, 17, 17, 14 } },
    { 'H', { 17, 17, 17, 31, 17, 17, 17 } },
    { 'I', { 31,  4,  4,  4,  4,  4, 31 } },
    { 'J', {  7,  2,  2,  2,  2, 18, 12 } },
    { 'K', { 17, 18, 20, 24, 20, 18, 17 } },
    { 'L', { 16, 16, 16, 16, 16, 16, 31 } },
    { 'M', { 17, 27, 21, 21, 17, 17, 17 } },
    { 'N', { 17, 25, 21, 19, 17, 17, 17 } },
    { 'O', { 14, 17, 17, 17, 17, 17, 14 } },
    { 'P', { 30, 17, 17, 30, 16, 16, 16 } },
    { 'Q', { 14, 17, 17, 17, 21, 18, 13 } },
    { 'R', { 30, 17, 17, 30, 20, 18, 17 } },
    { 'S', { 15, 16, 16, 14,  1,  1, 30 } },
    { 'T', { 31,  4,  4,  4,  4,  4,  4 } },
    { 'U', { 17, 17, 17, 17, 17, 17, 14 } },
    { 'V', { 17, 17, 17, 17, 17, 10,  4 } },
    { 'W', { 17, 17, 17, 21, 21, 27, 17 } },
    { 'X', { 17, 17, 10,  4, 10, 17, 17 } },
    { 'Y', { 17, 17, 10,  4,  4,  4,  4 } },
    { 'Z', { 31,  1,  2,  4,  8, 16, 31 } },
    { '[', { 14,  8,  8,  8,  8,  8, 14 } },
    { ']', { 14,  2,  2,  2,  2,  2, 14 } },
    { '_', {  0,  0,  0,  0,  0,  0, 31 } },
};

#define FALLBACK_LINE_MAX 72
#define FALLBACK_MAX_LINES 12

// Little-endian RGBA8888: byte 0 = red, matches WINDOW_FORMAT_RGBA_8888.
#define RGB(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))

#define COL_BG     RGB(0x12, 0x16, 0x1B)
#define COL_TITLE  RGB(0xF2, 0xF5, 0xF9)
#define COL_DETAIL RGB(0xA9, 0xB4, 0xC0)
#define COL_PANEL  RGB(0x1B, 0x22, 0x2A)
#define COL_EDGE   RGB(0x3A, 0x44, 0x50)
#define COL_GO     RGB(0x2F, 0x7D, 0x5B)
#define COL_GO_TXT RGB(0xEC, 0xFF, 0xF4)
#define COL_ON     RGB(0x26, 0x2E, 0x38)

typedef struct Rect { int32_t x, y, w, h; } Rect;

typedef struct Layout {
    int32_t scale, margin, title_y, detail_y, line_h, max_chars;
    Rect    retry, exit;
} Layout;

static const uint8_t *glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
    for (size_t i = 0; i < sizeof k_font / sizeof k_font[0]; ++i)
        if (k_font[i].ch == c) return k_font[i].rows;
    return glyph('?');
}

static void fill_rect(uint32_t *px, int32_t stride, int32_t w, int32_t h, Rect r, uint32_t color) {
    for (int32_t y = r.y; y < r.y + r.h; ++y) {
        if (y < 0 || y >= h) continue;
        for (int32_t x = r.x; x < r.x + r.w; ++x) {
            if (x < 0 || x >= w) continue;
            px[(size_t)y * (size_t)stride + (size_t)x] = color;
        }
    }
}

static void stroke_rect(uint32_t *px, int32_t stride, int32_t w, int32_t h, Rect r, int32_t t, uint32_t color) {
    fill_rect(px, stride, w, h, (Rect){ r.x, r.y, r.w, t }, color);
    fill_rect(px, stride, w, h, (Rect){ r.x, r.y + r.h - t, r.w, t }, color);
    fill_rect(px, stride, w, h, (Rect){ r.x, r.y, t, r.h }, color);
    fill_rect(px, stride, w, h, (Rect){ r.x + r.w - t, r.y, t, r.h }, color);
}

static int32_t text_width(const char *s, int32_t scale) {
    int32_t n = (int32_t)strlen(s);
    return n > 0 ? n * 6 * scale - scale : 0;
}

static void draw_text(uint32_t *px, int32_t stride, int32_t w, int32_t h,
                      int32_t x, int32_t y, int32_t scale, uint32_t color, const char *s) {
    for (const char *c = s; *c; ++c, x += 6 * scale) {
        const uint8_t *rows = glyph(*c);
        for (int32_t ry = 0; ry < 7; ++ry)
            for (int32_t rx = 0; rx < 5; ++rx) {
                if (!(rows[ry] & (1u << (4 - rx)))) continue;
                Rect p = { x + rx * scale, y + ry * scale, scale, scale };
                fill_rect(px, stride, w, h, p, color);
            }
    }
}

static void draw_text_centered(uint32_t *px, int32_t stride, int32_t w, int32_t h,
                               int32_t y, int32_t scale, uint32_t color, const char *s) {
    draw_text(px, stride, w, h, (w - text_width(s, scale)) / 2, y, scale, color, s);
}

static void draw_text_in_rect(uint32_t *px, int32_t stride, int32_t w, int32_t h,
                              Rect r, int32_t scale, uint32_t color, const char *s) {
    int32_t tx = r.x + (r.w - text_width(s, scale)) / 2;
    int32_t ty = r.y + (r.h - 7 * scale) / 2;
    draw_text(px, stride, w, h, tx, ty, scale, color, s);
}

static Layout layout_for(int32_t w, int32_t h) {
    Layout l = { 0 };
    l.scale = w / 150;
    if (l.scale < 2) l.scale = 2;
    if (l.scale > 9) l.scale = 9;
    l.line_h  = 9 * l.scale;
    l.margin  = w / 16;
    if (l.margin < 8 * l.scale) l.margin = 8 * l.scale;
    l.max_chars = (w - 2 * l.margin) / (6 * l.scale);
    if (l.max_chars < 8) l.max_chars = 8;
    if (l.max_chars > FALLBACK_LINE_MAX - 1) l.max_chars = FALLBACK_LINE_MAX - 1;
    l.title_y  = h / 4;
    l.detail_y = l.title_y + 2 * l.line_h;

    int32_t bh  = 14 * l.scale;
    int32_t bw  = (w - 2 * l.margin - l.margin) / 2;
    int32_t top = h - l.margin - bh;
    l.retry = (Rect){ l.margin, top, bw, bh };
    l.exit  = (Rect){ w - l.margin - bw, top, bw, bh };
    return l;
}

void fallback_draw(uint32_t *pixels, int32_t width, int32_t height, int32_t stride_px,
                   const char *title, const char *detail) {
    if (!pixels || width <= 0 || height <= 0 || stride_px < width) return;
    Layout l = layout_for(width, height);

    fill_rect(pixels, stride_px, width, height, (Rect){ 0, 0, width, height }, COL_BG);

    // Wrap first so the panel is sized to the message instead of the screen.
    char    lines[FALLBACK_MAX_LINES][FALLBACK_LINE_MAX];
    int32_t line_count = 0;
    const char *s = detail ? detail : "";
    int32_t bottom = l.retry.y - 2 * l.line_h;
    while (*s && line_count < FALLBACK_MAX_LINES && l.detail_y + line_count * l.line_h < bottom) {
        while (*s == ' ' || *s == '\n' || *s == '\t') ++s;
        if (!*s) break;
        int32_t n = 0;
        while (s[n] && s[n] != '\n' && n < l.max_chars) ++n;
        if (s[n] && s[n] != '\n') {
            int32_t cut = n;
            while (cut > 0 && s[cut] != ' ') --cut;
            if (cut > 0) n = cut;
        }
        memcpy(lines[line_count], s, (size_t)n);
        lines[line_count][n] = 0;
        ++line_count;
        s += n;
    }

    // A panel behind the text keeps the message readable over any wallpaper.
    int32_t panel_top = l.title_y - 2 * l.line_h;
    int32_t panel_bottom = l.detail_y + (line_count ? line_count - 1 : 0) * l.line_h + 3 * l.line_h;
    if (panel_bottom > panel_top)
        fill_rect(pixels, stride_px, width, height,
                  (Rect){ l.margin, panel_top, width - 2 * l.margin, panel_bottom - panel_top }, COL_PANEL);

    if (title && *title) draw_text_centered(pixels, stride_px, width, height, l.title_y, l.scale, COL_TITLE, title);
    for (int32_t i = 0; i < line_count; ++i)
        draw_text_centered(pixels, stride_px, width, height, l.detail_y + i * l.line_h, l.scale, COL_DETAIL, lines[i]);

    int32_t border = l.scale > 1 ? l.scale : 1;
    fill_rect(pixels, stride_px, width, height, l.retry, COL_GO);
    stroke_rect(pixels, stride_px, width, height, l.retry, border, COL_GO_TXT);
    draw_text_in_rect(pixels, stride_px, width, height, l.retry, l.scale, COL_GO_TXT, "RETRY");

    fill_rect(pixels, stride_px, width, height, l.exit, COL_ON);
    stroke_rect(pixels, stride_px, width, height, l.exit, border, COL_EDGE);
    draw_text_in_rect(pixels, stride_px, width, height, l.exit, l.scale, COL_DETAIL, "EXIT");
}

FallbackAction fallback_hit(int32_t width, int32_t height, float x, float y) {
    if (width <= 0 || height <= 0) return FALLBACK_NONE;
    Layout l = layout_for(width, height);
    // Buttons are touch targets: accept a band one text row above and below.
    int32_t pad = l.line_h;
    for (int32_t i = 0; i < 2; ++i) {
        Rect r = i == 0 ? l.retry : l.exit;
        if (x >= (float)(r.x) && x <= (float)(r.x + r.w) &&
            y >= (float)(r.y - pad) && y <= (float)(r.y + r.h + pad))
            return i == 0 ? FALLBACK_RETRY : FALLBACK_EXIT;
    }
    return FALLBACK_NONE;
}
