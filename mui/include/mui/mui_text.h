/* mui_text.h -- fonts, text buffers, preflight. Shaping internals live in
 * src/internal/mui_text_internal.h; this header never exposes FreeType or
 * HarfBuzz types.
 */
#ifndef MUI_TEXT_H
#define MUI_TEXT_H

#include "mui_types.h"

typedef uint16_t MuiFontId;
#define MUI_FONT_NONE ((MuiFontId)0)

/* Register a font from memory (TTF/OTF bytes are COPIED into the ctx).
 * Returns a handle; 0 only if cfg.max_fonts is exhausted (fatal in debug). */
MuiFontId mui_font_add(struct MuiCtx *ui, const void *bytes, size_t len);

/* Convenience: read a whole file and add it. Fatal on failure (house style). */
MuiFontId mui_font_add_file(struct MuiCtx *ui, const char *path);

/* Append to the global fallback chain ( consulted after the primary font
 * misses a glyph, in order ). */
void mui_font_add_fallback(struct MuiCtx *ui, MuiFontId font);

void mui_font_remove(struct MuiCtx *ui, MuiFontId font);

/* Default font (and optional bold static fallback) for labels/text fields. */
void mui_font_set_default(struct MuiCtx *ui, MuiFontId font);
void mui_font_set_bold(struct MuiCtx *ui, MuiFontId font);

/* Measure a UTF-8 string in dp without creating a node. */
void mui_measure_text(struct MuiCtx *ui, MuiFontId font, float size_dp,
                      uint16_t weight, const char *utf8, float max_w_dp,
                      float *out_w_dp, float *out_h_dp);

/* ------------------------------------------------------- text buffers --- */

/* App-owned, fixed-capacity UTF-8 buffer used by text fields.
 * mui never reallocates it; overlong IME commits are truncated. */
typedef struct MuiTextBuffer {
    char    *data;    /* borrowed storage, not owned by mui */
    uint32_t cap;     /* bytes, including room for '\0' */
    uint32_t len;     /* bytes used, excluding '\0' */
} MuiTextBuffer;

#define MUI_TEXT_BUFFER(storage) \
    ((MuiTextBuffer){ (storage), (uint32_t)sizeof(storage), 0 })

/* ----------------------------------------------------------- preflight --- */

/* Rasterize every glyph of `utf8` that is not already resident. Call during
 * load screens so first paint pays nothing. Returns glyphs actually added. */
uint32_t mui_preflight_text(struct MuiCtx *ui, const char *utf8, size_t len);

/* Drop all cached shaping + glyph data for one font (e.g. language pack
 * unloaded). Nodes using it re-shape on next paint. */
void mui_text_purge_font(struct MuiCtx *ui, MuiFontId font);

#endif /* MUI_TEXT_H */
