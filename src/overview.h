/* ========================================================================= */
/**
 * @file overview.h
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#ifndef __OVERVIEW_H__
#define __OVERVIEW_H__

#include <stdbool.h>

/** Forward definition: Overview handle. */
typedef struct _wlmaker_overview_t wlmaker_overview_t;
/** A handle for a wlmaker server. */
typedef struct _wlmaker_server_t wlmaker_server_t;

#include "task_list.h"

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/**
 * Creates the overview ("Exposé"): Shows all windows of the current
 * workspace side by side, scaled down, to pick one with the pointer or keys.
 *
 * @param server_ptr
 * @param style_ptr           Font and text color of the titles.
 *
 * @return The overview handle or NULL on error. Must be released by calling
 *     @ref wlmaker_overview_destroy.
 */
wlmaker_overview_t *wlmaker_overview_create(
    wlmaker_server_t *server_ptr,
    const struct wlmaker_task_list_style *style_ptr);

/**
 * Destroys the overview, as created by @ref wlmaker_overview_create.
 *
 * @param overview_ptr
 */
void wlmaker_overview_destroy(wlmaker_overview_t *overview_ptr);

/** Shows the overview, or closes it if already shown. */
void wlmaker_overview_toggle(wlmaker_overview_t *overview_ptr);

/** Whether the overview is shown. */
bool wlmaker_overview_is_open(wlmaker_overview_t *overview_ptr);

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __OVERVIEW_H__ */
/* == End of overview.h ==================================================== */
