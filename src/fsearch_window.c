/*
   FSearch - A fast file search utility
   Copyright © 2026 Christian Boxdörfer

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, see <http://www.gnu.org/licenses/>.
   */

#define G_LOG_DOMAIN "fsearch-window"

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "fsearch_config.h"
#include "fsearch_database.h"
#include "fsearch_database_info.h"
#include "fsearch_database_search_info.h"
#include "fsearch_filter_panel.h"
#include "fsearch_media_info.h"
#include "fsearch_filter_panel_query.h"
#include "fsearch_smart_match.h"
#include "fsearch_list_view.h"
#include "fsearch_listview_popup.h"
#include "fsearch_result_view.h"
#include "fsearch_statusbar.h"
#include "fsearch_window.h"
#include "fsearch_window_actions.h"
#include <glib/gi18n.h>
#include <string.h>

// Searches which only count results use view ids above this value, followed by the window id and a slot
#define PROBE_VIEW_ID_BASE 0x40000000u
#define MAX_PROBES 12

struct _FsearchApplicationWindow {
    GtkApplicationWindow parent_instance;

    GtkWidget *app_menu;
    GtkWidget *filter_combobox;
    GtkWidget *filter_revealer;
    GtkWidget *headerbar_box;
    GtkWidget *listview_scrolled_window;
    GtkWidget *main_box;
    GtkWidget *menu_box;
    GtkWidget *overlay_database_empty;
    GtkWidget *overlay_database_loading;
    GtkWidget *overlay_database_updating;
    GtkWidget *overlay_query_empty;
    GtkWidget *overlay_results_empty;
    GtkWidget *overlay_results_sorting;
    GtkWidget *popover_update_button_stack;
    GtkWidget *search_box;
    GtkWidget *search_button_revealer;
    GtkWidget *search_entry;
    GtkWidget *main_stack;
    GtkWidget *main_database_overlay_stack;
    GtkWidget *main_result_overlay;
    GtkWidget *main_search_overlay_stack;

    GtkWidget *statusbar;

    GtkWidget *filter_panel;
    GtkWidget *filter_panel_button;
    GtkWidget *history_button;
    GtkWidget *favorites_button;
    GtkWidget *views_button;
    GtkWidget *examples_button;
    // Reading the media info of all videos in the results: 1 = searching without the media conditions,
    // 2 = sorting by duration (which reads the files), 0 = not analyzing
    int analysis_stage;

    // Searches without one of the conditions, to suggest what to remove when nothing was found
    FsearchDatabaseWork *probe_works[MAX_PROBES];
    char *probe_ids[MAX_PROBES];
    char *probe_labels[MAX_PROBES];
    gint64 probe_counts[MAX_PROBES];
    guint probe_total;
    guint probe_pending;
    bool probe_panel_has_conditions;

    char *active_filter_name;

    FsearchDatabase *db;
    FsearchDatabaseWork *work_search;
    FsearchDatabaseWork *work_sort;

    guint apply_overlay_timeout_id;
    int32_t apply_depth;
    bool applying_overlay_shown;

    uint32_t num_files_selected;
    uint32_t num_folders_selected;

    FsearchResultView *result_view;
};

typedef enum {
    OVERLAY_DATABASE,
    OVERLAY_DATABASE_EMPTY,
    OVERLAY_DATABASE_LOADING,
    OVERLAY_DATABASE_UPDATING,
    OVERLAY_QUERY_EMPTY,
    OVERLAY_RESULTS,
    OVERLAY_RESULTS_EMPTY,
    OVERLAY_RESULTS_SORTING,
    NUM_OVERLAYS,
} FsearchOverlay;

G_DEFINE_TYPE(FsearchApplicationWindow, fsearch_application_window, GTK_TYPE_APPLICATION_WINDOW)

static void
perform_search(FsearchApplicationWindow *win);

static void
cancel_probes(FsearchApplicationWindow *win);

static void
cancel_probes_ex(FsearchApplicationWindow *win, bool update_panel);

static void
start_probes(FsearchApplicationWindow *win, FsearchDatabaseSearchInfo *info);

static void
handle_probe_finished(guint id, FsearchDatabaseSearchInfo *info);

static void
show_overlay(FsearchApplicationWindow *win, FsearchOverlay overlay);

static void
fsearch_window_set_overlay_for_database_state(FsearchApplicationWindow *win, uint32_t num_items);

static void
on_filter_combobox_changed(GtkComboBox *widget, gpointer user_data);

static void
modify_selection(FsearchApplicationWindow *self, FsearchSelectionType type, int32_t start_idx, int32_t end_idx) {
    const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(self));
    g_autoptr(FsearchDatabaseWork) work = fsearch_database_work_new_modify_selection(win_id, type, start_idx, end_idx);
    fsearch_database_queue_work(self->db, work);
}

static void
redraw_listview(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    gtk_widget_queue_draw(GTK_WIDGET(self->result_view->list_view));
}

static FsearchFilter *
get_active_filter(FsearchApplicationWindow *win) {
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);
    const uint32_t active_filter = gtk_combo_box_get_active(GTK_COMBO_BOX(win->filter_combobox));
    return fsearch_filter_manager_get_filter(config->filters, active_filter);
}

static FsearchQueryFlags
get_query_flags() {
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);
    FsearchQueryFlags flags = 0;
    if (config->match_case) {
        flags |= QUERY_FLAG_MATCH_CASE;
    }
    if (config->auto_match_case) {
        flags |= QUERY_FLAG_AUTO_MATCH_CASE;
    }
    if (config->enable_regex) {
        flags |= QUERY_FLAG_REGEX;
    }
    if (config->search_in_path) {
        flags |= QUERY_FLAG_SEARCH_IN_PATH;
    }
    if (config->auto_search_in_path) {
        flags |= QUERY_FLAG_AUTO_SEARCH_IN_PATH;
    }
    return flags;
}

static const char *
get_query_text(FsearchApplicationWindow *win) {
    return gtk_entry_get_text(GTK_ENTRY(win->search_entry));
}

// The text of the search entry combined with the conditions of the filter panel.
// With `include_media` false, conditions which need information from inside video files are left out.
static char *
get_effective_query_text_excluding(FsearchApplicationWindow *win, bool include_media, const char *exclude_id) {
    // The id "text" leaves out the text of the search entry, any other id one condition of the filter panel
    const bool exclude_text = exclude_id && !strcmp(exclude_id, "text");
    const char *typed_text = exclude_text ? "" : get_query_text(win);

    // Smart matching: words match whatever separators and Arabic spelling variants the file names use.
    // Not with regular expressions as the default search mode, where the text has its own meaning.
    g_autofree char *smart_text = NULL;
    const char *text = typed_text;
    if (typed_text && typed_text[0] != '\0' && fsearch_filter_panel_widget_get_smart_matching(win->filter_panel)
        && !(get_query_flags() & QUERY_FLAG_REGEX)) {
        smart_text = fsearch_smart_match_rewrite(typed_text);
        text = smart_text;
    }
    g_autofree char *panel_query =
        fsearch_filter_panel_widget_get_query_excluding(win->filter_panel, include_media, exclude_text ? NULL : exclude_id);
    if (!panel_query) {
        return g_strdup(text);
    }
    if (!text || text[0] == '\0') {
        return g_steal_pointer(&panel_query);
    }
    // An OR in the typed text must not swallow the conditions of the panel: (a || b) ext:mp4
    if (strchr(text, '|')) {
        return g_strdup_printf("(%s) %s", text, panel_query);
    }
    return g_strdup_printf("%s %s", text, panel_query);
}

static FsearchApplicationWindow *
get_window_for_id(uint32_t win_id) {
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    return FSEARCH_APPLICATION_WINDOW(gtk_application_get_window_by_id(GTK_APPLICATION(app), win_id));
}

static gboolean
is_empty_search(FsearchApplicationWindow *win) {
    const gchar *text = gtk_entry_get_text(GTK_ENTRY(win->search_entry));

    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);

    if (text && text[0] == '\0' && config->hide_results_on_empty_search) {
        // Active filters of the panel are a search as well
        g_autofree char *panel_query = fsearch_filter_panel_widget_get_query(win->filter_panel, true);
        return panel_query ? FALSE : TRUE;
    }
    return FALSE;
}

static void
fsearch_window_listview_set_empty(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    self->result_view->sort_order = fsearch_list_view_get_sort_order(self->result_view->list_view);
    self->result_view->sort_direction = fsearch_list_view_get_sort_direction(self->result_view->list_view);
    fsearch_list_view_set_config(self->result_view->list_view,
                                 0,
                                 self->result_view->sort_order,
                                 self->result_view->sort_direction);
}

static void
apply_overlay_reset(FsearchApplicationWindow *win) {
    if (win->apply_overlay_timeout_id) {
        g_source_remove(win->apply_overlay_timeout_id);
        win->apply_overlay_timeout_id = 0;
    }
    win->apply_depth = 0;
    win->applying_overlay_shown = false;
}

static gboolean
on_apply_overlay_timeout(gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    win->apply_overlay_timeout_id = 0;
    win->applying_overlay_shown = true;
    // Bring the database overlay stack to the front (over the results), then show the updating page.
    show_overlay(win, OVERLAY_DATABASE);
    show_overlay(win, OVERLAY_DATABASE_UPDATING);
    return G_SOURCE_REMOVE;
}

static void
on_database_apply_started(FsearchDatabase *db, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    win->apply_depth++;
    if (win->apply_depth == 1 && !win->apply_overlay_timeout_id && !win->applying_overlay_shown) {
        win->apply_overlay_timeout_id = g_timeout_add(500, on_apply_overlay_timeout, win);
    }
}

static void
on_database_apply_finished(FsearchDatabase *db, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    if (win->apply_depth > 0) {
        win->apply_depth--;
    }
    if (win->apply_depth > 0) {
        // Probably won't ever be reached in practice, since no two index updates will be applied simultanously
        // But still we should correctly handle this case and still keep the overlay up
        return;
    }

    if (win->apply_overlay_timeout_id) {
        g_source_remove(win->apply_overlay_timeout_id);
        win->apply_overlay_timeout_id = 0;
    }
    if (win->applying_overlay_shown) {
        win->applying_overlay_shown = false;
        // No need to perform a new search here, the results will be updated inplace and we receive a content changed
        // signal
        FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
        fsearch_window_set_overlay_for_database_state(win, fsearch_application_get_num_db_entries(app));
    }
}

static void
database_load_started(FsearchApplicationWindow *win) {
    apply_overlay_reset(win);
    show_overlay(win, OVERLAY_DATABASE_LOADING);
}

static void
database_scan_started(FsearchApplicationWindow *win) {
    apply_overlay_reset(win);
    show_overlay(win, OVERLAY_DATABASE_UPDATING);

    GtkWidget *cancel_update_button = gtk_stack_get_child_by_name(GTK_STACK(win->popover_update_button_stack),
                                                                  "cancel_database_update");
    if (cancel_update_button) {
        gtk_stack_set_visible_child(GTK_STACK(win->popover_update_button_stack), cancel_update_button);
    }
}

