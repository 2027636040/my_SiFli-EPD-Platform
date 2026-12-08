/* SPDX-License-Identifier: Apache-2.0 */
#include "platform/epd_app.h"
#include "platform/epd_i18n.h"
#include "store_model.h"
#include "store_png.h"
#include "store_service.h"
#include "store_ui.h"
#include <dlmodule.h>
#include <string.h>

EPD_APP_DEFINE("store");

static void store_module_init(void)
{
    store_json_init();
    store_icon_cache_init();
    (void)store_service_init();
}

static void store_module_cleanup(void)
{
    store_service_set_ui_notify(NULL);
    store_icon_cache_clear();
    store_service_deinit();
}

MODULE_INIT_DEF(store_module_init)
MODULE_CLEANUP_DEF(store_module_cleanup)

int app_main(intent_t intent)
{
    if (!store_service_ready()) return -RT_ENOMEM;
    store_service_ensure_started();

    const char *entry = intent ? intent_get_string(intent, "page") : NULL;
    gui_page_msg_cb_t handler = (entry && strcmp(entry, "settings") == 0)
                                             ? store_ui_settings_message
                                             : store_ui_home_message;

    return gui_app_regist_msg_handler_ext("store", handler, NULL,
                                          store_ui_page_memory_size());
}
