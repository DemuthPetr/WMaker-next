/* ========================================================================= */
/**
 * @file launcher.c
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 * Copyright 2024 Google LLC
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

#include "launcher.h"

#include <stdio.h>

#include <cairo.h>
#include <libbase/libbase.h>
#include <libbase/plist.h>
#include <linux/input-event-codes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>

#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_scene.h>
#undef WLR_USE_UNSTABLE

#include "action.h"
#include "server.h"
#include "popup_menu.h"
#include "tooltip.h"
#include "toolkit/toolkit.h"

/* == Declarations ========================================================= */

/** State of a launcher. */
struct _wlmaker_launcher_t {
    /** The launcher is derived from a @ref wlmtk_tile_t. */
    wlmtk_tile_t              super_tile;
    /** Original virtual method table fo the element. */
    wlmtk_element_vmt_t       orig_element_vmt;

    /** Image element. One element of @ref wlmaker_launcher_t::super_tile. */
    wlmtk_image_t             *image_ptr;
    /** Overlay element. Atop on the tile. */
    wlmtk_buffer_t            overlay_buffer;

    /** Subprocess monitor to register launched processes to. */
    wlmaker_subprocess_monitor_t *monitor_ptr;

    /** Commandline to launch the associated application. */
    char                      *cmdline_ptr;
    /** Optional commandline for a middle click (else as a left click). */
    char                      *middle_cmdline_ptr;
    /** Whether to launch it when the session starts. */
    bool                      auto_launch;
    /** Whether it is protected from removal. */
    bool                      locked;
    /** Called on a right click: The dock's menu for this launcher. */
    void (*menu_fn)(void *ud_ptr, wlmaker_launcher_t *launcher_ptr);
    /** Argument for `menu_fn`. */
    void                      *menu_ud_ptr;
    /** Alternatively: A wlmaker action to execute, eg. "ShowDesktop". */
    char                      *action_ptr;
    /** Server, for executing `action_ptr`. */
    wlmaker_server_t          *server_ptr;

    /** Drag & drop: Left button is pressed on the launcher. */
    bool                      pressed;
    /** Drag & drop: The pointer moved far enough: It's a drag. */
    bool                      dragging;
    /** Drag & drop: A drag ended; don't launch on the click following. */
    bool                      suppress_click;
    /** Drag & drop: Pointer position at press, local coordinates. */
    double                    press_x, press_y;
    /** Called when a drag ends, with the pointer's layout position. */
    void (*drop_fn)(void *ud_ptr, wlmaker_launcher_t *launcher_ptr,
                    double x, double y);
    /** Argument for `drop_fn`. */
    void                      *drop_ud_ptr;
    /** Pending drop, run when idle: The dock re-arranges this very tile. */
    struct wl_event_source    *drop_idle_ptr;
    /** Layout position of the pending drop. */
    double                    drop_x, drop_y;
    /** The launcher's plist definition, for saving the dock's order. */
    bspl_dict_t               *dict_ptr;
    /** Path to the icon. */
    char                      *icon_path_ptr;
    /** Name, for the tooltip. Optional. */
    char                      *name_ptr;
    /** Listener for the tile's pointer_enter: Schedules the tooltip. */
    struct wl_listener        pointer_enter_listener;
    /** Listener for the tile's pointer_leave: Hides the tooltip. */
    struct wl_listener        pointer_leave_listener;

    /** Resolved icon path. */
    char                      *resolved_icon_path_ptr;

    /** Windows that are running from subprocesses of this App (launcher). */
    bs_ptr_set_t              *created_windows_ptr;
    /** Windows that are mapped from subprocesses of this App (launcher). */
    bs_ptr_set_t              *mapped_windows_ptr;
    /** Subprocesses that were created by this launcher. */
    bs_ptr_set_t              *subprocesses_ptr;
};

/** Plist descroptor for a launcher. */
static const bspl_desc_t _wlmaker_launcher_plist_desc[] = {
    BSPL_DESC_STRING(
        "CommandLine", false, wlmaker_launcher_t, cmdline_ptr, cmdline_ptr, ""),
    BSPL_DESC_STRING(
        "Action", false, wlmaker_launcher_t, action_ptr, action_ptr, ""),
    BSPL_DESC_STRING(
        "MiddleClick", false, wlmaker_launcher_t,
        middle_cmdline_ptr, middle_cmdline_ptr, ""),
    BSPL_DESC_BOOL(
        "AutoLaunch", false, wlmaker_launcher_t, auto_launch, auto_launch,
        false),
    BSPL_DESC_BOOL(
        "Lock", false, wlmaker_launcher_t, locked, locked, false),
    BSPL_DESC_STRING(
        "Icon", true, wlmaker_launcher_t, icon_path_ptr, icon_path_ptr, ""),
    BSPL_DESC_STRING(
        "Name", false, wlmaker_launcher_t, name_ptr, name_ptr, ""),
    BSPL_DESC_SENTINEL(),
};

static void _wlmaker_launcher_update_overlay(wlmaker_launcher_t *launcher_ptr);
static void _wlmaker_launcher_run(
    wlmaker_launcher_t *launcher_ptr,
    const char *cmdline_ptr);
static struct wlr_buffer *_wlmaker_launcher_create_overlay_buffer(
    wlmaker_launcher_t *launcher_ptr);

static void _wlmaker_launcher_element_destroy(
    wlmtk_element_t *element_ptr);