static void
fsearch_window_apply_menubar_config(FsearchApplicationWindow *win) {
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    gtk_widget_set_visible(win->menu_box, config->show_menubar);
    gtk_widget_set_visible(win->app_menu, !config->show_menubar);

    if (config->show_menubar) {
        gtk_window_set_titlebar(GTK_WINDOW(win), NULL);
        gtk_window_set_title(GTK_WINDOW(win), g_get_application_name());

        g_object_ref(G_OBJECT(win->search_box));
        gtk_container_remove(GTK_CONTAINER(win->headerbar_box), win->search_box);
        gtk_box_pack_start(GTK_BOX(win->menu_box), win->search_box, TRUE, TRUE, 0);
        gtk_box_reorder_child(GTK_BOX(win->menu_box), win->search_box, 0);
        g_object_unref(G_OBJECT(win->search_box));
    }
    else {
        GtkStyleContext *list_style = gtk_widget_get_style_context(win->listview_scrolled_window);
        gtk_style_context_add_class(list_style, "results_frame_csd_mode");
    }
    // ensure search entry still has focus after reordering the search_box
    gtk_widget_grab_focus(win->search_entry);
}

static void
fsearch_window_set_overlay_for_database_state(FsearchApplicationWindow *win, uint32_t num_items) {
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    if (num_items > 0) {
        show_overlay(win, OVERLAY_RESULTS);
        return;
    }

    FsearchDatabaseState state = fsearch_application_get_db_state(app);
    show_overlay(win, OVERLAY_DATABASE);
    if (state == FSEARCH_DATABASE_STATE_LOADING) {
        show_overlay(win, OVERLAY_DATABASE_LOADING);
    }
    else if (state == FSEARCH_DATABASE_STATE_SCANNING) {
        show_overlay(win, OVERLAY_DATABASE_UPDATING);
    }
    else {
        show_overlay(win, OVERLAY_DATABASE_EMPTY);
    }
}

static void
apply_filter_config(FsearchApplicationWindow *win) {
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);
    g_signal_handlers_block_by_func(win->filter_combobox, on_filter_combobox_changed, win);
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(win->filter_combobox));

    uint32_t active_filter = 0;
    for (uint32_t i = 0; i < fsearch_filter_manager_get_num_filters(config->filters); ++i) {
        FsearchFilter *filter = fsearch_filter_manager_get_filter(config->filters, i);
        if (filter && filter->name) {
            if (win->active_filter_name && !strcmp(win->active_filter_name, filter->name)) {
                // in order to restore the previously active filter we remember the index of the filter which matches
                // the active filter name
                active_filter = i;
            }
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(win->filter_combobox), NULL, filter->name);
            g_clear_pointer(&filter, fsearch_filter_unref);
        }
    }
    g_signal_handlers_unblock_by_func(win->filter_combobox, on_filter_combobox_changed, win);
    gtk_combo_box_set_active(GTK_COMBO_BOX(win->filter_combobox), (int32_t)active_filter);

    perform_search(win);
}

static void
fsearch_window_apply_config(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);

    if (config->restore_window_size) {
        gtk_window_set_default_size(GTK_WINDOW(self), config->window_width, config->window_height);
    }
    fsearch_application_window_apply_search_revealer_config(self);
    fsearch_application_window_apply_statusbar_revealer_config(self);
    apply_filter_config(self);

    const uint32_t num_items = fsearch_application_get_num_db_entries(app);
    fsearch_window_set_overlay_for_database_state(self, num_items);
}

static void
fsearch_application_window_constructed(GObject *object) {
    FsearchApplicationWindow *self = (FsearchApplicationWindow *)object;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));

    G_OBJECT_CLASS(fsearch_application_window_parent_class)->constructed(object);

    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    self->work_search = NULL;
    self->work_sort = NULL;

    fsearch_window_apply_menubar_config(self);

    switch (fsearch_application_get_db_state(app)) {
    case FSEARCH_DATABASE_STATE_LOADING:
        database_load_started(self);
        break;
    case FSEARCH_DATABASE_STATE_SCANNING:
        database_scan_started(self);
        break;
    default:
        break;
    }
}

static void
fsearch_application_window_finalize(GObject *object) {
    FsearchApplicationWindow *self = (FsearchApplicationWindow *)object;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));

    if (self->apply_overlay_timeout_id) {
        g_source_remove(self->apply_overlay_timeout_id);
        self->apply_overlay_timeout_id = 0;
    }
    g_clear_pointer(&self->active_filter_name, free);
    g_clear_pointer(&self->result_view, fsearch_result_view_free);
    g_clear_pointer(&self->work_search, fsearch_database_work_unref);
    g_clear_pointer(&self->work_sort, fsearch_database_work_unref);
    cancel_probes_ex(self, false);
    g_clear_object(&self->db);

    G_OBJECT_CLASS(fsearch_application_window_parent_class)->finalize(object);
}

static void
show_overlay(FsearchApplicationWindow *win, FsearchOverlay overlay) {
    switch (overlay) {
    case OVERLAY_RESULTS:
        gtk_stack_set_visible_child(GTK_STACK(win->main_stack), win->main_result_overlay);
        break;
    case OVERLAY_RESULTS_EMPTY:
        gtk_stack_set_visible_child(GTK_STACK(win->main_search_overlay_stack), win->overlay_results_empty);
        break;
    case OVERLAY_RESULTS_SORTING:
        gtk_stack_set_visible_child(GTK_STACK(win->main_stack), win->overlay_results_sorting);
        break;
    case OVERLAY_DATABASE:
        gtk_stack_set_visible_child(GTK_STACK(win->main_stack), win->main_database_overlay_stack);
        break;
    case OVERLAY_DATABASE_EMPTY:
        gtk_stack_set_visible_child(GTK_STACK(win->main_database_overlay_stack), win->overlay_database_empty);
        break;
    case OVERLAY_QUERY_EMPTY:
        gtk_stack_set_visible_child(GTK_STACK(win->main_search_overlay_stack), win->overlay_query_empty);
        break;
    case OVERLAY_DATABASE_LOADING:
        gtk_stack_set_visible_child(GTK_STACK(win->main_database_overlay_stack), win->overlay_database_loading);
        break;
    case OVERLAY_DATABASE_UPDATING:
        gtk_stack_set_visible_child(GTK_STACK(win->main_database_overlay_stack), win->overlay_database_updating);
        break;
    default:
        gtk_stack_set_visible_child(GTK_STACK(win->main_stack), win->main_result_overlay);
        g_debug("[win] overlay %d unknown", overlay);
    }
}

typedef struct {
    uint64_t size;
    int64_t duration_ms;
    uint32_t videos;
    uint32_t videos_without_info;
    bool count_durations;
} SelectionTotals;

static void
add_to_selection_totals(FsearchDatabaseEntry *entry, gpointer user_data) {
    SelectionTotals *totals = user_data;
    if (db_entry_is_folder(entry)) {
        return;
    }
    totals->size += (uint64_t)MAX(0, (int64_t)db_entry_get_size(entry));

    if (!totals->count_durations || !fsearch_media_info_is_video_extension(db_entry_get_extension(entry))) {
        return;
    }
    totals->videos++;
    FsearchMediaInfo info;
    if (db_entry_get_cached_media_info(entry, &info) && info.duration_ms >= 0) {
        totals->duration_ms += info.duration_ms;
    }
    else {
        totals->videos_without_info++;
    }
}

// Total size (and duration of the videos) of the selected files, shown in the status bar
static void
update_selection_totals(FsearchApplicationWindow *win) {
    FsearchStatusbar *statusbar = FSEARCH_STATUSBAR(win->statusbar);
    if (win->num_files_selected == 0) {
        fsearch_statusbar_set_selection_totals(statusbar, NULL, NULL);
        return;
    }

    // Looking up the duration of every selected video takes time: only do it for selections of a sensible size
    SelectionTotals totals = {.count_durations = win->num_files_selected <= 5000};
    fsearch_application_window_selection_for_each(win, add_to_selection_totals, &totals);

    g_autofree char *size = g_format_size(totals.size);
    g_autofree char *text = NULL;
    g_autofree char *tooltip = NULL;
    if (totals.videos > 0) {
        g_autofree char *duration = fsearch_media_info_format_duration(totals.duration_ms);
        text = g_strdup_printf("%s · %s", size, duration);
        if (totals.videos_without_info > 0) {
            tooltip = g_strdup_printf(_("Total size and duration of the selected files. %u of %u videos haven't been analyzed yet "
                                        "and aren't part of the duration."),
                                      totals.videos_without_info,
                                      totals.videos);
        }
        else {
            tooltip = g_strdup(_("Total size and duration of the selected files"));
        }
    }
    else {
        text = g_strdup(size);
        tooltip = g_strdup(_("Total size of the selected files"));
    }
    fsearch_statusbar_set_selection_totals(statusbar, text, tooltip);
}

static void
apply_search_info(FsearchApplicationWindow *win, FsearchDatabaseSearchInfo *info, bool reset_view) {
    if (!info) {
        return;
    }
    g_autoptr(FsearchQuery) query = fsearch_database_search_info_get_query(info);
    if (query) {
        fsearch_statusbar_set_revealer_visibility(FSEARCH_STATUSBAR(win->statusbar),
                                                  FSEARCH_STATUSBAR_REVEALER_SMART_MATCH_CASE,
                                                  query->triggers_auto_match_case);
        fsearch_statusbar_set_revealer_visibility(FSEARCH_STATUSBAR(win->statusbar),
                                                  FSEARCH_STATUSBAR_REVEALER_SMART_SEARCH_IN_PATH,
                                                  query->triggers_auto_match_path);
    }
    fsearch_statusbar_set_revealer_visibility(FSEARCH_STATUSBAR(win->statusbar),
                                              FSEARCH_STATUSBAR_REVEALER_PARTIAL_RESULTS,
                                              !fsearch_database_search_info_get_is_complete(info));

    win->num_files_selected = fsearch_database_search_info_get_num_files_selected(info);
    win->num_folders_selected = fsearch_database_search_info_get_num_folders_selected(info);

    win->result_view->sort_order = fsearch_database_search_info_get_sort_order(info);
    win->result_view->sort_direction = fsearch_database_search_info_get_sort_direction(info);

    const uint32_t num_rows = fsearch_database_search_info_get_num_entries(info);
    fsearch_statusbar_set_num_search_results(FSEARCH_STATUSBAR(win->statusbar), num_rows);

    const uint32_t num_files = fsearch_database_search_info_get_num_files(info);
    const uint32_t num_folders = fsearch_database_search_info_get_num_folders(info);
    fsearch_statusbar_set_selection(FSEARCH_STATUSBAR(win->statusbar),
                                    win->num_files_selected,
                                    win->num_folders_selected,
                                    num_files,
                                    num_folders);
    update_selection_totals(win);

    fsearch_result_view_row_cache_reset(win->result_view);

    const bool empty_search = is_empty_search(win);
    if (reset_view) {
        fsearch_list_view_set_config(win->result_view->list_view,
                                     empty_search ? 0 : num_rows,
                                     win->result_view->sort_order,
                                     win->result_view->sort_direction);
    }
    else {
        fsearch_list_view_update(win->result_view->list_view,
                                 empty_search ? 0 : num_rows,
                                 win->result_view->sort_order,
                                 win->result_view->sort_direction);
    }
    fsearch_window_actions_update(win);

    if (empty_search) {
        show_overlay(win, OVERLAY_QUERY_EMPTY);
        gtk_widget_show(win->main_search_overlay_stack);
    }
    else if (num_rows == 0) {
        show_overlay(win, OVERLAY_RESULTS_EMPTY);
        gtk_widget_show(win->main_search_overlay_stack);
    }
    else {
        gtk_widget_hide(win->main_search_overlay_stack);
    }
}

