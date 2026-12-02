/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_BT_AUDIO_H
#define EPD_BT_AUDIO_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool connected;
    int battery_percent; /* -1 until this headset reports a percentage. */
    uint8_t address[6]; /* Audio peer, or all zeroes when disconnected. */
} bt_audio_snapshot_t;

void bt_audio_get_snapshot(bt_audio_snapshot_t *out);
/* Streaming media or an open SCO audio channel prevents Bluetooth suspension. */
bool bt_audio_is_active(void);
/* Called by the Bluetooth service under its control mutex. */
void bt_audio_set_enabled(bool enabled);
void bt_audio_handle_event(uint16_t type, uint16_t event,
                           const uint8_t *data, uint16_t size);
/* Sync local media volume to A2DP/AVRCP (set from_remote=true when reflecting
 * a headset-initiated AVRCP change to avoid echoing SetAbsoluteVolume back). */
void bt_audio_sync_volume(uint8_t media_level, uint8_t max_level, bool muted,
                          bool from_remote);
/* Flush deferred AVRCP volume writes and detect remote rejection fallback. */
void bt_audio_poll_volume(void);
/* Consume a headset-initiated AVRCP volume change (0..max_level), if pending. */
bool bt_audio_take_remote_volume(uint8_t *level_out);
#endif
