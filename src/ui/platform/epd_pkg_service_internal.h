/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EPD_PKG_SERVICE_INTERNAL_H
#define EPD_PKG_SERVICE_INTERNAL_H

#include "epd_pkg_service.h"

/* UI thread: advance queued package submissions, poll installer progress, and
 * schedule deterministic temporary .sap cleanup under sleep guard. */
void epd_pkg_service_process(void);

/* Storage release guard: true when no background .sap cleanup thread holds I/O. */
bool epd_pkg_service_storage_idle(void);

/* Boot / TF-remount orphan cleanup for /sdcard/.epd/store/tmp.
 * Call ONLY outside active installs (app_installer_init / prepare_card). */
void epd_pkg_service_cleanup_orphans(void);

/* Validate an https:// repository URL (or empty string to clear). */
bool epd_pkg_repo_url_valid(const char *url);

#endif