// Detects a finished signal from a sort that was already superseded by a newer one.
static bool
sort_info_matches_tracked_work(FsearchApplicationWindow *win, FsearchDatabaseSearchInfo *info) {
    if (!win->work_sort) {
        return false;
    }
    return fsearch_database_work_sort_get_sort_order(win->work_sort) == fsearch_database_search_info_get_sort_order(info)
        && fsearch_database_work_sort_get_sort_direction(win->work_sort) == fsearch_database_search_info_get_sort_direction(info);
}

static void
on_sort_finished(FsearchDatabase *db, guint id, FsearchDatabaseSearchInfo *info, gpointer user_data) {
    FsearchApplicationWindow *win = get_window_for_id(id);

    if (win) {
        if (!sort_info_matches_tracked_work(win, info)) {
            return;
        }
        if (win->analysis_stage == 2) {
            // The videos are analyzed now: run the real search, including the filters for video properties
            win->analysis_stage = 0;
            g_clear_pointer(&win->work_sort, fsearch_database_work_unref);
            fsearch_filter_panel_widget_set_analyzing(win->filter_panel, false);
            perform_search(win);
            return;
        }
        apply_search_info(win, info, true);

        g_clear_pointer(&win->work_sort, fsearch_database_work_unref);
    }
}

static void
on_sort_started(FsearchDatabase *db, gpointer data, gpointer user_data) {
    const guint win_id = GPOINTER_TO_UINT(data);
    FsearchApplicationWindow *win = get_window_for_id(win_id);
    if (win) {
        fsearch_statusbar_set_sort_status_delayed(FSEARCH_STATUSBAR(win->statusbar));
    }
}

static void
on_selection_changed(FsearchDatabase *db, guint id, FsearchDatabaseSearchInfo *info, gpointer self) {
    FsearchApplicationWindow *win = get_window_for_id(id);

    if (win) {
        apply_search_info(win, info, false);
    }
}

// Detects a finished signal from a search that was already superseded by a newer one.
static bool
search_info_matches_tracked_work(FsearchApplicationWindow *win, FsearchDatabaseSearchInfo *info) {
    if (!win->work_search) {
        return false;
    }
    g_autoptr(FsearchQuery) tracked_query = fsearch_database_work_search_get_query(win->work_search);
    g_autoptr(FsearchQuery) info_query = fsearch_database_search_info_get_query(info);
    return tracked_query == info_query;
}

static void
on_search_finished(FsearchDatabase *db, guint id, FsearchDatabaseSearchInfo *info, gpointer self) {
    if (id >= PROBE_VIEW_ID_BASE) {
        handle_probe_finished(id, info);
        return;
    }
    FsearchApplicationWindow *win = get_window_for_id(id);

    if (win) {
        if (!search_info_matches_tracked_work(win, info)) {
            return;
        }
        apply_search_info(win, info, true);
        g_clear_pointer(&win->work_search, fsearch_database_work_unref);
        start_probes(win, info);
        if (win->analysis_stage == 1) {
            // Found all videos which match the other filters: read their media info by sorting by duration
            win->analysis_stage = 2;
            const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(win));
            if (win->work_sort) {
                fsearch_database_work_cancel(win->work_sort);
            }
            g_clear_pointer(&win->work_sort, fsearch_database_work_unref);
            win->work_sort = fsearch_database_work_new_sort(win_id,
                                                            DATABASE_INDEX_PROPERTY_DURATION,
                                                            fsearch_list_view_get_sort_direction(win->result_view->list_view));
            fsearch_database_queue_work(win->db, win->work_sort);
        }
    }
}

static void
on_search_started(FsearchDatabase *db, gpointer data, gpointer user_data) {
    const guint win_id = GPOINTER_TO_UINT(data);
    FsearchApplicationWindow *win = get_window_for_id(win_id);

    if (win) {
        fsearch_statusbar_set_query_status_delayed(FSEARCH_STATUSBAR(win->statusbar));
    }
    return;
}

static char *
get_effective_query_text(FsearchApplicationWindow *win, bool include_media) {
    return get_effective_query_text_excluding(win, include_media, NULL);
}

// With `analysis` the conditions about the contents of video files are left out. The window then sorts these
// results by duration, which reads the media info of all videos in them (see fsearch_database_sort.c), and
// afterwards runs the normal search again, so that the media conditions see the freshly read information.
static void
perform_search_ex(FsearchApplicationWindow *win, bool analysis) {
    if (!win) {
        return;
    }

    g_autofree char *text = get_effective_query_text(win, !analysis);
    const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(win));
    FsearchFilter *filter = get_active_filter(win);
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    g_autoptr(FsearchQuery) query = fsearch_query_new(text, filter, config->filters, get_query_flags(), "test");
    if (win->work_search) {
        fsearch_database_work_cancel(win->work_search);
    }
    g_clear_pointer(&win->work_search, fsearch_database_work_unref);
    cancel_probes(win);
    if (!analysis && win->analysis_stage != 0) {
        // a new search replaces a running analysis
        win->analysis_stage = 0;
        if (win->work_sort) {
            fsearch_database_work_cancel(win->work_sort);
            g_clear_pointer(&win->work_sort, fsearch_database_work_unref);
        }
        fsearch_filter_panel_widget_set_analyzing(win->filter_panel, false);
    }
    win->work_search = fsearch_database_work_new_search(win_id,
                                                        query,
                                                        fsearch_list_view_get_sort_order(win->result_view->list_view),
                                                        fsearch_list_view_get_sort_direction(win->result_view->list_view));
    g_clear_pointer(&filter, fsearch_filter_unref);
    fsearch_database_queue_work(win->db, win->work_search);
}

static void
perform_search(FsearchApplicationWindow *win) {
    perform_search_ex(win, false);
}

static void
on_filter_panel_changed(gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    config->smart_matching = fsearch_filter_panel_widget_get_smart_matching(win->filter_panel);
    perform_search(win);
}

static void
on_filter_panel_analyze(gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));
    perform_search_ex(win, true);
    win->analysis_stage = 1;
    fsearch_filter_panel_widget_set_analyzing(win->filter_panel, true);
}

// With `update_panel` false only the searches are stopped: when the window is destroyed the panel is gone already
static void
cancel_probes_ex(FsearchApplicationWindow *win, bool update_panel) {
    for (guint i = 0; i < win->probe_total; ++i) {
        if (win->probe_works[i]) {
            fsearch_database_work_cancel(win->probe_works[i]);
        }
        g_clear_pointer(&win->probe_works[i], fsearch_database_work_unref);
        g_clear_pointer(&win->probe_ids[i], g_free);
        g_clear_pointer(&win->probe_labels[i], g_free);
    }
    win->probe_total = 0;
    win->probe_pending = 0;
    if (update_panel && win->filter_panel) {
        fsearch_filter_panel_widget_clear_suggestions(win->filter_panel);
    }
}

static void
cancel_probes(FsearchApplicationWindow *win) {
    cancel_probes_ex(win, true);
}

static void
add_probe(FsearchApplicationWindow *win, const char *id, char *label) {
    const guint slot = win->probe_total;
    g_autofree char *text = get_effective_query_text_excluding(win, true, id);
    const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(win));
    FsearchFilter *filter = get_active_filter(win);
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    g_autoptr(FsearchQuery) query = fsearch_query_new(text, filter, config->filters, get_query_flags(), "probe");
    g_clear_pointer(&filter, fsearch_filter_unref);

    win->probe_ids[slot] = g_strdup(id);
    win->probe_labels[slot] = label;
    win->probe_counts[slot] = 0;
    win->probe_works[slot] = fsearch_database_work_new_search(PROBE_VIEW_ID_BASE + (win_id << 8) + slot,
                                                              query,
                                                              DATABASE_INDEX_PROPERTY_NAME,
                                                              FSEARCH_SORT_DIRECTION_ASCENDING);
    win->probe_total++;
    win->probe_pending++;
}

// A search without results: find out which condition, if removed, would give results
static void
start_probes(FsearchApplicationWindow *win, FsearchDatabaseSearchInfo *info) {
    if (win->analysis_stage != 0 || fsearch_database_search_info_get_num_entries(info) != 0) {
        return;
    }
    cancel_probes(win);

    g_autoptr(GPtrArray) conditions = fsearch_filter_panel_widget_get_conditions(win->filter_panel);
    const char *typed_text = get_query_text(win);
    const bool has_text = typed_text && typed_text[0] != '\0';
    if (conditions->len + (has_text ? 1 : 0) < 2) {
        // With a single condition there's nothing to relax
        return;
    }
    win->probe_panel_has_conditions = conditions->len > 0;

    if (has_text) {
        g_autofree char *shortened = g_utf8_strlen(typed_text, -1) > 24
                                         ? g_strdup_printf("%.*s…", (int)(g_utf8_offset_to_pointer(typed_text, 24) - typed_text), typed_text)
                                         : g_strdup(typed_text);
        add_probe(win, "text", g_strdup_printf(_("Search text: %s"), shortened));
    }
    for (guint i = 0; i < conditions->len && win->probe_total < MAX_PROBES; ++i) {
        const FsearchFilterPanelCondition *c = g_ptr_array_index(conditions, i);
        add_probe(win, c->id, g_strdup(c->label));
    }
    for (guint i = 0; i < win->probe_total; ++i) {
        fsearch_database_queue_work(win->db, win->probe_works[i]);
    }
}

static void
finish_probes(FsearchApplicationWindow *win) {
    // Conditions whose removal gives results, the one with the fewest results (closest to the original) first
    guint order[MAX_PROBES];
    guint n = 0;
    for (guint i = 0; i < win->probe_total; ++i) {
        if (win->probe_counts[i] > 0) {
            guint pos = n++;
            while (pos > 0 && win->probe_counts[order[pos - 1]] > win->probe_counts[i]) {
                order[pos] = order[pos - 1];
                pos--;
            }
            order[pos] = i;
        }
    }

    const char *ids[MAX_PROBES];
    char *labels[MAX_PROBES] = {NULL};
    for (guint k = 0; k < n; ++k) {
        const guint i = order[k];
        ids[k] = win->probe_ids[i];
        labels[k] = g_strdup_printf(g_dngettext(NULL, "%s → %ld result", "%s → %ld results", (gulong)win->probe_counts[i]),
                                    win->probe_labels[i],
                                    (long)win->probe_counts[i]);
    }

    if (n > 0) {
        fsearch_filter_panel_widget_set_suggestions(win->filter_panel,
                                                    _("Nothing found. Remove a condition to get results:"),
                                                    ids,
                                                    (const char *const *)labels,
                                                    n);
    }
    else {
        fsearch_filter_panel_widget_set_suggestions(win->filter_panel,
                                                    _("Nothing found, and removing any single condition doesn't help. Try removing several."),
                                                    NULL,
                                                    NULL,
                                                    0);
    }
    for (guint k = 0; k < n; ++k) {
        g_free(labels[k]);
        labels[k] = NULL;
    }

    // The suggestions are part of the panel: show it if the conditions of the panel are involved
    if (win->probe_panel_has_conditions && !fsearch_filter_panel_widget_get_revealed(win->filter_panel)) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(win->filter_panel_button), TRUE);
    }
}

static void
handle_probe_finished(guint id, FsearchDatabaseSearchInfo *info) {
    const guint slot = id & 0xff;
    const guint win_id = (id - PROBE_VIEW_ID_BASE) >> 8;
    FsearchApplicationWindow *win = get_window_for_id(win_id);
    if (!win || slot >= win->probe_total || !win->probe_works[slot]) {
        return;
    }
    g_autoptr(FsearchQuery) tracked_query = fsearch_database_work_search_get_query(win->probe_works[slot]);
    g_autoptr(FsearchQuery) info_query = fsearch_database_search_info_get_query(info);
    if (tracked_query != info_query) {
        return;
    }
    win->probe_counts[slot] = (gint64)fsearch_database_search_info_get_num_entries(info);
    g_clear_pointer(&win->probe_works[slot], fsearch_database_work_unref);
    if (win->probe_pending > 0 && --win->probe_pending == 0) {
        finish_probes(win);
    }
}

