/* ========================================================================= */
/**
 * @file workspace.c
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

#include "workspace.h"

#include <cairo.h>
#include <libbase/libbase.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wayland-util.h>

#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/edges.h>
#include <wlr/version.h>
#undef WLR_USE_UNSTABLE

#include "buffer.h"
#include "container.h"
#include "behavior.h"
#include "gfxbuf.h"  // IWYU pragma: keep
#include "effects.h"
#include "rectangle.h"
#include "fsm.h"
#include "input.h"
#include "layer.h"
#include "test.h"  // IWYU pragma: keep
#include "tile.h"
#include "util.h"

/* == Declarations ========================================================= */

/** State of the workspace. */
struct _wlmtk_workspace_t {
    /** Superclass: Container. */
    wlmtk_container_t         super_container;
    /** Original virtual method table. We're overwriting parts. */
    wlmtk_element_vmt_t       orig_super_element_vmt;

    /** Link to the @ref wlmtk_root_t this workspace is attached to. */
    wlmtk_root_t              *root_ptr;
    /** An element of @ref wlmtk_root_t::workspaces. */
    bs_dllist_node_t          dlnode;

    /** Name of the workspace. */
    char                      *name_ptr;
    /** Index of this workspace. */
    int                       index;

    /** Current FSM state. */
    wlmtk_fsm_t               fsm;

    /** Whether this workspace is enabled, ie. can have activated windows. */
    bool                      enabled;
    /** Container that holds the windows, ie. the window layer. */
    wlmtk_container_t         window_container;
    /** Container that holds the fullscreen elements. Should have only one. */
    wlmtk_container_t         fullscreen_container;

    /** List of toplevel windows. Via @ref wlmtk_window_t::dlnode. */
    bs_dllist_t               windows;

    /** The activated window. */
    wlmtk_window_t           *activated_window_ptr;
    /** The most recent activated window, if none is activated now. */
    wlmtk_window_t           *formerly_activated_window_ptr;

    /** The grabbed window. */
    wlmtk_window_t           *grabbed_window_ptr;
    /** Motion X */
    int                       motion_x;
    /** Motion Y */
    int                       motion_y;
    /** Element's X position when initiating a move or resize. */
    int                       initial_x;
    /** Element's Y position when initiating a move or resize. */
    int                       initial_y;
    /** Window's width when initiazing the resize. */
    int                       initial_width;
    /** Window's height  when initiazing the resize. */
    int                       initial_height;
    /** Edges currently active for resizing: `enum wlr_edges`. */
    uint32_t                  resize_edges;

    /** Top left X coordinate of workspace. */
    int                       x1;
    /** Top left Y coordinate of workspace. */
    int                       y1;
    /** Bottom right X coordinate of workspace. */
    int                       x2;
    /** Bottom right Y coordinate of workspace. */
    int                       y2;

    /** Window placement: Counter for stacking windows. OK to overflow. */
    uint32_t                  position_counter;

    /** Background layer. */
    wlmtk_layer_t             *background_layer_ptr;
    /** Bottom layer. */
    wlmtk_layer_t             *bottom_layer_ptr;
    /** Top layer. */
    wlmtk_layer_t             *top_layer_ptr;
    /** Overlay layer. */
    wlmtk_layer_t             *overlay_layer_ptr;

    /** Copy of the tile's style, for dimensions; */
    struct wlmtk_tile_style   tile_style;

    /** Listener for wlr_output_layout::events.change. */
    struct wl_listener        output_layout_change_listener;
    /** Listener for @ref wlmtk_element_events_t::pointer_leave. */
    struct wl_listener        element_pointer_leave_listener;
    /** Listener for @ref wlmtk_element_events_t::pointer_motion. */
    struct wl_listener        element_pointer_motion_listener;

    /** Preview of where a dragged window will snap to. NULL if none. */
    /**
     * The window that looks active. As the activated window -- except while a
     * compositor menu (not iconifiable) has the focus: Then still the window
     * that had it before, so opening a menu doesn't flash the window inactive.
     */
    wlmtk_window_t            *visually_active_window_ptr;
    wlmtk_rectangle_t         *snap_preview_ptr;
    /** Geometry info box shown while moving or resizing. NULL if hidden. */
    wlmtk_buffer_t            *geometry_ptr;
    /** Edges the dragged window will snap to, on release. */
    uint32_t                  snap_edges;
    /** Whether the dragged window will be maximized, on release. */
    bool                      snap_maximize;

    // Elements below not owned by wlmtk_workspace_t.
    /** Output layout. */
    struct wlr_output_layout *wlr_output_layout_ptr;
};

static void _wlmtk_workspace_element_destroy(wlmtk_element_t *element_ptr);
static void _wlmtk_workspace_element_get_dimensions(
    wlmtk_element_t *element_ptr,
    int *left_ptr,
    int *top_ptr,
    int *right_ptr,
    int *bottom_ptr);
static bool _wlmtk_workspace_element_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr);

