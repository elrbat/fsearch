#define G_LOG_DOMAIN "fsearch-smart-rescan"

#include "fsearch_database_smart_rescan.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_THREADS 8
#define CHUNK_SIZE 64

// Folders which don't exist any more: if more than half of the folders (and more than this many) seem to be
// gone, the share is probably unmounted or broken, not cleaned up.
#define UNRELIABLE_MIN_FOLDERS 100
#define UNRELIABLE_UNREADABLE_PERCENT 20

FsearchSmartFolder *
fsearch_smart_folder_new(const char *path, int64_t mtime) {
    FsearchSmartFolder *folder = g_new0(FsearchSmartFolder, 1);
    folder->path = g_strdup(path);
    folder->mtime = mtime;
    return folder;
}

void
fsearch_smart_folder_free(FsearchSmartFolder *folder) {
    if (!folder) {
        return;
    }
    g_free(folder->path);
    g_free(folder);
}

static void
smart_child_clear(FsearchSmartChild *child) {
    g_free(child->name);
}

static void
smart_dirty_free(FsearchSmartDirty *dirty) {
    if (!dirty) {
        return;
    }
    g_free(dirty->path);
    if (dirty->children) {
        g_array_unref(dirty->children);
    }
    g_free(dirty);
}

void
fsearch_smart_scan_result_free(FsearchSmartScanResult *result) {
    if (!result) {
        return;
    }
    g_clear_pointer(&result->deleted_folders, g_ptr_array_unref);
    g_clear_pointer(&result->dirty_folders, g_ptr_array_unref);
    g_free(result);
}

// ---- A tiny parallel for: runs func(chunk_start, chunk_end) for chunks of an index range ----------

typedef struct {
    GMutex mutex;
    GCond cond;
    uint32_t pending;
} ParallelWait;

typedef struct {
    uint32_t start;
    uint32_t end;
    void (*func)(uint32_t start, uint32_t end, gpointer user_data);
    gpointer user_data;
    ParallelWait *wait;
} ParallelTask;

static void
parallel_task_cb(gpointer data, gpointer user_data) {
    ParallelTask *task = data;
    task->func(task->start, task->end, task->user_data);

    g_mutex_lock(&task->wait->mutex);
    task->wait->pending--;
    if (task->wait->pending == 0) {
        g_cond_signal(&task->wait->cond);
    }
    g_mutex_unlock(&task->wait->mutex);
    g_free(task);
}

static void
parallel_for(uint32_t count, void (*func)(uint32_t, uint32_t, gpointer), gpointer user_data) {
    if (count == 0) {
        return;
    }
    const uint32_t num_chunks = (count + CHUNK_SIZE - 1) / CHUNK_SIZE;
    ParallelWait wait;
    g_mutex_init(&wait.mutex);
    g_cond_init(&wait.cond);
    wait.pending = num_chunks;

    GThreadPool *pool = g_thread_pool_new(parallel_task_cb, NULL, (gint)MIN(num_chunks, MAX_THREADS), FALSE, NULL);
    for (uint32_t i = 0; i < num_chunks; ++i) {
        ParallelTask *task = g_new0(ParallelTask, 1);
        task->start = i * CHUNK_SIZE;
        task->end = MIN(count, task->start + CHUNK_SIZE);
        task->func = func;
        task->user_data = user_data;
        task->wait = &wait;
        g_thread_pool_push(pool, task, NULL);
    }

    g_mutex_lock(&wait.mutex);
    while (wait.pending > 0) {
        g_cond_wait(&wait.cond, &wait.mutex);
    }
    g_mutex_unlock(&wait.mutex);

    g_thread_pool_free(pool, FALSE, TRUE);
    g_mutex_clear(&wait.mutex);
    g_cond_clear(&wait.cond);
}

// ---- Phase 1: stat all folders of the index -------------------------------------------------------------

typedef struct {
    int64_t mtime;
    int error; // errno, 0 if the folder could be read
    bool is_dir;
} FolderStat;