static void
on_filter_panel_suggestion(const char *id, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));
    if (!strcmp(id, "text")) {
        gtk_entry_set_text(GTK_ENTRY(win->search_entry), "");
        perform_search(win);
    }
}

static void
on_filter_panel_button_toggled(GtkToggleButton *button, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    fsearch_filter_panel_widget_set_revealed(win->filter_panel, gtk_toggle_button_get_active(button));
}

static gboolean
on_fsearch_list_view_popup(FsearchListView *view, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(win));

    return listview_popup_menu(user_data, win->db, win_id);
}

static gboolean
on_listview_key_press_event(GtkWidget *widget, GdkEvent *event, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));
    GActionGroup *group = G_ACTION_GROUP(win);

    GdkModifierType default_modifiers = gtk_accelerator_get_default_mod_mask();
    guint keyval;
    GdkModifierType state;

    gdk_event_get_state(event, &state);
    gdk_event_get_keyval(event, &keyval);

    if ((state & default_modifiers) == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
        switch (keyval) {
        case GDK_KEY_C:
            g_action_group_activate_action(group, "copy_filepath_clipboard", NULL);
            return GDK_EVENT_STOP;
        default:
            return GDK_EVENT_PROPAGATE;
        }
    }
    else if ((state & default_modifiers) == GDK_CONTROL_MASK) {
        switch (keyval) {
        case GDK_KEY_Return:
        case GDK_KEY_KP_Enter:
            g_action_group_activate_action(group, "open_folder", NULL);
            return GDK_EVENT_STOP;
        case GDK_KEY_c:
            g_action_group_activate_action(group, "copy_clipboard", NULL);
            return GDK_EVENT_STOP;
        case GDK_KEY_x:
            g_action_group_activate_action(group, "cut_clipboard", NULL);
            return GDK_EVENT_STOP;
        default:
            return GDK_EVENT_PROPAGATE;
        }
    }
    else if ((state & default_modifiers) == GDK_SHIFT_MASK) {
        switch (keyval) {
        case GDK_KEY_Delete:
            g_action_group_activate_action(group, "delete_selection", NULL);
            return GDK_EVENT_STOP;
        default:
            return GDK_EVENT_PROPAGATE;
        }
    }
    else {
        switch (keyval) {
        case GDK_KEY_Delete:
            g_action_group_activate_action(group, "move_to_trash", NULL);
            return GDK_EVENT_STOP;
        case GDK_KEY_Return:
        case GDK_KEY_KP_Enter:
            g_action_group_activate_action(group, "open", NULL);
            return GDK_EVENT_STOP;
        case GDK_KEY_space:
            g_action_group_activate_action(group, "preview", NULL);
            return GDK_EVENT_STOP;
        default:
            return GDK_EVENT_PROPAGATE;
        }
    }
    return GDK_EVENT_PROPAGATE;
}

static void
on_fsearch_list_view_row_activated(FsearchListView *view, FsearchDatabaseIndexProperty col, int row_idx, gpointer user_data) {
    FsearchApplicationWindow *self = user_data;

    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    const bool launch_folder = config->double_click_path && col == DATABASE_INDEX_PROPERTY_PATH;

    fsearch_window_action_open_row(self, (uint32_t)row_idx, launch_folder);
}

static void
on_favorite_search_toggled(GtkWidget *widget, gpointer user_data);

static GtkWidget *
create_views_menu(FsearchApplicationWindow *win, const char *saved_views);

static gboolean
string_list_contains(const char *list, const char *value) {
    if (!list || !*list || !value || !*value) {
        return FALSE;
    }
    g_auto(GStrv) items = g_strsplit(list, "\n", -1);
    for (guint i = 0; items[i]; ++i) {
        if (g_strcmp0(items[i], value) == 0) {
            return TRUE;
        }
    }
    return FALSE;
}

static char *
string_list_prepend_unique(const char *list, const char *value, guint limit) {
    GString *result = g_string_new(value);
    guint count = 1;
    if (list && *list) {
        g_auto(GStrv) items = g_strsplit(list, "\n", -1);
        for (guint i = 0; items[i] && count < limit; ++i) {
            if (*items[i] && g_strcmp0(items[i], value) != 0) {
                g_string_append_c(result, '\n');
                g_string_append(result, items[i]);
                ++count;
            }
        }
    }
    return g_string_free(result, FALSE);
}

static void
on_saved_search_activated(GtkMenuItem *item, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    const char *query = g_object_get_data(G_OBJECT(item), "fsearch-query");
    if (query) {
        gtk_entry_set_text(GTK_ENTRY(win->search_entry), query);
        gtk_editable_set_position(GTK_EDITABLE(win->search_entry), -1);
        gtk_widget_grab_focus(win->search_entry);
        if (!fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT)->search_as_you_type) {
            perform_search(win);
        }
    }
}

static GtkWidget *
create_saved_search_menu(FsearchApplicationWindow *win, const char *list, const char *empty_text, gboolean favorites) {
    GtkWidget *menu = gtk_menu_new();
    if (favorites) {
        GtkWidget *manage = gtk_menu_item_new_with_label(_("Add / remove current search"));
        g_signal_connect(manage, "activate", G_CALLBACK(on_favorite_search_toggled), win);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), manage);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    }
    if (!list || !*list) {
        GtkWidget *empty = gtk_menu_item_new_with_label(empty_text);
        gtk_widget_set_sensitive(empty, FALSE);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), empty);
    }
    else {
        g_auto(GStrv) items = g_strsplit(list, "\n", -1);
        for (guint i = 0; items[i]; ++i) {
            if (!*items[i]) continue;
            GtkWidget *item = gtk_menu_item_new_with_label(items[i]);
            g_object_set_data_full(G_OBJECT(item), "fsearch-query", g_strdup(items[i]), g_free);
            g_signal_connect(item, "activate", G_CALLBACK(on_saved_search_activated), win);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        }
    }
    gtk_widget_show_all(menu);
    return menu;
}

static void
refresh_saved_search_menus(FsearchApplicationWindow *win) {
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    GtkWidget *history_menu = create_saved_search_menu(win, config->search_history, _("No recent searches"), FALSE);
    GtkWidget *favorites_menu = create_saved_search_menu(win, config->favorite_searches, _("No favorite searches"), TRUE);
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(win->history_button), history_menu);
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(win->favorites_button), favorites_menu);
    GtkWidget *views_menu = create_views_menu(win, config->saved_views);
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(win->views_button), views_menu);
}

static void
record_search(FsearchApplicationWindow *win) {
    const char *query = gtk_entry_get_text(GTK_ENTRY(win->search_entry));
    if (!query || !*query) return;
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    char *updated = string_list_prepend_unique(config->search_history, query, 30);
    g_free(config->search_history);
    config->search_history = updated;
    refresh_saved_search_menus(win);
    config_save(config);
}

static void
on_favorite_search_toggled(GtkWidget *widget, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    const char *query = gtk_entry_get_text(GTK_ENTRY(win->search_entry));
    if (!query || !*query) return;
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    if (string_list_contains(config->favorite_searches, query)) {
        g_auto(GStrv) items = g_strsplit(config->favorite_searches, "\n", -1);
        GString *remaining = g_string_new(NULL);
        for (guint i = 0; items[i]; ++i) {
            if (*items[i] && g_strcmp0(items[i], query) != 0) {
                if (remaining->len) g_string_append_c(remaining, '\n');
                g_string_append(remaining, items[i]);
            }
        }
        g_free(config->favorite_searches);
        config->favorite_searches = g_string_free(remaining, FALSE);
    }
    else {
        char *updated = string_list_prepend_unique(config->favorite_searches, query, 50);
        g_free(config->favorite_searches);
        config->favorite_searches = updated;
    }
    refresh_saved_search_menus(win);
    config_save(config);
}

static void
on_search_example_activated(GtkMenuItem *item, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    const char *query = g_object_get_data(G_OBJECT(item), "fsearch-query");
    if (query) {
        gtk_entry_set_text(GTK_ENTRY(win->search_entry), query);
        gtk_editable_set_position(GTK_EDITABLE(win->search_entry), -1);
        gtk_widget_grab_focus(win->search_entry);
        if (!fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT)->search_as_you_type) {
            perform_search(win);
        }
    }
}

static void
on_search_syntax_reference_activated(GtkMenuItem *item, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    g_autoptr(GError) error = NULL;
    if (!gtk_show_uri_on_window(GTK_WINDOW(win),
                                "https://github.com/cboxdoerfer/fsearch/wiki/Search-syntax",
                                GDK_CURRENT_TIME,
                                &error)) {
        g_warning("Failed to open search syntax reference: %s", error->message);
    }
}

static GtkWidget *
create_search_examples_menu(FsearchApplicationWindow *win) {
    static const struct {
        const char *label;
        const char *query;
    } examples[] = {
        {N_("Images: JPG or PNG"), "ext:jpg;png"},
        {N_("Large MP4 videos"), "ext:mp4 size:>1gb"},
        {N_("PDF files using RegEx"), "file:regex:\".+\\.pdf$\""},
        {N_("Files modified last month"), "dm:lastmonth"},
        {N_("Exclude temporary files"), "NOT ext:tmp"},
        {N_("Group alternatives with OR"), "(mum OR dad) ext:jpg;png"},
    };
    GtkWidget *menu = gtk_menu_new();
    for (guint i = 0; i < G_N_ELEMENTS(examples); ++i) {
        GtkWidget *item = gtk_menu_item_new_with_label(_(examples[i].label));
        g_object_set_data_full(G_OBJECT(item), "fsearch-query", g_strdup(examples[i].query), g_free);
        g_signal_connect(item, "activate", G_CALLBACK(on_search_example_activated), win);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    GtkWidget *reference = gtk_menu_item_new_with_label(_("Search syntax reference…"));
    g_signal_connect(reference, "activate", G_CALLBACK(on_search_syntax_reference_activated), win);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), reference);
    gtk_widget_show_all(menu);
    return menu;
}

static void
on_saved_view_activated(GtkMenuItem *item, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    const char *layout = g_object_get_data(G_OBJECT(item), "fsearch-layout");
    if (layout) {
        fsearch_list_view_apply_serialized_columns(win->result_view->list_view, layout);
    }
}

