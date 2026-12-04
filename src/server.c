/* ========================================================================= */
/**
 * @file server.c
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

#include "server.h"

#include <inttypes.h>
#include <libbase/libbase.h>
#include <libbase/plist.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#define WLR_USE_UNSTABLE
#include <wlr/backend.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_scene.h>
#undef WLR_USE_UNSTABLE

#include "background.h"
#include "input/manager.h"
#include "task_list.h"
#include "session.h"
#include "xdg_toplevel.h"
#include "toolkit/toolkit.h"

/* == Declarations ========================================================= */

/** Name of the "seat". */
static const char             *seat_name_ptr = "seat0";

static void _wlmaker_server_unclaimed_button_event_handler(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_input_activity(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_deactivate_task_list(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_request_start_drag(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_start_drag(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_drag_destroy(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_drag_cursor(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void handle_request_set_selection(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void handle_request_set_primary_selection(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_xdg_activation_request_activate(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_new_virtual_pointer(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_server_handle_new_virtual_keyboard(
    struct wl_listener *listener_ptr,
    void *data_ptr);

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmaker_server_t *wlmaker_server_create(
    bspl_dict_t *config_dict_ptr,
    wlmaker_files_t *files_ptr,
    wlmaker_config_style_t *style_ptr,
    const wlmaker_server_options_t *options_ptr)
{
    wlmaker_server_t *server_ptr = logged_calloc(1, sizeof(wlmaker_server_t));
    if (NULL == server_ptr) return NULL;
    server_ptr->options_ptr = options_ptr;
    server_ptr->files_ptr = files_ptr;
    server_ptr->style_ptr = style_ptr;

    server_ptr->config_dict_ptr = bspl_dict_ref(config_dict_ptr);
    if (NULL == server_ptr->config_dict_ptr) {
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    wl_signal_init(&server_ptr->task_list_enabled_event);
    wl_signal_init(&server_ptr->task_list_disabled_event);

    wl_signal_init(&server_ptr->window_created_event);
    wl_signal_init(&server_ptr->window_destroyed_event);
    wl_signal_init(&server_ptr->theme_changed_event);

    // Prepare display and socket.
    server_ptr->wl_display_ptr = wl_display_create();
    if (NULL == server_ptr->wl_display_ptr) {
        bs_log(BS_ERROR, "Failed wl_display_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    server_ptr->wl_socket_name_ptr = wl_display_add_socket_auto(
        server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wl_socket_name_ptr) {
        bs_log(BS_ERROR, "Failed wl_display_add_socket_auto()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->wlr_viewporter_ptr = wlr_viewporter_create(
        server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_viewporter_ptr) {
        bs_log(BS_ERROR, "Failed wlr_viewporter_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->wlr_fractional_scale_manager_ptr =
        wlr_fractional_scale_manager_v1_create(server_ptr->wl_display_ptr, 1);
    if (NULL == server_ptr->wlr_fractional_scale_manager_ptr) {
        bs_log(BS_ERROR, "Failed wlr_fractional_scale_manager_v1_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    // Configure the seat, which is the potential set of input devices operated
    // by one user at a computer's "seat".
    server_ptr->wlr_seat_ptr = wlr_seat_create(
        server_ptr->wl_display_ptr, seat_name_ptr);
    if (NULL == server_ptr->wlr_seat_ptr) {
        bs_log(BS_ERROR, "Failed wlr_seat_create()");
        wlmaker_server_destroy(server_ptr);
    }

    // The scene graph.
    server_ptr->wlr_scene_ptr = wlr_scene_create();
    if (NULL == server_ptr->wlr_scene_ptr) {
        bs_log(BS_ERROR, "Failed wlr_scene_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->wlr_output_layout_ptr = wlr_output_layout_create(
        server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_output_layout_ptr) {
        bs_log(BS_ERROR, "Failed wlr_output_layout_create(%p)",
               server_ptr->wl_display_ptr);
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    char *f = wlmaker_files_xdg_config_fname(
        server_ptr->files_ptr, "OutputState.plist");
    if (NULL == f) {
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    server_ptr->backend_ptr = wlmbe_backend_create(
        server_ptr->wl_display_ptr,
        server_ptr->wlr_scene_ptr,
        server_ptr->wlr_output_layout_ptr,
        server_ptr->options_ptr->width,
        server_ptr->options_ptr->height,
        server_ptr->config_dict_ptr,
        f);
    free(f);
    if (NULL == server_ptr->backend_ptr) {
        bs_log(BS_ERROR, "Failed wlmbe_backend_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    // Root element.
    server_ptr->root_ptr = wlmtk_root_create(
        server_ptr->wlr_scene_ptr,
        server_ptr->wlr_output_layout_ptr);
    if (NULL == server_ptr->root_ptr) {
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    wlmtk_util_connect_listener_signal(
        &wlmtk_root_events(server_ptr->root_ptr)->unclaimed_button_event,
        &server_ptr->unclaimed_button_event_listener,
        _wlmaker_server_unclaimed_button_event_handler);

    server_ptr->input_manager_ptr = wlmim_input_manager_create(
        wlmbe_backend_wlr(server_ptr->backend_ptr),
        server_ptr->wlr_output_layout_ptr,
        server_ptr->wlr_seat_ptr,
        server_ptr->config_dict_ptr,
        &style_ptr->cursor,
        server_ptr->root_ptr);
    if (NULL == server_ptr->input_manager_ptr) {
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    wlmtk_util_connect_listener_signal(
        &wlmim_events(server_ptr->input_manager_ptr)->deactivate_task_list,
        &server_ptr->deactivate_task_list_listener,
        _wlmaker_server_handle_deactivate_task_list);
    wlmtk_util_connect_listener_signal(
        &wlmim_events(server_ptr->input_manager_ptr)->activity,
        &server_ptr->input_activity_listener,
        _wlmaker_server_handle_input_activity);

    // Session lock manager.
    server_ptr->lock_mgr_ptr = wlmaker_lock_mgr_create(server_ptr);
    if (NULL == server_ptr->lock_mgr_ptr) {
        bs_log(BS_ERROR, "Failed wlmaker_lock_mgr_create(%p)", server_ptr);
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    // Idle monitor.
    server_ptr->idle_monitor_ptr = wlmaker_idle_monitor_create(server_ptr);
    if (NULL == server_ptr->idle_monitor_ptr) {
        bs_log(BS_ERROR, "Failed wlmaker_idle_monitor_create(%p)", server_ptr);
        return NULL;
    }

    // The below clipboard-related helpers all setup a listener |display_destroy|
    // for freeing the assets held via the respective create() calls. Hence no
    // need to call a clean-up method from our end.
    server_ptr->wlr_data_device_manager_ptr = wlr_data_device_manager_create(
        server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_data_device_manager_ptr) {
        bs_log(BS_ERROR, "Failed wlr_data_device_manager_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    server_ptr->wlr_primary_selection_v1_device_manager_ptr =
        wlr_primary_selection_v1_device_manager_create(
            server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_primary_selection_v1_device_manager_ptr) {
        bs_log(BS_ERROR, "Failed wlr_primary_selection_v1_device_manager_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    server_ptr->wlr_data_control_manager_v1_ptr =
        wlr_data_control_manager_v1_create(server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_data_control_manager_v1_ptr) {
        bs_log(BS_ERROR, "Failed wlr_data_control_manager_v1_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    wlmtk_util_connect_listener_signal(
        &server_ptr->wlr_seat_ptr->events.request_set_selection,
        &server_ptr->request_set_selection_listener,
        handle_request_set_selection);
    wlmtk_util_connect_listener_signal(
        &server_ptr->wlr_seat_ptr->events.request_set_primary_selection,
        &server_ptr->request_set_primary_selection_listener,
        handle_request_set_primary_selection);
    // Drag & drop between clients (wl_data_device): Approve, and show the
    // drag icon. The seat's pointer grab then routes the pointer to it.
    wlmtk_util_connect_listener_signal(
        &server_ptr->wlr_seat_ptr->events.request_start_drag,
        &server_ptr->request_start_drag_listener,
        _wlmaker_server_handle_request_start_drag);
    wlmtk_util_connect_listener_signal(
        &server_ptr->wlr_seat_ptr->events.start_drag,
        &server_ptr->start_drag_listener,
        _wlmaker_server_handle_start_drag);

    server_ptr->xdg_shell_ptr = wlmaker_xdg_shell_create(server_ptr);
    if (NULL == server_ptr->xdg_shell_ptr) {
        bs_log(BS_ERROR, "Failed wlmaker_xdg_shell_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->xdg_decoration_manager_ptr =
        wlmaker_xdg_decoration_manager_create(
            server_ptr->wl_display_ptr,
            server_ptr->config_dict_ptr);
    if (NULL == server_ptr->xdg_decoration_manager_ptr) {
        bs_log(BS_ERROR,
               "Failed wlmaker_xdg_decoration_manager_create(%p, %p)",
               server_ptr->wl_display_ptr,
               server_ptr->config_dict_ptr);
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->wlr_xdg_activation_ptr = wlr_xdg_activation_v1_create(
        server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_xdg_activation_ptr) {
        bs_log(BS_ERROR, "Failed wlr_xdg_activation_v1_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    wlmtk_util_connect_listener_signal(
        &server_ptr->wlr_xdg_activation_ptr->events.request_activate,
        &server_ptr->xdg_activation_request_activate_listener,
        _wlmaker_server_handle_xdg_activation_request_activate);

    server_ptr->wlr_virtual_pointer_manager_ptr =
        wlr_virtual_pointer_manager_v1_create(server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_virtual_pointer_manager_ptr) {
        bs_log(BS_ERROR, "Failed wlr_virtual_pointer_manager_v1_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    wlmtk_util_connect_listener_signal(
        &server_ptr->wlr_virtual_pointer_manager_ptr->events.new_virtual_pointer,
        &server_ptr->new_virtual_pointer_listener,
        _wlmaker_server_handle_new_virtual_pointer);

    server_ptr->wlr_virtual_keyboard_manager_ptr =
        wlr_virtual_keyboard_manager_v1_create(server_ptr->wl_display_ptr);
    if (NULL == server_ptr->wlr_virtual_keyboard_manager_ptr) {
        bs_log(BS_ERROR, "Failed wlr_virtual_keyboard_manager_v1_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }
    wlmtk_util_connect_listener_signal(
        &server_ptr->wlr_virtual_keyboard_manager_ptr->events.new_virtual_keyboard,
        &server_ptr->new_virtual_keyboard_listener,
        _wlmaker_server_handle_new_virtual_keyboard);

    server_ptr->layer_shell_ptr = wlmaker_layer_shell_create(server_ptr);
    if (NULL == server_ptr->layer_shell_ptr) {
        bs_log(BS_ERROR, "Failed wlmaker_layer_shell_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->icon_manager_ptr = wlmaker_icon_manager_create(
        server_ptr->wl_display_ptr, server_ptr);
    if (NULL == server_ptr->icon_manager_ptr) {
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->input_observation_manager_ptr =
        wlmaker_input_observation_manager_create(
            server_ptr->wl_display_ptr,
            server_ptr->wlr_seat_ptr,
            wlmim_wlr_cursor(server_ptr->input_manager_ptr));
    if (NULL == server_ptr->input_observation_manager_ptr) {
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    if (server_ptr->options_ptr->start_xwayland) {
        server_ptr->xwl_ptr = wlmaker_xwl_create(server_ptr);
        if (NULL == server_ptr->xwl_ptr) {
            wlmaker_server_destroy(server_ptr);
            return NULL;
        }
    }

    server_ptr->monitor_ptr = wlmaker_subprocess_monitor_create(server_ptr);
    if (NULL == server_ptr->monitor_ptr) {
        bs_log(BS_ERROR, "Failed wlmaker_subprocess_monitor_create()");
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    server_ptr->corner_ptr = wlmaker_corner_create(
        bspl_dict_get_dict(server_ptr->config_dict_ptr, "HotCorner"),
        wl_display_get_event_loop(server_ptr->wl_display_ptr),
        server_ptr->wlr_output_layout_ptr,
        wlmim_wlr_cursor(server_ptr->input_manager_ptr),
        &wlmim_events(server_ptr->input_manager_ptr)->cursor_position_updated,
        server_ptr);
    if (NULL == server_ptr->corner_ptr) {
        bs_log(BS_ERROR, "Failed wlmaker_corner_create(%p, %p, %p, %p, %p, %p)",
               bspl_dict_get_dict(server_ptr->config_dict_ptr, "HotCorner"),
               wl_display_get_event_loop(server_ptr->wl_display_ptr),
               server_ptr->wlr_output_layout_ptr,
               wlmim_wlr_cursor(server_ptr->input_manager_ptr),
               &wlmim_events(server_ptr->input_manager_ptr)->cursor_position_updated,
               server_ptr);
        wlmaker_server_destroy(server_ptr);
        return NULL;
    }

    return server_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_server_destroy(wlmaker_server_t *server_ptr)
{
    if (NULL != server_ptr->quit_timer_ptr) {
        wl_event_source_remove(server_ptr->quit_timer_ptr);
        server_ptr->quit_timer_ptr = NULL;
    }
    bs_dllist_for_each(
        &server_ptr->backgrounds,
        wlmaker_background_dlnode_destroy,
        NULL);

    if (NULL != server_ptr->window_list_ptr) {
        wlmaker_window_list_destroy(server_ptr->window_list_ptr);
        server_ptr->window_list_ptr = NULL;
    }
    if (NULL != server_ptr->root_menu_ptr) {
        wlmaker_root_menu_destroy(server_ptr->root_menu_ptr);
        server_ptr->root_menu_ptr = NULL;
    }

    // We don't destroy a few of the handlers, since wlroots will crash if
    // they are destroyed -- and apparently, wlroots cleans them up anyway.
    // These are:
    // * server_ptr->wlr_seat_ptr
    // * server_ptr->wlr_backend_ptr
    // * server_ptr->wlr_scene_ptr  (there is no "destroy" function)
    if (NULL != server_ptr->corner_ptr) {
        wlmaker_corner_destroy(server_ptr->corner_ptr);
        server_ptr->corner_ptr = NULL;
    }

    if (NULL != server_ptr->monitor_ptr) {
        wlmaker_subprocess_monitor_destroy(server_ptr->monitor_ptr);
        server_ptr->monitor_ptr =NULL;
    }

    if (NULL != server_ptr->xwl_ptr) {
        wlmaker_xwl_destroy(server_ptr->xwl_ptr);
        server_ptr->xwl_ptr = NULL;
    }

    if (NULL != server_ptr->input_observation_manager_ptr) {
        wlmaker_input_observation_manager_destroy(
            server_ptr->input_observation_manager_ptr);
        server_ptr->input_observation_manager_ptr = NULL;
    }

    if (NULL != server_ptr->icon_manager_ptr) {
        wlmaker_icon_manager_destroy(server_ptr->icon_manager_ptr);
        server_ptr->icon_manager_ptr = NULL;
    }

    wlmtk_util_disconnect_listener(
        &server_ptr->xdg_activation_request_activate_listener);
    wlmtk_util_disconnect_listener(&server_ptr->new_virtual_pointer_listener);
    wlmtk_util_disconnect_listener(&server_ptr->new_virtual_keyboard_listener);
    wlmtk_util_disconnect_listener(&server_ptr->drag_cursor_listener);
    wlmtk_util_disconnect_listener(&server_ptr->drag_destroy_listener);
    wlmtk_util_disconnect_listener(&server_ptr->start_drag_listener);
    wlmtk_util_disconnect_listener(&server_ptr->request_start_drag_listener);

    if (NULL != server_ptr->layer_shell_ptr) {
        wlmaker_layer_shell_destroy(server_ptr->layer_shell_ptr);
        server_ptr->layer_shell_ptr = NULL;
    }

    if (NULL != server_ptr->xdg_decoration_manager_ptr) {
        wlmaker_xdg_decoration_manager_destroy(
            server_ptr->xdg_decoration_manager_ptr);
        server_ptr->xdg_decoration_manager_ptr = NULL;
    }

    if (NULL != server_ptr->xdg_shell_ptr) {
        wlmaker_xdg_shell_destroy(server_ptr->xdg_shell_ptr);
        server_ptr->xdg_shell_ptr = NULL;
    }

    if (NULL != server_ptr->wl_display_ptr) {
        wl_display_destroy_clients(server_ptr->wl_display_ptr);
        server_ptr->wl_display_ptr = NULL;
    }

    if (NULL != server_ptr->idle_monitor_ptr) {
        wlmaker_idle_monitor_destroy(server_ptr->idle_monitor_ptr);
        server_ptr->idle_monitor_ptr = NULL;
    }

    if (NULL != server_ptr->lock_mgr_ptr) {
        wlmaker_lock_mgr_destroy(server_ptr->lock_mgr_ptr);
        server_ptr->lock_mgr_ptr = NULL;
    }

    if (NULL != server_ptr->input_manager_ptr) {
        wlmtk_util_disconnect_listener(
            &server_ptr->deactivate_task_list_listener);
        wlmtk_util_disconnect_listener(
            &server_ptr->input_activity_listener);
        wlmim_input_manager_destroy(server_ptr->input_manager_ptr);
        server_ptr->input_manager_ptr = NULL;
    }

    if (NULL != server_ptr->root_ptr) {
        wlmtk_util_disconnect_listener(
            &server_ptr->unclaimed_button_event_listener);
        wlmtk_root_destroy(server_ptr->root_ptr);
        server_ptr->root_ptr = NULL;
    }

    if (NULL != server_ptr->backend_ptr) {
        wlmbe_backend_destroy(server_ptr->backend_ptr);
        server_ptr->backend_ptr = NULL;
    }

    if (NULL != server_ptr->wl_display_ptr) {
        wl_display_destroy(server_ptr->wl_display_ptr);
        server_ptr->wl_display_ptr = NULL;
    }

    if (NULL != server_ptr->config_dict_ptr) {
        bspl_dict_unref(server_ptr->config_dict_ptr);
        server_ptr->config_dict_ptr = NULL;
    }

    if (NULL != server_ptr->files_ptr) {
        wlmaker_files_destroy(server_ptr->files_ptr);
        server_ptr->files_ptr = NULL;
    }

    free(server_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmaker_server_activate_task_list(wlmaker_server_t *server_ptr)
{
    server_ptr->task_list_enabled = true;
    wl_signal_emit(&server_ptr->task_list_enabled_event, NULL);
}

/* ------------------------------------------------------------------------- */
struct wlr_output *wlmaker_server_get_output_at_cursor(
    wlmaker_server_t *server_ptr)
{
    return wlr_output_layout_output_at(
        server_ptr->wlr_output_layout_ptr,
        wlmim_wlr_cursor(server_ptr->input_manager_ptr)->x,
        wlmim_wlr_cursor(server_ptr->input_manager_ptr)->y);
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/**
 * Handles unclaimed button events: Right 'down' opens root menu, middle
 * 'down' opens the window list.
 */
void _wlmaker_server_unclaimed_button_event_handler(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, unclaimed_button_event_listener);
    wlmtk_button_event_t *button_event_ptr = data_ptr;

    if (BTN_MIDDLE == button_event_ptr->button &&
        WLMTK_BUTTON_DOWN == button_event_ptr->type &&
        NULL != server_ptr->window_list_ptr) {
        wlmaker_window_list_open(server_ptr->window_list_ptr);
        return;
    }

    if (BTN_RIGHT == button_event_ptr->button &&
        WLMTK_BUTTON_DOWN == button_event_ptr->type &&
        NULL != server_ptr->root_menu_ptr &&
        // TODO(kaeser@gubbe.ch): Clean up.
        !wlmtk_menu_is_open(
            wlmaker_root_menu_menu(server_ptr->root_menu_ptr))) {
        wlmtk_workspace_map_window(
            wlmtk_root_get_current_workspace(server_ptr->root_ptr),
            wlmaker_root_menu_window(server_ptr->root_menu_ptr));
        wlmtk_workspace_set_window_position(
            wlmtk_root_get_current_workspace(server_ptr->root_ptr),
            wlmaker_root_menu_window(server_ptr->root_menu_ptr),
            wlmim_wlr_cursor(server_ptr->input_manager_ptr)->x,
            wlmim_wlr_cursor(server_ptr->input_manager_ptr)->y);
        wlmtk_workspace_confine_within(
            wlmtk_root_get_current_workspace(server_ptr->root_ptr),
            wlmaker_root_menu_window(server_ptr->root_menu_ptr));
        wlmtk_menu_set_mode(
            wlmaker_root_menu_menu(server_ptr->root_menu_ptr),
            WLMTK_MENU_MODE_RIGHTCLICK);
        wlmtk_menu_set_open(
            wlmaker_root_menu_menu(server_ptr->root_menu_ptr),
            true);
    }
}

/* ------------------------------------------------------------------------- */
/** Handles input activity: Resets the idle timer. */
void _wlmaker_server_handle_input_activity(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, input_activity_listener);
     wlmaker_idle_monitor_reset(server_ptr->idle_monitor_ptr);
}

/* ------------------------------------------------------------------------- */
/** Handles suggestions to deactivate the task list. */
static void _wlmaker_server_handle_deactivate_task_list(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, deactivate_task_list_listener);

    if (!server_ptr->task_list_enabled) return;

    server_ptr->task_list_enabled = false;
    wl_signal_emit(&server_ptr->task_list_disabled_event, NULL);

    wlmtk_workspace_t *workspace_ptr =
        wlmtk_root_get_current_workspace(server_ptr->root_ptr);
    wlmtk_window_t *window_ptr =
        wlmtk_workspace_get_activated_window(workspace_ptr);
    if (NULL != window_ptr) {
        wlmtk_workspace_raise_window(workspace_ptr, window_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Approves a client's request to set the clipboard selection.
 *
 * @param listener_ptr
 * @param data_ptr            Points to a struct wlr_seat_request_set_selection_event.
 */
void handle_request_set_selection(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, request_set_selection_listener);
    struct wlr_seat_request_set_selection_event *event_ptr = data_ptr;

    wlr_seat_set_selection(
        server_ptr->wlr_seat_ptr, event_ptr->source, event_ptr->serial);
}

/* ------------------------------------------------------------------------- */
/**
 * Approves a client's request to start a drag (drag & drop), if it holds the
 * pointer button it says it does. Otherwise, cancels it.
 *
 * @param listener_ptr
 * @param data_ptr            Points to a struct
 *                            wlr_seat_request_start_drag_event.
 */
void _wlmaker_server_handle_request_start_drag(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, request_start_drag_listener);
    struct wlr_seat_request_start_drag_event *event_ptr = data_ptr;

    if (wlr_seat_validate_pointer_grab_serial(
            server_ptr->wlr_seat_ptr, event_ptr->origin, event_ptr->serial)) {
        wlr_seat_start_pointer_drag(
            server_ptr->wlr_seat_ptr, event_ptr->drag, event_ptr->serial);
        return;
    }
    bs_log(BS_INFO, "Drag request with invalid serial %"PRIu32", ignored.",
           event_ptr->serial);
    if (NULL != event_ptr->drag->source) {
        wlr_data_source_destroy(event_ptr->drag->source);
    }
}

/* ------------------------------------------------------------------------- */
/**
 * A drag started: Shows its icon (if any) atop everything, at the pointer.
 *
 * @param listener_ptr
 * @param data_ptr            Points to the struct wlr_drag.
 */
void _wlmaker_server_handle_start_drag(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, start_drag_listener);
    struct wlr_drag *wlr_drag_ptr = data_ptr;

    wlmtk_util_connect_listener_signal(
        &wlr_drag_ptr->events.destroy,
        &server_ptr->drag_destroy_listener,
        _wlmaker_server_handle_drag_destroy);
    if (NULL == wlr_drag_ptr->icon) return;

    server_ptr->drag_icon_tree_ptr = wlr_scene_tree_create(
        &server_ptr->wlr_scene_ptr->tree);
    if (NULL == server_ptr->drag_icon_tree_ptr) return;
    wlr_scene_drag_icon_create(server_ptr->drag_icon_tree_ptr,
                               wlr_drag_ptr->icon);
    wlr_scene_node_raise_to_top(&server_ptr->drag_icon_tree_ptr->node);
    struct wlr_cursor *wlr_cursor_ptr = wlmim_wlr_cursor(
        server_ptr->input_manager_ptr);
    wlr_scene_node_set_position(&server_ptr->drag_icon_tree_ptr->node,
                                wlr_cursor_ptr->x, wlr_cursor_ptr->y);
    wlmtk_util_connect_listener_signal(
        &wlmim_events(server_ptr->input_manager_ptr)->cursor_position_updated,
        &server_ptr->drag_cursor_listener,
        _wlmaker_server_handle_drag_cursor);
}

/* ------------------------------------------------------------------------- */
/** The drag ended (dropped or cancelled): Removes its icon. */
void _wlmaker_server_handle_drag_destroy(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, drag_destroy_listener);
    wlmtk_util_disconnect_listener(&server_ptr->drag_destroy_listener);
    wlmtk_util_disconnect_listener(&server_ptr->drag_cursor_listener);
    if (NULL != server_ptr->drag_icon_tree_ptr) {
        wlr_scene_node_destroy(&server_ptr->drag_icon_tree_ptr->node);
        server_ptr->drag_icon_tree_ptr = NULL;
    }
}

/* ------------------------------------------------------------------------- */
/** The pointer moved, while dragging: The icon follows. */
void _wlmaker_server_handle_drag_cursor(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, drag_cursor_listener);
    struct wlr_cursor *wlr_cursor_ptr = data_ptr;
    if (NULL == server_ptr->drag_icon_tree_ptr) return;
    wlr_scene_node_set_position(&server_ptr->drag_icon_tree_ptr->node,
                                wlr_cursor_ptr->x, wlr_cursor_ptr->y);
}

/* ------------------------------------------------------------------------- */
/**
 * Approves a client's request to set the primary selection.
 *
 * @param listener_ptr
 * @param data_ptr        Points to a struct
 *                        wlr_seat_request_set_primary_selection_event.
 */
void handle_request_set_primary_selection(
    struct wl_listener *listener_ptr,    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, request_set_primary_selection_listener);
    struct wlr_seat_request_set_primary_selection_event *event_ptr = data_ptr;

    wlr_seat_set_primary_selection(
        server_ptr->wlr_seat_ptr, event_ptr->source, event_ptr->serial);
}

/* ------------------------------------------------------------------------- */
/**
 * Handles xdg-activation's `request_activate`: Switches to the window's
 * workspace, restores, raises and focuses it. Only for tokens tied to the
 * seat -- that is, created upon an input event -- so a window can't steal
 * the focus on its own.
 *
 * @param listener_ptr
 * @param data_ptr            struct wlr_xdg_activation_v1_request_activate_event.
 */
void _wlmaker_server_handle_xdg_activation_request_activate(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t,
        xdg_activation_request_activate_listener);
    struct wlr_xdg_activation_v1_request_activate_event *event_ptr = data_ptr;

    wlmtk_window_t *window_ptr = wlmaker_xdg_toplevel_window_from_wlr_surface(
        event_ptr->surface);
    if (NULL == window_ptr) return;
    if (NULL == event_ptr->token->seat) {
        bs_log(BS_INFO, "Ignoring activation request without a seat for %p",
               window_ptr);
        return;
    }
    // A minimized window activating itself (eg. Chrome, right after being
    // minimized) would restore itself: Only another client may restore it.
    if (wlmtk_window_is_minimized(window_ptr) &&
        (NULL == event_ptr->token->surface ||
         wl_resource_get_client(event_ptr->token->surface->resource) ==
         wl_resource_get_client(event_ptr->surface->resource))) {
        bs_log(BS_INFO, "Ignoring self-activation of minimized window %p (%s)",
               window_ptr, wlmtk_window_get_app_id(window_ptr));
        return;
    }
    wlmtk_workspace_t *workspace_ptr = wlmtk_window_get_workspace(window_ptr);
    if (NULL == workspace_ptr) return;
    wlmtk_root_switch_to_workspace(server_ptr->root_ptr, workspace_ptr);
    wlmtk_workspace_activate_window(workspace_ptr, window_ptr);
    wlmtk_workspace_raise_window(workspace_ptr, window_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Handles `new_virtual_pointer`: Adds it like any other pointer device.
 *
 * @param listener_ptr
 * @param data_ptr            struct wlr_virtual_pointer_v1_new_pointer_event.
 */
void _wlmaker_server_handle_new_virtual_pointer(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, new_virtual_pointer_listener);
    struct wlr_virtual_pointer_v1_new_pointer_event *event_ptr = data_ptr;
    if (NULL == server_ptr->input_manager_ptr) return;
    wlmim_add_input_device(server_ptr->input_manager_ptr,
                           &event_ptr->new_pointer->pointer.base);
}

/* ------------------------------------------------------------------------- */
/**
 * Handles `new_virtual_keyboard`: Adds it like any other keyboard.
 *
 * @param listener_ptr
 * @param data_ptr            struct wlr_virtual_keyboard_v1.
 */
void _wlmaker_server_handle_new_virtual_keyboard(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_server_t *server_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_server_t, new_virtual_keyboard_listener);
    struct wlr_virtual_keyboard_v1 *keyboard_ptr = data_ptr;
    if (NULL == server_ptr->input_manager_ptr) return;
    wlmim_add_input_device(server_ptr->input_manager_ptr,
                           &keyboard_ptr->keyboard.base);
}

/* ------------------------------------------------------------------------- */
/** Applications that quit cleanly -- saving their session -- on SIGTERM. */
static const char *_wlmaker_server_sigterm_apps[] = {
    "chrome", "chromium", "brave", "vivaldi", "edge", "opera", "claude",
    "electron", "discord", "slack", NULL
};

/** Longest wait for applications to quit, in milliseconds. */
static const uint64_t _wlmaker_server_quit_msec = 6000;

/* ------------------------------------------------------------------------- */
/** Counts the windows (minimized ones too), or asks them to quit. */
static size_t _wlmaker_server_windows(wlmaker_server_t *server_ptr, bool ask)
{
    size_t n = 0;
    pid_t signalled[64];
    size_t num_signalled = 0;
    for (bs_dllist_node_t *wsdl_ptr = wlmtk_root_get_workspaces(
             server_ptr->root_ptr)->head_ptr;
         NULL != wsdl_ptr;
         wsdl_ptr = wsdl_ptr->next_ptr) {
        wlmtk_workspace_t *ws_ptr = wlmtk_workspace_from_dlnode(wsdl_ptr);
        for (bs_dllist_node_t *wdl_ptr =
                 wlmtk_workspace_get_windows_dllist(ws_ptr)->head_ptr;
             NULL != wdl_ptr;) {
            wlmtk_window_t *w = wlmtk_window_from_dlnode(wdl_ptr);
            wdl_ptr = wdl_ptr->next_ptr;   // Closing may unmap it.
            if (!wlmtk_window_is_iconifiable(w)) continue;
            ++n;
            if (!ask) continue;

            const char *app_id_ptr = wlmtk_window_get_app_id(w);
            const wlmtk_util_client_t *c_ptr = wlmtk_window_get_client_ptr(w);
            bool sigterm = false;
            for (const char **a = _wlmaker_server_sigterm_apps;
                 NULL != *a && NULL != app_id_ptr; ++a) {
                if (NULL != strcasestr(app_id_ptr, *a)) sigterm = true;
            }
            if (sigterm && NULL != c_ptr && 1 < c_ptr->pid &&
                getpid() != c_ptr->pid && getuid() == c_ptr->uid) {
                bool done = false;
                for (size_t i = 0; i < num_signalled; ++i) {
                    if (signalled[i] == c_ptr->pid) done = true;
                }
                if (!done && num_signalled < 64) {
                    bs_log(BS_INFO, "Quit: SIGTERM to %s (pid %d)",
                           app_id_ptr, (int)c_ptr->pid);
                    kill(c_ptr->pid, SIGTERM);
                    signalled[num_signalled++] = c_ptr->pid;
                }
                continue;
            }
            wlmtk_window_request_close(w);
        }
    }
    return n;
}

/* ------------------------------------------------------------------------- */
/** While quitting: Terminates once the windows are gone, or time's up. */
static int _wlmaker_server_handle_quit_timer(void *data_ptr)
{
    wlmaker_server_t *server_ptr = data_ptr;
    size_t n = _wlmaker_server_windows(server_ptr, false);
    if (0 == n || bs_mono_nsec() / 1000000 - server_ptr->quit_start_msec >=
        _wlmaker_server_quit_msec) {
        if (0 < n) bs_log(BS_INFO, "Quit: %zu windows still open.", n);
        wl_display_terminate(server_ptr->wl_display_ptr);
        return 0;
    }
    wl_event_source_timer_update(server_ptr->quit_timer_ptr, 100);
    return 0;
}

/* ------------------------------------------------------------------------- */
void wlmaker_server_quit(wlmaker_server_t *server_ptr)
{
    // Again (eg. a second SIGTERM): Don't wait any longer.
    if (NULL != server_ptr->quit_timer_ptr) {
        wl_display_terminate(server_ptr->wl_display_ptr);
        return;
    }
    if (NULL != server_ptr->session_ptr &&
        wlmaker_session_save_on_exit(server_ptr->session_ptr)) {
        wlmaker_session_save(server_ptr->session_ptr);
    }
    server_ptr->quit_start_msec = bs_mono_nsec() / 1000000;
    server_ptr->quit_timer_ptr = wl_event_loop_add_timer(
        wl_display_get_event_loop(server_ptr->wl_display_ptr),
        _wlmaker_server_handle_quit_timer, server_ptr);
    if (NULL == server_ptr->quit_timer_ptr ||
        0 == _wlmaker_server_windows(server_ptr, true)) {
        wl_display_terminate(server_ptr->wl_display_ptr);
        return;
    }
    bs_log(BS_INFO, "Quit: Asked the applications to quit, waiting.");
    wl_event_source_timer_update(server_ptr->quit_timer_ptr, 100);
}

/* == End of server.c ====================================================== */