static void _wlmtk_workspace_handle_output_layout_change(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmtk_workspace_handle_element_pointer_leave(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmtk_workspace_handle_element_pointer_motion(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmtk_window_reposition_window(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);
static bool _wlmtk_workspace_window_overlaps(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr);
static void _wlmtk_workspace_place_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr);

static wlmtk_window_t *_wlmtk_workspace_topmost_shown_window(
    wlmtk_workspace_t *workspace_ptr);
static void _wlmtk_workspace_emit_minimize_changed(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr);
static void _wlmtk_workspace_minimize_animation_done(
    wlmtk_element_t *element_ptr,
    void *ud_ptr);
static void _wlmtk_workspace_show_animation_done(
    wlmtk_element_t *element_ptr,
    void *ud_ptr);
static double _wlmtk_workspace_target_opacity(wlmtk_window_t *window_ptr);
static bool _wlmtk_workspace_skip_cycling(wlmtk_window_t *window_ptr);

static void _wlmtk_workspace_show_geometry(
    wlmtk_workspace_t *workspace_ptr,
    const char *text_ptr);
static bool pfsm_move_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_move_motion(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_resize_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_resize_motion(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_reset(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static bool pfsm_move_release(wlmtk_fsm_t *fsm_ptr, void *ud_ptr);
static void _wlmtk_workspace_set_snap_preview(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr,
    uint32_t edges,
    bool maximize);

/* == Data ================================================================= */

/** States of the pointer FSM. */
typedef enum {
    PFSMS_PASSTHROUGH,
    PFSMS_MOVE,
    PFSMS_RESIZE
} pointer_state_t;

/** Events for the pointer FSM. */
typedef enum {
    PFSME_BEGIN_MOVE,
    PFSME_BEGIN_RESIZE,
    PFSME_RELEASED,
    PFSME_MOTION,
    PFSME_RESET,
} pointer_state_event_t;

/** Extensions to the workspace's super element's virtual methods. */
const wlmtk_element_vmt_t     workspace_element_vmt = {
    .destroy = _wlmtk_workspace_element_destroy,
    .get_dimensions = _wlmtk_workspace_element_get_dimensions,
    .pointer_button = _wlmtk_workspace_element_pointer_button,
};

/** Finite state machine definition for pointer events. */
static const wlmtk_fsm_transition_t pfsm_transitions[] = {
    { PFSMS_PASSTHROUGH, PFSME_BEGIN_MOVE, PFSMS_MOVE, pfsm_move_begin },
    { PFSMS_MOVE, PFSME_MOTION, PFSMS_MOVE, pfsm_move_motion },
    { PFSMS_MOVE, PFSME_RELEASED, PFSMS_PASSTHROUGH, pfsm_move_release },
    { PFSMS_MOVE, PFSME_RESET, PFSMS_PASSTHROUGH, pfsm_reset },
    { PFSMS_PASSTHROUGH, PFSME_BEGIN_RESIZE, PFSMS_RESIZE, pfsm_resize_begin },
    { PFSMS_RESIZE, PFSME_MOTION, PFSMS_RESIZE, pfsm_resize_motion },
    { PFSMS_RESIZE, PFSME_RELEASED, PFSMS_PASSTHROUGH, pfsm_reset },
    { PFSMS_RESIZE, PFSME_RESET, PFSMS_PASSTHROUGH, pfsm_reset },
    WLMTK_FSM_TRANSITION_SENTINEL,
};

/** For window placement: Pixel distance between each stacked position. */
static const int _wlmtk_workspace_placement_step = 24;

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmtk_workspace_t *wlmtk_workspace_create(
    struct wlr_output_layout *wlr_output_layout_ptr,
    const char *name_ptr,
    const struct wlmtk_tile_style *tile_style_ptr)
{
    wlmtk_workspace_t *workspace_ptr =
        logged_calloc(1, sizeof(wlmtk_workspace_t));
    if (NULL == workspace_ptr) return NULL;
    workspace_ptr->wlr_output_layout_ptr = wlr_output_layout_ptr;
    workspace_ptr->tile_style = *tile_style_ptr;
    workspace_ptr->name_ptr = logged_strdup(name_ptr);
    if (NULL == workspace_ptr->name_ptr) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }

    if (!wlmtk_container_init(&workspace_ptr->super_container)) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    workspace_ptr->orig_super_element_vmt = wlmtk_element_extend(
        &workspace_ptr->super_container.super_element,
        &workspace_element_vmt);
    wlmtk_util_connect_listener_signal(
        &workspace_ptr->super_container.super_element.events.pointer_leave,
        &workspace_ptr->element_pointer_leave_listener,
        _wlmtk_workspace_handle_element_pointer_leave);
    wlmtk_util_connect_listener_signal(
        &workspace_ptr->super_container.super_element.events.pointer_motion,
        &workspace_ptr->element_pointer_motion_listener,
        _wlmtk_workspace_handle_element_pointer_motion);

    if (!wlmtk_container_init(&workspace_ptr->window_container)) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        &workspace_ptr->window_container.super_element,
        true);
    wlmtk_container_add_element(
        &workspace_ptr->super_container,
        &workspace_ptr->window_container.super_element);

    if (!wlmtk_container_init(&workspace_ptr->fullscreen_container)) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        &workspace_ptr->fullscreen_container.super_element,
        true);
    wlmtk_container_add_element(
        &workspace_ptr->super_container,
        &workspace_ptr->fullscreen_container.super_element);

    workspace_ptr->background_layer_ptr = wlmtk_layer_create(
        wlr_output_layout_ptr);
    if (NULL == workspace_ptr->background_layer_ptr) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_layer_element(workspace_ptr->background_layer_ptr),
        true);
    wlmtk_container_add_element_atop(
        &workspace_ptr->super_container,
        NULL,
        wlmtk_layer_element(workspace_ptr->background_layer_ptr));
    wlmtk_layer_set_workspace(
        workspace_ptr->background_layer_ptr,
        workspace_ptr);

    workspace_ptr->bottom_layer_ptr = wlmtk_layer_create(
        wlr_output_layout_ptr);
    if (NULL == workspace_ptr->bottom_layer_ptr) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_layer_element(workspace_ptr->bottom_layer_ptr),
        true);
    wlmtk_container_add_element_atop(
        &workspace_ptr->super_container,
        wlmtk_layer_element(workspace_ptr->background_layer_ptr),
        wlmtk_layer_element(workspace_ptr->bottom_layer_ptr));
    wlmtk_layer_set_workspace(workspace_ptr->bottom_layer_ptr, workspace_ptr);

    workspace_ptr->top_layer_ptr = wlmtk_layer_create(
        wlr_output_layout_ptr);
    if (NULL == workspace_ptr->top_layer_ptr) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_layer_element(workspace_ptr->top_layer_ptr),
        true);
    wlmtk_container_add_element_atop(
        &workspace_ptr->super_container,
        &workspace_ptr->window_container.super_element,
        wlmtk_layer_element(workspace_ptr->top_layer_ptr));
    wlmtk_layer_set_workspace(workspace_ptr->top_layer_ptr, workspace_ptr);

    workspace_ptr->overlay_layer_ptr = wlmtk_layer_create(
        wlr_output_layout_ptr);
    if (NULL == workspace_ptr->overlay_layer_ptr) {
        wlmtk_workspace_destroy(workspace_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_layer_element(workspace_ptr->overlay_layer_ptr),
        true);
    wlmtk_container_add_element_atop(
        &workspace_ptr->super_container,
        wlmtk_layer_element(workspace_ptr->top_layer_ptr),
        wlmtk_layer_element(workspace_ptr->overlay_layer_ptr));
    wlmtk_layer_set_workspace(workspace_ptr->overlay_layer_ptr, workspace_ptr);

    wlmtk_fsm_init(&workspace_ptr->fsm, pfsm_transitions, PFSMS_PASSTHROUGH);

    wlmtk_util_connect_listener_signal(
        &workspace_ptr->wlr_output_layout_ptr->events.change,
        &workspace_ptr->output_layout_change_listener,
        _wlmtk_workspace_handle_output_layout_change);
    _wlmtk_workspace_handle_output_layout_change(
        &workspace_ptr->output_layout_change_listener,
        workspace_ptr->wlr_output_layout_ptr);

    return workspace_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_destroy(wlmtk_workspace_t *workspace_ptr)
{
    wlmtk_behavior_cancel_raise(workspace_ptr);
    _wlmtk_workspace_set_snap_preview(workspace_ptr, NULL, 0, false);
    workspace_ptr->grabbed_window_ptr = NULL;
    _wlmtk_workspace_show_geometry(workspace_ptr, NULL);
    wlmtk_util_disconnect_listener(
        &workspace_ptr->output_layout_change_listener);

    if (NULL != workspace_ptr->overlay_layer_ptr) {
        wlmtk_layer_set_workspace(workspace_ptr->overlay_layer_ptr, NULL);
        wlmtk_container_remove_element(
            &workspace_ptr->super_container,
            wlmtk_layer_element(workspace_ptr->overlay_layer_ptr));
        wlmtk_layer_destroy(workspace_ptr->overlay_layer_ptr);
        workspace_ptr->overlay_layer_ptr = NULL;
    }
    if (NULL != workspace_ptr->top_layer_ptr) {
        wlmtk_layer_set_workspace(workspace_ptr->top_layer_ptr, NULL);
        wlmtk_container_remove_element(
            &workspace_ptr->super_container,
            wlmtk_layer_element(workspace_ptr->top_layer_ptr));
        wlmtk_layer_destroy(workspace_ptr->top_layer_ptr);
        workspace_ptr->top_layer_ptr = NULL;
    }
    if (NULL != workspace_ptr->bottom_layer_ptr) {
        wlmtk_layer_set_workspace(workspace_ptr->bottom_layer_ptr, NULL);
        wlmtk_container_remove_element(
            &workspace_ptr->super_container,
            wlmtk_layer_element(workspace_ptr->bottom_layer_ptr));
        wlmtk_layer_destroy(workspace_ptr->bottom_layer_ptr);
        workspace_ptr->bottom_layer_ptr = NULL;
    }
    if (NULL != workspace_ptr->background_layer_ptr) {
        wlmtk_layer_set_workspace(workspace_ptr->background_layer_ptr, NULL);
        wlmtk_container_remove_element(
            &workspace_ptr->super_container,
            wlmtk_layer_element(workspace_ptr->background_layer_ptr));
        wlmtk_layer_destroy(workspace_ptr->background_layer_ptr);
        workspace_ptr->background_layer_ptr = NULL;
    }

    if (NULL != workspace_ptr->fullscreen_container.super_element.parent_container_ptr) {
        wlmtk_container_remove_element(
            &workspace_ptr->super_container,
            &workspace_ptr->fullscreen_container.super_element);
    }
    wlmtk_util_disconnect_listener(
        &workspace_ptr->element_pointer_leave_listener);
    wlmtk_util_disconnect_listener(
        &workspace_ptr->element_pointer_motion_listener);
    wlmtk_container_fini(&workspace_ptr->fullscreen_container);

    if (NULL != workspace_ptr->window_container.super_element.parent_container_ptr) {
        wlmtk_container_remove_element(
            &workspace_ptr->super_container,
            &workspace_ptr->window_container.super_element);
    }
    wlmtk_container_fini(&workspace_ptr->window_container);

    wlmtk_container_fini(&workspace_ptr->super_container);

    if (NULL != workspace_ptr->name_ptr) {
        free(workspace_ptr->name_ptr);
        workspace_ptr->name_ptr = NULL;
    }
    free(workspace_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_set_details(
    wlmtk_workspace_t *workspace_ptr,
    int index)
{
    workspace_ptr->index = index;
}

/* ------------------------------------------------------------------------- */
bool wlmtk_workspace_set_name(
    wlmtk_workspace_t *workspace_ptr,
    const char *name_ptr)
{
    char *new_name_ptr = logged_strdup(name_ptr);
    if (NULL == new_name_ptr) return false;
    free(workspace_ptr->name_ptr);
    workspace_ptr->name_ptr = new_name_ptr;
    return true;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_get_details(
    wlmtk_workspace_t *workspace_ptr,
    const char **name_ptr_ptr,
    int *index_ptr)
{
    *index_ptr = workspace_ptr->index;
    *name_ptr_ptr = workspace_ptr->name_ptr;
}

/* ------------------------------------------------------------------------- */
struct wlr_box wlmtk_workspace_get_maximize_extents(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr)
{
    struct wlr_box extents = {};

    // No output provided. Pick the primary (first one in layout).
    if (NULL == wlr_output_ptr) {
        if (wl_list_empty(&workspace_ptr->wlr_output_layout_ptr->outputs)) {
            return extents;
        }

        struct wlr_output_layout_output *wol_output_ptr = BS_CONTAINER_OF(
            workspace_ptr->wlr_output_layout_ptr->outputs.next,
            struct wlr_output_layout_output,
            link);
        wlr_output_ptr = wol_output_ptr->output;
    }

    wlr_output_layout_get_box(
        workspace_ptr->wlr_output_layout_ptr,
        wlr_output_ptr,
        &extents);

    if (!wlr_box_empty(&extents)) {
        // Keep clear of exclusive zones of panels (eg. a bar) in any layer.
        // And of panes above the windows (eg. the dock, the tray): Windows
        // may cover those below them.
        wlmtk_layer_t *layers[] = {
            workspace_ptr->background_layer_ptr, workspace_ptr->bottom_layer_ptr,
            workspace_ptr->top_layer_ptr, workspace_ptr->overlay_layer_ptr };
        for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); ++i) {
            struct wlr_box usable;
            bool above = layers[i] == workspace_ptr->top_layer_ptr ||
                layers[i] == workspace_ptr->overlay_layer_ptr;
            if (NULL == layers[i] ||
                !(above
                  ? wlmtk_layer_get_clear_area(layers[i], wlr_output_ptr, &usable)
                  : wlmtk_layer_get_usable_area(layers[i], wlr_output_ptr, &usable))) {
                continue;
            }
            struct wlr_box intersection;
            if (wlr_box_intersection(&intersection, &extents, &usable)) {
                extents = intersection;
            }
        }
    }
    return extents;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_confine_within(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    // Only act if the window belongs to this workspace.
    if (workspace_ptr != wlmtk_window_get_workspace(window_ptr)) return;

    struct wlr_box box = {
        .x = workspace_ptr->x1,
        .y = workspace_ptr->y1,
        .width = workspace_ptr->x2 - workspace_ptr->x1,
        .height = workspace_ptr->y2 - workspace_ptr->y1 };

    struct wlr_box elem_box = wlmtk_element_get_dimensions_box(
        wlmtk_window_element(window_ptr));
    int x, y;
    wlmtk_element_get_position(wlmtk_window_element(window_ptr), &x, &y);

    int max_x = x - elem_box.x + elem_box.width;
    if (max_x > box.width) x -= max_x - box.width;

    int max_y = y - elem_box.y + elem_box.height;
    if (max_y > box.height) y -= max_y - box.height;

    if (x < box.x) x = box.x;
    if (y < box.y) y = box.y;

    wlmtk_workspace_set_window_position(workspace_ptr, window_ptr, x, y);
}

/* ------------------------------------------------------------------------- */
struct wlr_output_layout *wlmtk_workspace_get_wlr_output_layout(
    wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->wlr_output_layout_ptr;
}

/* ------------------------------------------------------------------------- */
struct wlr_box wlmtk_workspace_get_fullscreen_extents(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr)
{
    struct wlr_box extents = {};

    // No output provided. Pick the primary (first one in layout).
    if (NULL == wlr_output_ptr) {
        if (wl_list_empty(&workspace_ptr->wlr_output_layout_ptr->outputs)) {
            return extents;
        }

        struct wlr_output_layout_output *wol_output_ptr = BS_CONTAINER_OF(
            workspace_ptr->wlr_output_layout_ptr->outputs.next,
            struct wlr_output_layout_output,
            link);
        wlr_output_ptr = wol_output_ptr->output;
    }

    wlr_output_layout_get_box(
        workspace_ptr->wlr_output_layout_ptr,
        wlr_output_ptr,
        &extents);
    return extents;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_enable(wlmtk_workspace_t *workspace_ptr, bool enabled)
{
    if (workspace_ptr->enabled == enabled) return;

    workspace_ptr->enabled = enabled;
    if (!enabled) {
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
    } else {
        wlmtk_workspace_activate_window(
            workspace_ptr,
            workspace_ptr->formerly_activated_window_ptr);
    }
}

/* ------------------------------------------------------------------------- */
bool wlmtk_workspace_enabled(wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->enabled;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_map_window(wlmtk_workspace_t *workspace_ptr,
                                wlmtk_window_t *window_ptr)
{
    BS_ASSERT(NULL == wlmtk_window_get_workspace(window_ptr));

    _wlmtk_workspace_place_window(workspace_ptr, window_ptr);

    wlmtk_element_set_visible(wlmtk_window_element(window_ptr), true);
    wlmtk_container_add_element(
        &workspace_ptr->window_container,
        wlmtk_window_element(window_ptr));
    bs_dllist_push_front(&workspace_ptr->windows,
                         wlmtk_dlnode_from_window(window_ptr));
    wlmtk_window_set_workspace(window_ptr, workspace_ptr);
    wlmtk_workspace_restack(workspace_ptr);
    wlmtk_workspace_activate_window(workspace_ptr, window_ptr);
    if (wlmtk_effects_get()->animate_map) {
        wlmtk_effects_animate(
            wlmtk_window_element(window_ptr),
            0.0, _wlmtk_workspace_target_opacity(window_ptr), 12, 0,
            _wlmtk_workspace_show_animation_done, NULL);
    } else {
        wlmtk_window_apply_effects_opacity(window_ptr);
    }

    if (NULL != workspace_ptr->root_ptr) {
        wl_signal_emit(
            &wlmtk_root_events(workspace_ptr->root_ptr)->window_mapped,
            window_ptr);
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_unmap_window(wlmtk_workspace_t *workspace_ptr,
                                   wlmtk_window_t *window_ptr)
{
    bool need_activation = false;

    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    wlmtk_effects_cancel(wlmtk_window_element(window_ptr));

    if (workspace_ptr->grabbed_window_ptr == window_ptr) {
        wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RESET, NULL);
        BS_ASSERT(NULL == workspace_ptr->grabbed_window_ptr);
    }

    if (workspace_ptr->activated_window_ptr == window_ptr) {
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
        need_activation = true;
    }
    if (workspace_ptr->formerly_activated_window_ptr == window_ptr) {
        workspace_ptr->formerly_activated_window_ptr = NULL;
        need_activation = true;
    }
    if (workspace_ptr->visually_active_window_ptr == window_ptr) {
        workspace_ptr->visually_active_window_ptr = NULL;
    }

    wlmtk_element_set_visible(wlmtk_window_element(window_ptr), false);
    if (wlmtk_window_is_minimized(window_ptr)) {
        wlmtk_window_set_minimized(window_ptr, false);
        _wlmtk_workspace_emit_minimize_changed(workspace_ptr, window_ptr);
    }

    if (wlmtk_window_is_fullscreen(window_ptr)) {
        wlmtk_container_remove_element(
            &workspace_ptr->fullscreen_container,
            wlmtk_window_element(window_ptr));
    } else {
        wlmtk_container_remove_element(
            &workspace_ptr->window_container,
            wlmtk_window_element(window_ptr));
    }
    bs_dllist_remove(&workspace_ptr->windows,
                     wlmtk_dlnode_from_window(window_ptr));
    wlmtk_window_set_workspace(window_ptr, NULL);
    if (NULL != workspace_ptr->root_ptr) {
        wl_signal_emit(
            &wlmtk_root_events(workspace_ptr->root_ptr)->window_unmapped,
            window_ptr);
    }

    if (need_activation) {
        // FIXME: What about raising?
        wlmtk_window_t *next_ptr = _wlmtk_workspace_topmost_shown_window(
            workspace_ptr);
        if (NULL != next_ptr) {
            wlmtk_workspace_activate_window(workspace_ptr, next_ptr);
        }
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_minimize_window(wlmtk_workspace_t *workspace_ptr,
                                      wlmtk_window_t *window_ptr)
{
    if (workspace_ptr != wlmtk_window_get_workspace(window_ptr) ||
        wlmtk_window_is_minimized(window_ptr)) return;

    if (workspace_ptr->grabbed_window_ptr == window_ptr) {
        wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RESET, NULL);
    }

    bool need_activation = false;
    if (workspace_ptr->activated_window_ptr == window_ptr) {
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
        need_activation = true;
    }
    // Don't re-activate a minimized window when the workspace is re-enabled.
    if (workspace_ptr->formerly_activated_window_ptr == window_ptr) {
        workspace_ptr->formerly_activated_window_ptr = NULL;
    }

    wlmtk_window_set_minimized(window_ptr, true);
    // Fade and slide down toward the icon area; hidden when done.
    if (!wlmtk_effects_get()->animate_minimize ||
        !wlmtk_effects_animate(
            wlmtk_window_element(window_ptr),
            _wlmtk_workspace_target_opacity(window_ptr), 0.0, 0, 80,
            _wlmtk_workspace_minimize_animation_done, NULL)) {
        wlmtk_element_set_visible(wlmtk_window_element(window_ptr), false);
    }
    _wlmtk_workspace_emit_minimize_changed(workspace_ptr, window_ptr);

    if (need_activation) {
        wlmtk_window_t *next_ptr = _wlmtk_workspace_topmost_shown_window(
            workspace_ptr);
        if (NULL != next_ptr) {
            wlmtk_workspace_activate_window(workspace_ptr, next_ptr);
        }
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_restore_window(wlmtk_workspace_t *workspace_ptr,
                                     wlmtk_window_t *window_ptr)
{
    if (workspace_ptr != wlmtk_window_get_workspace(window_ptr) ||
        !wlmtk_window_is_minimized(window_ptr)) return;

    wlmtk_window_set_minimized(window_ptr, false);
    bool was_hidden = !wlmtk_window_element(window_ptr)->visible;
    wlmtk_effects_cancel(wlmtk_window_element(window_ptr));
    wlmtk_element_set_visible(wlmtk_window_element(window_ptr), true);
    wlmtk_workspace_raise_window(workspace_ptr, window_ptr);
    _wlmtk_workspace_emit_minimize_changed(workspace_ptr, window_ptr);
    wlmtk_workspace_activate_window(workspace_ptr, window_ptr);
    if (wlmtk_effects_get()->animate_minimize) {
        wlmtk_effects_animate(
            wlmtk_window_element(window_ptr),
            was_hidden ? 0.0 : 0.5, _wlmtk_workspace_target_opacity(window_ptr),
            was_hidden ? 80 : 20, 0,
            _wlmtk_workspace_show_animation_done, NULL);
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_set_window_position(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr,
    int x,
    int y)
{
    if (workspace_ptr != wlmtk_window_get_workspace(window_ptr)) return;
    wlmtk_element_set_position(wlmtk_window_element(window_ptr), x, y);
    wlmtk_window_position_changed(window_ptr);
}

/* ------------------------------------------------------------------------- */
wlmtk_layer_t *wlmtk_workspace_get_layer(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_workspace_layer_t layer)
{
    wlmtk_layer_t *layer_ptr = NULL;
    switch (layer) {
    case WLMTK_WORKSPACE_LAYER_BACKGROUND:
        layer_ptr = workspace_ptr->background_layer_ptr;
        break;
    case WLMTK_WORKSPACE_LAYER_BOTTOM:
        layer_ptr = workspace_ptr->bottom_layer_ptr;
        break;
    case WLMTK_WORKSPACE_LAYER_TOP:
        layer_ptr = workspace_ptr->top_layer_ptr;
        break;
    case WLMTK_WORKSPACE_LAYER_OVERLAY:
        layer_ptr = workspace_ptr->overlay_layer_ptr;
        break;
    default:
        break;
    }

    return layer_ptr;
}

/* ------------------------------------------------------------------------- */
bs_dllist_t *wlmtk_workspace_get_windows_dllist(
    wlmtk_workspace_t *workspace_ptr)
{
    return &workspace_ptr->windows;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_window_to_fullscreen(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr,
    bool fullscreen)
{
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    BS_ASSERT(fullscreen == wlmtk_window_is_fullscreen(window_ptr));

    if (fullscreen) {
        BS_ASSERT(
            bs_dllist_contains(
                &workspace_ptr->window_container.elements,
                wlmtk_dlnode_from_element(wlmtk_window_element(window_ptr))));

        // TODO(kaeser@gubbe.ch): Add a method to just reparent an element. The
        // current implementation will destroy, then re-create each of the
        // scene nodes.
        wlmtk_container_remove_element(
            &workspace_ptr->window_container,
            wlmtk_window_element(window_ptr));
        wlmtk_container_add_element(
            &workspace_ptr->fullscreen_container,
            wlmtk_window_element(window_ptr));
        // TODO(kaeser@gubbe.ch): Removing the element appears to not reset
        // the keyboard focus, hence the unset/set combo. Debug & fix this.
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
        wlmtk_workspace_activate_window(workspace_ptr, window_ptr);

    } else {
        BS_ASSERT(
            bs_dllist_contains(
                &workspace_ptr->fullscreen_container.elements,
                wlmtk_dlnode_from_element(wlmtk_window_element(window_ptr))));

        wlmtk_container_remove_element(
            &workspace_ptr->fullscreen_container,
            wlmtk_window_element(window_ptr));
        wlmtk_container_add_element(
            &workspace_ptr->window_container,
            wlmtk_window_element(window_ptr));
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
        wlmtk_workspace_activate_window(workspace_ptr, window_ptr);

        // The un-fullscreened window will come on top of the container. Also
        // reflect that in @ref wlmtk_workspace_t::windows.
        bs_dllist_remove(&workspace_ptr->windows,
                         wlmtk_dlnode_from_window(window_ptr));
        bs_dllist_push_front(&workspace_ptr->windows,
                             wlmtk_dlnode_from_window(window_ptr));
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_begin_window_move(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    BS_ASSERT(NULL != workspace_ptr);
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_BEGIN_MOVE, window_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_begin_window_resize(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr,
    uint32_t edges)
{
    BS_ASSERT(NULL != workspace_ptr);
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    workspace_ptr->resize_edges = edges;
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_BEGIN_RESIZE, window_ptr);
}

/* ------------------------------------------------------------------------- */
/** Acticates `window_ptr`. Will de-activate an earlier window. */
void wlmtk_workspace_activate_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    // A window that never takes focus: Leave the focus where it is.
    if (NULL != window_ptr &&
        (wlmtk_window_get_attributes(window_ptr) & WLMTK_WINDOW_ATTR_NO_FOCUS)) {
        return;
    }
    // Activating a minimized window (eg. from the task list) restores it.
    if (NULL != window_ptr && wlmtk_window_is_minimized(window_ptr)) {
        wlmtk_workspace_restore_window(workspace_ptr, window_ptr);
        return;
    }

    // Already active: Only make sure it has the keyboard focus. (A click on
    // it must give it back, if eg. a launcher had taken the focus.)
    if (workspace_ptr->activated_window_ptr == window_ptr) {
        if (NULL != window_ptr) wlmtk_window_refocus(window_ptr);
        return;
    }

    // Which window looks active: Not changed by compositor menus taking (or
    // giving back) the focus.
    wlmtk_window_t *old_visual_ptr = workspace_ptr->visually_active_window_ptr;
    bool to_menu = NULL != window_ptr && !wlmtk_window_is_iconifiable(window_ptr);
    bool from_menu = NULL == window_ptr &&
        NULL != workspace_ptr->activated_window_ptr &&
        !wlmtk_window_is_iconifiable(workspace_ptr->activated_window_ptr);
    if (!to_menu && !from_menu) {
        workspace_ptr->visually_active_window_ptr = window_ptr;
    }

    if (NULL != workspace_ptr->activated_window_ptr) {
        wlmtk_window_t *w_ptr = workspace_ptr->activated_window_ptr;
        workspace_ptr->formerly_activated_window_ptr =
            workspace_ptr->activated_window_ptr;
        workspace_ptr->activated_window_ptr = NULL;
        wlmtk_window_set_activated(w_ptr, false);
    }

    if (NULL != window_ptr) {
        if (workspace_ptr->enabled) {
            workspace_ptr->activated_window_ptr = window_ptr;
            wlmtk_window_set_activated(window_ptr, true);
        }
        workspace_ptr->formerly_activated_window_ptr = window_ptr;
    }

    // The window that looked active, but wasn't activated (a menu was):
    // Now it looks inactive.
    if (NULL != old_visual_ptr &&
        old_visual_ptr != workspace_ptr->visually_active_window_ptr &&
        old_visual_ptr != window_ptr &&
        wlmtk_window_get_workspace(old_visual_ptr) == workspace_ptr) {
        wlmtk_window_refresh_look(old_visual_ptr);
    }
}

/* ------------------------------------------------------------------------- */
wlmtk_window_t *wlmtk_workspace_get_visually_active_window(
    wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->visually_active_window_ptr;
}

/* ------------------------------------------------------------------------- */
wlmtk_window_t *wlmtk_workspace_get_activated_window(
    wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->activated_window_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_activate_previous_window(
    wlmtk_workspace_t *workspace_ptr)
{
    bs_dllist_node_t *dlnode_ptr = NULL;
    if (NULL != workspace_ptr->activated_window_ptr) {
        dlnode_ptr = wlmtk_dlnode_from_window(
            workspace_ptr->activated_window_ptr);
        dlnode_ptr = dlnode_ptr->prev_ptr;
    }
    if (NULL == dlnode_ptr) {
        dlnode_ptr = workspace_ptr->windows.tail_ptr;
    }
    // Skip minimized windows: Cycling must not restore them on the way.
    for (size_t n = bs_dllist_size(&workspace_ptr->windows);
         NULL != dlnode_ptr && 0 < n &&
             _wlmtk_workspace_skip_cycling(wlmtk_window_from_dlnode(dlnode_ptr));
         --n) {
        dlnode_ptr = dlnode_ptr->prev_ptr;
        if (NULL == dlnode_ptr) dlnode_ptr = workspace_ptr->windows.tail_ptr;
    }
    if (NULL != dlnode_ptr &&
        _wlmtk_workspace_skip_cycling(wlmtk_window_from_dlnode(dlnode_ptr))) {
        return;
    }

    if (NULL == dlnode_ptr) return;

    wlmtk_workspace_activate_window(
        workspace_ptr, wlmtk_window_from_dlnode(dlnode_ptr));
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_activate_window_in_order(
    wlmtk_workspace_t *workspace_ptr,
    bool forward)
{
    wlmtk_window_t *active_ptr = workspace_ptr->activated_window_ptr;
    uint64_t current = (NULL != active_ptr) ?
        wlmtk_window_get_serial(active_ptr) : 0;
    // The window with the closest serial after (before) the current one;
    // else wrap around to the first (last).
    wlmtk_window_t *best_ptr = NULL, *wrap_ptr = NULL;
    for (bs_dllist_node_t *dlnode_ptr = workspace_ptr->windows.head_ptr;
         NULL != dlnode_ptr;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        wlmtk_window_t *w = wlmtk_window_from_dlnode(dlnode_ptr);
        if (_wlmtk_workspace_skip_cycling(w) || w == active_ptr) continue;
        uint64_t s = wlmtk_window_get_serial(w);
        bool after = forward ? s > current : s < current;
        if (after && (NULL == best_ptr ||
                      (forward ? s < wlmtk_window_get_serial(best_ptr) :
                       s > wlmtk_window_get_serial(best_ptr)))) {
            best_ptr = w;
        }
        if (NULL == wrap_ptr ||
            (forward ? s < wlmtk_window_get_serial(wrap_ptr) :
             s > wlmtk_window_get_serial(wrap_ptr))) {
            wrap_ptr = w;
        }
    }
    wlmtk_window_t *target_ptr = (NULL != best_ptr) ? best_ptr : wrap_ptr;
    if (NULL != target_ptr) {
        wlmtk_workspace_activate_window(workspace_ptr, target_ptr);
    }
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_activate_next_window(
    wlmtk_workspace_t *workspace_ptr)
{
    bs_dllist_node_t *dlnode_ptr = NULL;
    if (NULL != workspace_ptr->activated_window_ptr) {
        dlnode_ptr = wlmtk_dlnode_from_window(
            workspace_ptr->activated_window_ptr);
        dlnode_ptr = dlnode_ptr->next_ptr;
    }
    if (NULL == dlnode_ptr) {
        dlnode_ptr = workspace_ptr->windows.head_ptr;
    }
    // Skip minimized windows: Cycling must not restore them on the way.
    for (size_t n = bs_dllist_size(&workspace_ptr->windows);
         NULL != dlnode_ptr && 0 < n &&
             _wlmtk_workspace_skip_cycling(wlmtk_window_from_dlnode(dlnode_ptr));
         --n) {
        dlnode_ptr = dlnode_ptr->next_ptr;
        if (NULL == dlnode_ptr) dlnode_ptr = workspace_ptr->windows.head_ptr;
    }
    if (NULL != dlnode_ptr &&
        _wlmtk_workspace_skip_cycling(wlmtk_window_from_dlnode(dlnode_ptr))) {
        return;
    }

    if (NULL == dlnode_ptr) return;

    wlmtk_workspace_activate_window(
        workspace_ptr, wlmtk_window_from_dlnode(dlnode_ptr));
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_raise_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    bs_dllist_remove(&workspace_ptr->windows,
                     wlmtk_dlnode_from_window(window_ptr));
    bs_dllist_push_front(&workspace_ptr->windows,
                         wlmtk_dlnode_from_window(window_ptr));
    // Fullscreen windows (eg. a video) live in the fullscreen container.
    wlmtk_container_raise_element_to_top(
        wlmtk_window_is_fullscreen(window_ptr) ?
        &workspace_ptr->fullscreen_container :
        &workspace_ptr->window_container,
        wlmtk_window_element(window_ptr));
    wlmtk_workspace_restack(workspace_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_lower_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    BS_ASSERT(workspace_ptr == wlmtk_window_get_workspace(window_ptr));
    if (wlmtk_window_is_fullscreen(window_ptr)) return;
    bs_dllist_remove(&workspace_ptr->windows,
                     wlmtk_dlnode_from_window(window_ptr));
    bs_dllist_push_back(&workspace_ptr->windows,
                        wlmtk_dlnode_from_window(window_ptr));
    wlmtk_container_lower_element_to_bottom(
        &workspace_ptr->window_container,
        wlmtk_window_element(window_ptr));
    wlmtk_workspace_restack(workspace_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_restack(wlmtk_workspace_t *workspace_ptr)
{
    wlmtk_container_t *c_ptr = &workspace_ptr->window_container;
    size_t n = bs_dllist_size(&c_ptr->elements);
    if (2 > n) return;
    wlmtk_element_t **elements_ptr = logged_calloc(n, sizeof(*elements_ptr));
    if (NULL == elements_ptr) return;
    size_t i = 0;
    for (bs_dllist_node_t *dlnode_ptr = c_ptr->elements.head_ptr;
         NULL != dlnode_ptr && i < n;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        elements_ptr[i++] = wlmtk_element_from_dlnode(dlnode_ptr);
    }
    // Keep-at-bottom windows to the bottom, top-most first: Keeps their order.
    for (size_t j = 0; j < i; ++j) {
        if (wlmtk_window_is_keep_at_bottom(
                wlmtk_window_from_element(elements_ptr[j]))) {
            wlmtk_container_lower_element_to_bottom(c_ptr, elements_ptr[j]);
        }
    }
    // Keep-on-top windows to the top, bottom-most first: Keeps their order.
    for (size_t j = i; j > 0; --j) {
        if (wlmtk_window_is_keep_on_top(
                wlmtk_window_from_element(elements_ptr[j - 1]))) {
            wlmtk_container_raise_element_to_top(c_ptr, elements_ptr[j - 1]);
        }
    }
    free(elements_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_transfer_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    wlmtk_workspace_t *from_ptr = wlmtk_window_get_workspace(window_ptr);
    if (NULL == from_ptr || from_ptr == workspace_ptr ||
        wlmtk_window_is_fullscreen(window_ptr)) return;

    if (from_ptr->grabbed_window_ptr == window_ptr) {
        wlmtk_fsm_event(&from_ptr->fsm, PFSME_RESET, NULL);
    }
    if (from_ptr->activated_window_ptr == window_ptr) {
        wlmtk_workspace_activate_window(from_ptr, NULL);
    }
    if (from_ptr->formerly_activated_window_ptr == window_ptr) {
        from_ptr->formerly_activated_window_ptr = NULL;
    }
    wlmtk_container_remove_element(&from_ptr->window_container,
                                   wlmtk_window_element(window_ptr));
    bs_dllist_remove(&from_ptr->windows, wlmtk_dlnode_from_window(window_ptr));

    wlmtk_container_add_element(&workspace_ptr->window_container,
                                wlmtk_window_element(window_ptr));
    bs_dllist_push_front(&workspace_ptr->windows,
                         wlmtk_dlnode_from_window(window_ptr));
    wlmtk_window_set_workspace(window_ptr, workspace_ptr);
    wlmtk_workspace_restack(workspace_ptr);
}

/* ------------------------------------------------------------------------- */
struct wlr_box wlmtk_workspace_get_tile_extents(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr,
    uint32_t edges)
{
    struct wlr_box box = wlmtk_workspace_get_maximize_extents(
        workspace_ptr, wlr_output_ptr);
    if (edges & WLR_EDGE_LEFT) {
        box.width /= 2;
    } else if (edges & WLR_EDGE_RIGHT) {
        box.x += box.width / 2;
        box.width -= box.width / 2;
    }
    if (edges & WLR_EDGE_TOP) {
        box.height /= 2;
    } else if (edges & WLR_EDGE_BOTTOM) {
        box.y += box.height / 2;
        box.height -= box.height / 2;
    }
    return box;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_center_window(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    if (wlmtk_window_is_fullscreen(window_ptr) ||
        wlmtk_window_is_maximized(window_ptr)) return;
    struct wlr_box extents = wlmtk_workspace_get_maximize_extents(
        workspace_ptr, wlmtk_window_get_wlr_output(window_ptr));
    struct wlr_box wbox = wlmtk_window_get_bounding_box(window_ptr);
    if (0 != wlmtk_window_get_tiled_edges(window_ptr)) {
        // Untiling resizes later (the client commits): Center by the size
        // it will have -- its own, plus the decoration.
        struct wlr_box content = wlmtk_window_get_size(window_ptr);
        struct wlr_box organic = wlmtk_window_get_organic_size(window_ptr);
        wbox.width += organic.width - content.width;
        wbox.height += organic.height - content.height;
        wlmtk_window_request_tiled(window_ptr, 0);
    }
    int x, y;
    wlmtk_element_get_position(wlmtk_window_element(window_ptr), &x, &y);
    // Bounding box may start off the element's origin (eg. borders).
    x = extents.x + (extents.width - wbox.width) / 2 + (x - wbox.x);
    y = extents.y + (extents.height - wbox.height) / 2 + (y - wbox.y);
    wlmtk_workspace_set_window_position(workspace_ptr, window_ptr, x, y);
}

/* ------------------------------------------------------------------------- */
wlmtk_element_t *wlmtk_workspace_element(wlmtk_workspace_t *workspace_ptr)
{
    return &workspace_ptr->super_container.super_element;
}

/* ------------------------------------------------------------------------- */
wlmtk_root_t *wlmtk_workspace_get_root(wlmtk_workspace_t *workspace_ptr)
{
    return workspace_ptr->root_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmtk_workspace_set_root(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_root_t *root_ptr)
{
    workspace_ptr->root_ptr = root_ptr;
}

/* ------------------------------------------------------------------------- */
bs_dllist_node_t *wlmtk_dlnode_from_workspace(
    wlmtk_workspace_t *workspace_ptr)
{
    return &workspace_ptr->dlnode;
}

/* ------------------------------------------------------------------------- */
wlmtk_workspace_t *wlmtk_workspace_from_dlnode(
    bs_dllist_node_t *dlnode_ptr)
{
    if (NULL == dlnode_ptr) return NULL;
    return BS_CONTAINER_OF(dlnode_ptr, wlmtk_workspace_t, dlnode);
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Minimize animation done: Hide the window (unless restored since). */
void _wlmtk_workspace_minimize_animation_done(
    wlmtk_element_t *element_ptr,
    __UNUSED__ void *ud_ptr)
{
    wlmtk_window_t *window_ptr = wlmtk_window_from_element(element_ptr);
    if (!wlmtk_window_is_minimized(window_ptr)) return;
    wlmtk_element_set_visible(element_ptr, false);
    // Base position again; full opacity for when it's restored.
    wlmtk_effects_apply_opacity(element_ptr, 1.0);
    wlmtk_window_apply_effects_opacity(window_ptr);
}

/* ------------------------------------------------------------------------- */
/** Map or restore animation done: Settle at the configured opacity. */
void _wlmtk_workspace_show_animation_done(
    wlmtk_element_t *element_ptr,
    __UNUSED__ void *ud_ptr)
{
    wlmtk_effects_apply_opacity(element_ptr, 1.0);
    wlmtk_window_apply_effects_opacity(wlmtk_window_from_element(element_ptr));
}

/* ------------------------------------------------------------------------- */
/** @return The opacity a window settles at, after showing animations. */
double _wlmtk_workspace_target_opacity(wlmtk_window_t *window_ptr)
{
    const wlmtk_effects_t *e = wlmtk_effects_get();
    return wlmtk_window_is_activated(window_ptr) ?
        e->active_opacity : e->inactive_opacity;
}

/* ------------------------------------------------------------------------- */
/** Window cycling skips minimized windows, and menus (not iconifiable). */
bool _wlmtk_workspace_skip_cycling(wlmtk_window_t *window_ptr)
{
    return wlmtk_window_is_minimized(window_ptr) ||
        !wlmtk_window_is_iconifiable(window_ptr) ||
        (wlmtk_window_get_attributes(window_ptr) &
         (WLMTK_WINDOW_ATTR_SKIP_SWITCHER | WLMTK_WINDOW_ATTR_NO_FOCUS));
}

/* ------------------------------------------------------------------------- */
/**
 * The topmost window that is shown: Not minimized, and visible. Closing or
 * minimizing the active window hands the activation to it; activating a
 * minimized window would restore it.
 */
wlmtk_window_t *_wlmtk_workspace_topmost_shown_window(
    wlmtk_workspace_t *workspace_ptr)
{
    for (bs_dllist_node_t *dlnode_ptr =
             workspace_ptr->window_container.elements.head_ptr;
         NULL != dlnode_ptr;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        wlmtk_element_t *element_ptr = wlmtk_element_from_dlnode(dlnode_ptr);
        wlmtk_window_t *window_ptr = wlmtk_window_from_element(element_ptr);
        // Minimized windows may still be visible, while animating.
        if (element_ptr->visible && !wlmtk_window_is_minimized(window_ptr)) {
            return window_ptr;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** Raises @ref wlmtk_root_events_t::window_minimize_changed, if rooted. */
void _wlmtk_workspace_emit_minimize_changed(
    wlmtk_workspace_t *workspace_ptr,
    wlmtk_window_t *window_ptr)
{
    if (NULL == workspace_ptr->root_ptr) return;
    wl_signal_emit(
        &wlmtk_root_events(workspace_ptr->root_ptr)->window_minimize_changed,
        window_ptr);
}

/* ------------------------------------------------------------------------- */
/** Virtual destructor, wraps to our dtor. */
void _wlmtk_workspace_element_destroy(wlmtk_element_t *element_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, super_container.super_element);
    wlmtk_workspace_destroy(workspace_ptr);
}

/* ------------------------------------------------------------------------- */
/** Returns the workspace area. */
void _wlmtk_workspace_element_get_dimensions(
    wlmtk_element_t *element_ptr,
    int *left_ptr,
    int *top_ptr,
    int *right_ptr,
    int *bottom_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, super_container.super_element);

    if (NULL != left_ptr) *left_ptr = workspace_ptr->x1;
    if (NULL != top_ptr) *top_ptr = workspace_ptr->y1;
    if (NULL != right_ptr) *right_ptr = workspace_ptr->x2;
    if (NULL != bottom_ptr) *bottom_ptr = workspace_ptr->y2;
}

/* ------------------------------------------------------------------------- */
/**
 * Extends wlmtk_container_t::pointer_button.
 *
 * @param element_ptr
 * @param button_event_ptr
 *
 * @return Whether the button event was consumed.
 */
bool _wlmtk_workspace_element_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        element_ptr, wlmtk_workspace_t, super_container.super_element);

    // TODO(kaeser@gubbe.ch): We should retract as to which event had triggered
    // the move, and then figure out the exit condition (button up? key? ...)
    // from there.
    // See xdg_toplevel::move doc at https://wayland.app/protocols/xdg-shell.
    if (button_event_ptr->button == BTN_LEFT &&
        button_event_ptr->type == WLMTK_BUTTON_UP) {
        wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RELEASED, NULL);
    }

    return workspace_ptr->orig_super_element_vmt.pointer_button(
        element_ptr, button_event_ptr);
}

/* ------------------------------------------------------------------------- */
/** Handles output changes: Updates own extents, updates layers. */
void _wlmtk_workspace_handle_output_layout_change(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmtk_workspace_t, output_layout_change_listener);
    struct wlr_output_layout *wlr_output_layout_ptr = data_ptr;

    struct wlr_box extents;
    wlr_output_layout_get_box(wlr_output_layout_ptr, NULL, &extents);
    workspace_ptr->x1 = extents.x;
    workspace_ptr->y1 = extents.y;
    workspace_ptr->x2 = extents.x + extents.width;
    workspace_ptr->y2 = extents.y + extents.height;

    bs_dllist_for_each(
        &workspace_ptr->windows,
        _wlmtk_window_reposition_window,
        workspace_ptr);
}

/* ------------------------------------------------------------------------- */
/** Handles @ref wlmtk_element_events_t::pointer_leave. Reset state machine. */
void _wlmtk_workspace_handle_element_pointer_leave(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmtk_workspace_t, element_pointer_leave_listener);
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_RESET, NULL);
}

/* ------------------------------------------------------------------------- */
/** @ref wlmtk_element_events_t::pointer_motion. Feeds into state machine. */
void _wlmtk_workspace_handle_element_pointer_motion(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmtk_workspace_t, element_pointer_motion_listener);
    wlmtk_fsm_event(&workspace_ptr->fsm, PFSME_MOTION, NULL);

    // Focus follows mouse: Over the desktop, no window has focus.
    if (WLMTK_FOCUS_FOLLOWS_MOUSE == wlmtk_behavior_get()->focus_mode &&
        NULL == workspace_ptr->grabbed_window_ptr &&
        NULL == workspace_ptr->window_container.pointer_focus_element_ptr &&
        NULL == workspace_ptr->fullscreen_container.pointer_focus_element_ptr &&
        NULL != workspace_ptr->activated_window_ptr) {
        wlmtk_workspace_activate_window(workspace_ptr, NULL);
    }
}

/* ------------------------------------------------------------------------- */
/** Repositions the window. To be called when output layout changes. */
void _wlmtk_window_reposition_window(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
    wlmtk_workspace_t *workspace_ptr = ud_ptr;

    // No re-positioning if extents are zero.
    if (workspace_ptr->x1 >= workspace_ptr->x2 ||
        workspace_ptr->y1 >= workspace_ptr->y2) {
        return;
    }

    // Fullscreen window? Re-position it. We commit right away, to re-position
    // the element.
    if (wlmtk_window_is_fullscreen(window_ptr)) {
        wlmtk_window_request_fullscreen(window_ptr, true);
        struct wlr_box fsbox = wlmtk_workspace_get_fullscreen_extents(
            workspace_ptr,
            wlmtk_window_get_wlr_output(window_ptr));
        wlmtk_workspace_set_window_position(
            workspace_ptr, window_ptr, fsbox.x, fsbox.y);
        return;
    }

    // Maximized window? Re-request maximized, will polll the size.
    if (wlmtk_window_is_maximized(window_ptr)) {
        wlmtk_window_request_maximized(window_ptr, true);
        struct wlr_box box = wlmtk_workspace_get_maximize_extents(
            workspace_ptr,
            wlmtk_window_get_wlr_output(window_ptr));
        wlmtk_workspace_set_window_position(
            workspace_ptr, window_ptr, box.x, box.y);
        return;
    }

    // Otherwise: See if the window dimensions (still) intersect. If yes: OK.
    struct wlr_box wbox = wlmtk_window_get_bounding_box(window_ptr);
    if (wlr_output_layout_intersects(
            workspace_ptr->wlr_output_layout_ptr, NULL, &wbox)) return;

    // Otherwise: Re-position.
    double closest_x, closest_y;
    wlr_output_layout_closest_point(
        workspace_ptr->wlr_output_layout_ptr,
        NULL,  // reference.
        wbox.x + wbox.width / 2.0, wbox.y + wbox.height / 2.0,
        &closest_x, &closest_y);

    // May return NULL, but that's handled by wlr_output_layout_get_box().
    struct wlr_output *closest_wlr_output_ptr = wlr_output_layout_output_at(
        workspace_ptr->wlr_output_layout_ptr, closest_x, closest_y);
    struct wlr_box output_box;
    wlr_output_layout_get_box(
        workspace_ptr->wlr_output_layout_ptr,
        closest_wlr_output_ptr,
        &output_box);
    if (wlr_box_empty(&output_box)) {
        bs_log(BS_WARNING, "No nearby output found to re-position window %p",
               window_ptr);
        return;
    }

    wlmtk_workspace_set_window_position(
        workspace_ptr, window_ptr, output_box.x, output_box.y);
    wlmtk_window_request_size(window_ptr, &wbox);
}

// wlr_box_contains_box only available from wlroots >= 0.19.0.
#if WLR_VERSION_NUM < (19 << 8)
/** Whether `smaller` is fully contained in `bigger`. */
static bool wlr_box_contains_box(
    const struct wlr_box *parent_box_ptr,
    const struct wlr_box *child_box_ptr)
{
    if (wlr_box_empty(parent_box_ptr) || wlr_box_empty(child_box_ptr)) {
        return false;
    }

    return (
        child_box_ptr->x >= parent_box_ptr->x &&
        child_box_ptr->x + child_box_ptr->width <=
        parent_box_ptr->x + parent_box_ptr->width &&
        child_box_ptr->y >= parent_box_ptr->y &&
        child_box_ptr->y + child_box_ptr->height <=
        parent_box_ptr->y + parent_box_ptr->height);
}
#endif  // WLR_VERSION_NUM < (19 << 8)

/* ------------------------------------------------------------------------- */
/** Iterator for `bs_dllist_any`: Does window at `dlnode_ptr` overlap? */
bool _wlmtk_workspace_window_overlaps(
    bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    struct wlr_box *window_box_ptr = ud_ptr;

    wlmtk_window_t *iter_window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
    struct wlr_box iter_box = wlmtk_window_get_bounding_box(iter_window_ptr);

    struct wlr_box intersection_box;
    return wlr_box_intersection(&intersection_box, window_box_ptr, &iter_box);
}

/* ------------------------------------------------------------------------- */
/**
 * Window placement: Finds a place for the window.
 *
 * Looks for a non-overlapping space at the current position of `window_ptr`,
 * and then for tiles right or below it. If none is found, build a stacking
 * order, at @ref _wlmtk_workspace_placement_step pixels apart.
 *
 * @param workspace_ptr
 * @param window_ptr
 */
void _wlmtk_workspace_place_window(wlmtk_workspace_t *workspace_ptr,
                                   wlmtk_window_t *window_ptr)
{
    wlmtk_workspace_confine_within(workspace_ptr, window_ptr);
    struct wlr_box wbox = wlmtk_window_get_bounding_box(window_ptr);
    if (0 >= wbox.width || 0 >= wbox.height) return;

    struct wlr_box extents = wlmtk_workspace_get_maximize_extents(
        workspace_ptr, wlmtk_window_get_wlr_output(window_ptr));

    // The window's element origin, relative to its bounding box.
    int ex, ey;
    wlmtk_element_get_position(wlmtk_window_element(window_ptr), &ex, &ey);
    int dx = ex - wbox.x, dy = ey - wbox.y;
    int free_w = BS_MAX(extents.width - wbox.width, 0);
    int free_h = BS_MAX(extents.height - wbox.height, 0);
    int px = 0, py = 0;
    bool placed = true;
    switch (wlmtk_behavior_get()->placement) {
    case WLMTK_PLACEMENT_CENTER:
        px = extents.x + free_w / 2;
        py = extents.y + free_h / 2;
        break;
    case WLMTK_PLACEMENT_UNDER_POINTER:
        px = BS_MIN(BS_MAX(
            (int)workspace_ptr->super_container.super_element
            .last_pointer_motion_event.x - wbox.width / 2,
            extents.x), extents.x + free_w);
        py = BS_MIN(BS_MAX(
            (int)workspace_ptr->super_container.super_element
            .last_pointer_motion_event.y - wbox.height / 2,
            extents.y), extents.y + free_h);
        break;
    case WLMTK_PLACEMENT_RANDOM:
        px = extents.x + (free_w > 0 ? rand() % (free_w + 1) : 0);
        py = extents.y + (free_h > 0 ? rand() % (free_h + 1) : 0);
        break;
    case WLMTK_PLACEMENT_CASCADE:
        placed = false;
        goto cascade;
    default:
        placed = false;
        break;
    }
    if (placed) {
        wlmtk_element_set_position(
            wlmtk_window_element(window_ptr), px + dx, py + dy);
        wlmtk_window_position_changed(window_ptr);
        return;
    }

    // Search within the usable area (it may start below a panel bar).
    int x = BS_MAX(wbox.x, extents.x);
    for (wbox.y = BS_MAX(wbox.y, extents.y);
         wbox.y + 1 < extents.y + extents.height;
         wbox.y += wbox.height) {
        for (wbox.x = x;
             wbox.x + 1 < extents.x + extents.width;
             wbox.x += wbox.width) {
            if (!wlr_box_contains_box(&extents, &wbox)) continue;
            if (!bs_dllist_any(&workspace_ptr->windows,
                               _wlmtk_workspace_window_overlaps,
                               &wbox)) {
                wlmtk_element_set_position(
                    wlmtk_window_element(window_ptr), wbox.x, wbox.y);
                wlmtk_window_position_changed(window_ptr);
                return;
            }
        }
    }

cascade:
    ;
    const unsigned n = _wlmtk_workspace_placement_step;
    unsigned max_steps = BS_MAX(
        1u, BS_MIN(extents.width / n - 2, extents.height / n - 2));
    unsigned steps = workspace_ptr->position_counter++ % max_steps + 1;
    wlmtk_element_set_position(
        wlmtk_window_element(window_ptr),
        extents.x + (int)(steps * n), extents.y + (int)(steps * n));
}

/* ------------------------------------------------------------------------- */
/** Initiates a move. */
bool pfsm_move_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);

    workspace_ptr->grabbed_window_ptr = ud_ptr;
    workspace_ptr->motion_x =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.x;
    workspace_ptr->motion_y =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.y;

    // Dragging a tiled window gives it back its own size.
    wlmtk_window_untile_for_move(workspace_ptr->grabbed_window_ptr,
                                 (int)workspace_ptr->motion_x);
    wlmtk_element_get_position(
        wlmtk_window_element(workspace_ptr->grabbed_window_ptr),
        &workspace_ptr->initial_x,
        &workspace_ptr->initial_y);

    // TODO(kaeser@gubbe.ch): When in move mode, set (and keep) a corresponding
    // cursor image.
    return true;
}

/* ------------------------------------------------------------------------- */
/** Handles motion during a move. */
bool pfsm_move_motion(wlmtk_fsm_t *fsm_ptr, __UNUSED__ void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);
    // The window may have gone meanwhile (unmapped, or a nested reset).
    if (NULL == workspace_ptr->grabbed_window_ptr) return true;

    double rel_x =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.x -
        workspace_ptr->motion_x;
    double rel_y =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.y -
        workspace_ptr->motion_y;

    wlmtk_workspace_set_window_position(
        workspace_ptr,
        workspace_ptr->grabbed_window_ptr,
        workspace_ptr->initial_x + rel_x,
        workspace_ptr->initial_y + rel_y);
    char text[32];
    snprintf(text, sizeof(text), "%+d %+d",
             (int)(workspace_ptr->initial_x + rel_x),
             (int)(workspace_ptr->initial_y + rel_y));
    _wlmtk_workspace_show_geometry(workspace_ptr, text);

    // Snapping: Pointer at an edge (half) or corner (quarter) of its output.
    const wlmtk_behavior_t *b_ptr = wlmtk_behavior_get();
    uint32_t edges = 0;
    bool maximize = false;
    struct wlr_output *wlr_output_ptr = NULL;
    double px =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.x;
    double py =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.y;
    if (b_ptr->snapping && NULL != workspace_ptr->wlr_output_layout_ptr &&
        wlmtk_window_is_resizable(workspace_ptr->grabbed_window_ptr)) {
        wlr_output_ptr = wlr_output_layout_output_at(
            workspace_ptr->wlr_output_layout_ptr, px, py);
    }
    if (NULL != wlr_output_ptr) {
        struct wlr_box o;
        wlr_output_layout_get_box(workspace_ptr->wlr_output_layout_ptr,
                                  wlr_output_ptr, &o);
        int d = b_ptr->snap_distance;
        if (px < o.x + d) edges |= WLR_EDGE_LEFT;
        else if (px >= o.x + o.width - d) edges |= WLR_EDGE_RIGHT;
        if (py < o.y + d) edges |= WLR_EDGE_TOP;
        else if (py >= o.y + o.height - d) edges |= WLR_EDGE_BOTTOM;
        if (WLR_EDGE_TOP == edges && b_ptr->snap_top_maximizes) {
            maximize = true;
        }
    }
    _wlmtk_workspace_set_snap_preview(
        workspace_ptr, wlr_output_ptr, edges, maximize);
    return true;
}

/* ------------------------------------------------------------------------- */
/** Move ends with the button released: Snaps, if the pointer is at an edge. */
bool pfsm_move_release(wlmtk_fsm_t *fsm_ptr, void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);
    wlmtk_window_t *window_ptr = workspace_ptr->grabbed_window_ptr;
    if (NULL != window_ptr) {
        if (workspace_ptr->snap_maximize) {
            wlmtk_window_request_maximized(window_ptr, true);
        } else if (0 != workspace_ptr->snap_edges) {
            wlmtk_window_request_tiled(window_ptr, workspace_ptr->snap_edges);
        }
    }
    return pfsm_reset(fsm_ptr, ud_ptr);
}

/* ------------------------------------------------------------------------- */
/** Display-only elements (snap preview, geometry box): Never take the pointer. */
static bool _wlmtk_workspace_ignore_pointer(
    __UNUSED__ wlmtk_element_t *element_ptr,
    __UNUSED__ wlmtk_pointer_motion_event_t *motion_event_ptr)
{
    return false;
}

/** Virtual method table extension for display-only elements. */
static const wlmtk_element_vmt_t _wlmtk_workspace_display_only_vmt = {
    .pointer_accepts_motion = _wlmtk_workspace_ignore_pointer,
};

/* ------------------------------------------------------------------------- */
/** Shows (or, with no edges, hides) the preview of where a window snaps. */
void _wlmtk_workspace_set_snap_preview(
    wlmtk_workspace_t *workspace_ptr,
    struct wlr_output *wlr_output_ptr,
    uint32_t edges,
    bool maximize)
{
    workspace_ptr->snap_edges = edges;
    workspace_ptr->snap_maximize = maximize;
    if (0 == edges && !maximize) {
        // Forget it first: Removing it may move the pointer focus, which can
        // reset the move -- and get here again (re-entrant).
        wlmtk_rectangle_t *preview_ptr = workspace_ptr->snap_preview_ptr;
        workspace_ptr->snap_preview_ptr = NULL;
        if (NULL != preview_ptr) {
            wlmtk_element_t *e = wlmtk_rectangle_element(preview_ptr);
            if (NULL != e->parent_container_ptr) {
                wlmtk_container_remove_element(e->parent_container_ptr, e);
            }
            wlmtk_rectangle_destroy(preview_ptr);
        }
        return;
    }
    struct wlr_box box = maximize ?
        wlmtk_workspace_get_maximize_extents(workspace_ptr, wlr_output_ptr) :
        wlmtk_workspace_get_tile_extents(workspace_ptr, wlr_output_ptr, edges);
    if (NULL == workspace_ptr->snap_preview_ptr) {
        // Translucent, in the highlight blue of selections.
        workspace_ptr->snap_preview_ptr = wlmtk_rectangle_create(
            box.width, box.height, 0x5a3c78c8);
        if (NULL == workspace_ptr->snap_preview_ptr) return;
        wlmtk_element_t *e = wlmtk_rectangle_element(
            workspace_ptr->snap_preview_ptr);
        // Under the pointer, but it mustn't take the pointer from the drag.
        wlmtk_element_extend(e, &_wlmtk_workspace_display_only_vmt);
        wlmtk_container_add_element(&workspace_ptr->super_container, e);
        wlmtk_element_set_visible(e, true);
    }
    wlmtk_rectangle_set_size(workspace_ptr->snap_preview_ptr,
                             box.width, box.height);
    wlmtk_element_set_position(
        wlmtk_rectangle_element(workspace_ptr->snap_preview_ptr),
        box.x, box.y);
}

/* ------------------------------------------------------------------------- */
/**
 * Shows `text_ptr` in a small box at the center of the grabbed window, as
 * Window Maker's move & resize info. NULL, or behavior's `show_geometry`
 * off: Hides it.
 */
void _wlmtk_workspace_show_geometry(
    wlmtk_workspace_t *workspace_ptr,
    const char *text_ptr)
{
    if (NULL == text_ptr || NULL == workspace_ptr->grabbed_window_ptr ||
        !wlmtk_behavior_get()->show_geometry) {
        // Forget it first: See _wlmtk_workspace_set_snap_preview.
        wlmtk_buffer_t *geometry_ptr = workspace_ptr->geometry_ptr;
        workspace_ptr->geometry_ptr = NULL;
        if (NULL != geometry_ptr) {
            wlmtk_element_t *e = wlmtk_buffer_element(geometry_ptr);
            if (NULL != e->parent_container_ptr) {
                wlmtk_container_remove_element(e->parent_container_ptr, e);
            }
            wlmtk_buffer_fini(geometry_ptr);
            free(geometry_ptr);
        }
        return;
    }

    // Measure the text, to size the box.
    cairo_surface_t *s_ptr = cairo_image_surface_create(
        CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *c_ptr = cairo_create(s_ptr);
    cairo_select_font_face(c_ptr, "sans-serif", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(c_ptr, 13);
    cairo_text_extents_t extents;
    cairo_text_extents(c_ptr, text_ptr, &extents);
    cairo_destroy(c_ptr);
    cairo_surface_destroy(s_ptr);
    int w = (int)extents.x_advance + 20, h = 24;

    struct wlr_buffer *wlr_buffer_ptr = bs_gfxbuf_create_wlr_buffer(w, h);
    if (NULL == wlr_buffer_ptr) return;
    c_ptr = cairo_create_from_wlr_buffer(wlr_buffer_ptr);
    if (NULL == c_ptr) {
        wlr_buffer_drop(wlr_buffer_ptr);
        return;
    }
    cairo_set_source_rgba(c_ptr, 0.13, 0.13, 0.13, 0.9);
    cairo_paint(c_ptr);
    cairo_set_source_rgba(c_ptr, 0.6, 0.6, 0.6, 1.0);
    cairo_set_line_width(c_ptr, 1.0);
    cairo_rectangle(c_ptr, 0.5, 0.5, w - 1, h - 1);
    cairo_stroke(c_ptr);
    cairo_select_font_face(c_ptr, "sans-serif", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(c_ptr, 13);
    cairo_set_source_rgba(c_ptr, 1.0, 1.0, 1.0, 1.0);
    cairo_move_to(c_ptr, 10, h / 2.0 - extents.y_bearing - extents.height / 2);
    cairo_show_text(c_ptr, text_ptr);
    cairo_destroy(c_ptr);

    if (NULL == workspace_ptr->geometry_ptr) {
        workspace_ptr->geometry_ptr = logged_calloc(1, sizeof(wlmtk_buffer_t));
        if (NULL == workspace_ptr->geometry_ptr) {
            wlr_buffer_drop(wlr_buffer_ptr);
            return;
        }
        if (!wlmtk_buffer_init(workspace_ptr->geometry_ptr)) {
            free(workspace_ptr->geometry_ptr);
            workspace_ptr->geometry_ptr = NULL;
            wlr_buffer_drop(wlr_buffer_ptr);
            return;
        }
        wlmtk_element_t *e = wlmtk_buffer_element(workspace_ptr->geometry_ptr);
        wlmtk_element_extend(e, &_wlmtk_workspace_display_only_vmt);
        wlmtk_container_add_element(&workspace_ptr->super_container, e);
        wlmtk_element_set_visible(e, true);
    }
    wlmtk_buffer_set(workspace_ptr->geometry_ptr, wlr_buffer_ptr);
    wlr_buffer_drop(wlr_buffer_ptr);

    int x, y;
    wlmtk_element_get_position(
        wlmtk_window_element(workspace_ptr->grabbed_window_ptr), &x, &y);
    struct wlr_box box = wlmtk_window_get_size(
        workspace_ptr->grabbed_window_ptr);
    wlmtk_element_set_position(
        wlmtk_buffer_element(workspace_ptr->geometry_ptr),
        x + (box.width - w) / 2, y + (box.height - h) / 2);
}

/* ------------------------------------------------------------------------- */
/** Initiates a resize. */
bool pfsm_resize_begin(wlmtk_fsm_t *fsm_ptr, void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);

    workspace_ptr->grabbed_window_ptr = ud_ptr;
    workspace_ptr->motion_x =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.x;
    workspace_ptr->motion_y =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.y;

    wlmtk_element_get_position(
        wlmtk_window_element(workspace_ptr->grabbed_window_ptr),
        &workspace_ptr->initial_x,
        &workspace_ptr->initial_y);

    struct wlr_box box = wlmtk_window_get_size(
        workspace_ptr->grabbed_window_ptr);
    workspace_ptr->initial_width = box.width;
    workspace_ptr->initial_height = box.height;

    wlmtk_window_set_resize_edges(
        workspace_ptr->grabbed_window_ptr,
        workspace_ptr->resize_edges);

    return true;
}

/* ------------------------------------------------------------------------- */
/** Handles motion during a resize. */
bool pfsm_resize_motion(wlmtk_fsm_t *fsm_ptr, __UNUSED__ void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);
    // The window may have gone meanwhile (unmapped, or a nested reset).
    if (NULL == workspace_ptr->grabbed_window_ptr) return true;

    double rel_x =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.x -
        workspace_ptr->motion_x;
    double rel_y =
        workspace_ptr->super_container.super_element.last_pointer_motion_event.y -
        workspace_ptr->motion_y;

    // Update new boundaries by the relative movement.
    int top = workspace_ptr->initial_y;
    int bottom = workspace_ptr->initial_y + workspace_ptr->initial_height;
    if (workspace_ptr->resize_edges & WLR_EDGE_TOP) {
        top += rel_y;
        if (top >= bottom) top = bottom - 1;
    } else if (workspace_ptr->resize_edges & WLR_EDGE_BOTTOM) {
        bottom += rel_y;
        if (bottom <= top) bottom = top + 1;
    }

    int left = workspace_ptr->initial_x;
    int right = workspace_ptr->initial_x + workspace_ptr->initial_width;
    if (workspace_ptr->resize_edges & WLR_EDGE_LEFT) {
        left += rel_x;
        if (left >= right) left = right - 1 ;
    } else if (workspace_ptr->resize_edges & WLR_EDGE_RIGHT) {
        right += rel_x;
        if (right <= left) right = left + 1;
    }

    struct wlr_box box = {
        .width = right - left, .height = bottom - top
    };
    wlmtk_window_request_size(
        workspace_ptr->grabbed_window_ptr, &box);
    char text[32];
    snprintf(text, sizeof(text), "%d x %d", box.width, box.height);
    _wlmtk_workspace_show_geometry(workspace_ptr, text);
    return true;
}

/* ------------------------------------------------------------------------- */
/** Resets the state machine. */
bool pfsm_reset(wlmtk_fsm_t *fsm_ptr, __UNUSED__ void *ud_ptr)
{
    wlmtk_workspace_t *workspace_ptr = BS_CONTAINER_OF(
        fsm_ptr, wlmtk_workspace_t, fsm);
    _wlmtk_workspace_set_snap_preview(workspace_ptr, NULL, 0, false);
    _wlmtk_workspace_show_geometry(workspace_ptr, NULL);

    // A nested reset (eg. from removing the preview, above) may have
    // released the window already.
    if (NULL != workspace_ptr->grabbed_window_ptr) {
        wlmtk_window_set_resize_edges(workspace_ptr->grabbed_window_ptr, 0);
    }

    workspace_ptr->grabbed_window_ptr = NULL;
    return true;
}

/* == Unit tests =========================================================== */

static void test_create_destroy(bs_test_t *test_ptr);
static void test_map_unmap(bs_test_t *test_ptr);
static void test_move(bs_test_t *test_ptr);
static void test_unmap_during_move(bs_test_t *test_ptr);
static void test_resize(bs_test_t *test_ptr);
static void test_enable(bs_test_t *test_ptr);
static void test_activate(bs_test_t *test_ptr);
static void test_activate_cycling(bs_test_t *test_ptr);
static void test_minimize_restore(bs_test_t *test_ptr);
static void test_raise_fullscreen(bs_test_t *test_ptr);
static void test_layers_tiles_transfer(bs_test_t *test_ptr);
static void test_multi_output_extents(bs_test_t *test_ptr);
static void test_multi_output_reposition(bs_test_t *test_ptr);
static void test_window_position(bs_test_t *test_ptr);

static void *_wlmtk_workspace_test_setup(void);
static void _wlmtk_workspace_test_teardown(void *setup_context_ptr);
static void _wlmtk_workspace_test_unmap_and_destroy_window(
    bs_dllist_node_t *dlnode_ptr, void *ud_ptr);

/** Test cases */
static const bs_test_case_t _wlmtk_workspace_test_cases[] = {
    { 1, "create_destroy", test_create_destroy },
    { 1, "map_unmap", test_map_unmap },
    { 1, "move", test_move },
    { 1, "unmap_during_move", test_unmap_during_move },
    { 1, "resize", test_resize },
    { 1, "enable", test_enable } ,
    { 1, "activate", test_activate },
    { 1, "activate_cycling", test_activate_cycling },
    { 1, "minimize_restore", test_minimize_restore },
    { 1, "raise_fullscreen", test_raise_fullscreen },
    { 1, "layers_tiles_transfer", test_layers_tiles_transfer },
    { 1, "multi_output_extents", test_multi_output_extents },
    { 1, "multi_output_reposition", test_multi_output_reposition },
    { 1, "window_position", test_window_position },
    BS_TEST_CASE_SENTINEL()
};

/** Tile style used in tests. */
static const struct wlmtk_tile_style _wlmtk_workspace_test_tile_style = {
    .size = 64
};

/** Context for workspace tests. */
struct _wlmtk_workspace_test_context {
    /** Display. */
    struct wl_display         *wl_display_ptr;
    /** The output layout. */
    struct wlr_output_layout  *wlr_output_layout_ptr;
    /** Workspace for the output layout. */
    wlmtk_workspace_t         *workspace_ptr;
};

const bs_test_set_t wlmtk_workspace_test_set = BS_TEST_SET_CONTEXT(
    true, "workspace", _wlmtk_workspace_test_cases,
    _wlmtk_workspace_test_setup, _wlmtk_workspace_test_teardown);

/* ------------------------------------------------------------------------- */
/** Context setup for workspace tests. */
void *_wlmtk_workspace_test_setup(void)
{
    struct _wlmtk_workspace_test_context *c_ptr = calloc(1, sizeof(*c_ptr));
    if (NULL == c_ptr) return NULL;

    c_ptr->wl_display_ptr = wl_display_create();
    if (NULL == c_ptr->wl_display_ptr) goto error;

    c_ptr->wlr_output_layout_ptr = wlr_output_layout_create(
        c_ptr->wl_display_ptr);
    if (NULL == c_ptr->wlr_output_layout_ptr) goto error;

    c_ptr->workspace_ptr = wlmtk_workspace_create(
        c_ptr->wlr_output_layout_ptr,
        "t",
        &_wlmtk_workspace_test_tile_style);
    if (NULL == c_ptr->workspace_ptr) goto error;

    return c_ptr;

error:
    _wlmtk_workspace_test_teardown(c_ptr);
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** Context teardown for workspace tests. */
void _wlmtk_workspace_test_teardown(void *setup_context_ptr)
{
    struct _wlmtk_workspace_test_context *c_ptr = setup_context_ptr;

    if (NULL != c_ptr->workspace_ptr) {
        bs_dllist_for_each(
            &c_ptr->workspace_ptr->windows,
            _wlmtk_workspace_test_unmap_and_destroy_window,
            c_ptr->workspace_ptr);
        wlmtk_workspace_destroy(c_ptr->workspace_ptr);
    }

    if (NULL != c_ptr->wlr_output_layout_ptr) {
        wlr_output_layout_destroy(c_ptr->wlr_output_layout_ptr);
    }
    if (NULL != c_ptr->wl_display_ptr) {
        wl_display_destroy(c_ptr->wl_display_ptr);
    }
    free(c_ptr);
}

/* ------------------------------------------------------------------------- */
/** Iterator for `bs_dllist_for_each`: Unmaps and destroys any window. */
void _wlmtk_workspace_test_unmap_and_destroy_window(
    bs_dllist_node_t *dlnode_ptr, void *ud_ptr)
{
    wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
    wlmtk_workspace_t *workspace_ptr = ud_ptr;

    wlmtk_workspace_unmap_window(workspace_ptr, window_ptr);
    wlmtk_window_destroy(window_ptr);
}

/* ------------------------------------------------------------------------- */
/** Exercises workspace create & destroy methods. */
void test_create_destroy(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 100, .height = 200, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, -10, -20);

    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, workspace_ptr);

    BS_TEST_VERIFY_EQ(
        test_ptr,
        wlr_output_layout_ptr,
        wlmtk_workspace_get_wlr_output_layout(workspace_ptr));

    struct wlr_box box = { .x = -10, .y = -20, .width = 100, .height = 200 };
    workspace_ptr->x1 = -10;
    workspace_ptr->y1 = -20;
    workspace_ptr->x2 = 90;
    workspace_ptr->y2 = 180;

    box = wlmtk_workspace_get_maximize_extents(workspace_ptr, NULL);
    BS_TEST_VERIFY_EQ(test_ptr, -10, box.x);
    BS_TEST_VERIFY_EQ(test_ptr, -20, box.y);
    BS_TEST_VERIFY_EQ(test_ptr, 100, box.width);
    BS_TEST_VERIFY_EQ(test_ptr, 200, box.height);

    box = wlmtk_workspace_get_fullscreen_extents(workspace_ptr, NULL);
    BS_TEST_VERIFY_EQ(test_ptr, -10, box.x);
    BS_TEST_VERIFY_EQ(test_ptr, -20, box.y);
    BS_TEST_VERIFY_EQ(test_ptr, 100, box.width);
    BS_TEST_VERIFY_EQ(test_ptr, 200, box.height);

    const char *name_ptr;
    int index;
    wlmtk_workspace_set_details(workspace_ptr, 42);
    wlmtk_workspace_get_details(workspace_ptr, &name_ptr, &index);
    BS_TEST_VERIFY_STREQ(test_ptr, "t", name_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 42, index);

    wlmtk_workspace_destroy(workspace_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Verifies that mapping and unmapping windows works. */
void test_map_unmap(bs_test_t *test_ptr)
{
    struct wlr_scene *wlr_scene_ptr = wlr_scene_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_scene_ptr);
    struct wl_display *wl_display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wl_display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(wl_display_ptr);
    wlmtk_root_t *root_ptr = wlmtk_root_create(
        wlr_scene_ptr, wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, root_ptr);
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "test", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, workspace_ptr);
    wlmtk_root_add_workspace(root_ptr, workspace_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 20, 10);

    wlmtk_util_test_listener_t mapped, unmapped;
    wlmtk_util_connect_test_listener(
        &wlmtk_root_events(root_ptr)->window_mapped, &mapped);
    wlmtk_util_connect_test_listener(
        &wlmtk_root_events(root_ptr)->window_unmapped, &unmapped);

    bs_dllist_t *wdl_ptr = wlmtk_workspace_get_windows_dllist(workspace_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 0, bs_dllist_size(wdl_ptr));

    wlmtk_window_t *w = wlmtk_test_window_create(NULL);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);

    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_element(w)->visible);
    wlmtk_workspace_map_window(workspace_ptr, w);
    BS_TEST_VERIFY_NEQ(
        test_ptr, NULL, wlmtk_window_element(w)->wlr_scene_node_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_element(w)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, 1, bs_dllist_size(wdl_ptr));
    BS_TEST_VERIFY_EQ(test_ptr, 1, mapped.calls);
    BS_TEST_VERIFY_EQ(test_ptr, w, mapped.last_data_ptr);

    int x, y;
    wlmtk_element_get_position(wlmtk_window_element(w), &x, &y);
    BS_TEST_VERIFY_EQ(test_ptr, 0, x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, y);

    wlmtk_workspace_unmap_window(workspace_ptr, w);
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmtk_window_element(w)->wlr_scene_node_ptr);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_element(w)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, 0, bs_dllist_size(wdl_ptr));
    BS_TEST_VERIFY_EQ(test_ptr, 1, unmapped.calls);
    BS_TEST_VERIFY_EQ(test_ptr, w, mapped.last_data_ptr);

    wlmtk_util_disconnect_test_listener(&mapped);
    wlmtk_util_disconnect_test_listener(&unmapped);
    wlmtk_window_destroy(w);
    wlmtk_root_remove_workspace(root_ptr, workspace_ptr);
    wlmtk_workspace_destroy(workspace_ptr);
    wlmtk_root_destroy(root_ptr);
    wl_display_destroy(wl_display_ptr);
    wlr_scene_node_destroy(&wlr_scene_ptr->tree.node);
}

/* ------------------------------------------------------------------------- */
/** Tests moving a window. */
void test_move(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_element(ws_ptr), true);

    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_fake_element_set_dimensions(fe_ptr, 10, 2);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->y);

    wlmtk_pointer_motion_event_t mev = { .x = 0, .y = 0 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(wlmtk_workspace_element(ws_ptr), &mev));

    // Starts a move for the window. Will move it...
    wlmtk_workspace_begin_window_move(ws_ptr, w);
    mev = (wlmtk_pointer_motion_event_t){ .x = 1, .y = 2 };
    wlmtk_element_pointer_motion(wlmtk_workspace_element(ws_ptr), &mev);
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    // Releases the button. Should end the move.
    wlmtk_button_event_t button_event = {
        .button = BTN_LEFT,
        .type = WLMTK_BUTTON_UP,
        .time_msec = 44,
    };
    wlmtk_element_pointer_button(
        wlmtk_workspace_element(ws_ptr),
        &button_event);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, ws_ptr->grabbed_window_ptr);

    // More motion, no longer updates the position.
    mev = (wlmtk_pointer_motion_event_t){ .x = 3, .y = 4 };
    wlmtk_element_pointer_motion(wlmtk_workspace_element(ws_ptr), &mev);
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    wlmtk_workspace_unmap_window(ws_ptr, w);

    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests moving a window that unmaps during the move. */
void test_unmap_during_move(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_element(ws_ptr), true);

    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_fake_element_set_dimensions(fe_ptr, 40, 20);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->y);

    wlmtk_pointer_motion_event_t mev = { .x = 0, .y = 0 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_element(ws_ptr), &mev));

    // Starts a move for the window. Will move it...
    wlmtk_workspace_begin_window_move(ws_ptr, w);
    mev = (wlmtk_pointer_motion_event_t){ .x = 1, .y = 2 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    wlmtk_workspace_unmap_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, ws_ptr->grabbed_window_ptr);

    // More motion, no longer updates the position.
    mev = (wlmtk_pointer_motion_event_t){ .x = 3, .y = 4 };
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    // More motion, no longer updates the position.
    BS_TEST_VERIFY_FALSE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmtk_window_element(w)->y);

    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests resizing a window. */
void test_resize(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_element(ws_ptr), true);

    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_fake_element_set_dimensions(fe_ptr, 40, 20);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_workspace_map_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->x);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmtk_window_element(w)->y);
    wlmtk_util_test_listener_t l;
    wlmtk_util_connect_test_listener(
        &wlmtk_window_events(w)->request_size, &l);

    wlmtk_pointer_motion_event_t mev = { .x = 0, .y = 0 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_element(ws_ptr),  &mev));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 40, 20,
        wlmtk_element_get_dimensions_box(wlmtk_window_element(w)));

    // Starts a resize for the window. Must call the listener.
    wlmtk_workspace_begin_window_resize(ws_ptr, w, WLR_EDGE_TOP|WLR_EDGE_LEFT);
    mev = (wlmtk_pointer_motion_event_t){ .x = 1, .y = 2 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(
            wlmtk_workspace_element(ws_ptr), &mev));
    BS_TEST_VERIFY_EQ(test_ptr, 1, l.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 40, 20,
        wlmtk_element_get_dimensions_box(wlmtk_window_element(w)));

    // Now, apply the dimension.
    wlmtk_fake_element_set_dimensions(fe_ptr, 39, 18);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        ws_ptr->super_container.invalidated_layout);
    wlmtk_element_layout(wlmtk_workspace_element(ws_ptr));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 39, 18,
        wlmtk_element_get_dimensions_box(wlmtk_window_element(w)));
    int x, y;
    wlmtk_element_get_position(wlmtk_window_element(w), &x, &y);
    BS_TEST_VERIFY_EQ(test_ptr, 1, x);
    BS_TEST_VERIFY_EQ(test_ptr, 2, y);

    // Releases the button. Should end the move.
    wlmtk_button_event_t button_event = {
        .button = BTN_LEFT,
        .type = WLMTK_BUTTON_UP,
        .time_msec = 44,
    };
    wlmtk_element_pointer_button(
        wlmtk_workspace_element(ws_ptr),
        &button_event);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, ws_ptr->grabbed_window_ptr);

    wlmtk_workspace_unmap_window(ws_ptr, w);
    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests enabling or disabling the workspace. */
