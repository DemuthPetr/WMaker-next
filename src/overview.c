/* ========================================================================= */
/**
 * @file overview.c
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

/// For strcasestr.
#define _GNU_SOURCE

#include "overview.h"

#include <cairo.h>
#include <libbase/libbase.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
#undef WLR_USE_UNSTABLE

#include "input/manager.h"
#include "server.h"
#include "config.h"
#include "toolkit/toolkit.h"

/* == Declarations ========================================================= */

/** Most windows shown. */
#define _WLMAKER_OVERVIEW_MAX     64

/** State of the overview. */
struct _wlmaker_overview_t {
    /** Derived from a toolkit panel: Covers the output, in the overlay. */
    wlmtk_panel_t             super_panel;
    /** Back-link to the server. */
    wlmaker_server_t          *server_ptr;
    /** Font and text color of the titles. */
    struct wlmaker_task_list_style style;

    /** Dimmed background, below the thumbnails. */
    wlmtk_buffer_t            background;
    /** Thumbnails of the windows. */
    wlmtk_buffer_t            thumbs[_WLMAKER_OVERVIEW_MAX];
    /** Highlight and titles, atop the thumbnails. Takes the pointer input. */
    wlmtk_buffer_t            overlay;
    /** Element methods of @ref wlmaker_overview_t::overlay, before extending. */
    wlmtk_element_vmt_t       orig_overlay_vmt;

    /** Whether shown. */
    bool                      open;
    /** Size of the panel, as last requested. */
    int                       width, height;
    /** Windows shown, and the positions of their thumbnails (panel coords). */
    wlmtk_window_t            *windows[_WLMAKER_OVERVIEW_MAX];
    /** Boxes of the thumbnails. */
    struct wlr_box            boxes[_WLMAKER_OVERVIEW_MAX];
    /** Number of windows shown. */
    int                       num_windows;
    /** Highlighted window (pointer or keys), or -1. */
    int                       highlight;
    /** Whether a button was pressed in the overview (its release counts). */
    bool                      pressed;
    /** Where the pointer was last, in panel coordinates. NAN: not yet. */
    double                    pointer_x, pointer_y;

    /** The search text, typed while open. Filters by title and app ID. */
    char                      search[128];
    /** Deferred close, from within input handlers. */
    struct wl_event_source    *idle_close_ptr;
    /** Window to activate on the deferred close. NULL: none. */
    wlmtk_window_t            *selected_ptr;

    /** Listener for @ref wlmtk_root_events_t::window_mapped. */
    struct wl_listener        window_mapped_listener;
    /** Listener for @ref wlmtk_root_events_t::window_unmapped. */
    struct wl_listener        window_unmapped_listener;
    /** Listener for @ref wlmaker_server_t::theme_changed_event. */
    struct wl_listener        theme_changed_listener;
};

static void _wlmaker_overview_open(wlmaker_overview_t *overview_ptr);
static void _wlmaker_overview_close(wlmaker_overview_t *overview_ptr);
static void _wlmaker_overview_close_later(
    wlmaker_overview_t *overview_ptr,
    wlmtk_window_t *selected_ptr);
static void _wlmaker_overview_handle_idle_close(void *data_ptr);
static void _wlmaker_overview_build(wlmaker_overview_t *overview_ptr);
static void _wlmaker_overview_draw_overlay(wlmaker_overview_t *overview_ptr);
static int _wlmaker_overview_collect(
    wlmtk_workspace_t *workspace_ptr,
    const char *search_ptr,
    wlmtk_window_t **windows_ptr);
static void _wlmaker_overview_set_search(
    wlmaker_overview_t *overview_ptr,
    const char *search_ptr);
static void _wlmaker_overview_set_highlight(
    wlmaker_overview_t *overview_ptr,
    int highlight);
static int _wlmaker_overview_window_at(
    wlmaker_overview_t *overview_ptr,
    double x,
    double y);
static uint32_t _wlmaker_overview_request_size(
    wlmtk_panel_t *panel_ptr,
    int width,
    int height);
static bool _wlmaker_overview_overlay_pointer_accepts_motion(
    wlmtk_element_t *element_ptr,
    wlmtk_pointer_motion_event_t *motion_event_ptr);
static bool _wlmaker_overview_overlay_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr);
static void _wlmaker_overview_key(
    xkb_keysym_t keysym,
    uint32_t modifiers,
    const char *utf8_ptr,
    void *ud_ptr);