static void
on_save_view_dialog_response(GtkDialog *dialog, gint response, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    if (response == GTK_RESPONSE_ACCEPT) {
        GtkWidget *entry = g_object_get_data(G_OBJECT(dialog), "fsearch-name-entry");
        const char *name = gtk_entry_get_text(GTK_ENTRY(entry));
        if (name && *name && !strpbrk(name, "=\n")) {
            FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
            g_autofree char *layout = fsearch_list_view_serialize_columns(win->result_view->list_view);
            g_autofree char *record = g_strdup_printf("%s=%s", name, layout);
            GString *updated = g_string_new(record);
            if (config->saved_views && *config->saved_views) {
                g_auto(GStrv) lines = g_strsplit(config->saved_views, "\n", -1);
                for (guint i = 0; lines[i]; ++i) {
                    if (!*lines[i]) continue;
                    char *separator = strchr(lines[i], '=');
                    if (separator && (gsize)(separator - lines[i]) == strlen(name)
                        && strncmp(lines[i], name, strlen(name)) == 0) continue;
                    g_string_append_c(updated, '\n');
                    g_string_append(updated, lines[i]);
                }
            }
            g_free(config->saved_views);
            config->saved_views = g_string_free(updated, FALSE);
            config_save(config);
            refresh_saved_search_menus(win);
        }
    }
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

static void
on_save_view_activated(GtkMenuItem *item, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    GtkWidget *dialog = gtk_dialog_new_with_buttons(_("Save Current View"),
                                                    GTK_WINDOW(win),
                                                    GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                                    _("Cancel"),
                                                    GTK_RESPONSE_CANCEL,
                                                    _("Save"),
                                                    GTK_RESPONSE_ACCEPT,
                                                    NULL);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), _("View name"));
    gtk_widget_set_margin_start(entry, 12);
    gtk_widget_set_margin_end(entry, 12);
    gtk_widget_set_margin_top(entry, 12);
    gtk_widget_set_margin_bottom(entry, 12);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry, TRUE, TRUE, 0);
    g_object_set_data(G_OBJECT(dialog), "fsearch-name-entry", entry);
    g_signal_connect(dialog, "response", G_CALLBACK(on_save_view_dialog_response), win);
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(entry);
}

static GtkWidget *
create_views_menu(FsearchApplicationWindow *win, const char *saved_views) {
    GtkWidget *menu = gtk_menu_new();
    GtkWidget *save = gtk_menu_item_new_with_label(_("Save Current View…"));
    g_signal_connect(save, "activate", G_CALLBACK(on_save_view_activated), win);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), save);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    if (saved_views && *saved_views) {
        g_auto(GStrv) lines = g_strsplit(saved_views, "\n", -1);
        for (guint i = 0; lines[i]; ++i) {
            char *separator = strchr(lines[i], '=');
            if (!separator) continue;
            *separator = '\0';
            GtkWidget *item = gtk_menu_item_new_with_label(lines[i]);
            g_object_set_data_full(G_OBJECT(item), "fsearch-layout", g_strdup(separator + 1), g_free);
            g_signal_connect(item, "activate", G_CALLBACK(on_saved_view_activated), win);
            gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        }
    }
    gtk_widget_show_all(menu);
    return menu;
}

static void
on_search_entry_changed(GtkEntry *entry, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    if (config->search_as_you_type) {
        perform_search(win);
    }
}

static char *
on_listview_query_tooltip(PangoLayout *layout,
                          uint32_t row_height,
                          uint32_t row_idx,
                          FsearchListViewColumn *col,
                          gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    return fsearch_result_view_query_tooltip(win->result_view, row_idx, col, layout, row_height);
}

static void
on_listview_draw_row(cairo_t *cr,
                     GdkWindow *bin_window,
                     PangoLayout *layout,
                     GtkStyleContext *context,
                     GList *columns,
                     cairo_rectangle_int_t *rect,
                     uint32_t row,
                     gboolean row_selected,
                     gboolean row_focused,
                     gboolean row_hovered,
                     gboolean right_to_left_text,
                     gpointer user_data) {
    if (!columns) {
        return;
    }

    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);

    fsearch_result_view_draw_row(win->result_view,
                                 cr,
                                 bin_window,
                                 layout,
                                 context,
                                 columns,
                                 rect,
                                 row,
                                 row_selected,
                                 row_focused,
                                 row_hovered,
                                 right_to_left_text);
}

static void
on_listview_sort(int sort_order, FsearchSortDirection sort_direction, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(win));

    if (win->work_sort) {
        fsearch_database_work_cancel(win->work_sort);
    }
    g_clear_pointer(&win->work_sort, fsearch_database_work_unref);
    win->work_sort = fsearch_database_work_new_sort(win_id, sort_order, sort_direction);

    fsearch_database_queue_work(win->db, win->work_sort);
}

static void
add_columns(FsearchListView *view, FsearchConfig *config) {
    const bool restore = config->restore_column_config;
    FsearchListViewColumn *checkbox_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_CHECKBOX,
                                                                       "☑",
                                                                       PANGO_ALIGN_CENTER,
                                                                       PANGO_ELLIPSIZE_NONE,
                                                                       restore ? config->show_checkbox_column : TRUE,
                                                                       FALSE,
                                                                       64);
    fsearch_list_view_column_set_tooltip(checkbox_col, _("Check boxes to select rows. Click here to select or unselect all."));
    FsearchListViewColumn *thumbnail_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_THUMBNAIL,
                                                                        _("Thumbnail"),
                                                                        PANGO_ALIGN_CENTER,
                                                                        PANGO_ELLIPSIZE_NONE,
                                                                        TRUE,
                                                                        FALSE,
                                                                        64);
    FsearchListViewColumn *name_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_NAME,
                                                                   _("Name"),
                                                                   PANGO_ALIGN_LEFT,
                                                                   PANGO_ELLIPSIZE_END,
                                                                   TRUE,
                                                                   TRUE,
                                                                   restore ? config->name_column_width : 250);
    FsearchListViewColumn *path_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_PATH,
                                                                   _("Path"),
                                                                   PANGO_ALIGN_LEFT,
                                                                   PANGO_ELLIPSIZE_END,
                                                                   restore ? config->show_path_column : TRUE,
                                                                   FALSE,
                                                                   restore ? config->path_column_width : 250);
    FsearchListViewColumn *size_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_SIZE,
                                                                   _("Size"),
                                                                   PANGO_ALIGN_RIGHT,
                                                                   PANGO_ELLIPSIZE_END,
                                                                   restore ? config->show_size_column : TRUE,
                                                                   FALSE,
                                                                   restore ? config->size_column_width : 75);
    FsearchListViewColumn *type_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_FILETYPE,
                                                                   _("Type"),
                                                                   PANGO_ALIGN_LEFT,
                                                                   PANGO_ELLIPSIZE_END,
                                                                   restore ? config->show_type_column : FALSE,
                                                                   FALSE,
                                                                   restore ? config->type_column_width : 100);
    FsearchListViewColumn *ext_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_EXTENSION,
                                                                  _("Extension"),
                                                                  PANGO_ALIGN_LEFT,
                                                                  PANGO_ELLIPSIZE_END,
                                                                  restore ? config->show_extension_column : TRUE,
                                                                  FALSE,
                                                                  restore ? config->extension_column_width : 100);
    FsearchListViewColumn *path_length_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_PATH_LENGTH,
                                                                          _("Path Length"),
                                                                          PANGO_ALIGN_RIGHT,
                                                                          PANGO_ELLIPSIZE_END,
                                                                          restore ? config->show_path_length_column : FALSE,
                                                                          FALSE,
                                                                          restore ? config->path_length_column_width : 100);
    FsearchListViewColumn *duration_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_DURATION,
                                                                       _("Duration"),
                                                                       PANGO_ALIGN_RIGHT,
                                                                       PANGO_ELLIPSIZE_END,
                                                                       restore ? config->show_duration_column : FALSE,
                                                                       FALSE,
                                                                       restore ? config->duration_column_width : 100);
    FsearchListViewColumn *resolution_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_RESOLUTION,
                                                                  _("Resolution"),
                                                                  PANGO_ALIGN_LEFT,
                                                                  PANGO_ELLIPSIZE_END,
                                                                  restore ? config->show_resolution_column : FALSE,
                                                                  FALSE,
                                                                  restore ? config->resolution_column_width : 100);
    FsearchListViewColumn *video_codec_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_VIDEO_CODEC,
                                                                  _("Video Codec"),
                                                                  PANGO_ALIGN_LEFT,
                                                                  PANGO_ELLIPSIZE_END,
                                                                  restore ? config->show_video_codec_column : FALSE,
                                                                  FALSE,
                                                                  restore ? config->video_codec_column_width : 100);
    FsearchListViewColumn *bitrate_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_BITRATE,
                                                                  _("Bitrate"),
                                                                  PANGO_ALIGN_RIGHT,
                                                                  PANGO_ELLIPSIZE_END,
                                                                  restore ? config->show_bitrate_column : FALSE,
                                                                  FALSE,
                                                                  restore ? config->bitrate_column_width : 100);
    FsearchListViewColumn *fps_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_FPS,
                                                                  _("FPS"),
                                                                  PANGO_ALIGN_RIGHT,
                                                                  PANGO_ELLIPSIZE_END,
                                                                  restore ? config->show_fps_column : FALSE,
                                                                  FALSE,
                                                                  restore ? config->fps_column_width : 70);
    FsearchListViewColumn *changed_col = fsearch_list_view_column_new(DATABASE_INDEX_PROPERTY_MODIFICATION_TIME,
                                                                      _("Date Modified"),
                                                                      PANGO_ALIGN_RIGHT,
                                                                      PANGO_ELLIPSIZE_END,
                                                                      restore ? config->show_modified_column : TRUE,
                                                                      FALSE,
                                                                      restore ? config->modified_column_width : 125);

    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), checkbox_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), thumbnail_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), name_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), path_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), ext_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), type_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), path_length_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), duration_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), resolution_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), video_codec_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), bitrate_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), fps_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), size_col);
    fsearch_list_view_append_column(FSEARCH_LIST_VIEW(view), changed_col);
    fsearch_list_view_column_set_tooltip(type_col,
                                         _("Sorting by <b>Type</b> can take a few seconds with many results.\n\n"
                                           "This sort order is not persistent, it will be reset when the search term "
                                           "changes."));
    fsearch_list_view_column_set_emblem(type_col, "emblem-important-symbolic", TRUE);

    fsearch_list_view_set_checkbox_column_type(FSEARCH_LIST_VIEW(view), DATABASE_INDEX_PROPERTY_CHECKBOX);
    fsearch_list_view_set_rename_column_type(FSEARCH_LIST_VIEW(view), DATABASE_INDEX_PROPERTY_NAME);

    // The order of the columns which was set by dragging the headers last time
    if (restore && config->column_order && config->column_order[0] != '\0') {
        g_auto(GStrv) parts = g_strsplit(config->column_order, ",", -1);
        g_autoptr(GArray) types = g_array_new(FALSE, FALSE, sizeof(int));
        for (guint i = 0; parts[i]; ++i) {
            const int type = atoi(parts[i]);
            if (type > 0 && type < NUM_DATABASE_INDEX_PROPERTIES) {
                g_array_append_val(types, type);
            }
        }
        fsearch_list_view_set_column_order(FSEARCH_LIST_VIEW(view), (const int *)types->data, types->len);
    }
}

// ---- Renaming a file or folder in the list ----------------------------------------------------------------------

typedef struct {
    FsearchApplicationWindow *win;
    GtkWidget *popover;
    GtkWidget *entry;
    GtkWidget *error_label;
    char *old_path;
    char *old_name;
    bool is_dir;
} RenameContext;

static void
rename_context_free(gpointer data) {
    RenameContext *ctx = data;
    g_free(ctx->old_path);
    g_free(ctx->old_name);
    g_free(ctx);
}

static gboolean
destroy_popover_idle(gpointer data) {
    gtk_widget_destroy(GTK_WIDGET(data));
    g_object_unref(data);
    return G_SOURCE_REMOVE;
}

static void
on_rename_popover_closed(GtkPopover *popover, gpointer user_data) {
    g_idle_add(destroy_popover_idle, g_object_ref(popover));
}

static void
rename_show_error(RenameContext *ctx, const char *message) {
    gtk_label_set_text(GTK_LABEL(ctx->error_label), message);
    gtk_widget_show(ctx->error_label);
}

