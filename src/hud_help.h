#ifndef HUD_HELP_H
#define HUD_HELP_H

#include "raylib.h"
#include "theme.h"
#include "ui_logic.h"

// the text search inside help, started with /
// sel is the highlighted match while typing, picked is the row chosen with Enter
typedef struct { bool typing; char text[32]; int len; int sel; const void *picked; } help_search_t;

// Opens and closes help on ? and Esc and reads the search keys. Returns true while help owns the
// keyboard, and the caller keeps its other keys off for that frame.
bool hud_help_update(help_search_t *hs, bool *open);

// state is from help_state(). A row whose key does nothing right now is drawn dim. While Shift,
// Ctrl or Alt is held only the rows that use it stay lit, and a search keeps only its matches lit.
// A held key opens its description under its row.
void hud_draw_help(Font font_value, Font font_label,
                   int screen_w, int screen_h, const theme_t *theme, unsigned state,
                   const help_search_t *search);

#endif