static void _wlmaker_overview_handle_window_mapped(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_overview_handle_window_unmapped(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_overview_handle_theme_changed(
    struct wl_listener *listener_ptr,
    void *data_ptr);

/* == Data ================================================================= */

/** Covers the whole output, ignoring other panels' exclusive zones. */
static wlmtk_panel_positioning_t _wlmaker_overview_positioning = {
    .anchor = WLR_EDGE_BOTTOM | WLR_EDGE_TOP | WLR_EDGE_LEFT | WLR_EDGE_RIGHT,
    .exclusive_zone = -1,
};

/** Virtual method table for the panel. */
static const wlmtk_panel_vmt_t _wlmaker_overview_panel_vmt = {
    .request_size = _wlmaker_overview_request_size
};

/** Element methods of the overlay: Takes the pointer. */
static const wlmtk_element_vmt_t _wlmaker_overview_overlay_vmt = {
    .pointer_accepts_motion = _wlmaker_overview_overlay_pointer_accepts_motion,
    .pointer_button = _wlmaker_overview_overlay_pointer_button,
};


/** Margin around the thumbnails. */
static const int _wlmaker_overview_margin = 48;
/** Gap between the thumbnails. */
static const int _wlmaker_overview_gap = 32;
/** Height of the title below each thumbnail. */
static const int _wlmaker_overview_title_height = 26;
/** The search bar: At the top, centered. */
static const int _wlmaker_overview_search_y = 24;
/** Width of the search bar. */
static const int _wlmaker_overview_search_width = 480;
/** Height of the search bar. */
static const int _wlmaker_overview_search_height = 40;

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmaker_overview_t *wlmaker_overview_create(
    wlmaker_server_t *server_ptr,
    const struct wlmaker_task_list_style *style_ptr)
{
    wlmaker_overview_t *overview_ptr = logged_calloc(
        1, sizeof(wlmaker_overview_t));
    if (NULL == overview_ptr) return NULL;
    overview_ptr->server_ptr = server_ptr;
    overview_ptr->style = *style_ptr;
    overview_ptr->highlight = -1;

    if (!wlmtk_panel_init(&overview_ptr->super_panel,
                          &_wlmaker_overview_positioning)) {
        free(overview_ptr);
        return NULL;
    }
    wlmtk_panel_extend(&overview_ptr->super_panel,
                       &_wlmaker_overview_panel_vmt);
    wlmtk_element_set_visible(
        wlmtk_panel_element(&overview_ptr->super_panel), true);

    if (!wlmtk_buffer_init(&overview_ptr->background)) {
        wlmaker_overview_destroy(overview_ptr);
        return NULL;
    }
    wlmtk_element_set_visible(
        wlmtk_buffer_element(&overview_ptr->background), true);
    wlmtk_container_add_element(
        &overview_ptr->super_panel.super_container,
        wlmtk_buffer_element(&overview_ptr->background));
    for (int i = 0; i < _WLMAKER_OVERVIEW_MAX; ++i) {
        if (!wlmtk_buffer_init(&overview_ptr->thumbs[i])) {
            wlmaker_overview_destroy(overview_ptr);
            return NULL;
        }
        wlmtk_container_add_element(
            &overview_ptr->super_panel.super_container,
            wlmtk_buffer_element(&overview_ptr->thumbs[i]));
    }
    if (!wlmtk_buffer_init(&overview_ptr->overlay)) {
        wlmaker_overview_destroy(overview_ptr);
        return NULL;
    }
    overview_ptr->orig_overlay_vmt = wlmtk_element_extend(
        wlmtk_buffer_element(&overview_ptr->overlay),
        &_wlmaker_overview_overlay_vmt);
    wlmtk_element_set_visible(
        wlmtk_buffer_element(&overview_ptr->overlay), true);
    wlmtk_container_add_element(
        &overview_ptr->super_panel.super_container,
        wlmtk_buffer_element(&overview_ptr->overlay));

    wlmtk_util_connect_listener_signal(
        &wlmtk_root_events(server_ptr->root_ptr)->window_mapped,
        &overview_ptr->window_mapped_listener,
        _wlmaker_overview_handle_window_mapped);
    wlmtk_util_connect_listener_signal(
        &wlmtk_root_events(server_ptr->root_ptr)->window_unmapped,
        &overview_ptr->window_unmapped_listener,
        _wlmaker_overview_handle_window_unmapped);
    wlmtk_util_connect_listener_signal(
        &server_ptr->theme_changed_event,
        &overview_ptr->theme_changed_listener,
        _wlmaker_overview_handle_theme_changed);

    return overview_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_overview_destroy(wlmaker_overview_t *overview_ptr)
{
    if (overview_ptr->open) _wlmaker_overview_close(overview_ptr);
    if (NULL != overview_ptr->idle_close_ptr) {
        wl_event_source_remove(overview_ptr->idle_close_ptr);
        overview_ptr->idle_close_ptr = NULL;
    }

    wlmtk_util_disconnect_listener(&overview_ptr->theme_changed_listener);
    wlmtk_util_disconnect_listener(&overview_ptr->window_unmapped_listener);
    wlmtk_util_disconnect_listener(&overview_ptr->window_mapped_listener);

    wlmtk_buffer_t *buffers[_WLMAKER_OVERVIEW_MAX + 2];
    int n = 0;
    buffers[n++] = &overview_ptr->overlay;
    for (int i = 0; i < _WLMAKER_OVERVIEW_MAX; ++i) {
        buffers[n++] = &overview_ptr->thumbs[i];
    }
    buffers[n++] = &overview_ptr->background;
    for (int i = 0; i < n; ++i) {
        wlmtk_element_t *element_ptr = wlmtk_buffer_element(buffers[i]);
        if (NULL != element_ptr->parent_container_ptr) {
            wlmtk_container_remove_element(
                &overview_ptr->super_panel.super_container, element_ptr);
        }
        wlmtk_buffer_fini(buffers[i]);
    }
    wlmtk_panel_fini(&overview_ptr->super_panel);
    free(overview_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmaker_overview_toggle(wlmaker_overview_t *overview_ptr)
{
    if (overview_ptr->open) {
        _wlmaker_overview_close_later(overview_ptr, NULL);
    } else {
        _wlmaker_overview_open(overview_ptr);
    }
}

/* ------------------------------------------------------------------------- */
bool wlmaker_overview_is_open(wlmaker_overview_t *overview_ptr)
{
    return overview_ptr->open;
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Shows the overview on the output at the cursor; binds the keys. */
void _wlmaker_overview_open(wlmaker_overview_t *overview_ptr)
{
    wlmaker_server_t *server_ptr = overview_ptr->server_ptr;
    wlmtk_workspace_t *workspace_ptr =
        wlmtk_root_get_current_workspace(server_ptr->root_ptr);
    struct wlr_output *wlr_output_ptr =
        wlmaker_server_get_output_at_cursor(server_ptr);
    if (NULL == workspace_ptr || NULL == wlr_output_ptr) return;

    overview_ptr->open = true;
    // The first window is selected: Return brings it up, as with Alt+Tab.
    overview_ptr->highlight = 0;
    overview_ptr->pressed = false;
    overview_ptr->search[0] = '\0';
    overview_ptr->pointer_x = NAN;
    overview_ptr->pointer_y = NAN;
    overview_ptr->width = 0;
    overview_ptr->height = 0;
    // The layer requests the size: That builds the content.
    wlmtk_layer_add_panel(
        wlmtk_workspace_get_layer(workspace_ptr, WLMTK_WORKSPACE_LAYER_OVERLAY),
        &overview_ptr->super_panel,
        wlr_output_ptr);

    // Typing searches: The overview takes the keys (bindings still apply).
    wlmim_set_key_grab(server_ptr->input_manager_ptr,
                       _wlmaker_overview_key, overview_ptr);
}

/* ------------------------------------------------------------------------- */
/** Hides the overview, releases the keys. */
void _wlmaker_overview_close(wlmaker_overview_t *overview_ptr)
{
    if (!overview_ptr->open) return;
    overview_ptr->open = false;
    wlmim_set_key_grab(overview_ptr->server_ptr->input_manager_ptr,
                       NULL, NULL);
    if (NULL != wlmtk_panel_get_layer(&overview_ptr->super_panel)) {
        wlmtk_layer_remove_panel(
            wlmtk_panel_get_layer(&overview_ptr->super_panel),
            &overview_ptr->super_panel);
    }
    // Let go of the windows' pictures.
    for (int i = 0; i < _WLMAKER_OVERVIEW_MAX; ++i) {
        wlmtk_buffer_set(&overview_ptr->thumbs[i], NULL);
        wlmtk_element_set_visible(
            wlmtk_buffer_element(&overview_ptr->thumbs[i]), false);
    }
    overview_ptr->num_windows = 0;
}

/* ------------------------------------------------------------------------- */
/**
 * Closes the overview once the current input event is handled: Removing the
 * panel, or the key bindings, while dispatching to them isn't safe.
 *
 * @param overview_ptr
 * @param selected_ptr        Window to activate and raise then, or NULL.
 */
void _wlmaker_overview_close_later(
    wlmaker_overview_t *overview_ptr,
    wlmtk_window_t *selected_ptr)
{
    overview_ptr->selected_ptr = selected_ptr;
    if (NULL != overview_ptr->idle_close_ptr) return;
    overview_ptr->idle_close_ptr = wl_event_loop_add_idle(
        wl_display_get_event_loop(overview_ptr->server_ptr->wl_display_ptr),
        _wlmaker_overview_handle_idle_close,
        overview_ptr);
    if (NULL == overview_ptr->idle_close_ptr) {
        bs_log(BS_ERROR, "Failed wl_event_loop_add_idle()");
    }
}

/* ------------------------------------------------------------------------- */
/** Idle callback: Closes; activates the selected window. */
void _wlmaker_overview_handle_idle_close(void *data_ptr)
{
    wlmaker_overview_t *overview_ptr = data_ptr;
    overview_ptr->idle_close_ptr = NULL;
    wlmtk_window_t *window_ptr = overview_ptr->selected_ptr;
    overview_ptr->selected_ptr = NULL;
    _wlmaker_overview_close(overview_ptr);

    if (NULL == window_ptr) return;
    wlmtk_workspace_t *workspace_ptr = wlmtk_window_get_workspace(window_ptr);
    if (NULL == workspace_ptr) return;
    wlmtk_workspace_raise_window(workspace_ptr, window_ptr);
    wlmtk_workspace_activate_window(workspace_ptr, window_ptr);
    return;
}

/* ------------------------------------------------------------------------- */
/**
 * Collects the windows to show: Not minimized, and not menus or the like. In
 * the order they were first mapped, so it doesn't shuffle around. With a
 * search text: Those with it in their title or app ID (ignoring case).
 *
 * @return The number of windows stored in `windows_ptr`.
 */
int _wlmaker_overview_collect(
    wlmtk_workspace_t *workspace_ptr,
    const char *search_ptr,
    wlmtk_window_t **windows_ptr)
{
    int n = 0;
    for (bs_dllist_node_t *dlnode_ptr =
             wlmtk_workspace_get_windows_dllist(workspace_ptr)->head_ptr;
         NULL != dlnode_ptr && n < _WLMAKER_OVERVIEW_MAX;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        wlmtk_window_t *window_ptr = wlmtk_window_from_dlnode(dlnode_ptr);
        if (wlmtk_window_is_minimized(window_ptr) ||
            !wlmtk_window_is_iconifiable(window_ptr) ||
            (wlmtk_window_get_attributes(window_ptr) &
             (WLMTK_WINDOW_ATTR_SKIP_SWITCHER | WLMTK_WINDOW_ATTR_NO_FOCUS))) {
            continue;
        }
        if (NULL != search_ptr && '\0' != *search_ptr) {
            const char *title_ptr = wlmtk_window_get_title(window_ptr);
            const char *app_id_ptr = wlmtk_window_get_app_id(window_ptr);
            if ((NULL == title_ptr || NULL == strcasestr(title_ptr, search_ptr)) &&
                (NULL == app_id_ptr || NULL == strcasestr(app_id_ptr, search_ptr))) {
                continue;
            }
        }
        int k = n++;
        while (0 < k && wlmtk_window_get_serial(windows_ptr[k - 1]) >
               wlmtk_window_get_serial(window_ptr)) {
            windows_ptr[k] = windows_ptr[k - 1];
            --k;
        }
        windows_ptr[k] = window_ptr;
    }
    return n;
}

/* ------------------------------------------------------------------------- */
/**
 * Lays out and renders the windows of the current workspace: A grid, with
 * the number of columns that shows the windows largest. Not scaled up.
 */
void _wlmaker_overview_build(wlmaker_overview_t *overview_ptr)
{
    wlmaker_server_t *server_ptr = overview_ptr->server_ptr;
    int w = overview_ptr->width, h = overview_ptr->height;
    if (0 >= w || 0 >= h) return;

    // The dimmed background.
    struct wlr_buffer *bg_ptr = bs_gfxbuf_create_wlr_buffer(w, h);
    if (NULL != bg_ptr) {
        cairo_t *cairo_ptr = cairo_create_from_wlr_buffer(bg_ptr);
        if (NULL != cairo_ptr) {
            cairo_set_source_rgba(cairo_ptr, 0.0, 0.0, 0.0, 0.6);
            cairo_set_operator(cairo_ptr, CAIRO_OPERATOR_SOURCE);
            cairo_paint(cairo_ptr);
            cairo_destroy(cairo_ptr);
        }
        wlmtk_buffer_set(&overview_ptr->background, bg_ptr);
        wlr_buffer_drop(bg_ptr);
    }

    wlmtk_workspace_t *workspace_ptr =
        wlmtk_root_get_current_workspace(server_ptr->root_ptr);
    int n = NULL != workspace_ptr ?
        _wlmaker_overview_collect(workspace_ptr, overview_ptr->search,
                                  overview_ptr->windows) : 0;
    overview_ptr->num_windows = n;
    if (overview_ptr->highlight >= n) overview_ptr->highlight = n - 1;

    // Choose the columns: Largest total area of the thumbnails.
    // Below the search bar.
    int area_top = _wlmaker_overview_search_y + _wlmaker_overview_search_height +
        _wlmaker_overview_gap;
    int area_w = w - 2 * _wlmaker_overview_margin;
    int area_h = h - area_top - _wlmaker_overview_margin;
    int best_cols = 1;
    double best_area = -1;
    for (int cols = 1; cols <= BS_MAX(1, n); ++cols) {
        int rows = (n + cols - 1) / cols;
        if (0 == rows) rows = 1;
        double cell_w = (double)(area_w - (cols - 1) * _wlmaker_overview_gap) / cols;
        double cell_h = (double)(area_h - (rows - 1) * _wlmaker_overview_gap) / rows -
            _wlmaker_overview_title_height;
        if (cell_w <= 0 || cell_h <= 0) break;
        double area = 0;
        for (int i = 0; i < n; ++i) {
            struct wlr_box b = wlmtk_element_get_dimensions_box(
                wlmtk_window_element(overview_ptr->windows[i]));
            if (0 >= b.width || 0 >= b.height) continue;
            double s = BS_MIN(1.0, BS_MIN(cell_w / b.width, cell_h / b.height));
            area += s * b.width * s * b.height;
        }
        if (area > best_area) {
            best_area = area;
            best_cols = cols;
        }
    }
    int cols = best_cols;
    int rows = BS_MAX(1, (n + cols - 1) / cols);
    int cell_w = (area_w - (cols - 1) * _wlmaker_overview_gap) / cols;
    int cell_h = (area_h - (rows - 1) * _wlmaker_overview_gap) / rows;
    int thumb_h = BS_MAX(1, cell_h - _wlmaker_overview_title_height);

    for (int i = 0; i < _WLMAKER_OVERVIEW_MAX; ++i) {
        wlmtk_buffer_t *thumb_ptr = &overview_ptr->thumbs[i];
        if (i >= n) {
            wlmtk_buffer_set(thumb_ptr, NULL);
            wlmtk_element_set_visible(wlmtk_buffer_element(thumb_ptr), false);
            continue;
        }
        // Rows are centered; the last one may hold fewer windows.
        int row = i / cols, col = i % cols;
        int in_row = BS_MIN(cols, n - row * cols);
        int row_w = in_row * cell_w + (in_row - 1) * _wlmaker_overview_gap;
        int grid_h = rows * cell_h + (rows - 1) * _wlmaker_overview_gap;
        int cx = (w - row_w) / 2 + col * (cell_w + _wlmaker_overview_gap);
        int cy = area_top + (area_h - grid_h) / 2 +
            row * (cell_h + _wlmaker_overview_gap);

        struct wlr_buffer *tb_ptr = wlmaker_task_list_render_thumbnail(
            server_ptr, overview_ptr->windows[i], cell_w, thumb_h);
        int tw = NULL != tb_ptr ? tb_ptr->width : BS_MIN(cell_w, 160);
        int th = NULL != tb_ptr ? tb_ptr->height : BS_MIN(thumb_h, 100);
        overview_ptr->boxes[i] = (struct wlr_box){
            .x = cx + (cell_w - tw) / 2,
            .y = cy + (thumb_h - th) / 2,
            .width = tw,
            .height = th };
        wlmtk_buffer_set(thumb_ptr, tb_ptr);
        wlmtk_element_set_visible(wlmtk_buffer_element(thumb_ptr),
                                  NULL != tb_ptr);
        wlmtk_element_set_position(wlmtk_buffer_element(thumb_ptr),
                                   overview_ptr->boxes[i].x,
                                   overview_ptr->boxes[i].y);
        if (NULL != tb_ptr) wlr_buffer_drop(tb_ptr);
    }
    _wlmaker_overview_draw_overlay(overview_ptr);
}

/* ------------------------------------------------------------------------- */
/** Draws the titles below the thumbnails, and frames the highlighted one. */
void _wlmaker_overview_draw_overlay(wlmaker_overview_t *overview_ptr)
{
    int w = overview_ptr->width, h = overview_ptr->height;
    if (0 >= w || 0 >= h) return;
    struct wlr_buffer *buffer_ptr = bs_gfxbuf_create_wlr_buffer(w, h);
    if (NULL == buffer_ptr) return;
    cairo_t *cairo_ptr = cairo_create_from_wlr_buffer(buffer_ptr);
    if (NULL == cairo_ptr) {
        wlr_buffer_drop(buffer_ptr);
        return;
    }
    cairo_set_operator(cairo_ptr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cairo_ptr, 0, 0, 0, 0);
    cairo_paint(cairo_ptr);
    cairo_set_operator(cairo_ptr, CAIRO_OPERATOR_OVER);

    cairo_select_font_face(cairo_ptr, overview_ptr->style.font.face,
                           CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cairo_ptr, overview_ptr->style.font.size);

    // The search bar: Rounded, with the text typed (or a hint), and a caret.
    {
        double bw = BS_MIN(_wlmaker_overview_search_width, w - 32);
        double bx = (w - bw) / 2, by = _wlmaker_overview_search_y;
        double bh = _wlmaker_overview_search_height, r = bh / 2;
        cairo_new_sub_path(cairo_ptr);
        cairo_arc(cairo_ptr, bx + bw - r, by + r, r, -M_PI / 2, M_PI / 2);
        cairo_arc(cairo_ptr, bx + r, by + r, r, M_PI / 2, 3 * M_PI / 2);
        cairo_close_path(cairo_ptr);
        cairo_set_source_rgba(cairo_ptr, 0, 0, 0, 0.7);
        cairo_fill_preserve(cairo_ptr);
        cairo_set_source_rgba(cairo_ptr, 1, 1, 1, 0.5);
        cairo_set_line_width(cairo_ptr, 1.5);
        cairo_stroke(cairo_ptr);

        cairo_select_font_face(cairo_ptr, overview_ptr->style.font.face,
                               CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        bool empty = '\0' == overview_ptr->search[0];
        const char *text_ptr = empty ? "Type to search windows" :
            overview_ptr->search;
        cairo_text_extents_t extents;
        cairo_text_extents(cairo_ptr, text_ptr, &extents);
        double tx = bx + r;
        double ty = by + (bh + overview_ptr->style.font.size * 0.7) / 2;
        // Long text: Show its end, where the caret is.
        cairo_save(cairo_ptr);
        cairo_rectangle(cairo_ptr, bx + r, by, bw - 2 * r, bh);
        cairo_clip(cairo_ptr);
        if (!empty && extents.x_advance > bw - 2 * r - 4) {
            tx = bx + bw - r - 4 - extents.x_advance;
        }
        cairo_set_source_rgba(cairo_ptr, 1, 1, 1, empty ? 0.45 : 1.0);
        cairo_move_to(cairo_ptr, tx, ty);
        cairo_show_text(cairo_ptr, text_ptr);
        if (!empty) {
            double cx = tx + extents.x_advance + 2;
            cairo_set_source_rgba(cairo_ptr, 1, 1, 1, 0.9);
            cairo_rectangle(cairo_ptr, cx, by + 9, 2, bh - 18);
            cairo_fill(cairo_ptr);
        }
        cairo_restore(cairo_ptr);
        cairo_select_font_face(cairo_ptr, overview_ptr->style.font.face,
                               CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    }

    if (0 == overview_ptr->num_windows) {
        const char *text_ptr = '\0' == overview_ptr->search[0] ?
            "No windows on this workspace" : "No matching windows";
        cairo_text_extents_t extents;
        cairo_text_extents(cairo_ptr, text_ptr, &extents);
        cairo_set_source_rgba(cairo_ptr, 1, 1, 1, 0.9);
        cairo_move_to(cairo_ptr, (w - extents.x_advance) / 2, h / 2);
        cairo_show_text(cairo_ptr, text_ptr);
    }

    for (int i = 0; i < overview_ptr->num_windows; ++i) {
        struct wlr_box *b_ptr = &overview_ptr->boxes[i];
        bool hl = i == overview_ptr->highlight;
        if (hl) {
            cairo_set_source_rgba(cairo_ptr, 1, 1, 1, 0.9);
            cairo_set_line_width(cairo_ptr, 3);
            cairo_rectangle(cairo_ptr, b_ptr->x - 4.5, b_ptr->y - 4.5,
                            b_ptr->width + 9, b_ptr->height + 9);
            cairo_stroke(cairo_ptr);
        }

        // The title, shortened to the thumbnail's width (at least 160px).
        int max_w = BS_MAX(b_ptr->width, 160);
        char full[256], title[256];
        const char *title_ptr = wlmtk_window_get_title(overview_ptr->windows[i]);
        snprintf(full, sizeof(full), "%s", NULL != title_ptr ? title_ptr : "");
        memcpy(title, full, sizeof(title));
        cairo_text_extents_t extents;
        cairo_text_extents(cairo_ptr, title, &extents);
        for (size_t len = strlen(full); extents.x_advance > max_w && 0 < len; ) {
            do { --len; } while (0 < len && (full[len] & 0xc0) == 0x80);
            snprintf(title, sizeof(title), "%.*s..", (int)len, full);
            cairo_text_extents(cairo_ptr, title, &extents);
        }
        double tx = b_ptr->x + (b_ptr->width - extents.x_advance) / 2;
        double ty = b_ptr->y + b_ptr->height + 8 + overview_ptr->style.font.size;
        // A dark plate behind the title, so it reads on any wallpaper.
        cairo_set_source_rgba(cairo_ptr, 0, 0, 0, hl ? 0.75 : 0.5);
        cairo_rectangle(cairo_ptr, tx - 6, ty - overview_ptr->style.font.size - 2,
                        extents.x_advance + 12, overview_ptr->style.font.size + 8);
        cairo_fill(cairo_ptr);
        cairo_set_source_rgba(cairo_ptr, 1, 1, 1, hl ? 1.0 : 0.8);
        cairo_move_to(cairo_ptr, tx, ty);
        cairo_show_text(cairo_ptr, title);
    }
    cairo_destroy(cairo_ptr);
    wlmtk_buffer_set(&overview_ptr->overlay, buffer_ptr);
    wlr_buffer_drop(buffer_ptr);
}

/* ------------------------------------------------------------------------- */
/** Sets the search text: Shows the matching windows, the first highlighted. */
void _wlmaker_overview_set_search(
    wlmaker_overview_t *overview_ptr,
    const char *search_ptr)
{
    snprintf(overview_ptr->search, sizeof(overview_ptr->search), "%s",
             search_ptr);
    _wlmaker_overview_build(overview_ptr);
    overview_ptr->highlight = 0 < overview_ptr->num_windows ? 0 : -1;
    _wlmaker_overview_draw_overlay(overview_ptr);
}

/* ------------------------------------------------------------------------- */
/** Highlights window `highlight` (-1: none), redrawing if it changed. */
void _wlmaker_overview_set_highlight(
    wlmaker_overview_t *overview_ptr,
    int highlight)
{
    if (highlight == overview_ptr->highlight) return;
    overview_ptr->highlight = highlight;
    _wlmaker_overview_draw_overlay(overview_ptr);
}

/* ------------------------------------------------------------------------- */
/** Implements @ref wlmtk_panel_vmt_t::request_size: Builds at that size. */
uint32_t _wlmaker_overview_request_size(
    wlmtk_panel_t *panel_ptr,
    int width,
    int height)
{
    wlmaker_overview_t *overview_ptr = BS_CONTAINER_OF(
        panel_ptr, wlmaker_overview_t, super_panel);
    if (overview_ptr->open &&
        (width != overview_ptr->width || height != overview_ptr->height)) {
        overview_ptr->width = width;
        overview_ptr->height = height;
        _wlmaker_overview_build(overview_ptr);
    }
    wlmtk_panel_commit(panel_ptr, 0, &_wlmaker_overview_positioning);
    return 0;
}

/* ------------------------------------------------------------------------- */
/** The window at (x, y), panel coordinates, with its title; or -1. */
int _wlmaker_overview_window_at(
    wlmaker_overview_t *overview_ptr,
    double x,
    double y)
{
    for (int i = 0; i < overview_ptr->num_windows; ++i) {
        struct wlr_box *b_ptr = &overview_ptr->boxes[i];
        struct wlr_box hit = {
            .x = b_ptr->x - 8, .y = b_ptr->y - 8,
            .width = b_ptr->width + 16,
            .height = b_ptr->height + 16 + _wlmaker_overview_title_height };
        if (wlr_box_contains_point(&hit, x, y)) return i;
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/**
 * Pointer motion: Highlights the window under the pointer. Off the windows,
 * the highlight stays (it may have been set by keys, or be the first).
 */
bool _wlmaker_overview_overlay_pointer_accepts_motion(
    wlmtk_element_t *element_ptr,
    wlmtk_pointer_motion_event_t *motion_event_ptr)
{
    wlmaker_overview_t *overview_ptr = BS_CONTAINER_OF(
        element_ptr, wlmaker_overview_t, overlay.super_element);
    overview_ptr->orig_overlay_vmt.pointer_accepts_motion(
        element_ptr, motion_event_ptr);
    // Motion is re-sent when the overlay changes: Only an actual move of the
    // pointer changes the highlight.
    if (motion_event_ptr->x == overview_ptr->pointer_x &&
        motion_event_ptr->y == overview_ptr->pointer_y) return true;
    overview_ptr->pointer_x = motion_event_ptr->x;
    overview_ptr->pointer_y = motion_event_ptr->y;

    int highlight = _wlmaker_overview_window_at(
        overview_ptr, motion_event_ptr->x, motion_event_ptr->y);
    if (0 <= highlight) _wlmaker_overview_set_highlight(overview_ptr, highlight);
    return true;
}

/* ------------------------------------------------------------------------- */
/**
 * Left button: Released over a window (pressed in the overview), brings that
 * one to the front; elsewhere, closes. Other buttons close.
 */
bool _wlmaker_overview_overlay_pointer_button(
    wlmtk_element_t *element_ptr,
    const wlmtk_button_event_t *button_event_ptr)
{
    wlmaker_overview_t *overview_ptr = BS_CONTAINER_OF(
        element_ptr, wlmaker_overview_t, overlay.super_element);
    if (WLMTK_BUTTON_DOWN == button_event_ptr->type) {
        overview_ptr->pressed = true;
        return true;
    }
    if (WLMTK_BUTTON_UP != button_event_ptr->type || !overview_ptr->pressed) {
        return true;
    }
    overview_ptr->pressed = false;

    wlmtk_window_t *window_ptr = NULL;
    if (BTN_LEFT == button_event_ptr->button) {
        int i = _wlmaker_overview_window_at(
            overview_ptr,
            element_ptr->last_pointer_motion_event.x,
            element_ptr->last_pointer_motion_event.y);
        if (0 <= i) window_ptr = overview_ptr->windows[i];
    }
    _wlmaker_overview_close_later(overview_ptr, window_ptr);
    return true;
}

/* ------------------------------------------------------------------------- */
/**
 * Keys while open (the key grab): Typing searches, Backspace deletes. Escape
 * clears the search, or closes. Return picks, arrows & Tab move.
 */
void _wlmaker_overview_key(
    xkb_keysym_t keysym,
    uint32_t modifiers,
    const char *utf8_ptr,
    void *ud_ptr)
{
    wlmaker_overview_t *overview_ptr = ud_ptr;
    if (!overview_ptr->open) return;
    int n = overview_ptr->num_windows;
    int hl = overview_ptr->highlight;
    size_t len = strlen(overview_ptr->search);

    switch (keysym) {
    case XKB_KEY_Escape:
        if (0 < len) {
            _wlmaker_overview_set_search(overview_ptr, "");
        } else {
            _wlmaker_overview_close_later(overview_ptr, NULL);
        }
        return;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        _wlmaker_overview_close_later(
            overview_ptr,
            (0 <= hl && hl < n) ? overview_ptr->windows[hl] : NULL);
        return;
    case XKB_KEY_BackSpace:
        if (0 < len) {
            char search[sizeof(overview_ptr->search)];
            memcpy(search, overview_ptr->search, sizeof(search));
            // Drop a whole UTF-8 sequence; Ctrl drops all.
            do { --len; } while (0 < len && (search[len] & 0xc0) == 0x80);
            if (modifiers & WLR_MODIFIER_CTRL) len = 0;
            search[len] = '\0';
            _wlmaker_overview_set_search(overview_ptr, search);
        }
        return;
    case XKB_KEY_Left:
    case XKB_KEY_Right:
    case XKB_KEY_Up:
    case XKB_KEY_Down:
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab:
        break;
    default:
        // Text: Printable, not with Ctrl, Alt or Logo.
        if (!(modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT |
                           WLR_MODIFIER_LOGO)) &&
            (unsigned char)utf8_ptr[0] >= 0x20 && 0x7f != utf8_ptr[0] &&
            len + strlen(utf8_ptr) < sizeof(overview_ptr->search)) {
            char search[sizeof(overview_ptr->search)];
            memcpy(search, overview_ptr->search, len);
            memcpy(search + len, utf8_ptr, strlen(utf8_ptr) + 1);
            _wlmaker_overview_set_search(overview_ptr, search);
        }
        return;
    }
    if (0 == n) return;
    if (0 > hl) {
        _wlmaker_overview_set_highlight(overview_ptr, 0);
        return;
    }

    // Up & down: The thumbnail closest in the row above or below.
    struct wlr_box *cur_ptr = &overview_ptr->boxes[hl];
    int cur_cx = cur_ptr->x + cur_ptr->width / 2;
    int cur_cy = cur_ptr->y + cur_ptr->height / 2;
    switch (keysym) {
    case XKB_KEY_Right:
    case XKB_KEY_Tab:
        hl = (hl + 1) % n;
        break;
    case XKB_KEY_Left:
    case XKB_KEY_ISO_Left_Tab:
        hl = (hl + n - 1) % n;
        break;
    case XKB_KEY_Up:
    case XKB_KEY_Down: {
        int best = hl;
        int64_t best_dist = INT64_MAX;
        for (int i = 0; i < n; ++i) {
            struct wlr_box *b_ptr = &overview_ptr->boxes[i];
            int cx = b_ptr->x + b_ptr->width / 2;
            int cy = b_ptr->y + b_ptr->height / 2;
            bool ok = XKB_KEY_Up == keysym ?
                cy < cur_cy - cur_ptr->height / 2 :
                cy > cur_cy + cur_ptr->height / 2;
            if (!ok) continue;
            int64_t d = (int64_t)(cx - cur_cx) * (cx - cur_cx) +
                4 * (int64_t)(cy - cur_cy) * (cy - cur_cy);
            if (d < best_dist) {
                best_dist = d;
                best = i;
            }
        }
        hl = best;
        break;
    }
    default:
        break;
    }
    _wlmaker_overview_set_highlight(overview_ptr, hl);
    return;
}

/* ------------------------------------------------------------------------- */
/** A window was mapped: Rebuild, if open. */
void _wlmaker_overview_handle_window_mapped(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_overview_t *overview_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_overview_t, window_mapped_listener);
    if (overview_ptr->open) _wlmaker_overview_build(overview_ptr);
}

/* ------------------------------------------------------------------------- */
/** A window was unmapped: Forget it, and rebuild, if open. */
void _wlmaker_overview_handle_window_unmapped(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_overview_t *overview_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_overview_t, window_unmapped_listener);
    if (overview_ptr->selected_ptr == data_ptr) {
        overview_ptr->selected_ptr = NULL;
    }
    // It's no longer in the workspace: Rebuilding leaves it out.
    if (overview_ptr->open) _wlmaker_overview_build(overview_ptr);
}

/* ------------------------------------------------------------------------- */
/** The theme changed: Take its fonts. */
void _wlmaker_overview_handle_theme_changed(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmaker_overview_t *overview_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_overview_t, theme_changed_listener);
    wlmaker_config_style_t *style_ptr = data_ptr;
    overview_ptr->style = style_ptr->task_list;
    if (overview_ptr->open) _wlmaker_overview_draw_overlay(overview_ptr);
}

/* == End of overview.c ==================================================== */
