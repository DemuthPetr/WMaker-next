/* ========================================================================= */
/**
 * @file server.h
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 * Copyright 2023 Google LLC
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
#ifndef __WLMAKER_SERVER_H__
#define __WLMAKER_SERVER_H__

#include <libbase/libbase.h>
#include <libbase/plist.h>
#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>
#define WLR_USE_UNSTABLE
#include <wlr/backend.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_seat.h>
#undef WLR_USE_UNSTABLE

#include "input/manager.h"

/** A handle for a wlmaker server. */
typedef struct _wlmaker_server_t wlmaker_server_t;
/** Forward declaration: The overview. */
typedef struct _wlmaker_overview_t wlmaker_overview_t;

#include "backend/backend.h"
#include "config.h"
#include "corner.h"  // IWYU pragma: keep
#include "cursor.h"  // IWYU pragma: keep
#include "files.h"
#include "icon_manager.h"  // IWYU pragma: keep
#include "input_observation.h"
#include "idle.h"  // IWYU pragma: keep
#include "layer_shell.h"  // IWYU pragma: keep
#include "lock_mgr.h"  // IWYU pragma: keep
#include "root_menu.h"  // IWYU pragma: keep
#include "window_list.h"  // IWYU pragma: keep
#include "subprocess_monitor.h"  // IWYU pragma: keep
#include "toolkit/toolkit.h"
#include "xdg_decoration.h"  // IWYU pragma: keep
#include "xdg_shell.h"  // IWYU pragma: keep
#include "xwl.h"  // IWYU pragma: keep

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/** Options for the Wayland server. */
typedef struct {
    /** Whether to start XWayland. */
    bool                      start_xwayland;
    /** Desired output width, for windowed mode. 0 for no preference. */
    uint32_t                  width;
    /** Desired output height, for windowed mode. 0 for no preference. */
    uint32_t                  height;
    /** Whether to include 'Logo' to modifiers. */
    bool                      bind_with_logo;
} wlmaker_server_options_t;

/** State of the Wayland server. */
struct _wlmaker_server_t {
    /** Files module handle. */
    wlmaker_files_t           *files_ptr;
    /** Configuration dictionnary. */
    bspl_dict_t               *config_dict_ptr;
    /** Copy of the options. */
    const wlmaker_server_options_t *options_ptr;

    /** Wayland display. */
    struct wl_display         *wl_display_ptr;
    /** Name of the socket for clients to connect. */
    const char                *wl_socket_name_ptr;

    /** Session lock manager. */
    wlmaker_lock_mgr_t        *lock_mgr_ptr;
    /** Idle monitor. */
    wlmaker_idle_monitor_t    *idle_monitor_ptr;

    /** WLR viewporter. */
    struct wlr_viewporter     *wlr_viewporter_ptr;
    /** Fractional scale manager. */
    struct wlr_fractional_scale_manager_v1 *wlr_fractional_scale_manager_ptr;
    /** wlroots seat. */
    struct wlr_seat           *wlr_seat_ptr;
    /** The scene graph API. */
    struct wlr_scene          *wlr_scene_ptr;
    /** wlroots output layout. */
    struct wlr_output_layout  *wlr_output_layout_ptr;

    // Clipboard and selection support.
    /** Provides the wl_data_device protocol for clipboard (Ctrl+C/V). */
    struct wlr_data_device_manager *wlr_data_device_manager_ptr;
    /** Listener to approve clipboard selection requests. */
    struct wl_listener        request_set_selection_listener;
    /** Listener to approve a client's drag & drop (request_start_drag). */
    struct wl_listener        request_start_drag_listener;
    /** Listener for a drag that started: Shows its icon. */
    struct wl_listener        start_drag_listener;
    /** The drag's icon, atop everything, following the pointer. Or NULL. */
    struct wlr_scene_tree     *drag_icon_tree_ptr;
    /** Listener for the drag's `destroy`: Removes the icon. */
    struct wl_listener        drag_destroy_listener;
    /** Listener for cursor moves, while dragging: Moves the icon. */
    struct wl_listener        drag_cursor_listener;
    /** Provides the primary selection protocol for middle-click paste. */
    struct wlr_primary_selection_v1_device_manager
        *wlr_primary_selection_v1_device_manager_ptr;
    /** Listener to approve primary selection requests. */
    struct wl_listener        request_set_primary_selection_listener;
    /** xdg-activation-v1: Lets a client activate a (its own) window. */
    struct wlr_xdg_activation_v1 *wlr_xdg_activation_ptr;
    /** Listener for `request_activate` of the xdg-activation manager. */
    struct wl_listener        xdg_activation_request_activate_listener;
    /** wlr-virtual-pointer: Pointers of clients, eg. remote input. */
    struct wlr_virtual_pointer_manager_v1 *wlr_virtual_pointer_manager_ptr;
    /** Listener for `new_virtual_pointer`. */
    struct wl_listener        new_virtual_pointer_listener;
    /** virtual-keyboard: Keyboards of clients, eg. remote input, wtype. */
    struct wlr_virtual_keyboard_manager_v1 *wlr_virtual_keyboard_manager_ptr;
    /** Listener for `new_virtual_keyboard`. */
    struct wl_listener        new_virtual_keyboard_listener;
    /** Enables clipboard managers and tools (wl-copy, wl-paste). */
    struct wlr_data_control_manager_v1 *wlr_data_control_manager_v1_ptr;

