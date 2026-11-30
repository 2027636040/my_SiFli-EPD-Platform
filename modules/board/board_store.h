#ifndef BOARD_STORE_H
#define BOARD_STORE_H
#include "board_model.h"
typedef enum
{
    BOARD_MESSAGE_NONE,
    BOARD_MESSAGE_CONFIG_UNAVAILABLE,
    BOARD_MESSAGE_LOAD_MEMORY,
    BOARD_MESSAGE_CONFIG_INVALID,
    BOARD_MESSAGE_CONFIG_BOUNDS,
    BOARD_MESSAGE_LAYOUT_BOUNDS,
    BOARD_MESSAGE_DISPLAY_MEMORY,
    BOARD_MESSAGE_TIMER_FAILED,
    BOARD_MESSAGE_LOADING,
} board_message_t;
/* Missing user configuration falls back to the package; invalid user data is reported. */
board_result_t board_store_load(board_model_t **out, board_message_t *message);
board_result_t board_store_load_cancelable(board_model_t **out, board_message_t *message,
                                          bool (*cancel)(void *), void *context);
/* Validate source JSON & layout bounds before atomically replacing user config. */
board_result_t board_store_import(const char *source_path, int32_t width, int32_t height,
                                  board_message_t *message);
/* Export active board JSON (user or package default) atomically to dest_path. */
bool board_store_export(const char *dest_path);
/* Remove user override so the package default layout takes effect. */
bool board_store_reset_default(void);
#endif