static void
rename_commit(RenameContext *ctx) {
    g_autofree char *new_name = g_strdup(gtk_entry_get_text(GTK_ENTRY(ctx->entry)));
    g_strstrip(new_name);

    if (!strcmp(new_name, ctx->old_name)) {
        gtk_popover_popdown(GTK_POPOVER(ctx->popover));
        return;
    }
    if (*new_name == '\0' || !strcmp(new_name, ".") || !strcmp(new_name, "..")) {
        rename_show_error(ctx, _("This isn't a valid name"));
        return;
    }
    if (strchr(new_name, G_DIR_SEPARATOR) || strlen(new_name) > 255) {
        rename_show_error(ctx, _("A name can't contain / and can't be longer than 255 bytes"));
        return;
    }

    g_autofree char *parent = g_path_get_dirname(ctx->old_path);
    g_autofree char *new_path = g_build_filename(parent, new_name, NULL);
    if (g_file_test(new_path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK)) {
        rename_show_error(ctx, _("A file or folder with this name already exists"));
        return;
    }

    // The file is renamed on disk, never overwriting anything
    g_autoptr(GFile) source = g_file_new_for_path(ctx->old_path);
    g_autoptr(GFile) target = g_file_new_for_path(new_path);
    g_autoptr(GError) error = NULL;
    if (!g_file_move(source, target, G_FILE_COPY_NOFOLLOW_SYMLINKS | G_FILE_COPY_NO_FALLBACK_FOR_MOVE, NULL, NULL, NULL, &error)) {
        rename_show_error(ctx, error ? error->message : _("The file couldn't be renamed"));
        return;
    }

    // What the program knows about the file follows the new name
    if (!ctx->is_dir) {
        fsearch_media_info_rename(ctx->old_path, new_path);
    }
    fsearch_database_apply_rename(ctx->win->db, ctx->old_path, new_name, ctx->is_dir);
    gtk_popover_popdown(GTK_POPOVER(ctx->popover));
}

static void
on_rename_entry_activate(GtkEntry *entry, gpointer user_data) {
    rename_commit(user_data);
}

static void
on_rename_ok_clicked(GtkButton *button, gpointer user_data) {
    rename_commit(user_data);
}

static void
on_rename_cancel_clicked(GtkButton *button, gpointer user_data) {
    RenameContext *ctx = user_data;
    gtk_popover_popdown(GTK_POPOVER(ctx->popover));
}

static void
on_listview_rename_requested(FsearchListView *view, gint row_idx, gint x, gint y, gint width, gint height, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_autoptr(FsearchDatabaseEntryInfo) info = fsearch_application_window_get_entry_info_for_row(win, row_idx);
    if (!info) {
        return;
    }
    GString *name = fsearch_database_entry_info_get_name(info);
    GString *path = fsearch_database_entry_info_get_path_full(info);
    if (!name || !path) {
        return;
    }

    RenameContext *ctx = g_new0(RenameContext, 1);
    ctx->win = win;
    ctx->old_path = g_strdup(path->str);
    ctx->old_name = g_strdup(name->str);
    ctx->is_dir = fsearch_database_entry_info_get_entry_type(info) == DATABASE_ENTRY_TYPE_FOLDER;

    ctx->popover = gtk_popover_new(GTK_WIDGET(view));
    g_object_set_data_full(G_OBJECT(ctx->popover), "rename-context", ctx, rename_context_free);
    GdkRectangle cell = {x, y, width, height};
    gtk_popover_set_pointing_to(GTK_POPOVER(ctx->popover), &cell);
    gtk_popover_set_position(GTK_POPOVER(ctx->popover), GTK_POS_BOTTOM);
    g_signal_connect(ctx->popover, "closed", G_CALLBACK(on_rename_popover_closed), NULL);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(box), 6);
    gtk_container_add(GTK_CONTAINER(ctx->popover), box);

    ctx->error_label = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(ctx->error_label), "fsearch-filter-warning");
    gtk_label_set_line_wrap(GTK_LABEL(ctx->error_label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(ctx->error_label), 40);
    gtk_widget_set_no_show_all(ctx->error_label, TRUE);

    if (!fsearch_database_can_rename_path(win->db, ctx->old_path)) {
        GtkWidget *label = gtk_label_new(_("The top folder of an indexed location can't be renamed here."));
        gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(label), 40);
        gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
        gtk_widget_show_all(box);
        gtk_popover_popup(GTK_POPOVER(ctx->popover));
        return;
    }

    ctx->entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(ctx->entry), ctx->old_name);
    gtk_widget_set_size_request(ctx->entry, MAX(width, 300), -1);
    g_signal_connect(ctx->entry, "activate", G_CALLBACK(on_rename_entry_activate), ctx);
    gtk_box_pack_start(GTK_BOX(box), ctx->entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), ctx->error_label, FALSE, FALSE, 0);

    // The buttons below the text box
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    GtkWidget *cancel_button = gtk_button_new_with_label(_("Cancel"));
    GtkWidget *ok_button = gtk_button_new_with_label(_("OK"));
    gtk_style_context_add_class(gtk_widget_get_style_context(ok_button), GTK_STYLE_CLASS_SUGGESTED_ACTION);
    g_signal_connect(cancel_button, "clicked", G_CALLBACK(on_rename_cancel_clicked), ctx);
    g_signal_connect(ok_button, "clicked", G_CALLBACK(on_rename_ok_clicked), ctx);
    gtk_box_pack_start(GTK_BOX(buttons), cancel_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(buttons), ok_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 0);
    gtk_widget_show_all(box);
    gtk_popover_popup(GTK_POPOVER(ctx->popover));

    // Like in file managers: only the name without the extension is selected
    const char *dot = ctx->is_dir ? NULL : strrchr(ctx->old_name, '.');
    glong end = (dot && dot != ctx->old_name) ? g_utf8_pointer_to_offset(ctx->old_name, dot) : -1;
    gtk_widget_grab_focus(ctx->entry);
    gtk_editable_select_region(GTK_EDITABLE(ctx->entry), 0, (gint)end);
}

// Remembers the order of the columns after it was changed with the mouse
static void
on_listview_columns_reordered(FsearchListView *view, gpointer user_data) {
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    g_autoptr(GArray) types = fsearch_list_view_get_column_order(view);
    GString *order = g_string_new(NULL);
    for (guint i = 0; i < types->len; ++i) {
        if (i > 0) {
            g_string_append_c(order, ',');
        }
        g_string_append_printf(order, "%d", g_array_index(types, int, i));
    }
    g_free(config->column_order);
    config->column_order = g_string_free(order, FALSE);
}

static guint
on_listview_row_num_selected(gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    return fsearch_application_window_get_num_selected(win);
}

static void
on_listview_row_unselect_all(gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    modify_selection(win, FSEARCH_SELECTION_TYPE_CLEAR, 0, 0);
}

static void
on_listview_row_toggle_range(int start_row, int end_row, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    modify_selection(win, FSEARCH_SELECTION_TYPE_TOGGLE_RANGE, start_row, end_row);
}

static void
on_listview_row_select_range(int start_row, int end_row, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    modify_selection(win, FSEARCH_SELECTION_TYPE_SELECT_RANGE, start_row, end_row);
}

static void
on_listview_row_select_toggle(int row, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    modify_selection(win, FSEARCH_SELECTION_TYPE_TOGGLE, row, 0);
}

static void
on_listview_row_select(int row, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);
    modify_selection(win, FSEARCH_SELECTION_TYPE_SELECT, row, 0);
}

static gboolean
on_listview_row_is_selected(int row, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(user_data);

    g_autoptr(FsearchDatabaseEntryInfo) info = NULL;
    // TODO: handle async case where entry info isn't ready yet or maybe use blocking call?
    if (fsearch_database_try_get_item_info(win->result_view->db,
                                           win->result_view->view_id,
                                           row,
                                           FSEARCH_DATABASE_ENTRY_INFO_FLAG_SELECTED,
                                           &info)
        == FSEARCH_RESULT_SUCCESS) {
        return info ? fsearch_database_entry_info_get_selected(info) : FALSE;
    }
    return FALSE;
}

static void
fsearch_application_window_init_overlays(FsearchApplicationWindow *win) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    g_autoptr(GtkBuilder) builder = gtk_builder_new_from_resource("/io/github/cboxdoerfer/fsearch/ui/"
                                                                  "fsearch_overlay.ui");

    win->main_database_overlay_stack = GTK_WIDGET(gtk_builder_get_object(builder, "main_database_overlay_stack"));
    win->main_search_overlay_stack = GTK_WIDGET(gtk_builder_get_object(builder, "main_search_overlay_stack"));

    // Overlay when no search results are found
    win->overlay_results_empty = GTK_WIDGET(gtk_builder_get_object(builder, "overlay_results_empty"));

    // Overlay when database is empty
    win->overlay_database_empty = GTK_WIDGET(gtk_builder_get_object(builder, "overlay_database_empty"));

    // Overlay when search query is empty
    win->overlay_query_empty = GTK_WIDGET(gtk_builder_get_object(builder, "overlay_query_empty"));

    // Overlay when database is updating
    win->overlay_database_updating = GTK_WIDGET(gtk_builder_get_object(builder, "overlay_database_updating"));

    // Overlay when database is loading
    win->overlay_database_loading = GTK_WIDGET(gtk_builder_get_object(builder, "overlay_database_loading"));

    // Overlay when results are being sorted
    win->overlay_results_sorting = GTK_WIDGET(gtk_builder_get_object(builder, "overlay_results_sorting"));

    gtk_stack_add_named(GTK_STACK(win->main_stack), win->overlay_results_sorting, "overlay_results_sorting");
    gtk_stack_add_named(GTK_STACK(win->main_stack), win->main_database_overlay_stack, "overlay_database_stack");

    gtk_overlay_add_overlay(GTK_OVERLAY(win->main_result_overlay), win->main_search_overlay_stack);
    gtk_stack_set_visible_child(GTK_STACK(win->main_stack), win->main_database_overlay_stack);

    gtk_widget_show(win->main_stack);
}

static void
fsearch_application_window_init_listview(FsearchApplicationWindow *win) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);

    GtkAdjustment *hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(win->listview_scrolled_window));
    GtkAdjustment *vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(win->listview_scrolled_window));
    FsearchListView *list_view = fsearch_list_view_new(hadj, vadj);
    gtk_container_add(GTK_CONTAINER(win->listview_scrolled_window), GTK_WIDGET(list_view));

    gtk_widget_show(GTK_WIDGET(list_view));
    fsearch_list_view_set_query_tooltip_func(list_view, on_listview_query_tooltip, win);
    fsearch_list_view_set_draw_row_func(list_view, on_listview_draw_row, win);
    fsearch_list_view_set_sort_func(list_view, on_listview_sort, win);
    fsearch_list_view_set_selection_handlers(list_view,
                                             on_listview_row_is_selected,
                                             on_listview_row_select,
                                             on_listview_row_select_toggle,
                                             on_listview_row_select_range,
                                             on_listview_row_toggle_range,
                                             on_listview_row_unselect_all,
                                             on_listview_row_num_selected,
                                             win);
    fsearch_list_view_set_single_click_activate(list_view, config->single_click_open);
    fsearch_list_view_set_row_height_mode(list_view, config->row_height_mode);
    gtk_widget_set_has_tooltip(GTK_WIDGET(list_view), config->enable_list_tooltips);

    add_columns(list_view, config);

    g_signal_connect_object(list_view, "row-popup", G_CALLBACK(on_fsearch_list_view_popup), win, G_CONNECT_AFTER);
    g_signal_connect_object(list_view, "columns-reordered", G_CALLBACK(on_listview_columns_reordered), win, G_CONNECT_AFTER);
    g_signal_connect_object(list_view, "rename-requested", G_CALLBACK(on_listview_rename_requested), win, G_CONNECT_AFTER);
    g_signal_connect_object(list_view, "row-activated", G_CALLBACK(on_fsearch_list_view_row_activated), win, G_CONNECT_AFTER);
    g_signal_connect(list_view, "key-press-event", G_CALLBACK(on_listview_key_press_event), win);

    win->result_view->list_view = list_view;
}

