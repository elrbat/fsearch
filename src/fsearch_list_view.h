#pragma once

#include "fsearch_sort_direction.h"

#include <gtk/gtk.h>
#include <stdint.h>

#define ROW_PADDING_Y 4
#define ROW_PADDING_X 3

G_BEGIN_DECLS

#define FSEARCH_TYPE_LIST_VIEW (fsearch_list_view_get_type())

G_DECLARE_FINAL_TYPE(FsearchListView, fsearch_list_view, FSEARCH, LIST_VIEW, GtkContainer)

G_END_DECLS

typedef struct {
    GtkWidget *button;
    GtkWidget *arrow;
    GtkWidget *emblem;
    FsearchListView *view;
    int type;
    char *name;
    gint width;
    gint effective_width;
    gboolean expand;
    gboolean visible;
    PangoAlignment alignment;
    PangoEllipsizeMode ellipsize_mode;

    GdkWindow *window;

    GtkGesture *popup_gesture;

    volatile gint ref_count;
} FsearchListViewColumn;

typedef char *
(*FsearchListViewQueryTooltipFunc)(PangoLayout *layout,
                                   uint32_t row_height,
                                   uint32_t row,
                                   FsearchListViewColumn *col,
                                   gpointer user_data);

typedef void
(*FsearchListViewDrawRowFunc)(cairo_t *cr,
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
                              gpointer user_data);

typedef void
(*FsearchListViewSortFunc)(int sort_order, FsearchSortDirection sort_direction, gpointer user_data);

// selection handlers
typedef gboolean
(*FsearchListViewIsSelectedFunc)(int row_idx, gpointer user_data);
typedef void
(*FsearchListViewSelectFunc)(int row_idx, gpointer user_data);
typedef void
(*FsearchListViewSelectToggleFunc)(int row_idx, gpointer user_data);
typedef void
(*FsearchListViewSelectRangeFunc)(int start_idx, int end_idx, gpointer user_data);
typedef void
(*FsearchListViewUnselectAllFunc)(gpointer user_data);
typedef guint
(*FsearchListViewNumSelectedFunc)(gpointer user_data);

FsearchListViewColumn *
fsearch_list_view_column_ref(FsearchListViewColumn *col);

void
fsearch_list_view_column_unref(FsearchListViewColumn *col);

FsearchListViewColumn *
fsearch_list_view_column_new(int type,
                             char *name,
                             PangoAlignment alignment,
                             PangoEllipsizeMode ellipsize_mode,
                             gboolean visible,
                             gboolean expand,
                             uint32_t width);

FsearchListView *
fsearch_list_view_new(GtkAdjustment *hadjustment, GtkAdjustment *vadjustment);

void
fsearch_list_view_set_selection_handlers(FsearchListView *view,
                                         FsearchListViewIsSelectedFunc is_selected_func,
                                         FsearchListViewSelectFunc select_func,
                                         FsearchListViewSelectToggleFunc select_toggle_func,
                                         FsearchListViewSelectRangeFunc select_range_func,
                                         FsearchListViewSelectRangeFunc toggle_range_func,
                                         FsearchListViewUnselectAllFunc unselect_func,
                                         FsearchListViewNumSelectedFunc num_selected_func,
                                         gpointer user_data);

void
fsearch_list_view_column_set_visible(FsearchListView *view, FsearchListViewColumn *col, gboolean visible);

void
fsearch_list_view_column_set_tooltip(FsearchListViewColumn *col, const char *tooltip);

void
fsearch_list_view_column_set_emblem(FsearchListViewColumn *col, const char *emblem_name, gboolean visible);

void
fsearch_list_view_remove_column(FsearchListView *view, FsearchListViewColumn *col);

void
fsearch_list_view_append_column(FsearchListView *view, FsearchListViewColumn *col);

FsearchListViewColumn *
fsearch_list_view_get_first_column_for_type(FsearchListView *view, int type);

// ---- Checkbox column, column order and renaming -------------------------------------------------------------

// The column of this type shows a check box for every row. A click on it toggles the selection of the row without
// touching the other rows (Shift + click adds the rows up to the last clicked one), a click on its header selects
// or unselects all rows.
void
fsearch_list_view_set_checkbox_column_type(FsearchListView *view, int type);

// A click on an entry of the column of this type, which is the only selected row, starts renaming (signal
// "rename-requested"), like in file managers. F2 does the same for the row of the cursor.
void
fsearch_list_view_set_rename_column_type(FsearchListView *view, int type);

// Moves `col` in front of `before` (or to the end, if `before` is NULL). The columns can also be dragged by
// their header with the mouse. Emits "columns-reordered".
void
fsearch_list_view_move_column(FsearchListView *view, FsearchListViewColumn *col, FsearchListViewColumn *before);

// The types of all columns (hidden ones too) from left to right; free with g_array_unref()
GArray *
fsearch_list_view_get_column_order(FsearchListView *view);

char *
fsearch_list_view_serialize_columns(FsearchListView *view);

void
fsearch_list_view_apply_serialized_columns(FsearchListView *view, const char *layout);

// Brings the columns in the given order. Columns which aren't mentioned keep their relative order after the others.
void
fsearch_list_view_set_column_order(FsearchListView *view, const int *types, guint num_types);

// Position and size of a cell in view coordinates; scrolls the row into view first. FALSE if there is no such cell.
gboolean
fsearch_list_view_get_cell_rect(FsearchListView *view, int row_idx, int column_type, GdkRectangle *rect);

void
fsearch_list_view_update(FsearchListView *view, uint32_t num_rows, int sort_order, FsearchSortDirection sort_direction);

void
fsearch_list_view_set_config(FsearchListView *view, uint32_t num_rows, int sort_order, FsearchSortDirection sort_direction);

gint
fsearch_list_view_get_cursor(FsearchListView *view);

void
fsearch_list_view_set_cursor(FsearchListView *view, int row_idx);

void
fsearch_list_view_set_single_click_activate(FsearchListView *view, gboolean value);

void
fsearch_list_view_set_row_height_mode(FsearchListView *view, int mode);

int
fsearch_list_view_get_sort_order(FsearchListView *view);

FsearchSortDirection
fsearch_list_view_get_sort_direction(FsearchListView *view);

uint32_t
fsearch_list_view_get_num_rows(FsearchListView *view);

void
fsearch_list_view_set_sort_func(FsearchListView *view, FsearchListViewSortFunc func, gpointer sort_func_data);

void
fsearch_list_view_set_query_tooltip_func(FsearchListView *view,
                                         FsearchListViewQueryTooltipFunc func,
                                         gpointer func_data);

void
fsearch_list_view_set_draw_row_func(FsearchListView *view, FsearchListViewDrawRowFunc func, gpointer func_data);

gboolean
fsearch_list_view_redraw_row(FsearchListView *view, int row_idx);