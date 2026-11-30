#include "ui_shell_model.h"

ui_shell_gesture_t ui_shell_edge_gesture(int x, int y, int dx, int dy,
                                        bool immersive, bool status_visible,
                                        bool center, bool locked)
{
    (void)immersive;
    if (locked) return UI_SHELL_NONE;
    int horizontal = dx < 0 ? -dx : dx;
    if ((center || y >= 1180) && dy <= -36 && -dy > horizontal)
        return center ? UI_SHELL_CLOSE_CENTER : UI_SHELL_REVEAL_NAV;
    if (!center && y < (status_visible ? 64 : 40) && dy >= 36 && dy > horizontal)
    {
        return x < 342 ? UI_SHELL_NOTIFICATIONS : UI_SHELL_CONTROLS;
    }
    return UI_SHELL_NONE;
}