static void
on_database_changed(FsearchDatabase *db2, FsearchDatabaseInfo *info, gpointer user_data) {
    FsearchApplicationWindow *win = (FsearchApplicationWindow *)user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    const uint32_t num_items = fsearch_database_info_get_num_entries(info);

    fsearch_window_set_overlay_for_database_state(win, num_items);
}

static void
on_database_update_finished(FsearchDatabase *db2, FsearchDatabaseInfo *info, gpointer user_data) {
    FsearchApplicationWindow *win = (FsearchApplicationWindow *)user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    fsearch_window_listview_set_empty(win);
    fsearch_statusbar_set_num_search_results(FSEARCH_STATUSBAR(win->statusbar), 0);

    GtkWidget *update_database_button = gtk_stack_get_child_by_name(GTK_STACK(win->popover_update_button_stack),
                                                                    "update_database");
    if (update_database_button) {
        gtk_stack_set_visible_child(GTK_STACK(win->popover_update_button_stack), update_database_button);
    }

    const uint32_t num_items = fsearch_database_info_get_num_entries(info);

    fsearch_window_set_overlay_for_database_state(win, num_items);

    perform_search(win);
}

static void
on_database_load_started(FsearchDatabase *db2, gpointer user_data) {
    FsearchApplicationWindow *win = (FsearchApplicationWindow *)user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    database_load_started(win);
}

static void
on_database_scan_started(FsearchDatabase *db2, gpointer user_data) {
    FsearchApplicationWindow *win = (FsearchApplicationWindow *)user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    database_scan_started(win);
}

static void
fsearch_application_window_init(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));

    gtk_widget_init_template(GTK_WIDGET(self));

    // Panel with filters, below the search entry and above the results
    self->filter_panel = fsearch_filter_panel_widget_new(on_filter_panel_changed, on_filter_panel_analyze, on_filter_panel_suggestion, self);
    fsearch_filter_panel_widget_set_smart_matching(self->filter_panel,
                                                   fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT)->smart_matching);
    gtk_box_pack_start(GTK_BOX(self->main_box), self->filter_panel, FALSE, TRUE, 0);
    gtk_box_reorder_child(GTK_BOX(self->main_box), self->filter_panel, 1);

    self->filter_panel_button = gtk_toggle_button_new_with_label(_("Filters"));
    gtk_widget_set_tooltip_text(self->filter_panel_button, _("Show or hide the filter panel (Ctrl+Shift+F)"));
    g_signal_connect(self->filter_panel_button, "toggled", G_CALLBACK(on_filter_panel_button_toggled), self);
    gtk_box_pack_end(GTK_BOX(self->search_box), self->filter_panel_button, FALSE, FALSE, 0);
    gtk_widget_show(self->filter_panel_button);

    self->history_button = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(self->history_button), _("History"));
    gtk_widget_set_tooltip_text(self->history_button, _("Recent searches"));
    gtk_box_pack_end(GTK_BOX(self->search_box), self->history_button, FALSE, FALSE, 0);
    gtk_widget_show(self->history_button);

    self->favorites_button = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(self->favorites_button), _("Favorites"));
    gtk_widget_set_tooltip_text(self->favorites_button, _("Favorite searches"));
    gtk_box_pack_end(GTK_BOX(self->search_box), self->favorites_button, FALSE, FALSE, 0);
    gtk_widget_show(self->favorites_button);

    self->views_button = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(self->views_button), _("Views"));
    gtk_widget_set_tooltip_text(self->views_button, _("Saved column layouts"));
    gtk_box_pack_end(GTK_BOX(self->search_box), self->views_button, FALSE, FALSE, 0);
    gtk_widget_show(self->views_button);

    self->examples_button = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(self->examples_button), _("Examples"));
    gtk_widget_set_tooltip_text(self->examples_button, _("Search query examples and syntax help"));
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(self->examples_button), create_search_examples_menu(self));
    gtk_box_pack_end(GTK_BOX(self->search_box), self->examples_button, FALSE, FALSE, 0);
    gtk_widget_show(self->examples_button);
    refresh_saved_search_menus(self);

    guint id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(self));
    self->result_view = fsearch_result_view_new(id);

    self->statusbar = GTK_WIDGET(fsearch_statusbar_new());
    gtk_box_pack_end(GTK_BOX(self->main_box), self->statusbar, FALSE, TRUE, 0);

    fsearch_window_actions_init(self);
    fsearch_application_window_init_listview(self);
    fsearch_application_window_init_overlays(self);

    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    self->db = fsearch_application_get_db(app);
    g_signal_connect_object(self->db, "search-started", G_CALLBACK(on_search_started), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "search-finished", G_CALLBACK(on_search_finished), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "sort-started", G_CALLBACK(on_sort_started), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "sort-finished", G_CALLBACK(on_sort_finished), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "scan-started", G_CALLBACK(on_database_scan_started), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "scan-finished", G_CALLBACK(on_database_update_finished), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "database-changed", G_CALLBACK(on_database_changed), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "load-started", G_CALLBACK(on_database_load_started), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "load-finished", G_CALLBACK(on_database_update_finished), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "selection-changed", G_CALLBACK(on_selection_changed), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "apply-started", G_CALLBACK(on_database_apply_started), self, G_CONNECT_AFTER);
    g_signal_connect_object(self->db, "apply-finished", G_CALLBACK(on_database_apply_finished), self, G_CONNECT_AFTER);
}

static void
on_filter_combobox_changed(GtkComboBox *widget, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    int active = gtk_combo_box_get_active(GTK_COMBO_BOX(win->filter_combobox));
    char *active_filter_name = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(win->filter_combobox));
    if (active_filter_name) {
        g_clear_pointer(&win->active_filter_name, free);
        win->active_filter_name = active_filter_name;
    }
    fsearch_statusbar_set_filter(FSEARCH_STATUSBAR(win->statusbar), active ? active_filter_name : NULL);

    perform_search(win);
}

static gboolean
on_search_entry_key_press_event(GtkWidget *widget, GdkEvent *event, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    guint keyval;
    gdk_event_get_keyval(event, &keyval);
    if (keyval == GDK_KEY_Down) {
        const gint cursor_idx = fsearch_list_view_get_cursor(win->result_view->list_view);
        gtk_widget_grab_focus(GTK_WIDGET(win->result_view->list_view));
        fsearch_list_view_set_cursor(win->result_view->list_view, cursor_idx);
        return TRUE;
    }
    return FALSE;
}

static void
on_search_entry_activate(GtkButton *widget, gpointer user_data) {
    FsearchApplicationWindow *win = user_data;
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    record_search(win);
    if (config->search_as_you_type) {
        // select the first entry in the result list if the selection is empty
        fsearch_window_actions_update(win);
        GActionGroup *group = G_ACTION_GROUP(win);
        g_action_group_activate_action(group, "open", NULL);
        gtk_widget_grab_focus(GTK_WIDGET(win->result_view->list_view));
    }
    else {
        perform_search(win);
    }
}

static gboolean
on_fsearch_window_delete_event(GtkWidget *widget, GdkEvent *event, gpointer user_data) {
    FsearchApplicationWindow *win = FSEARCH_APPLICATION_WINDOW(widget);
    fsearch_application_window_cancel_current_task(win);
    cancel_probes_ex(win, false);
    fsearch_result_view_cancel_media_probes(win->result_view);
    fsearch_application_window_prepare_shutdown(win);
    g_clear_pointer(&widget, gtk_widget_destroy);
    return TRUE;
}

static void
fsearch_application_window_class_init(FsearchApplicationWindowClass *klass) {
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

    object_class->constructed = fsearch_application_window_constructed;
    object_class->finalize = fsearch_application_window_finalize;

    gtk_widget_class_set_template_from_resource(widget_class, "/io/github/cboxdoerfer/fsearch/ui/fsearch_window.ui");
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, app_menu);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, filter_combobox);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, filter_revealer);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, headerbar_box);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, listview_scrolled_window);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, main_box);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, main_stack);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, main_result_overlay);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, menu_box);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, popover_update_button_stack);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, search_box);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, search_button_revealer);
    gtk_widget_class_bind_template_child(widget_class, FsearchApplicationWindow, search_entry);

    gtk_widget_class_bind_template_callback(widget_class, on_filter_combobox_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_fsearch_window_delete_event);
    gtk_widget_class_bind_template_callback(widget_class, on_search_entry_activate);
    gtk_widget_class_bind_template_callback(widget_class, on_search_entry_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_search_entry_key_press_event);
}

void
fsearch_application_window_apply_statusbar_revealer_config(FsearchApplicationWindow *win) {
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);
    GtkStyleContext *filter_style = gtk_widget_get_style_context(win->listview_scrolled_window);
    if (!config->show_statusbar) {
        gtk_style_context_add_class(filter_style, "results_frame_last");
    }
    else {
        gtk_style_context_remove_class(filter_style, "results_frame_last");
    }
    gtk_revealer_set_reveal_child(GTK_REVEALER(win->statusbar), config->show_statusbar);

    fsearch_statusbar_set_revealer_visibility(FSEARCH_STATUSBAR(win->statusbar),
                                              FSEARCH_STATUSBAR_REVEALER_MATCH_CASE,
                                              config->match_case);
    fsearch_statusbar_set_revealer_visibility(FSEARCH_STATUSBAR(win->statusbar),
                                              FSEARCH_STATUSBAR_REVEALER_REGEX,
                                              config->enable_regex);
    fsearch_statusbar_set_revealer_visibility(FSEARCH_STATUSBAR(win->statusbar),
                                              FSEARCH_STATUSBAR_REVEALER_SEARCH_IN_PATH,
                                              config->search_in_path);
}

void
fsearch_application_window_apply_search_revealer_config(FsearchApplicationWindow *win) {
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);
    GtkStyleContext *filter_style = gtk_widget_get_style_context(win->filter_combobox);
    if (config->show_search_button && config->show_filter) {
        gtk_style_context_add_class(filter_style, "filter_centered");
    }
    else {
        gtk_style_context_remove_class(filter_style, "filter_centered");
    }
    GtkStyleContext *entry_style = gtk_widget_get_style_context(win->search_entry);
    if (config->show_search_button || config->show_filter) {
        gtk_style_context_add_class(entry_style, "search_entry_has_neighbours");
    }
    else {
        gtk_style_context_remove_class(entry_style, "search_entry_has_neighbours");
    }

    gtk_revealer_set_reveal_child(GTK_REVEALER(win->filter_revealer), config->show_filter);
    gtk_revealer_set_reveal_child(GTK_REVEALER(win->search_button_revealer), config->show_search_button);
}

void
fsearch_application_window_update_query_flags(FsearchApplicationWindow *win) {
    apply_filter_config(win);
}

