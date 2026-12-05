#pragma once

#include "fsearch_database_exclude_manager.h"

#include <gio/gio.h>
#include <glib.h>
#include <stdbool.h>
#include <stdint.h>

G_BEGIN_DECLS

// "Smart rescan" updates an existing index instead of building it again from scratch.
//
// A folder's modification time changes whenever an entry is added to it, removed from it or renamed in
// it. So the only folders which have to be read again are the ones whose modification time is different
// from the one stored in the index: for everything else a single stat() call is enough. On a big network
// share this is the difference between visiting every file and visiting every folder.
//
// What is not noticed is a file which changes in place without a change of the folder it is in (its size
// or modification time differ, but no entry was added or removed). A full rescan finds those.

// A folder of the index: its full path and the modification time stored in the index
typedef struct {
    char *path;
    int64_t mtime;
} FsearchSmartFolder;

// One entry of a folder as found on disk
typedef struct {
    char *name;
    bool is_dir;
    int64_t size;
    int64_t mtime;
} FsearchSmartChild;

// A folder whose modification time differs from the index, with its current content
typedef struct {
    char *path;
    int64_t mtime; // modification time at the time the content was read
    GArray *children; // FsearchSmartChild
} FsearchSmartDirty;

typedef struct {
    GPtrArray *deleted_folders; // char *: folders which are gone (all of their subfolders are covered by them)
    GPtrArray *dirty_folders;   // FsearchSmartDirty *
    uint32_t num_folders_checked;
} FsearchSmartScanResult;

typedef enum {
    FSEARCH_SMART_SCAN_OK,
    FSEARCH_SMART_SCAN_CANCELLED,
    // The root folder can't be read: the share is probably not mounted. Nothing may be removed from the index.
    FSEARCH_SMART_SCAN_ROOT_UNAVAILABLE,
    // Too many folders look deleted or unreadable to be believable (unmounted share, I/O errors): don't touch the index
    FSEARCH_SMART_SCAN_UNRELIABLE,
} FsearchSmartScanStatus;

FsearchSmartFolder *
fsearch_smart_folder_new(const char *path, int64_t mtime);

void
fsearch_smart_folder_free(FsearchSmartFolder *folder);

void
fsearch_smart_scan_result_free(FsearchSmartScanResult *result);

// Compares the folders of an index (`folders`, FsearchSmartFolder *, the root first) with the file system.
// Only stats the folders and reads the ones which changed, using several threads. `result` is always set
// (and has to be freed), even if the status isn't OK.
FsearchSmartScanStatus
fsearch_smart_scan(GPtrArray *folders,
                   FsearchDatabaseExcludeManager *exclude_manager,
                   bool one_file_system,
                   GCancellable *cancellable,
                   void (*status_cb)(const char *, gpointer),
                   gpointer status_cb_data,
                   FsearchSmartScanResult **result);

G_END_DECLS
