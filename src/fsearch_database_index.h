#pragma once

#include "fsearch_array.h"
#include "fsearch_database_exclude_manager.h"
#include "fsearch_database_include.h"
#include "fsearch_database_index_properties.h"
#include "fsearch_database_smart_rescan.h"

#include <gio/gio.h>
#include <glib-object.h>
#include <glib.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

G_BEGIN_DECLS

#define FSEARCH_DATABASE_INDEX (fsearch_database_index_get_type())

typedef struct _FsearchDatabaseIndex FsearchDatabaseIndex;
typedef struct FsearchDatabaseIndexStore FsearchDatabaseIndexStore;

GType
fsearch_database_index_get_type(void);

FsearchDatabaseIndex *
fsearch_database_index_ref(FsearchDatabaseIndex *self);

void
fsearch_database_index_unref(FsearchDatabaseIndex *self);

FsearchDatabaseIndex *
fsearch_database_index_new(FsearchDatabaseInclude *include,
                           FsearchDatabaseExcludeManager *exclude_manager,
                           FsearchDatabaseIndexPropertyFlags flags,
                           GMainContext *monitor_ctx,
                           FsearchDatabaseIndexStore *store);

FsearchDatabaseInclude *
fsearch_database_index_get_include(FsearchDatabaseIndex *self);

FsearchDatabaseExcludeManager *
fsearch_database_index_get_exclude_manager(FsearchDatabaseIndex *self);

DynamicArray *
fsearch_database_index_get_files(FsearchDatabaseIndex *self);

DynamicArray *
fsearch_database_index_get_folders(FsearchDatabaseIndex *self);

void
fsearch_database_index_attach(FsearchDatabaseIndex *self, FsearchDatabaseIndexStore *store);

void
fsearch_database_index_detach(FsearchDatabaseIndex *self);

FsearchDatabaseIndexPropertyFlags
fsearch_database_index_get_flags(FsearchDatabaseIndex *self);

const char *
fsearch_database_index_get_path(FsearchDatabaseIndex *self);

bool
fsearch_database_index_wants_root_reappear_poll(FsearchDatabaseIndex *self);

bool
fsearch_database_index_scan(FsearchDatabaseIndex *self, GCancellable *cancellable);

void
fsearch_database_index_start_monitoring(FsearchDatabaseIndex *self, bool start);

gboolean
fsearch_database_index_process_events(FsearchDatabaseIndex *self);

bool
fsearch_database_index_has_pending_events(FsearchDatabaseIndex *self);

// Store must be locked
bool
fsearch_database_index_remove_path_locked(FsearchDatabaseIndex *self, const char *path, bool *root_removed);

bool
fsearch_database_index_get_one_file_system(FsearchDatabaseIndex *self);

// ---- Smart rescan, see fsearch_database_smart_rescan.h ------------------------------------------------------

typedef struct {
    uint32_t folders_created; // folders which are new (including everything in them)
    uint32_t files_created;
    uint32_t folders_deleted;
    uint32_t files_deleted;
    uint32_t attributes_changed;
    uint32_t folders_updated; // folders which were read again
} FsearchDatabaseIndexSmartStats;

// True if the index has what a smart rescan needs: it's part of a store and the modification time of its
// entries is known. Store must be locked.
bool
fsearch_database_index_supports_smart_rescan_locked(FsearchDatabaseIndex *self);

// A file or folder of this index was renamed on disk (to `new_name` in the same folder): updates the index.
// Not possible for the root folder of the index. Store must be locked.
bool
fsearch_database_index_rename_path_locked(FsearchDatabaseIndex *self, const char *old_path, const char *new_name, bool is_dir);

// All folders of the index with the modification time stored in the index (FsearchSmartFolder *, root first),
// the input of fsearch_smart_scan(). Store must be locked.
GPtrArray *
fsearch_database_index_get_smart_folders_locked(FsearchDatabaseIndex *self);

// Applies the result of fsearch_smart_scan() to the index: the removal of deleted folders (if `apply_deletions`)
// and the changes found in the folders `first` to `last_exclusive` of result->dirty_folders. Can be called several
// times for slices of the result, so that the store doesn't have to stay locked for the whole time.
// `scan_started` is the time (unix seconds) the scan began at. Store must be locked.
bool
fsearch_database_index_smart_apply_locked(FsearchDatabaseIndex *self,
                                          const FsearchSmartScanResult *result,
                                          bool apply_deletions,
                                          uint32_t first,
                                          uint32_t last_exclusive,
                                          int64_t scan_started,
                                          FsearchDatabaseIndexSmartStats *stats);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(FsearchDatabaseIndex, fsearch_database_index_unref)