static bool _wlmaker_launcher_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr);
static bool _wlmaker_launcher_pointer_accepts_motion(
    wlmtk_element_t *element_ptr,
    wlmtk_pointer_motion_event_t *motion_event_ptr);
static void _wlmaker_launcher_pointer_grab_cancel(
    wlmtk_element_t *element_ptr);
static void _wlmaker_launcher_drop_idle(void *data_ptr);

static void _wlmaker_launcher_start(wlmaker_launcher_t *launcher_ptr);
static void _wlmaker_launcher_handle_pointer_enter(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_launcher_handle_pointer_leave(
    struct wl_listener *listener_ptr,
    void *data_ptr);

static void _wlmaker_launcher_handle_terminated(
    void *userdata_ptr,
    wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    int state,
    int code);
static void _wlmaker_launcher_handle_window_created(
    void *userdata_ptr,
    wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr);
static void _wlmaker_launcher_handle_window_mapped(
    void *userdata_ptr,
    wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr);
static void _wlmaker_launcher_handle_window_unmapped(
    void *userdata_ptr,
    wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr);
static void _wlmaker_launcher_handle_window_destroyed(
    void *userdata_ptr,
    wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr);

static bool _wlmaker_launcher_set_content_size(
    wlmtk_tile_t *tile_ptr,
    uint64_t content_size);

/* == Data ================================================================= */

/** The launcher's extension to @ref wlmtk_element_t virtual method table. */
static const wlmtk_element_vmt_t _wlmaker_launcher_element_vmt = {
    .destroy = _wlmaker_launcher_element_destroy,
    .pointer_button = _wlmaker_launcher_pointer_button,
    .pointer_accepts_motion = _wlmaker_launcher_pointer_accepts_motion,
    .pointer_grab_cancel = _wlmaker_launcher_pointer_grab_cancel,
};

/** Launcher's extension to @ref wlmtk_tile_t virtual method table. */
static const wlmtk_tile_vmt_t _wlmaker_launcher_tile_vmt = {
    .set_content_size = _wlmaker_launcher_set_content_size,
};

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmaker_launcher_t *wlmaker_launcher_create_from_plist(
    const struct wlmtk_tile_style *style_ptr,
    bspl_dict_t *dict_ptr,
    wlmaker_subprocess_monitor_t *monitor_ptr,
    wlmaker_files_t *files_ptr)
{
    wlmaker_launcher_t *launcher_ptr = logged_calloc(
        1, sizeof(wlmaker_launcher_t));
    if (NULL == launcher_ptr) return NULL;
    launcher_ptr->monitor_ptr = monitor_ptr;

     if (!wlmtk_tile_init(&launcher_ptr->super_tile, style_ptr)) {
         return NULL;
    }
    launcher_ptr->orig_element_vmt = wlmtk_element_extend(
        wlmtk_tile_element(&launcher_ptr->super_tile),
        &_wlmaker_launcher_element_vmt);
    wlmtk_tile_extend(&launcher_ptr->super_tile, &_wlmaker_launcher_tile_vmt);
    wlmtk_element_set_visible(
        wlmtk_tile_element(&launcher_ptr->super_tile), true);

    launcher_ptr->created_windows_ptr = bs_ptr_set_create();
    if (NULL == launcher_ptr->created_windows_ptr) {
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
    }
    launcher_ptr->mapped_windows_ptr = bs_ptr_set_create();
    if (NULL == launcher_ptr->mapped_windows_ptr) {
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
    }
    launcher_ptr->subprocesses_ptr = bs_ptr_set_create();
    if (NULL == launcher_ptr->subprocesses_ptr) {
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
    }

    if (!wlmtk_buffer_init(&launcher_ptr->overlay_buffer)) {
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_buffer_element(&launcher_ptr->overlay_buffer), true);
    _wlmaker_launcher_update_overlay(launcher_ptr);
    wlmtk_tile_set_overlay(
        &launcher_ptr->super_tile,
        wlmtk_buffer_element(&launcher_ptr->overlay_buffer));

    launcher_ptr->dict_ptr = bspl_dict_ref(dict_ptr);
    if (!bspl_decode_dict(
            dict_ptr, _wlmaker_launcher_plist_desc, launcher_ptr)) {
        bs_log(BS_ERROR, "Failed to create launcher from plist dict.");
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
    }
    wlmtk_util_connect_listener_signal(
        &wlmtk_tile_element(&launcher_ptr->super_tile)->events.pointer_enter,
        &launcher_ptr->pointer_enter_listener,
        _wlmaker_launcher_handle_pointer_enter);
    wlmtk_util_connect_listener_signal(
        &wlmtk_tile_element(&launcher_ptr->super_tile)->events.pointer_leave,
        &launcher_ptr->pointer_leave_listener,
        _wlmaker_launcher_handle_pointer_leave);

    // Resolves to a full path, and verifies the icon file exists.
    char *p = bs_strdupf("icons/%s", launcher_ptr->icon_path_ptr);
    if (NULL == p) {
        bs_log(BS_ERROR | BS_ERRNO, "Failed bs_strdupf(\"icons/%s\")",
               launcher_ptr->icon_path_ptr);
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
    }
    launcher_ptr->resolved_icon_path_ptr = wlmaker_files_xdg_data_find(
        files_ptr, p, S_IFREG);
    free(p);
    if (NULL == launcher_ptr->resolved_icon_path_ptr) {
        bs_log(BS_ERROR,
               "Failed to locate \"icons/%s\" in ${XDG_DATA_DIRS}/wmaker-next",
               launcher_ptr->icon_path_ptr);
#ifndef WLMAKER_SOURCE_DIR
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
#else
        launcher_ptr->resolved_icon_path_ptr = bs_strdupf(
            WLMAKER_SOURCE_DIR "/share/wmaker-next/icons/%s",
            launcher_ptr->icon_path_ptr);
        if (NULL == launcher_ptr->resolved_icon_path_ptr) {
            wlmaker_launcher_destroy(launcher_ptr);
            return NULL;
        }
#endif
    }
    launcher_ptr->image_ptr = wlmtk_image_create_scaled(
        launcher_ptr->resolved_icon_path_ptr,
        launcher_ptr->super_tile.style.content_size,
        launcher_ptr->super_tile.style.content_size);
    if (NULL == launcher_ptr->image_ptr) {
        wlmaker_launcher_destroy(launcher_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_image_element(launcher_ptr->image_ptr), true);
    wlmtk_tile_set_content(
        &launcher_ptr->super_tile,
        wlmtk_image_element(launcher_ptr->image_ptr));

    return launcher_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_launcher_destroy(wlmaker_launcher_t *launcher_ptr)
{
    wlmaker_tooltip_hide(launcher_ptr);
    wlmtk_util_disconnect_listener(&launcher_ptr->pointer_leave_listener);
    wlmtk_util_disconnect_listener(&launcher_ptr->pointer_enter_listener);
    if (NULL != launcher_ptr->name_ptr) {
        free(launcher_ptr->name_ptr);
        launcher_ptr->name_ptr = NULL;
    }
    if (NULL != launcher_ptr->server_ptr) {
        wlmaker_popup_menu_cancel(launcher_ptr->server_ptr->popup_menu_ptr,
                                  launcher_ptr);
    }
    if (NULL != launcher_ptr->drop_idle_ptr) {
        wl_event_source_remove(launcher_ptr->drop_idle_ptr);
        launcher_ptr->drop_idle_ptr = NULL;
    }
    if (NULL != launcher_ptr->image_ptr) {
        wlmtk_tile_set_content(&launcher_ptr->super_tile, NULL);
        wlmtk_image_destroy(launcher_ptr->image_ptr);
        launcher_ptr->image_ptr = NULL;
    }

    wlmtk_tile_set_overlay(&launcher_ptr->super_tile, NULL);
    wlmtk_buffer_fini(&launcher_ptr->overlay_buffer);

    if (NULL != launcher_ptr->subprocesses_ptr) {
        wlmaker_subprocess_handle_t *subprocess_handle_ptr;
        while (NULL != (subprocess_handle_ptr = bs_ptr_set_any(
                            launcher_ptr->subprocesses_ptr))) {
            wlmaker_subprocess_monitor_cede(
                launcher_ptr->monitor_ptr,
                subprocess_handle_ptr);
            bs_ptr_set_erase(launcher_ptr->subprocesses_ptr,
                             subprocess_handle_ptr);
        }
        bs_ptr_set_destroy(launcher_ptr->subprocesses_ptr);
        launcher_ptr->subprocesses_ptr = NULL;
    }

    if (NULL != launcher_ptr->mapped_windows_ptr) {
        bs_ptr_set_destroy(launcher_ptr->mapped_windows_ptr);
        launcher_ptr->mapped_windows_ptr = NULL;
    }
    if (NULL != launcher_ptr->created_windows_ptr) {
        bs_ptr_set_destroy(launcher_ptr->created_windows_ptr);
        launcher_ptr->created_windows_ptr = NULL;
    }

    if (NULL != launcher_ptr->resolved_icon_path_ptr) {
        free(launcher_ptr->resolved_icon_path_ptr);
        launcher_ptr->resolved_icon_path_ptr = NULL;
    }

    if (NULL != launcher_ptr->cmdline_ptr) {
        free(launcher_ptr->cmdline_ptr);
        launcher_ptr->cmdline_ptr = NULL;
    }
    if (NULL != launcher_ptr->action_ptr) {
        free(launcher_ptr->action_ptr);
        launcher_ptr->action_ptr = NULL;
    }
    if (NULL != launcher_ptr->middle_cmdline_ptr) {
        free(launcher_ptr->middle_cmdline_ptr);
        launcher_ptr->middle_cmdline_ptr = NULL;
    }
    if (NULL != launcher_ptr->dict_ptr) {
        bspl_dict_unref(launcher_ptr->dict_ptr);
        launcher_ptr->dict_ptr = NULL;
    }

    if (NULL != launcher_ptr->icon_path_ptr) {
        free(launcher_ptr->icon_path_ptr);
        launcher_ptr->icon_path_ptr = NULL;
    }

    wlmtk_tile_fini(&launcher_ptr->super_tile);
    free(launcher_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmaker_launcher_set_server(
    wlmaker_launcher_t *launcher_ptr,
    wlmaker_server_t *server_ptr)
{
    launcher_ptr->server_ptr = server_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_launcher_set_drop_handler(
    wlmaker_launcher_t *launcher_ptr,
    void (*drop_fn)(void *ud_ptr, wlmaker_launcher_t *launcher_ptr,
                    double x, double y),
    void *ud_ptr)
{
    launcher_ptr->drop_fn = drop_fn;
    launcher_ptr->drop_ud_ptr = ud_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_launcher_set_menu_handler(
    wlmaker_launcher_t *launcher_ptr,
    void (*menu_fn)(void *ud_ptr, wlmaker_launcher_t *launcher_ptr),
    void *ud_ptr)
{
    launcher_ptr->menu_fn = menu_fn;
    launcher_ptr->menu_ud_ptr = ud_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_launcher_launch(wlmaker_launcher_t *launcher_ptr)
{
    _wlmaker_launcher_start(launcher_ptr);
}

/* ------------------------------------------------------------------------- */
bool wlmaker_launcher_is_running(wlmaker_launcher_t *launcher_ptr)
{
    return !bs_ptr_set_empty(launcher_ptr->mapped_windows_ptr);
}

/* ------------------------------------------------------------------------- */
bool wlmaker_launcher_has_command(wlmaker_launcher_t *launcher_ptr)
{
    return NULL != launcher_ptr->cmdline_ptr && 0 != *launcher_ptr->cmdline_ptr;
}

/* ------------------------------------------------------------------------- */
bool wlmaker_launcher_is_locked(wlmaker_launcher_t *launcher_ptr)
{
    return launcher_ptr->locked;
}

/* ------------------------------------------------------------------------- */
bool wlmaker_launcher_auto_launches(wlmaker_launcher_t *launcher_ptr)
{
    return launcher_ptr->auto_launch;
}

/** Argument for @ref _wlmaker_launcher_hide_iterator. */
typedef struct {
    /** The launcher. */
    wlmaker_launcher_t        *launcher_ptr;
    /** Whether any of its windows is shown. */
    bool                      any_shown;
    /** 0: Find out; 1: Minimize; 2: Restore. */
    int                       mode;
} _wlmaker_launcher_hide_arg_t;

/* ------------------------------------------------------------------------- */
/** For each window of a workspace that the launcher started. */
static void _wlmaker_launcher_hide_windows(bs_dllist_node_t *dlnode_ptr,
                                           void *ud_ptr)
{
    _wlmaker_launcher_hide_arg_t *arg_ptr = ud_ptr;
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_from_dlnode(dlnode_ptr);
    for (bs_dllist_node_t *wdl_ptr =
             wlmtk_workspace_get_windows_dllist(workspace_ptr)->head_ptr;
         NULL != wdl_ptr;) {
        wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(wdl_ptr);
        wdl_ptr = wdl_ptr->next_ptr;
        if (!bs_ptr_set_contains(arg_ptr->launcher_ptr->mapped_windows_ptr,
                                 window_ptr)) continue;
        switch (arg_ptr->mode) {
        case 0:
            arg_ptr->any_shown |= !wlmtk_window_is_minimized(window_ptr);
            break;
        case 1:
            if (!wlmtk_window_is_minimized(window_ptr)) {
                wlmtk_window_request_minimize(window_ptr);
            }
            break;
        default:
            if (wlmtk_window_is_minimized(window_ptr)) {
                wlmtk_workspace_restore_window(workspace_ptr, window_ptr);
            }
            break;
        }
    }
}

/* ------------------------------------------------------------------------- */
bool wlmaker_launcher_toggle_hidden(wlmaker_launcher_t *launcher_ptr)
{
    if (NULL == launcher_ptr->server_ptr) return false;
    _wlmaker_launcher_hide_arg_t arg = { .launcher_ptr = launcher_ptr };
    wlmtk_root_t *root_ptr = launcher_ptr->server_ptr->root_ptr;
    wlmtk_root_for_each_workspace(root_ptr, _wlmaker_launcher_hide_windows, &arg);
    arg.mode = arg.any_shown ? 1 : 2;
    wlmtk_root_for_each_workspace(root_ptr, _wlmaker_launcher_hide_windows, &arg);
    return arg.any_shown;
}

/* ------------------------------------------------------------------------- */
bool wlmaker_launcher_any_shown(wlmaker_launcher_t *launcher_ptr)
{
    if (NULL == launcher_ptr->server_ptr) return false;
    _wlmaker_launcher_hide_arg_t arg = { .launcher_ptr = launcher_ptr };
    wlmtk_root_for_each_workspace(launcher_ptr->server_ptr->root_ptr,
                                  _wlmaker_launcher_hide_windows, &arg);
    return arg.any_shown;
}

/* ------------------------------------------------------------------------- */
bspl_dict_t *wlmaker_launcher_dict(wlmaker_launcher_t *launcher_ptr)
{
    return launcher_ptr->dict_ptr;
}

/* ------------------------------------------------------------------------- */
wlmtk_tile_t *wlmaker_launcher_tile(wlmaker_launcher_t *launcher_ptr)
{
    return &launcher_ptr->super_tile;
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Redraws the overlay element. */
void _wlmaker_launcher_update_overlay(wlmaker_launcher_t *launcher_ptr)
{
    struct wlr_buffer *wlr_buffer_ptr = _wlmaker_launcher_create_overlay_buffer(
        launcher_ptr);
    if (NULL == wlr_buffer_ptr) return;
    wlmtk_buffer_set(&launcher_ptr->overlay_buffer, wlr_buffer_ptr);
    wlr_buffer_drop(wlr_buffer_ptr);
}

/* ------------------------------------------------------------------------- */
/** Creates an overlay wlr_buffer. */
struct wlr_buffer *_wlmaker_launcher_create_overlay_buffer(
    wlmaker_launcher_t *launcher_ptr)
{
    int s = launcher_ptr->super_tile.style.size;
    struct wlr_buffer *wlr_buffer_ptr = bs_gfxbuf_create_wlr_buffer(s, s);
    if (NULL == wlr_buffer_ptr) return NULL;

    const char *status_ptr = NULL;
    if (!bs_ptr_set_empty(launcher_ptr->mapped_windows_ptr)) {
        status_ptr = "Running";
    } else if (!bs_ptr_set_empty(launcher_ptr->created_windows_ptr)) {
        status_ptr = "Started";
    }
    if (NULL == status_ptr) return wlr_buffer_ptr;

    cairo_t *cairo_ptr = cairo_create_from_wlr_buffer(wlr_buffer_ptr);
    if (NULL == cairo_ptr) {
        wlr_buffer_drop(wlr_buffer_ptr);
        return NULL;
    }

    float r, g, b, alpha;
    bs_gfxbuf_argb8888_to_floats(0xff12905a, &r, &g, &b, &alpha);
    cairo_pattern_t *cairo_pattern_ptr = cairo_pattern_create_rgba(
        r, g, b, alpha);
    cairo_set_source(cairo_ptr, cairo_pattern_ptr);
    cairo_pattern_destroy(cairo_pattern_ptr);
    cairo_rectangle(cairo_ptr, 0, s - 12 * s / 64, s, 12 * s / 64);
    cairo_fill(cairo_ptr);
    cairo_stroke(cairo_ptr);

    cairo_select_font_face(cairo_ptr, "Helvetica",
                           CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cairo_ptr, 10.0 * s / 64.0);
    cairo_set_source_argb8888(cairo_ptr, 0xffffffff);
    cairo_move_to(cairo_ptr, 4 * s / 64, s - 2 * s / 64);
    cairo_show_text(cairo_ptr, status_ptr);

    cairo_destroy(cairo_ptr);
    return wlr_buffer_ptr;
}

/* ------------------------------------------------------------------------- */
/**
 * Implements @ref wlmtk_element_vmt_t::destroy. Calls
 * @ref wlmaker_launcher_destroy.
 *
 * @param element_ptr
 */
void _wlmaker_launcher_element_destroy(
    wlmtk_element_t *element_ptr)
{
    wlmaker_launcher_t *launcher_ptr = BS_CONTAINER_OF(
        element_ptr, wlmaker_launcher_t,
        super_tile.super_container.super_element);
    wlmaker_launcher_destroy(launcher_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Implements @ref wlmtk_element_vmt_t::pointer_button.
 *
 * @param element_ptr
 * @param button_event_ptr
 *
 * @return true always.
 */
bool _wlmaker_launcher_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr)
{
    wlmaker_launcher_t *launcher_ptr = BS_CONTAINER_OF(
        element_ptr, wlmaker_launcher_t,
        super_tile.super_container.super_element);
    wlmaker_tooltip_hide(launcher_ptr);

    // Right click: The dock's menu. Middle click: The alternate command.
    if (BTN_RIGHT == button_event_ptr->button &&
        WLMTK_BUTTON_CLICK == button_event_ptr->type) {
        if (NULL != launcher_ptr->menu_fn) {
            launcher_ptr->menu_fn(launcher_ptr->menu_ud_ptr, launcher_ptr);
        }
        return true;
    }
    if (BTN_MIDDLE == button_event_ptr->button &&
        WLMTK_BUTTON_CLICK == button_event_ptr->type) {
        _wlmaker_launcher_run(
            launcher_ptr,
            (NULL != launcher_ptr->middle_cmdline_ptr &&
             0 != *launcher_ptr->middle_cmdline_ptr) ?
            launcher_ptr->middle_cmdline_ptr : NULL);
        return true;
    }
    if (BTN_LEFT != button_event_ptr->button) return true;
    wlmtk_element_t *e = wlmtk_tile_element(&launcher_ptr->super_tile);

    switch (button_event_ptr->type) {
    case WLMTK_BUTTON_DOWN:
        // A press may start a drag: Grab the pointer to follow it.
        launcher_ptr->pressed = true;
        launcher_ptr->dragging = false;
        launcher_ptr->suppress_click = false;
        launcher_ptr->press_x = e->last_pointer_motion_event.x;
        launcher_ptr->press_y = e->last_pointer_motion_event.y;
        if (NULL != launcher_ptr->drop_fn && NULL != e->parent_container_ptr) {
            wlmtk_container_pointer_grab(e->parent_container_ptr, e);
        }
        return true;

    case WLMTK_BUTTON_UP:
        if (!launcher_ptr->pressed) return true;
        launcher_ptr->pressed = false;
        if (NULL != e->parent_container_ptr &&
            e->parent_container_ptr->pointer_grab_element_ptr == e) {
            wlmtk_container_pointer_grab_release(e->parent_container_ptr, e);
        }
        if (launcher_ptr->dragging) {
            launcher_ptr->dragging = false;
            launcher_ptr->suppress_click = true;
            int x, y;
            if (NULL != e->wlr_scene_node_ptr &&
                wlr_scene_node_coords(e->wlr_scene_node_ptr, &x, &y) &&
                NULL != launcher_ptr->server_ptr &&
                NULL == launcher_ptr->drop_idle_ptr) {
                launcher_ptr->drop_x = x + e->last_pointer_motion_event.x;
                launcher_ptr->drop_y = y + e->last_pointer_motion_event.y;
                launcher_ptr->drop_idle_ptr = wl_event_loop_add_idle(
                    wl_display_get_event_loop(
                        launcher_ptr->server_ptr->wl_display_ptr),
                    _wlmaker_launcher_drop_idle, launcher_ptr);
            }
        }
        return true;

    case WLMTK_BUTTON_CLICK:
        if (launcher_ptr->suppress_click) {
            launcher_ptr->suppress_click = false;
            return true;
        }
        _wlmaker_launcher_start(launcher_ptr);
        return true;

    default:
        return true;
    }
}

/* ------------------------------------------------------------------------- */
/** Tracks a press turning into a drag (more than a few pixels). */
bool _wlmaker_launcher_pointer_accepts_motion(
    wlmtk_element_t *element_ptr,
    wlmtk_pointer_motion_event_t *motion_event_ptr)
{
    wlmaker_launcher_t *launcher_ptr = BS_CONTAINER_OF(
        element_ptr, wlmaker_launcher_t,
        super_tile.super_container.super_element);
    bool rv = launcher_ptr->orig_element_vmt.pointer_accepts_motion(
        element_ptr, motion_event_ptr);
    if (launcher_ptr->pressed && !launcher_ptr->dragging) {
        double dx = motion_event_ptr->x - launcher_ptr->press_x;
        double dy = motion_event_ptr->y - launcher_ptr->press_y;
        if (dx * dx + dy * dy > 8 * 8) launcher_ptr->dragging = true;
    }
    return rv;
}

/* ------------------------------------------------------------------------- */
/** Runs the drop, once the toolkit is done dispatching the button event. */
void _wlmaker_launcher_drop_idle(void *data_ptr)
{
    wlmaker_launcher_t *launcher_ptr = data_ptr;
    launcher_ptr->drop_idle_ptr = NULL;  // One-shot: Already removed.
    launcher_ptr->drop_fn(launcher_ptr->drop_ud_ptr, launcher_ptr,
                          launcher_ptr->drop_x, launcher_ptr->drop_y);
}

/* ------------------------------------------------------------------------- */
/** The pointer grab got cancelled: Abort a drag. */
void _wlmaker_launcher_pointer_grab_cancel(wlmtk_element_t *element_ptr)
{
    wlmaker_launcher_t *launcher_ptr = BS_CONTAINER_OF(
        element_ptr, wlmaker_launcher_t,
        super_tile.super_container.super_element);
    launcher_ptr->pressed = false;
    launcher_ptr->dragging = false;
    if (NULL != launcher_ptr->orig_element_vmt.pointer_grab_cancel) {
        launcher_ptr->orig_element_vmt.pointer_grab_cancel(element_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Starts the application, called when the launcher is clicked.
 *
 * @param launcher_ptr
 */
void _wlmaker_launcher_start(wlmaker_launcher_t *launcher_ptr)
{
    _wlmaker_launcher_run(launcher_ptr, NULL);
}

/* ------------------------------------------------------------------------- */
/**
 * Runs the launcher's action or command; or `cmdline_ptr`, if not NULL.
 *
 * @param launcher_ptr
 * @param cmdline_ptr         Command to run instead. May be NULL.
 */
void _wlmaker_launcher_run(
    wlmaker_launcher_t *launcher_ptr,
    const char *cmdline_ptr)
{
    if (NULL == cmdline_ptr &&
        NULL != launcher_ptr->action_ptr && 0 != *launcher_ptr->action_ptr) {
        for (const bspl_enum_desc_t *d = wlmaker_action_desc;
             NULL != d->name_ptr; ++d) {
            if (0 != strcmp(d->name_ptr, launcher_ptr->action_ptr)) continue;
            if (NULL != launcher_ptr->server_ptr) {
                wlmaker_action_execute(launcher_ptr->server_ptr, d->value, NULL);
            }
            return;
        }
        bs_log(BS_ERROR, "Launcher: Unknown action '%s'",
               launcher_ptr->action_ptr);
        return;
    }

    if (NULL == cmdline_ptr) cmdline_ptr = launcher_ptr->cmdline_ptr;
    if (NULL == cmdline_ptr || 0 == *cmdline_ptr) return;
    bs_subprocess_t *subprocess_ptr = bs_subprocess_create_cmdline(
        cmdline_ptr);
    if (NULL == subprocess_ptr) {
        bs_log(BS_ERROR, "Failed bs_subprocess_create_cmdline(%s)",
               cmdline_ptr);
        return;
    }

    if (!bs_subprocess_start(subprocess_ptr)) {
        bs_log(BS_ERROR, "Failed bs_subprocess_start for %s", cmdline_ptr);
        bs_subprocess_destroy(subprocess_ptr);
        return;
    }

    wlmaker_subprocess_handle_t *subprocess_handle_ptr;
    subprocess_handle_ptr = wlmaker_subprocess_monitor_entrust(
        launcher_ptr->monitor_ptr,
        subprocess_ptr,
        _wlmaker_launcher_handle_terminated,
        launcher_ptr,
        _wlmaker_launcher_handle_window_created,
        _wlmaker_launcher_handle_window_mapped,
        _wlmaker_launcher_handle_window_unmapped,
        _wlmaker_launcher_handle_window_destroyed,
        NULL);

    if (!bs_ptr_set_insert(launcher_ptr->subprocesses_ptr,
                           subprocess_handle_ptr)) {
        bs_log(BS_WARNING, "Launcher %p: Failed bs_ptr_set_insert(%p, %p). "
               "Will not show status of subprocess in App.",
               launcher_ptr, launcher_ptr->subprocesses_ptr,
               subprocess_handle_ptr);
        wlmaker_subprocess_monitor_cede(
            launcher_ptr->monitor_ptr,
            subprocess_handle_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Callback handler for when the registered subprocess terminates.
 *
 * @param userdata_ptr        Points to @ref wlmaker_launcher_t.
 * @param subprocess_handle_ptr
 * @param exit_status
 * @param signal_number
 */
void _wlmaker_launcher_handle_terminated(
    void *userdata_ptr,
    wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    int exit_status,
    int signal_number)
{
    wlmaker_launcher_t *launcher_ptr = userdata_ptr;
    const char *format_ptr;
    int code;

    if (0 == signal_number) {
        format_ptr = "App '%s' (%p) terminated, status code %d.";
        code = exit_status;
    } else {
        format_ptr = "App '%s' (%p) killed by signal %d.";
        code = signal_number;
    }

    bs_log(BS_INFO, format_ptr,
           launcher_ptr->cmdline_ptr,
           launcher_ptr,
           code);
    // TODO(kaeser@gubbe.ch): Keep exit status and latest output available
    // for visualization.
    wlmaker_subprocess_monitor_cede(
        launcher_ptr->monitor_ptr,
        subprocess_handle_ptr);
    bs_ptr_set_erase(launcher_ptr->subprocesses_ptr,
                     subprocess_handle_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Callback for then a window from the launched subprocess is created.
 *
 * Registers the windows as "created", and will then redraw the launcher tile
 * to reflect potential status changes.
 *
 * @param userdata_ptr        Points to the @ref wlmaker_launcher_t.
 * @param subprocess_handle_ptr
 * @param window_ptr
 */
void _wlmaker_launcher_handle_window_created(
    void *userdata_ptr,
    __UNUSED__ wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr)
{
    wlmaker_launcher_t *launcher_ptr = userdata_ptr;

    bool rv = bs_ptr_set_insert(launcher_ptr->created_windows_ptr, window_ptr);
    if (!rv) bs_log(BS_ERROR, "Failed bs_ptr_set_insert(%p)", window_ptr);

    _wlmaker_launcher_update_overlay(launcher_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Callback for then a window from the launched subprocess is mapped.
 *
 * Registers the window as "mapped", and will then redraw the launcher tile
 * to reflect potential status changes.
 *
 * @param userdata_ptr        Points to the @ref wlmaker_launcher_t.
 * @param subprocess_handle_ptr
 * @param window_ptr
 */
void _wlmaker_launcher_handle_window_mapped(
    void *userdata_ptr,
    __UNUSED__ wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr)
{
    wlmaker_launcher_t *launcher_ptr = userdata_ptr;

    // TODO(kaeser@gubbe.ch): Appears we do encounter this scenario. File this
    // as a bug and fix it.
    // BS_ASSERT(bs_ptr_set_contains(launcher_ptr->created_windows_ptr, window_ptr));

    bool rv = bs_ptr_set_insert(launcher_ptr->mapped_windows_ptr, window_ptr);
    if (!rv) bs_log(BS_ERROR, "Failed bs_ptr_set_insert(%p)", window_ptr);

    _wlmaker_launcher_update_overlay(launcher_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Callback for then a window from the launched subprocess is unmapped.
 *
 * Removes the window from the set of "mapped" windows, and will then redraw
 * the launcher tile to reflect potential status changes.
 *
 * @param userdata_ptr        Points to the @ref wlmaker_launcher_t.
 * @param subprocess_handle_ptr
 * @param window_ptr
 */
void _wlmaker_launcher_handle_window_unmapped(
    void *userdata_ptr,
    __UNUSED__ wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr)
{
    wlmaker_launcher_t *launcher_ptr = userdata_ptr;

    bs_ptr_set_erase(launcher_ptr->mapped_windows_ptr, window_ptr);

    _wlmaker_launcher_update_overlay(launcher_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Callback for then a window from the launched subprocess is destroyed.
 *
 * Removes the window from the set of "created" windows, and will then redraw
 * the launcher tile to reflect potential status changes.
 *
 * @param userdata_ptr        Points to the @ref wlmaker_launcher_t.
 * @param subprocess_handle_ptr
 * @param window_ptr
 */
void _wlmaker_launcher_handle_window_destroyed(
    void *userdata_ptr,
    __UNUSED__ wlmaker_subprocess_handle_t *subprocess_handle_ptr,
    wlmtk_window_t *window_ptr)
{
    wlmaker_launcher_t *launcher_ptr = userdata_ptr;

    bs_ptr_set_erase(launcher_ptr->created_windows_ptr, window_ptr);

    _wlmaker_launcher_update_overlay(launcher_ptr);
}

/* ------------------------------------------------------------------------- */
/** Implements @ref wlmtk_tile_vmt_t::set_content_size. Set the image size. */
bool _wlmaker_launcher_set_content_size(
    wlmtk_tile_t *tile_ptr,
    uint64_t content_size)
{
    wlmaker_launcher_t *launcher_ptr = BS_CONTAINER_OF(
        tile_ptr, wlmaker_launcher_t, super_tile);

    wlmtk_image_t *image_ptr = wlmtk_image_create_scaled(
        launcher_ptr->resolved_icon_path_ptr, content_size, content_size);
    if (NULL == image_ptr) return false;

    wlmtk_element_set_visible(wlmtk_image_element(image_ptr), true);
    wlmtk_tile_set_content(tile_ptr, wlmtk_image_element(image_ptr));
    wlmtk_image_destroy(launcher_ptr->image_ptr);
    launcher_ptr->image_ptr = image_ptr;
    return true;
}

/* ------------------------------------------------------------------------- */
/**
 * Derives a name from the command line: The `Name=` of the desktop entry
 * that the last argument names, if it is a ".desktop" file; else the
 * basename of the program.
 */
static void _wlmaker_launcher_name_from_cmdline(
    const char *cmdline_ptr,
    char *buf_ptr,
    size_t size)
{
    const char *c = cmdline_ptr;
    while (' ' == *c) ++c;
    size_t len = strcspn(c, " ");
    const char *b = c;
    for (const char *p = c; p < c + len; ++p) if ('/' == *p) b = p + 1;
    snprintf(buf_ptr, size, "%.*s", (int)(c + len - b), b);

    const char *last_ptr = strrchr(cmdline_ptr, ' ');
    last_ptr = (NULL != last_ptr) ? last_ptr + 1 : cmdline_ptr;
    size_t n = strlen(last_ptr);
    if (8 >= n || 0 != strcmp(last_ptr + n - 8, ".desktop")) return;

    FILE *f = fopen(last_ptr, "r");
    if (NULL == f) return;
    char line[512];
    bool in_entry = false;
    while (NULL != fgets(line, sizeof(line), f)) {
        if ('[' == line[0]) {
            in_entry = (0 == strncmp(line, "[Desktop Entry]", 15));
            continue;
        }
        if (in_entry && 0 == strncmp(line, "Name=", 5)) {
            line[strcspn(line, "\r\n")] = '\0';
            snprintf(buf_ptr, size, "%.*s", (int)(size - 1), line + 5);
            break;
        }
    }
    fclose(f);
}

/* ------------------------------------------------------------------------- */
/** Pointer entered the tile: Schedules the tooltip with the launcher's name. */
void _wlmaker_launcher_handle_pointer_enter(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_launcher_t *launcher_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_launcher_t, pointer_enter_listener);
    if (launcher_ptr->pressed || launcher_ptr->dragging) return;

    // The name; else the action; else the desktop entry's name, for a
    // command that runs one (eg. "dex app.desktop"); else the program name.
    char text[128] = "";
    if (NULL != launcher_ptr->name_ptr && 0 < strlen(launcher_ptr->name_ptr)) {
        snprintf(text, sizeof(text), "%s", launcher_ptr->name_ptr);
    } else if (NULL != launcher_ptr->action_ptr &&
               0 < strlen(launcher_ptr->action_ptr)) {
        snprintf(text, sizeof(text), "%s", launcher_ptr->action_ptr);
    } else if (NULL != launcher_ptr->cmdline_ptr) {
        _wlmaker_launcher_name_from_cmdline(
            launcher_ptr->cmdline_ptr, text, sizeof(text));
    }
    wlmaker_tooltip_show(launcher_ptr, text,
                         wlmtk_tile_element(&launcher_ptr->super_tile));
}

/* ------------------------------------------------------------------------- */
/** Pointer left the tile: Hides the tooltip. */
void _wlmaker_launcher_handle_pointer_leave(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_launcher_t *launcher_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_launcher_t, pointer_leave_listener);
    wlmaker_tooltip_hide(launcher_ptr);
}

/* == Unit tests =========================================================== */

static void test_create_from_plist(bs_test_t *test_ptr);

/** Unit test cases. */
static const bs_test_case_t wlmaker_launcher_test_cases[] = {
    { true, "create_from_plist", test_create_from_plist },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmaker_launcher_test_set = BS_TEST_SET(
    true, "launcher", wlmaker_launcher_test_cases);

/* ------------------------------------------------------------------------- */
/** Exercises plist parser. */
void test_create_from_plist(bs_test_t *test_ptr)
{
    static const struct wlmtk_tile_style style = { .size = 96 };
    static const char *plist_ptr =
        "{CommandLine = \"a\"; Icon = \"chrome-56x56.png\";}";

    bs_test_setenv(test_ptr, "XDG_DATA_DIRS", WLMAKER_SOURCE_DIR "/share");

    bspl_dict_t *dict_ptr = bspl_dict_from_object(
        bspl_create_object_from_plist_string(plist_ptr));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, dict_ptr);

    wlmaker_files_t *files_ptr = wlmaker_files_create("wmaker-next");
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, files_ptr);

    wlmaker_launcher_t *launcher_ptr = wlmaker_launcher_create_from_plist(
        &style, dict_ptr, NULL, files_ptr);
    bspl_dict_unref(dict_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, launcher_ptr);

    BS_TEST_VERIFY_STREQ(test_ptr, "a", launcher_ptr->cmdline_ptr);
    BS_TEST_VERIFY_STREQ(
        test_ptr, "chrome-56x56.png", launcher_ptr->icon_path_ptr);

    wlmaker_launcher_destroy(launcher_ptr);
    wlmaker_files_destroy(files_ptr);
}

/* == End of launcher.c ==================================================== */