    /** The XDG Shell handler. */
    wlmaker_xdg_shell_t       *xdg_shell_ptr;
    /** The XDG decoration manager. */
    wlmaker_xdg_decoration_manager_t *xdg_decoration_manager_ptr;
    /** Layer shell handler. */
    wlmaker_layer_shell_t     *layer_shell_ptr;
    /** Backend handler. */
    wlmbe_backend_t           *backend_ptr;
    /** Input device manager. */
    wlmim_t                   *input_manager_ptr;
    /** Any activity from the input manager. */
    struct wl_listener        input_activity_listener;
    /** Hack: Deactivate task list, when losing 'ALT' modifier. */
    struct wl_listener        deactivate_task_list_listener;
    /** Icon manager. */
    wlmaker_icon_manager_t    *icon_manager_ptr;
    /** Input observation. */
    wlmaker_input_observation_manager_t *input_observation_manager_ptr;
    /**
     * XWayland interface. Will be set only if compiled with XWayland, through
     * WLMAKER_HAVE_XWAYLAND defined.
     * And through setting @ref wlmaker_server_options_t::start_xwayland.
     */
    wlmaker_xwl_t             *xwl_ptr;

    /** The root element. */
    wlmtk_root_t              *root_ptr;
    /** Whether the task list is currently shown. */
    bool                      task_list_enabled;
    /** Signal: When the task list is enabled. (to be shown) */
    struct wl_signal          task_list_enabled_event;
    /** Signal: When the task list is disabled. (to be hidden) */
    struct wl_signal          task_list_disabled_event;

    /** Called when the theme has changed. */
    struct wl_signal          theme_changed_event;

    /** Clients for this server. */
    bs_dllist_t               clients;

    /** Subprocess monitoring. */
    wlmaker_subprocess_monitor_t *monitor_ptr;

    /** Montor & handler of 'hot corners'. */
    wlmaker_corner_t          *corner_ptr;

    // TODO(kaeser@gubbe.ch): Move these events into a 'registry' struct, so
    // it can be more easily shared throughout the code.
    /** Signal: Triggered whenever a window is created. */
    struct wl_signal          window_created_event;
    /** Signal: Triggered whenever a window is destroyed. */
    struct wl_signal          window_destroyed_event;

    /** Temporary: Points to the @ref wlmtk_dock_t of the clip. */
    wlmtk_dock_t              *clip_dock_ptr;

    /** Root menu, when active. NULL when not invoked. */
    wlmaker_root_menu_t       *root_menu_ptr;
    /** Window list menu (middle-click on the desktop). */
    wlmaker_window_list_t     *window_list_ptr;
    /** Command to run once quit (eg. "systemctl reboot"), or NULL. */
    const char                *after_quit_command_ptr;
    /** The overview ("Exposé"): All windows, side by side. */
    wlmaker_overview_t        *overview_ptr;
    /** Context menu at the pointer: Dock launchers, clip. */
    struct _wlmaker_popup_menu_t *popup_menu_ptr;
    /** Session saving & restoring. */
    struct _wlmaker_session_t *session_ptr;
    /** While quitting: Polls for the applications to have closed. */
    struct wl_event_source    *quit_timer_ptr;
    /** While quitting: When it began, monotonic msec. */
    uint64_t                  quit_start_msec;
    /** Parsed contents of the root menu definition, from plist. */
    bspl_array_t            *root_menu_array_ptr;
    /** Listener for `unclaimed_button_event` signal raised by `wlmtk_root`. */
    struct wl_listener        unclaimed_button_event_listener;

    /** From @ref wlmaker_background::dlnode. */
    bs_dllist_t               backgrounds;

    /** The current configuration style. */
    wlmaker_config_style_t    *style_ptr;
};

/**
 * Creates the server and initializes all needed sub-modules.
 *
 * @param config_dict_ptr     Configuration, as dictionary object. The server
 *                            will keep a reference on it until destroyed.
 * @param files_ptr           Files handle. Must outlive the server.
 * @param style_ptr           Style. Must outlive the server.
 * @param options_ptr         Options for the server. The server expects the
 *                            pointed area to outlive the server.
 *
 * @return The server handle or NULL on failure. The handle must be freed by
 * calling wlmaker_server_destroy().
 */
wlmaker_server_t *wlmaker_server_create(
    bspl_dict_t *config_dict_ptr,
    wlmaker_files_t *files_ptr,
    wlmaker_config_style_t *style_ptr,
    const wlmaker_server_options_t *options_ptr);

/**
 * Destroys the server handle, as created by wlmaker_server_create().
 *
 * @param server_ptr
 */
void wlmaker_server_destroy(wlmaker_server_t *server_ptr);

/**
 * Activates the task list.
 *
 * @param server_ptr
 */
void wlmaker_server_activate_task_list(wlmaker_server_t *server_ptr);

/**
 * Ends the session gracefully: Saves the session (if configured), asks the
 * applications to quit -- Chromium & Electron ones by SIGTERM, which makes
 * them save their session; others by closing their windows -- and terminates
 * once all windows are gone, or after a few seconds. A second call
 * terminates right away.
 *
 * @param server_ptr
 */
void wlmaker_server_quit(wlmaker_server_t *server_ptr);

/**
 * Looks up which output serves the current cursor coordinates and returns that.
 *
 * @param server_ptr
 *
 * @return Pointer to the output at the seat's cursor position.
 */
struct wlr_output *wlmaker_server_get_output_at_cursor(
    wlmaker_server_t *server_ptr);

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLMAKER_SERVER_H__ */
/* == End of server.h ================================================== */
