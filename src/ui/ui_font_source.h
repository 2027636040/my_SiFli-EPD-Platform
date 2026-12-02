#ifndef UI_FONT_SOURCE_H
#define UI_FONT_SOURCE_H
#include <stdbool.h>
#include <stdint.h>

#define UI_FONT_SOURCE_PATH "F:/MiSans.ttf"
#ifndef UI_EMOJI_FONT_PATH
#define UI_EMOJI_FONT_PATH "F:/Emoji.ttf"
#endif
bool ui_font_source_init(void);
bool ui_font_source_builtin_ready(void);
bool ui_font_source_read_builtin_box(uint32_t offset, void *output, uint32_t count);
bool ui_font_source_read_builtin(uint32_t offset, void *output, uint32_t count);
#endif
