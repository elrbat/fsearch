#pragma once

#include "fsearch_array.h"
#include "fsearch_database_chunked_array.h"
#include "fsearch_database_entry_info.h"
#include "fsearch_database_exclude_manager.h"
#include "fsearch_database_include_manager.h"
#include "fsearch_database_index.h"
#include "fsearch_database_index_properties.h"
#include "fsearch_database_rescan_manager.h"
#include "fsearch_database_search_info.h"
#include "fsearch_query.h"
#include "fsearch_selection_type.h"
#include "fsearch_sort_direction.h"

#include <gio/gio.h>
#include <glib.h>
#include <stdbool.h>
#include <stdint.h>

G_BEGIN_DECLS

// Forward declaration
typedef struct FsearchDatabaseSearchView FsearchDatabaseSearchView;

typedef struct FsearchDatabaseIndexStore FsearchDatabaseIndexStore;

typedef enum {
    FSEARCH_DATABASE_INDEX_STORE_EVENT_CONTENT_CHANGED,
    FSEARCH_DATABASE_INDEX_STORE_EVENT_PROGRESS,
    FSEARCH_DATABASE_INDEX_STORE_EVENT_VIEW_CHANGED,
    FSEARCH_DATABASE_INDEX_STORE_EVENT_APPLY_STARTED,
    FSEARCH_DATABASE_INDEX_STORE_EVENT_APPLY_FINISHED,
    NUM_FSEARCH_DATABASE_STORE_EVENTS,
} FsearchDatabaseIndexStoreEventKind;

typedef void (*FsearchDatabaseIndexStoreEventFunc)(FsearchDatabaseIndexStore *store,
                                                   FsearchDatabaseIndexStoreEventKind kind,
                                                   gpointer data,
                                                   gpointer user_data);

// Object management
FsearchDatabaseIndexStore *
fsearch_database_index_store_new(FsearchDatabaseIncludeManager *include_manager,
                                 FsearchDatabaseExcludeManager *exclude_manager,
                                 FsearchDatabaseIndexPropertyFlags flags,
                                 FsearchDatabaseIndexStoreEventFunc event_func,
                                 gpointer event_func_data);

FsearchDatabaseIndexStore *
fsearch_database_index_store_new_with_content(DynamicArray **files,
                                              DynamicArray **folders,
                                              FsearchDatabaseIncludeManager *include_manager,
                                              FsearchDatabaseExcludeManager *exclude_manager,
                                              FsearchDatabaseIndexPropertyFlags flags,
                                              FsearchDatabaseIndexStoreEventFunc event_func,
                                              gpointer event_func_data);

FsearchDatabaseIndexStore *
fsearch_database_index_store_ref(FsearchDatabaseIndexStore *store);
void
fsearch_database_index_store_unref(FsearchDatabaseIndexStore *store);

// Lifecycle

void
fsearch_database_index_store_start(FsearchDatabaseIndexStore *store, GCancellable *cancellable);
void
fsearch_database_index_store_start_monitoring(FsearchDatabaseIndexStore *store);

// True once fsearch_database_index_store_start() has completed without being cancelled.
// False if it was never called, is still in progress, or was aborted via `cancellable`.
bool
fsearch_database_index_store_is_running(FsearchDatabaseIndexStore *store);

FsearchDatabaseIndex *
fsearch_database_index_store_create_index_for_rescan(FsearchDatabaseIndexStore *store, const char *path);

bool
fsearch_database_index_store_replace_index(FsearchDatabaseIndexStore *store, FsearchDatabaseIndex *new_index);

void
fsearch_database_index_store_remove_paths_locked(FsearchDatabaseIndexStore *store,
                                                 DynamicArray *item_paths,
                                                 FsearchDatabaseRescanManager *rescan_manager);

// Getters
FsearchDatabaseChunkedArray *
fsearch_database_index_store_get_files(FsearchDatabaseIndexStore *store, FsearchDatabaseIndexProperty sort_order);

FsearchDatabaseChunkedArray *
fsearch_database_index_store_get_folders(FsearchDatabaseIndexStore *store, FsearchDatabaseIndexProperty sort_order);

FsearchDatabaseIndexPropertyFlags
fsearch_database_index_store_get_flags(FsearchDatabaseIndexStore *store);

uint32_t
fsearch_database_index_store_get_num_files(FsearchDatabaseIndexStore *store);

uint32_t
fsearch_database_index_store_get_num_folders(FsearchDatabaseIndexStore *store);

FsearchDatabaseIncludeManager *
fsearch_database_index_store_get_include_manager(FsearchDatabaseIndexStore *store);

FsearchDatabaseExcludeManager *
fsearch_database_index_store_get_exclude_manager(FsearchDatabaseIndexStore *store);