typedef struct {
    GPtrArray *folders;
    FolderStat *stats;
    GCancellable *cancellable;
    void (*status_cb)(const char *, gpointer);
    gpointer status_cb_data;
    GMutex status_mutex;
    GTimer *timer;
} StatContext;

static void
stat_chunk(uint32_t start, uint32_t end, gpointer user_data) {
    StatContext *ctx = user_data;
    for (uint32_t i = start; i < end; ++i) {
        if (g_cancellable_is_cancelled(ctx->cancellable)) {
            return;
        }
        const FsearchSmartFolder *folder = g_ptr_array_index(ctx->folders, i);
        struct stat st;
        if (lstat(folder->path, &st) == 0) {
            ctx->stats[i].mtime = (int64_t)st.st_mtime;
            ctx->stats[i].is_dir = S_ISDIR(st.st_mode);
            ctx->stats[i].error = 0;
        }
        else {
            ctx->stats[i].error = errno;
        }

        if (ctx->status_cb && g_mutex_trylock(&ctx->status_mutex)) {
            if (g_timer_elapsed(ctx->timer, NULL) > 0.1) {
                ctx->status_cb(folder->path, ctx->status_cb_data);
                g_timer_start(ctx->timer);
            }
            g_mutex_unlock(&ctx->status_mutex);
        }
    }
}

// ---- Phase 2: read the folders which changed -----------------------------------------------------------------

typedef struct {
    GPtrArray *dirty; // FsearchSmartDirty * (children get filled in)
    FsearchDatabaseExcludeManager *exclude_manager;
    bool one_file_system;
    dev_t root_device;
    GCancellable *cancellable;
    void (*status_cb)(const char *, gpointer);
    gpointer status_cb_data;
    GMutex status_mutex;
    GTimer *timer;
    // set to true if a folder couldn't be read: its content is left alone
    bool *failed;
} ReadContext;

static void
read_dirty_folder(ReadContext *ctx, uint32_t idx) {
    FsearchSmartDirty *dirty = g_ptr_array_index(ctx->dirty, idx);

    DIR *dir = opendir(dirty->path);
    if (!dir) {
        ctx->failed[idx] = true;
        return;
    }
    const int dir_fd = dirfd(dir);
    GString *child_path = g_string_new(dirty->path);
    g_string_append_c(child_path, G_DIR_SEPARATOR);
    const gsize prefix_len = child_path->len;

    struct dirent *dent = NULL;
    while ((dent = readdir(dir))) {
        if (g_cancellable_is_cancelled(ctx->cancellable)) {
            break;
        }
        if (!strcmp(dent->d_name, ".") || !strcmp(dent->d_name, "..")) {
            continue;
        }
        const size_t name_len = strlen(dent->d_name);
        if (name_len > UINT16_MAX) {
            continue;
        }

        struct stat st;
        int stat_flags = AT_SYMLINK_NOFOLLOW;
#ifdef AT_NO_AUTOMOUNT
        stat_flags |= AT_NO_AUTOMOUNT;
#endif
        if (fstatat(dir_fd, dent->d_name, &st, stat_flags)) {
            continue;
        }
        if (ctx->one_file_system && st.st_dev != ctx->root_device) {
            continue;
        }

        const bool is_dir = S_ISDIR(st.st_mode);
        g_string_truncate(child_path, prefix_len);
        g_string_append_len(child_path, dent->d_name, (gssize)name_len);
        if (ctx->exclude_manager && fsearch_database_exclude_manager_excludes(ctx->exclude_manager, child_path->str, dent->d_name, is_dir)) {
            continue;
        }

        FsearchSmartChild child = {
            .name = g_strdup(dent->d_name),
            .is_dir = is_dir,
            .size = (int64_t)st.st_size,
            .mtime = (int64_t)st.st_mtime,
        };
        g_array_append_val(dirty->children, child);
    }
    g_string_free(child_path, TRUE);
    closedir(dir);

    if (ctx->status_cb && g_mutex_trylock(&ctx->status_mutex)) {
        if (g_timer_elapsed(ctx->timer, NULL) > 0.1) {
            ctx->status_cb(dirty->path, ctx->status_cb_data);
            g_timer_start(ctx->timer);
        }
        g_mutex_unlock(&ctx->status_mutex);
    }
}