void test_enable(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_workspace_enable(ws_ptr, false);

    // Map while disabled: Not activated.
    wlmtk_window_t *w1 = wlmtk_test_window_create(NULL);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_workspace_map_window(ws_ptr, w1);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));

    // Enable: Activates the earlier-mapped window.
    wlmtk_workspace_enable(ws_ptr, true);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    // Disable: De-activate the window
    wlmtk_workspace_enable(ws_ptr, false);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));

    // Maps another window, while de-activated: Also don't activate.
    wlmtk_window_t *w2 = wlmtk_test_window_create(NULL);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    wlmtk_workspace_map_window(ws_ptr, w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));

    // Enable: Activates the window just mapped before.
    wlmtk_workspace_enable(ws_ptr, true);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Unmaps while de-activated. Enabling after should still activate fw1.
    wlmtk_workspace_enable(ws_ptr, false);
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_window_destroy(w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    wlmtk_workspace_enable(ws_ptr, true);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w1);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests window activation. */
void test_activate(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_element(ws_ptr), true);
    wlmtk_workspace_enable(ws_ptr, true);

    // Window 1: from (0, 0) to (100, 100)
    wlmtk_fake_element_t *fe1_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe1_ptr);
    wlmtk_fake_element_set_dimensions(fe1_ptr, 100, 100);
    wlmtk_window_t *w1 = wlmtk_test_window_create(&fe1_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_workspace_set_window_position(ws_ptr, w1, 0, 0);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));

    // Window 1 is mapped => it's activated.
    wlmtk_workspace_map_window(ws_ptr, w1);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    // Window 2: from (200, 0) to (300, 100).
    // Window 2 is mapped: Will get activated, and 1st one de-activated.
    wlmtk_fake_element_t *fe2_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe2_ptr);
    wlmtk_fake_element_set_dimensions(fe2_ptr, 100, 100);
    wlmtk_window_t *w2 = wlmtk_test_window_create(&fe2_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));
    wlmtk_workspace_map_window(ws_ptr, w2);
    wlmtk_workspace_set_window_position(ws_ptr, w2, 200, 0);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Pointer move, over window 1. Nothing happens: We have click-to-focus.
    wlmtk_pointer_motion_event_t mev = { .x = 50, .y = 50 };
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_motion(wlmtk_workspace_element(ws_ptr), &mev));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Click on window 1: Gets activated.
    wlmtk_button_event_t bev = {
        .button = BTN_RIGHT,
        .type = WLMTK_BUTTON_DOWN,
    };

    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_element_pointer_button(wlmtk_workspace_element(ws_ptr), &bev));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));

    // Unmap window 1. Now window 2 gets activated.
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Unmap the remaining window 2. Nothing is activated.
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));

    wlmtk_window_destroy(w2);
    wlmtk_element_destroy(&fe2_ptr->element);
    wlmtk_window_destroy(w1);
    wlmtk_element_destroy(&fe1_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests minimizing and restoring windows, and activation hand-over. */
void test_minimize_restore(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_element(ws_ptr), true);
    wlmtk_workspace_enable(ws_ptr, true);

    wlmtk_fake_element_t *fe1_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe1_ptr);
    wlmtk_window_t *w1 = wlmtk_test_window_create(&fe1_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_window_set_properties(w1, WLMTK_WINDOW_PROPERTY_ICONIFIABLE);
    wlmtk_workspace_map_window(ws_ptr, w1);

    wlmtk_fake_element_t *fe2_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe2_ptr);
    wlmtk_window_t *w2 = wlmtk_test_window_create(&fe2_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    wlmtk_window_set_properties(w2, WLMTK_WINDOW_PROPERTY_ICONIFIABLE);
    wlmtk_workspace_map_window(ws_ptr, w2);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Minimize window 2: Hidden, still mapped, window 1 gets activated.
    wlmtk_window_request_minimize(w2);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_minimized(w2));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_element(w2)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, ws_ptr, wlmtk_window_get_workspace(w2));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w2));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    // Minimize window 1 as well: Nothing is activated.
    wlmtk_window_request_minimize(w1);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_EQ(test_ptr, NULL,
                      wlmtk_workspace_get_activated_window(ws_ptr));

    // Re-enabling the workspace must not bring back a minimized window.
    wlmtk_workspace_enable(ws_ptr, false);
    wlmtk_workspace_enable(ws_ptr, true);
    BS_TEST_VERIFY_EQ(test_ptr, NULL,
                      wlmtk_workspace_get_activated_window(ws_ptr));

    // Restore window 2: Visible and activated.
    wlmtk_workspace_restore_window(ws_ptr, w2);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_minimized(w2));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_element(w2)->visible);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Activating minimized window 1 (eg. from the task list) restores it.
    wlmtk_workspace_activate_window(ws_ptr, w1);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_minimized(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_element(w1)->visible);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));

    // Unmapping a minimized window clears the minimized state.
    wlmtk_window_request_minimize(w1);
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_minimized(w1));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));

    // Closing the active window must not restore a minimized one, even if
    // that is on top of the stack.
    wlmtk_workspace_map_window(ws_ptr, w1);
    wlmtk_window_request_minimize(w1);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_minimized(w1));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_element(w1)->visible);
    BS_TEST_VERIFY_EQ(test_ptr, NULL,
                      wlmtk_workspace_get_activated_window(ws_ptr));

    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w2);
    wlmtk_element_destroy(&fe2_ptr->element);
    wlmtk_window_destroy(w1);
    wlmtk_element_destroy(&fe1_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Keep on top / at bottom, lowering, tile extents and quiet transfers. */
void test_layers_tiles_transfer(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_element(ws_ptr), true);
    wlmtk_workspace_enable(ws_ptr, true);
    wlmtk_workspace_t *ws2_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t2", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws2_ptr);

    wlmtk_fake_element_t *fe1_ptr = wlmtk_fake_element_create();
    wlmtk_window_t *w1 = wlmtk_test_window_create(&fe1_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_workspace_map_window(ws_ptr, w1);
    wlmtk_fake_element_t *fe2_ptr = wlmtk_fake_element_create();
    wlmtk_window_t *w2 = wlmtk_test_window_create(&fe2_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    wlmtk_workspace_map_window(ws_ptr, w2);
    bs_dllist_t *elements_ptr = &ws_ptr->window_container.elements;
    BS_TEST_VERIFY_EQ(test_ptr, wlmtk_dlnode_from_element(
                          wlmtk_window_element(w2)), elements_ptr->head_ptr);

    // Keep w1 on top: It goes above w2, and stays there when w2 is raised.
    wlmtk_window_set_keep_on_top(w1, true);
    BS_TEST_VERIFY_EQ(test_ptr, wlmtk_dlnode_from_element(
                          wlmtk_window_element(w1)), elements_ptr->head_ptr);
    wlmtk_workspace_raise_window(ws_ptr, w2);
    BS_TEST_VERIFY_EQ(test_ptr, wlmtk_dlnode_from_element(
                          wlmtk_window_element(w1)), elements_ptr->head_ptr);
    // Keep it at the bottom instead (clears on-top), lowering w2 stays above.
    wlmtk_window_set_keep_at_bottom(w1, true);
    BS_TEST_VERIFY_FALSE(test_ptr, wlmtk_window_is_keep_on_top(w1));
    wlmtk_workspace_lower_window(ws_ptr, w2);
    BS_TEST_VERIFY_EQ(test_ptr, wlmtk_dlnode_from_element(
                          wlmtk_window_element(w1)), elements_ptr->tail_ptr);
    wlmtk_window_set_keep_at_bottom(w1, false);

    // Tile extents: Halves & quarters of the area for maximized windows.
    struct wlr_box m = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    struct wlr_box b = wlmtk_workspace_get_tile_extents(
        ws_ptr, NULL, WLR_EDGE_LEFT);
    BS_TEST_VERIFY_EQ(test_ptr, m.x, b.x);
    BS_TEST_VERIFY_EQ(test_ptr, m.width / 2, b.width);
    BS_TEST_VERIFY_EQ(test_ptr, m.height, b.height);
    b = wlmtk_workspace_get_tile_extents(
        ws_ptr, NULL, WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT);
    BS_TEST_VERIFY_EQ(test_ptr, m.x + m.width / 2, b.x);
    BS_TEST_VERIFY_EQ(test_ptr, m.y + m.height / 2, b.y);
    BS_TEST_VERIFY_EQ(test_ptr, m.width - m.width / 2, b.width);
    BS_TEST_VERIFY_EQ(test_ptr, m.height - m.height / 2, b.height);

    // Transfer: Without unmapping, onto the other workspace.
    wlmtk_workspace_transfer_window(ws2_ptr, w1);
    BS_TEST_VERIFY_EQ(test_ptr, ws2_ptr, wlmtk_window_get_workspace(w1));
    BS_TEST_VERIFY_EQ(test_ptr, 1, bs_dllist_size(&ws_ptr->windows));
    BS_TEST_VERIFY_EQ(test_ptr, 1, bs_dllist_size(&ws2_ptr->windows));
    wlmtk_workspace_transfer_window(ws_ptr, w1);

    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_window_destroy(w2);
    wlmtk_element_destroy(&fe2_ptr->element);
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w1);
    wlmtk_element_destroy(&fe1_ptr->element);
    wlmtk_workspace_destroy(ws2_ptr);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Raising a fullscreen window (eg. after Alt+Tab) raises it in its container. */
void test_raise_fullscreen(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_element_set_visible(wlmtk_workspace_element(ws_ptr), true);
    wlmtk_workspace_enable(ws_ptr, true);

    wlmtk_fake_element_t *fe1_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe1_ptr);
    wlmtk_window_t *w1 = wlmtk_test_window_create(&fe1_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_workspace_map_window(ws_ptr, w1);
    wlmtk_fake_element_t *fe2_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe2_ptr);
    wlmtk_window_t *w2 = wlmtk_test_window_create(&fe2_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    wlmtk_workspace_map_window(ws_ptr, w2);

    wlmtk_window_commit_fullscreen(w1, true);
    BS_TEST_VERIFY_EQ(
        test_ptr, &ws_ptr->fullscreen_container,
        wlmtk_window_element(w1)->parent_container_ptr);
    wlmtk_workspace_raise_window(ws_ptr, w1);
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w1), ws_ptr->windows.head_ptr);
    wlmtk_workspace_raise_window(ws_ptr, w2);
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w2), ws_ptr->windows.head_ptr);

    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_window_destroy(w2);
    wlmtk_element_destroy(&fe2_ptr->element);
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w1);
    wlmtk_element_destroy(&fe1_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests cycling through windows. */
void test_activate_cycling(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);
    struct wlr_output output = { .width = 1024, .height = 768, .scale = 1 };
    wlmtk_test_wlr_output_init(&output);
    wlr_output_layout_add(wlr_output_layout_ptr, &output, 0, 0);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_workspace_enable(ws_ptr, true);
    bs_dllist_t *windows_ptr = wlmtk_workspace_get_windows_dllist(
        ws_ptr);

    // Window 1 gets mapped: Activated and on top.
    wlmtk_window_t *w1 = wlmtk_test_window_create(NULL);
    wlmtk_window_set_properties(w1, WLMTK_WINDOW_PROPERTY_ICONIFIABLE);
    wlmtk_workspace_map_window(ws_ptr, w1);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w1), windows_ptr->head_ptr);

    // Window 2 gets mapped: Activated and on top.
    wlmtk_window_t *w2 = wlmtk_test_window_create(NULL);
    wlmtk_window_set_properties(w2, WLMTK_WINDOW_PROPERTY_ICONIFIABLE);
    wlmtk_workspace_map_window(ws_ptr, w2);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w2), windows_ptr->head_ptr);

    // Window 3 gets mapped: Activated and on top.
    wlmtk_window_t *w3 = wlmtk_test_window_create(NULL);
    wlmtk_window_set_properties(w3, WLMTK_WINDOW_PROPERTY_ICONIFIABLE);
    wlmtk_workspace_map_window(ws_ptr, w3);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w3));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // From mapping sequence: We have 3 -> 2 -> 1. Cycling brings us to
    // window 2, but must not change the top window.
    wlmtk_workspace_activate_next_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w2));
    BS_TEST_VERIFY_EQ(
        test_ptr,
        wlmtk_dlnode_from_window(w3),
        windows_ptr->head_ptr);

    // One more cycle: 1.
    wlmtk_workspace_activate_next_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // One more cycle: Back at 3.
    wlmtk_workspace_activate_next_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w3));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // Cycle backward: Gets us to 1.
    wlmtk_workspace_activate_previous_window(ws_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmtk_window_is_activated(w1));
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w3), windows_ptr->head_ptr);

    // Raise: Must come to top.
    wlmtk_workspace_raise_window(ws_ptr, w1);
    BS_TEST_VERIFY_EQ(
        test_ptr, wlmtk_dlnode_from_window(w1), windows_ptr->head_ptr);

    wlmtk_workspace_unmap_window(ws_ptr, w3);
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w3);
    wlmtk_window_destroy(w2);
    wlmtk_window_destroy(w1);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests extents with multiple outputs. */