uint32_t
fsearch_database_index_store_get_num_fast_sort_indices(FsearchDatabaseIndexStore *store);

FsearchDatabaseSearchView *
fsearch_database_index_store_get_search_view(FsearchDatabaseIndexStore *store, uint32_t view_id);

FsearchDatabaseEntryInfo *
fsearch_database_index_store_get_entry_info(FsearchDatabaseIndexStore *store,
                                            uint32_t idx,
                                            uint32_t id,
                                            FsearchDatabaseEntryInfoFlags flags);

FsearchDatabaseSearchInfo *
fsearch_database_index_store_get_search_info(FsearchDatabaseIndexStore *store, uint32_t id);

bool
fsearch_database_index_store_has_chunks(FsearchDatabaseIndexStore *store, FsearchDatabaseChunkedArray *chunks);

// Manipulation
GMutexLocker *
fsearch_database_index_store_get_locker(FsearchDatabaseIndexStore *store);

gboolean
fsearch_database_index_store_trylock(FsearchDatabaseIndexStore *store);

void
fsearch_database_index_store_lock(FsearchDatabaseIndexStore *store);

void
fsearch_database_index_store_unlock(FsearchDatabaseIndexStore *store);

void
fsearch_database_index_store_sort_results(FsearchDatabaseIndexStore *store,
                                          uint32_t id,
                                          FsearchDatabaseIndexProperty sort_order,
                                          FsearchSortDirection sort_direction,
                                          GCancellable *cancellable);
bool
fsearch_database_index_store_search(FsearchDatabaseIndexStore *store,
                                    uint32_t id,
                                    FsearchQuery *query,
                                    FsearchDatabaseIndexProperty sort_order,
                                    FsearchSortDirection sort_direction,
                                    GCancellable *cancellable);

void
fsearch_database_index_store_modify_selection(FsearchDatabaseIndexStore *store,
                                              uint32_t view_id,
                                              FsearchSelectionType type,
                                              int32_t start_idx,
                                              int32_t end_idx);

void
fsearch_database_index_store_selection_foreach(FsearchDatabaseIndexStore *store,
                                               uint32_t view_id,
                                               GHFunc func,
                                               gpointer user_data);

typedef enum {
    FSEARCH_SMART_RESCAN_DONE,        // the index was updated in place
    FSEARCH_SMART_RESCAN_UNAVAILABLE, // not possible for this index (not loaded yet, no stored modification times): scan it
    FSEARCH_SMART_RESCAN_CANCELLED,
    FSEARCH_SMART_RESCAN_FAILED,      // the folder can't be read or the result isn't believable: the index is left as it is
} FsearchSmartRescanOutcome;

// Updates the index of the include `path` with only what changed on disk since it was built (see
// fsearch_database_smart_rescan.h). Doesn't hold the store locked while it reads the file system.
FsearchSmartRescanOutcome
fsearch_database_index_store_smart_rescan_index(FsearchDatabaseIndexStore *store,
                                                const char *path,
                                                GCancellable *cancellable,
                                                void (*status_cb)(const char *, gpointer),
                                                gpointer status_cb_data,
                                                FsearchDatabaseIndexSmartStats *stats);

// Can the file or folder at `path` be renamed with fsearch_database_index_store_rename_path()? Not if it is the
// top folder of an include (or not indexed at all).
bool
fsearch_database_index_store_can_rename_path(FsearchDatabaseIndexStore *store, const char *path);

// Updates the index after `path` was renamed on disk to `new_name` (in the same folder)
bool
fsearch_database_index_store_rename_path(FsearchDatabaseIndexStore *store, const char *path, const char *new_name, bool is_dir);

void
fsearch_database_index_store_results_foreach(FsearchDatabaseIndexStore *store,
                                             uint32_t view_id,
                                             void (*func)(FsearchDatabaseEntry *entry, gpointer user_data),
                                             gpointer user_data);

void
fsearch_database_index_store_add_entries_locked(FsearchDatabaseIndexStore *store,
                                                DynamicArray *files,
                                                DynamicArray *folders,
                                                FsearchDatabaseIndexPropertyFlags affected_sort_orders);

void
fsearch_database_index_store_remove_entries_locked(FsearchDatabaseIndexStore *store,
                                                   DynamicArray *files,
                                                   DynamicArray *folders,
                                                   FsearchDatabaseIndexPropertyFlags affected_sort_orders,
                                                   bool marked);

// Borrowed, NULL before the store is sorted
FsearchDatabaseChunkedArray *
fsearch_database_index_store_peek_path_sorted_locked(FsearchDatabaseIndexStore *store, FsearchDatabaseEntryType type);

void
fsearch_database_index_store_report_progress(FsearchDatabaseIndexStore *store, const char *path);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(FsearchDatabaseIndexStore, fsearch_database_index_store_unref)

G_END_DECLS