static void
read_chunk(uint32_t start, uint32_t end, gpointer user_data) {
    ReadContext *ctx = user_data;
    for (uint32_t i = start; i < end; ++i) {
        if (g_cancellable_is_cancelled(ctx->cancellable)) {
            return;
        }
        read_dirty_folder(ctx, i);
    }
}

static int
compare_folders_by_path(gconstpointer a, gconstpointer b) {
    const FsearchSmartFolder *fa = *(const FsearchSmartFolder **)a;
    const FsearchSmartFolder *fb = *(const FsearchSmartFolder **)b;
    return strcmp(fa->path, fb->path);
}

// True if one of the folders above `path` is in `deleted`
static bool
has_deleted_ancestor(GHashTable *deleted, const char *path) {
    if (g_hash_table_size(deleted) == 0) {
        return false;
    }
    g_autofree char *copy = g_strdup(path);
    for (char *slash = strrchr(copy, G_DIR_SEPARATOR); slash && slash != copy; slash = strrchr(copy, G_DIR_SEPARATOR)) {
        *slash = '\0';
        if (g_hash_table_contains(deleted, copy)) {
            return true;
        }
    }
    return false;
}

FsearchSmartScanStatus
fsearch_smart_scan(GPtrArray *folders,
                   FsearchDatabaseExcludeManager *exclude_manager,
                   bool one_file_system,
                   GCancellable *cancellable,
                   void (*status_cb)(const char *, gpointer),
                   gpointer status_cb_data,
                   FsearchSmartScanResult **result_out) {
    g_return_val_if_fail(folders, FSEARCH_SMART_SCAN_ROOT_UNAVAILABLE);
    g_return_val_if_fail(result_out, FSEARCH_SMART_SCAN_ROOT_UNAVAILABLE);

    FsearchSmartScanResult *result = g_new0(FsearchSmartScanResult, 1);
    result->deleted_folders = g_ptr_array_new_with_free_func(g_free);
    result->dirty_folders = g_ptr_array_new_with_free_func((GDestroyNotify)smart_dirty_free);
    *result_out = result;

    if (folders->len == 0) {
        return FSEARCH_SMART_SCAN_ROOT_UNAVAILABLE;
    }

    // Parents have to come before their children: a path is always sorted after the folders above it
    g_autoptr(GPtrArray) sorted = g_ptr_array_copy(folders, NULL, NULL);
    // A copy keeps the free function of the original, but the elements still belong to `folders`
    g_ptr_array_set_free_func(sorted, NULL);
    g_ptr_array_sort(sorted, compare_folders_by_path);
    const FsearchSmartFolder *root = g_ptr_array_index(sorted, 0);

    // The root must exist, otherwise the share is most likely not mounted
    struct stat root_st;
    if (lstat(root->path, &root_st) != 0 || !S_ISDIR(root_st.st_mode)) {
        return FSEARCH_SMART_SCAN_ROOT_UNAVAILABLE;
    }

    // --- 1. stat all folders
    StatContext stat_ctx = {
        .folders = sorted,
        .stats = g_new0(FolderStat, sorted->len),
        .cancellable = cancellable,
        .status_cb = status_cb,
        .status_cb_data = status_cb_data,
        .timer = g_timer_new(),
    };
    g_mutex_init(&stat_ctx.status_mutex);
    parallel_for(sorted->len, stat_chunk, &stat_ctx);
    g_mutex_clear(&stat_ctx.status_mutex);
    g_timer_destroy(stat_ctx.timer);

    FsearchSmartScanStatus status = FSEARCH_SMART_SCAN_OK;
    if (g_cancellable_is_cancelled(cancellable)) {
        g_free(stat_ctx.stats);
        return FSEARCH_SMART_SCAN_CANCELLED;
    }

    // --- 2. decide which folders are gone and which changed
    g_autoptr(GHashTable) deleted = g_hash_table_new(g_str_hash, g_str_equal);
    uint32_t num_unreadable = 0;
    g_autoptr(GPtrArray) dirty_indices = g_ptr_array_new();
    for (uint32_t i = 0; i < sorted->len; ++i) {
        const FsearchSmartFolder *folder = g_ptr_array_index(sorted, i);
        if (has_deleted_ancestor(deleted, folder->path)) {
            continue;
        }
        result->num_folders_checked++;
        const FolderStat *fs = &stat_ctx.stats[i];
        if (fs->error == ENOENT || fs->error == ENOTDIR) {
            g_hash_table_add(deleted, (gpointer)folder->path);
            g_ptr_array_add(result->deleted_folders, g_strdup(folder->path));
        }
        else if (fs->error != 0) {
            // Can't tell (I/O error, permissions, timeout): leave this folder alone
            num_unreadable++;
        }
        else if (!fs->is_dir) {
            // Replaced by something which isn't a folder
            g_hash_table_add(deleted, (gpointer)folder->path);
            g_ptr_array_add(result->deleted_folders, g_strdup(folder->path));
        }
        else if (fs->mtime != folder->mtime) {
            g_ptr_array_add(dirty_indices, GUINT_TO_POINTER(i + 1));
        }
    }

    if (result->deleted_folders->len > UNRELIABLE_MIN_FOLDERS && result->deleted_folders->len * 2 > result->num_folders_checked) {
        status = FSEARCH_SMART_SCAN_UNRELIABLE;
    }
    if (num_unreadable > UNRELIABLE_MIN_FOLDERS && num_unreadable * 100 > result->num_folders_checked * UNRELIABLE_UNREADABLE_PERCENT) {
        status = FSEARCH_SMART_SCAN_UNRELIABLE;
    }
    if (status != FSEARCH_SMART_SCAN_OK) {
        g_ptr_array_set_size(result->deleted_folders, 0);
        g_free(stat_ctx.stats);
        return status;
    }

    // --- 3. read the content of the folders which changed
    for (uint32_t k = 0; k < dirty_indices->len; ++k) {
        const uint32_t i = GPOINTER_TO_UINT(g_ptr_array_index(dirty_indices, k)) - 1;
        const FsearchSmartFolder *folder = g_ptr_array_index(sorted, i);
        FsearchSmartDirty *dirty = g_new0(FsearchSmartDirty, 1);
        dirty->path = g_strdup(folder->path);
        // The time from the stat call before reading: if the folder changes while it's read, it's read again next time
        dirty->mtime = stat_ctx.stats[i].mtime;
        dirty->children = g_array_new(FALSE, TRUE, sizeof(FsearchSmartChild));
        g_array_set_clear_func(dirty->children, (GDestroyNotify)smart_child_clear);
        g_ptr_array_add(result->dirty_folders, dirty);
    }
    g_free(stat_ctx.stats);

    bool *failed = g_new0(bool, result->dirty_folders->len + 1);
    ReadContext read_ctx = {
        .dirty = result->dirty_folders,
        .exclude_manager = exclude_manager,
        .one_file_system = one_file_system,
        .root_device = root_st.st_dev,
        .cancellable = cancellable,
        .status_cb = status_cb,
        .status_cb_data = status_cb_data,
        .timer = g_timer_new(),
        .failed = failed,
    };
    g_mutex_init(&read_ctx.status_mutex);
    parallel_for(result->dirty_folders->len, read_chunk, &read_ctx);
    g_mutex_clear(&read_ctx.status_mutex);
    g_timer_destroy(read_ctx.timer);

    if (g_cancellable_is_cancelled(cancellable)) {
        g_free(failed);
        return FSEARCH_SMART_SCAN_CANCELLED;
    }

    // Folders which couldn't be opened are left as they are in the index
    for (guint i = result->dirty_folders->len; i > 0; --i) {
        if (failed[i - 1]) {
            g_ptr_array_remove_index(result->dirty_folders, i - 1);
        }
    }
    g_free(failed);
    return FSEARCH_SMART_SCAN_OK;
}
