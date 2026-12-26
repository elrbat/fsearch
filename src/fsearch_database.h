#pragma once

#include <gio/gio.h>

#include "fsearch_database_entry_info.h"
#include "fsearch_database_info.h"
#include "fsearch_database_search_info.h"
#include "fsearch_database_work.h"
#include "fsearch_result.h"

G_BEGIN_DECLS

#define FSEARCH_TYPE_DATABASE fsearch_database_get_type()
G_DECLARE_FINAL_TYPE(FsearchDatabase, fsearch_database, FSEARCH, DATABASE, GObject)

typedef void
(*FsearchDatabaseForeachFunc)(FsearchDatabaseEntry *entry, gpointer user_data);

void
fsearch_database_queue_work(FsearchDatabase *self, FsearchDatabaseWork *work);

// Cancels the most recently queued scan (SCAN/RESCAN/RESCAN_INDEX), however it was triggered.
// No-op if none is pending. Only the filesystem walk can be aborted, not applying its results.
void
fsearch_database_cancel_scan(FsearchDatabase *self);

// Renaming files from the program: first check that the index can follow (`path` isn't the top folder of an
// include), rename the file on disk, then tell the index.
bool
fsearch_database_can_rename_path(FsearchDatabase *self, const char *path);

bool
fsearch_database_apply_rename(FsearchDatabase *self, const char *path, const char *new_name, bool is_dir);

// Updates the index. A normal update (`full` false) only reads the folders which changed since the index was
// built (smart rescan); a full update scans everything again, which also finds files which were changed in
// place and is the way to rebuild the index completely.
void
fsearch_database_queue_update(FsearchDatabase *self, bool full);

FsearchResult
fsearch_database_try_get_search_info(FsearchDatabase *self, uint32_t view_id, FsearchDatabaseSearchInfo **info_out);

FsearchResult
fsearch_database_try_get_database_info(FsearchDatabase *self, FsearchDatabaseInfo * *info_out);

FsearchResult
fsearch_database_rescan_blocking(FsearchDatabase *self);

void
fsearch_database_selection_foreach(FsearchDatabase *self,
                                   uint32_t view_id,
                                   FsearchDatabaseForeachFunc func,
                                   gpointer user_data);

// Calls `func` for every result of the search view (folders first, then files, in the current sort order)
void
fsearch_database_results_foreach(FsearchDatabase *self,
                                 uint32_t view_id,
                                 FsearchDatabaseForeachFunc func,
                                 gpointer user_data);

FsearchResult
fsearch_database_try_get_item_info(FsearchDatabase *self,
                                   uint32_t view_id,
                                   uint32_t idx,
                                   FsearchDatabaseEntryInfoFlags flags,
                                   FsearchDatabaseEntryInfo **info_out);

FsearchDatabase *
fsearch_database_new(GFile *file,
                     FsearchDatabaseIncludeManager *include_manager,
                     FsearchDatabaseExcludeManager *exclude_manager);

G_END_DECLS