void test_multi_output_extents(bs_test_t *test_ptr)
{
    struct wlr_box result;
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);

    struct wlr_output o1 = { .width = 100, .height = 200, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    struct wlr_output o2 = { .width = 300, .height = 250, .scale = 1 };
    wlmtk_test_wlr_output_init(&o2);

    // (1): Get extents without any output. Must be empty.
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    // (2): Add one output. Return extents on NULL or for &o1.
    wlr_output_layout_add(wlr_output_layout_ptr, &o1, -10, -20);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);

    // (3): Add second output. Must return extents on all.
    wlr_output_layout_add(wlr_output_layout_ptr, &o2, 400, 0);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, -10, -20, 100, 200, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    // (4): Remove first output. Must now default to 2nd output.
    wlr_output_layout_remove(wlr_output_layout_ptr, &o1);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_maximize_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, NULL);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o1);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 0, 0, 0, 0, result);
    result = wlmtk_workspace_get_fullscreen_extents(ws_ptr, &o2);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, result);

    wlmtk_workspace_destroy(ws_ptr);
    wlr_output_layout_destroy(wlr_output_layout_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Verifies that windows are re-positioned when output is removed. */
void test_multi_output_reposition(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, wlr_output_layout_ptr);

    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "t", &_wlmtk_workspace_test_tile_style);

    struct wlr_output o1 = { .width = 100, .height = 200, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    wlr_output_layout_add(wlr_output_layout_ptr, &o1, -10, -20);
    struct wlr_output o2 = { .width = 300, .height = 250, .scale = 1 };
    wlmtk_test_wlr_output_init(&o2);
    wlr_output_layout_add(wlr_output_layout_ptr, &o2, 400, 0);

    // A fullscreen window w1, on o1.
    wlmtk_fake_element_t *fe1_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe1_ptr);
    wlmtk_window_t *w1 = wlmtk_test_window_create(&fe1_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w1);
    wlmtk_workspace_map_window(ws_ptr, w1);
    wlmtk_window_commit_fullscreen(w1, true);
    wlmtk_fake_element_set_dimensions(fe1_ptr, 100, 200);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, -10, -20, 100, 200,
        wlmtk_window_get_bounding_box(w1));

    wlmtk_util_test_wlr_box_listener_t l1 = {};
    wlmtk_util_connect_test_wlr_box_listener(
        &wlmtk_window_events(w1)->request_size, &l1);

    // A normal window w2, on o1.
    wlmtk_fake_element_t *fe2_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe2_ptr);
    wlmtk_fake_element_set_dimensions(fe2_ptr, 30, 40);
    wlmtk_window_t *w2 = wlmtk_test_window_create(&fe2_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w2);
    wlmtk_workspace_map_window(ws_ptr, w2);
    wlmtk_workspace_set_window_position(ws_ptr, w2, 10, 20);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 10, 20, 30, 40,
        wlmtk_window_get_bounding_box(w2));

    // A maximized window w3, on o1.
    wlmtk_fake_element_t *fe3_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe2_ptr);
    wlmtk_window_t *w3 = wlmtk_test_window_create(&fe3_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w3);
    wlmtk_workspace_map_window(ws_ptr, w3);
    wlmtk_window_commit_maximized(w3, true);
    wlmtk_fake_element_set_dimensions(fe3_ptr, 100, 200);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(  // FIXME: but.. why?
        test_ptr, -10, -20, 100, 200,
        wlmtk_window_get_bounding_box(w3));
    wlmtk_util_test_wlr_box_listener_t l3 = {};
    wlmtk_util_connect_test_wlr_box_listener(
        &wlmtk_window_events(w3)->request_size, &l3);

    // Remove o1.
    wlr_output_layout_remove(wlr_output_layout_ptr, &o1);

    // The fullscreen window must have received a `request_size` call. Verify,
    // then let element take that dimension
    BS_TEST_VERIFY_EQ(test_ptr, 1, l1.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, l1.box);
    wlmtk_fake_element_set_dimensions(fe1_ptr, l1.box.width, l1.box.height);

    // Also, the maximimzed window must have receied a request_size call; now
    // suitable for o2. And be placed there.
    BS_TEST_VERIFY_EQ(test_ptr, 1, l3.calls);
    WLMTK_TEST_VERIFY_WLRBOX_EQ(test_ptr, 400, 0, 300, 250, l3.box);
    wlmtk_fake_element_set_dimensions(fe3_ptr, l3.box.width, l3.box.height);

    // Now both windows must be on o2. w1 must have a new size.
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 400, 0, 300, 250,
        wlmtk_window_get_bounding_box(w1));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 400, 0, 30, 40,
        wlmtk_window_get_bounding_box(w2));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 400, 0, 300, 250,
        wlmtk_window_get_bounding_box(w3));

    // Remove the other layout. Extents now 0x0 -- no re-sizing expected.
    wlmtk_util_clear_test_wlr_box_listener(&l1);
    wlmtk_util_clear_test_wlr_box_listener(&l3);
    wlr_output_layout_remove(wlr_output_layout_ptr, &o2);
    BS_TEST_VERIFY_EQ(test_ptr, 0, l1.calls);
    BS_TEST_VERIFY_EQ(test_ptr, 0, l3.calls);

    wlmtk_workspace_unmap_window(ws_ptr, w3);
    wlmtk_window_destroy(w3);
    wlmtk_element_destroy(&fe3_ptr->element);
    wlmtk_workspace_unmap_window(ws_ptr, w2);
    wlmtk_window_destroy(w2);
    wlmtk_element_destroy(&fe2_ptr->element);
    wlmtk_workspace_unmap_window(ws_ptr, w1);
    wlmtk_window_destroy(w1);
    wlmtk_element_destroy(&fe1_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wlr_output_layout_destroy(wlr_output_layout_ptr);
    wl_display_destroy(display_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests window placement. */
void test_window_position(bs_test_t *test_ptr)
{
    struct _wlmtk_workspace_test_context *c_ptr = bs_test_context(test_ptr);

    struct wlr_output o1 = { .width = 800, .height = 600, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    BS_TEST_VERIFY_NEQ_OR_RETURN(
        test_ptr,
        NULL,
        wlr_output_layout_add(c_ptr->wlr_output_layout_ptr, &o1, 0, 0));

    wlmtk_fake_element_t *fe[5] = {};
    wlmtk_window_t *w[5] = {};
    for (int i = 0; i < 5; ++i) {
        fe[i] = wlmtk_fake_element_create();
        BS_TEST_VERIFY_NEQ(test_ptr, NULL, fe[i]);
        if (bs_test_failed(test_ptr)) break;
        wlmtk_fake_element_set_dimensions(fe[i], 360, 240);

        w[i] = wlmtk_test_window_create(&fe[i]->element);
        BS_TEST_VERIFY_NEQ(test_ptr, NULL, w[i]);
        if (bs_test_failed(test_ptr)) break;
        wlmtk_workspace_map_window(c_ptr->workspace_ptr, w[i]);
    }

    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 0, 360, 240, wlmtk_window_get_bounding_box(w[0]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 360, 0, 360, 240, wlmtk_window_get_bounding_box(w[1]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 0, 240, 360, 240, wlmtk_window_get_bounding_box(w[2]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 360, 240, 360, 240, wlmtk_window_get_bounding_box(w[3]));
    WLMTK_TEST_VERIFY_WLRBOX_EQ(
        test_ptr, 24, 24, 360, 240, wlmtk_window_get_bounding_box(w[4]));

    for (int i = 0; i < 5; ++i) {
        if (NULL != w[i]) {
            wlmtk_workspace_unmap_window(c_ptr->workspace_ptr, w[i]);
            wlmtk_window_destroy(w[i]);
        }
        if (NULL != fe[i]) wlmtk_element_destroy(&fe[i]->element);
    }

    wlr_output_layout_remove(c_ptr->wlr_output_layout_ptr, &o1);
}

/* == End of workspace.c =================================================== */