static FsearchDatabaseIndexProperty
get_sort_order_for_name(const char *name) {
    if (!name) {
        g_warning("[get_sort_order_for_name] name is nullptr");
        return DATABASE_INDEX_PROPERTY_NAME;
    }
    if (!strcmp(name, DATABASE_INDEX_PROPERTY_NAME_STRING)) {
        return DATABASE_INDEX_PROPERTY_NAME;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_PATH_STRING)) {
        return DATABASE_INDEX_PROPERTY_PATH;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_SIZE_STRING)) {
        return DATABASE_INDEX_PROPERTY_SIZE;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_MODIFICATION_TIME_STRING)) {
        return DATABASE_INDEX_PROPERTY_MODIFICATION_TIME;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_EXTENSION_STRING)) {
        return DATABASE_INDEX_PROPERTY_EXTENSION;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_FILETYPE_STRING)) {
        return DATABASE_INDEX_PROPERTY_FILETYPE;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_PATH_LENGTH_STRING)) {
        return DATABASE_INDEX_PROPERTY_PATH_LENGTH;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_DURATION_STRING)) {
        return DATABASE_INDEX_PROPERTY_DURATION;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_RESOLUTION_STRING)) {
        return DATABASE_INDEX_PROPERTY_RESOLUTION;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_VIDEO_CODEC_STRING)) {
        return DATABASE_INDEX_PROPERTY_VIDEO_CODEC;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_BITRATE_STRING)) {
        return DATABASE_INDEX_PROPERTY_BITRATE;
    }
    else if (!strcmp(name, DATABASE_INDEX_PROPERTY_FPS_STRING)) {
        return DATABASE_INDEX_PROPERTY_FPS;
    }
    else {
        return DATABASE_INDEX_PROPERTY_NAME;
    }
}

static char *
get_sort_name_for_type(FsearchDatabaseIndexProperty type) {
    const char *name = NULL;
    switch (type) {
    case DATABASE_INDEX_PROPERTY_NAME:
        name = DATABASE_INDEX_PROPERTY_NAME_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_PATH:
        name = DATABASE_INDEX_PROPERTY_PATH_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_MODIFICATION_TIME:
        name = DATABASE_INDEX_PROPERTY_MODIFICATION_TIME_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_EXTENSION:
        name = DATABASE_INDEX_PROPERTY_EXTENSION_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_FILETYPE:
        name = DATABASE_INDEX_PROPERTY_FILETYPE_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_PATH_LENGTH:
        name = DATABASE_INDEX_PROPERTY_PATH_LENGTH_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_DURATION:
        name = DATABASE_INDEX_PROPERTY_DURATION_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_RESOLUTION:
        name = DATABASE_INDEX_PROPERTY_RESOLUTION_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_VIDEO_CODEC:
        name = DATABASE_INDEX_PROPERTY_VIDEO_CODEC_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_BITRATE:
        name = DATABASE_INDEX_PROPERTY_BITRATE_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_FPS:
        name = DATABASE_INDEX_PROPERTY_FPS_STRING;
        break;
    case DATABASE_INDEX_PROPERTY_SIZE:
        name = DATABASE_INDEX_PROPERTY_SIZE_STRING;
        break;
    default:
        name = DATABASE_INDEX_PROPERTY_NAME_STRING;
    }
    return g_strdup(name);
}

void
fsearch_application_window_prepare_shutdown(gpointer self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    FsearchApplicationWindow *win = self;
    FsearchApplication *app = FSEARCH_APPLICATION_DEFAULT;
    FsearchConfig *config = fsearch_application_get_config(app);

    gint width = 850;
    gint height = 800;
    gtk_window_get_size(GTK_WINDOW(self), &width, &height);
    config->window_width = width;
    config->window_height = height;

    if (win->result_view && win->result_view->list_view) {
        FsearchListView *list_view = win->result_view->list_view;
        config->sort_ascending = fsearch_list_view_get_sort_direction(list_view) == FSEARCH_SORT_DIRECTION_ASCENDING ? true : false;

        if (config->sort_by) {
            g_clear_pointer(&config->sort_by, g_free);
        }
        config->sort_by = get_sort_name_for_type(fsearch_list_view_get_sort_order(list_view));

        // update the config with the widths of all columns whose width we can store
        const struct {
            int type;
            uint32_t *width;
        } columns[] = {
            {DATABASE_INDEX_PROPERTY_NAME, &config->name_column_width},
            {DATABASE_INDEX_PROPERTY_PATH, &config->path_column_width},
            {DATABASE_INDEX_PROPERTY_FILETYPE, &config->type_column_width},
            {DATABASE_INDEX_PROPERTY_EXTENSION, &config->extension_column_width},
            {DATABASE_INDEX_PROPERTY_PATH_LENGTH, &config->path_length_column_width},
            {DATABASE_INDEX_PROPERTY_DURATION, &config->duration_column_width},
            {DATABASE_INDEX_PROPERTY_RESOLUTION, &config->resolution_column_width},
            {DATABASE_INDEX_PROPERTY_VIDEO_CODEC, &config->video_codec_column_width},
            {DATABASE_INDEX_PROPERTY_BITRATE, &config->bitrate_column_width},
            {DATABASE_INDEX_PROPERTY_FPS, &config->fps_column_width},
            {DATABASE_INDEX_PROPERTY_SIZE, &config->size_column_width},
            {DATABASE_INDEX_PROPERTY_MODIFICATION_TIME, &config->modified_column_width},
        };
        for (int i = 0; i < G_N_ELEMENTS(columns); i++) {
            const FsearchListViewColumn *col = fsearch_list_view_get_first_column_for_type(list_view, columns[i].type);
            if (col) {
                *columns[i].width = col->width;
            }
        }
    }
}

void
fsearch_application_window_added(FsearchApplicationWindow *win, FsearchApplication *app) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));
    guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(win));

    if (win_id <= 0) {
        g_warning("[window_added] window isn't part of FsearchApplication");
        return;
    }

    win->result_view->view_id = win_id;

    FsearchConfig *config = fsearch_application_get_config(app);

    FsearchDatabaseIndexProperty sort_order = config->restore_sort_order ? get_sort_order_for_name(config->sort_by)
                                                                         : DATABASE_INDEX_PROPERTY_NAME;
    if (sort_order == DATABASE_INDEX_PROPERTY_FILETYPE || sort_order == DATABASE_INDEX_PROPERTY_PATH_LENGTH
        || fsearch_database_index_property_is_media(sort_order)) {
        // file type and path length order are not indexed, so it would make startup really slow
        // -> fall back to sort by name instead
        sort_order = DATABASE_INDEX_PROPERTY_NAME;
    }
    const FsearchSortDirection sort_direction = config->restore_sort_order
                                    ? (config->sort_ascending ? FSEARCH_SORT_DIRECTION_ASCENDING : FSEARCH_SORT_DIRECTION_DESCENDING)
                                    : FSEARCH_SORT_DIRECTION_ASCENDING;

    fsearch_window_apply_config(win);
    fsearch_list_view_set_config(win->result_view->list_view, 0, sort_order, sort_direction);
    perform_search(win);
}

void
fsearch_application_window_cancel_current_task(FsearchApplicationWindow *win) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));
    if (win->work_search) {
        fsearch_database_work_cancel(win->work_search);
    }
    if (win->work_sort) {
        fsearch_database_work_cancel(win->work_sort);
    }
}

void
fsearch_application_window_invert_selection(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    modify_selection(self, FSEARCH_SELECTION_TYPE_INVERT, 0, 0);
}

void
fsearch_application_window_unselect_all(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    modify_selection(self, FSEARCH_SELECTION_TYPE_CLEAR, 0, 0);
}

void
fsearch_application_window_select_all(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    modify_selection(self, FSEARCH_SELECTION_TYPE_ALL, 0, 0);
}

uint32_t
fsearch_application_window_get_num_selected(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));

    return self->num_folders_selected + self->num_files_selected;
}

void
fsearch_application_window_selection_for_each(FsearchApplicationWindow *self,
                                              FsearchDatabaseForeachFunc func,
                                              gpointer user_data) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));

    const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(self));
    fsearch_database_selection_foreach(self->db, win_id, func, user_data);
}

void
fsearch_application_window_results_foreach(FsearchApplicationWindow *self, FsearchDatabaseForeachFunc func, gpointer user_data) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));

    const guint win_id = gtk_application_window_get_id(GTK_APPLICATION_WINDOW(self));
    fsearch_database_results_foreach(self->db, win_id, func, user_data);
}

FsearchDatabaseEntryInfo *
fsearch_application_window_get_entry_info_for_row(FsearchApplicationWindow *self, uint32_t row_idx) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));

    return fsearch_result_view_get_entry_info(self->result_view, row_idx);
}

void
fsearch_application_window_focus_search_entry(FsearchApplicationWindow *win) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));
    // Make sure the entry also has focus and the text is selected
    gtk_widget_grab_focus(win->search_entry);
}

GtkEntry *
fsearch_application_window_get_search_entry(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    return GTK_ENTRY(self->search_entry);
}

void
fsearch_application_window_set_search_query(FsearchApplicationWindow *self, const char *query) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    gtk_entry_set_text(GTK_ENTRY(self->search_entry), query ? query : "");
    gtk_editable_set_position(GTK_EDITABLE(self->search_entry), -1);
    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    if (!config->search_as_you_type) {
        perform_search(self);
    }
}

FsearchStatusbar *
fsearch_application_window_get_statusbar(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    return FSEARCH_STATUSBAR(self->statusbar);
}

void
fsearch_application_window_set_database_index_progress(FsearchApplicationWindow *self, const char *text) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    fsearch_statusbar_set_database_index_text(FSEARCH_STATUSBAR(self->statusbar), text);
}

uint32_t
fsearch_application_window_get_num_rows(FsearchApplicationWindow *self) {
    if (self->result_view->list_view) {
        return fsearch_list_view_get_num_rows(self->result_view->list_view);
    }
    return 0;
}

gint
fsearch_application_window_get_active_filter(FsearchApplicationWindow *self) {
    return gtk_combo_box_get_active(GTK_COMBO_BOX(self->filter_combobox));
}

void
fsearch_application_window_set_active_filter(FsearchApplicationWindow *self, guint active_filter) {
    gtk_combo_box_set_active(GTK_COMBO_BOX(self->filter_combobox), (gint)active_filter);
}

void
fsearch_application_window_update_listview_config(FsearchApplicationWindow *win) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(win));

    FsearchConfig *config = fsearch_application_get_config(FSEARCH_APPLICATION_DEFAULT);
    fsearch_list_view_set_single_click_activate(win->result_view->list_view, config->single_click_open);
    fsearch_list_view_set_row_height_mode(win->result_view->list_view, config->row_height_mode);
    gtk_widget_set_has_tooltip(GTK_WIDGET(win->result_view->list_view), config->enable_list_tooltips);

    redraw_listview(win);
}

void
fsearch_application_window_toggle_filter_panel(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    GtkToggleButton *button = GTK_TOGGLE_BUTTON(self->filter_panel_button);
    gtk_toggle_button_set_active(button, !gtk_toggle_button_get_active(button));
}

void
fsearch_application_window_toggle_app_menu(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    GtkToggleButton *app_menu = GTK_TOGGLE_BUTTON(self->app_menu);
    gtk_toggle_button_set_active(app_menu, !gtk_toggle_button_get_active(app_menu));
}

FsearchListView *
fsearch_application_window_get_listview(FsearchApplicationWindow *self) {
    g_assert(FSEARCH_IS_APPLICATION_WINDOW(self));
    return self->result_view->list_view;
}

FsearchApplicationWindow *
fsearch_application_window_new(FsearchApplication *app) {
    g_assert(FSEARCH_IS_APPLICATION(app));
    return g_object_new(FSEARCH_APPLICATION_WINDOW_TYPE, "application", app, NULL);
}