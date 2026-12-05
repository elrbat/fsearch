/*
 * Tests for the scan phase of the smart rescan (fsearch_database_smart_rescan.h): finding the folders
 * which changed or are gone by comparing their modification time with the one stored in the index.
 */

#include "fsearch_database_smart_rescan.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

static char *tmp_dir = NULL;

static char *
path_of(const char *relative) {
    return strcmp(relative, ".") == 0 ? g_strdup(tmp_dir) : g_build_filename(tmp_dir, relative, NULL);
}

static void
make_dir(const char *relative) {
    g_autofree char *path = path_of(relative);
    g_assert_cmpint(g_mkdir_with_parents(path, 0755), ==, 0);
}

static void
make_file(const char *relative, const char *content) {
    g_autofree char *path = path_of(relative);
    g_assert_true(g_file_set_contents(path, content, -1, NULL));
}

// Gives the folder a modification time in the past, so that a change made right now is always noticed
static void
age_dir(const char *relative) {
    g_autofree char *path = path_of(relative);
    struct utimbuf times = {.actime = 1000000000, .modtime = 1000000000};
    g_assert_cmpint(utime(path, &times), ==, 0);
}

static void
remove_tree(const char *path) {
    g_autofree char *cmd = g_strdup_printf("rm -rf '%s'", path);
    g_assert_cmpint(system(cmd), ==, 0);
}

// Snapshot of a folder tree like the index would have it: path and modification time of every folder
static void
snapshot_dir(GPtrArray *snapshot, const char *path) {
    struct stat st;
    g_assert_cmpint(lstat(path, &st), ==, 0);
    g_ptr_array_add(snapshot, fsearch_smart_folder_new(path, (int64_t)st.st_mtime));

    GDir *dir = g_dir_open(path, 0, NULL);
    g_assert_nonnull(dir);
    const char *name = NULL;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *child = g_build_filename(path, name, NULL);
        struct stat cst;
        if (lstat(child, &cst) == 0 && S_ISDIR(cst.st_mode)) {
            snapshot_dir(snapshot, child);
        }
    }
    g_dir_close(dir);
}

static GPtrArray *
take_snapshot(void) {
    GPtrArray *snapshot = g_ptr_array_new_with_free_func((GDestroyNotify)fsearch_smart_folder_free);
    snapshot_dir(snapshot, tmp_dir);
    return snapshot;
}

static void
build_tree(void) {
    remove_tree(tmp_dir);
    make_dir("a/b");
    make_dir("a/c/d");
    make_dir("e");
    make_file("a/one.txt", "1");
    make_file("a/b/two.mp4", "22");
    make_file("e/three.txt", "333");
    // Old modification times: every change made later has a different one
    age_dir("a/c/d");
    age_dir("a/c");
    age_dir("a/b");
    age_dir("a");
    age_dir("e");
    age_dir(".");
}

static FsearchSmartScanStatus
scan(GPtrArray *snapshot, FsearchSmartScanResult **result, GCancellable *cancellable) {
    return fsearch_smart_scan(snapshot, NULL, false, cancellable, NULL, NULL, result);
}

static bool
list_contains(GPtrArray *paths, const char *relative) {
    g_autofree char *full = path_of(relative);
    for (guint i = 0; i < paths->len; ++i) {
        if (!strcmp(g_ptr_array_index(paths, i), full)) {
            return true;
        }
    }
    return false;
}

static FsearchSmartDirty *
find_dirty(FsearchSmartScanResult *result, const char *relative) {
    g_autofree char *full = path_of(relative);
    for (guint i = 0; i < result->dirty_folders->len; ++i) {
        FsearchSmartDirty *d = g_ptr_array_index(result->dirty_folders, i);
        if (!strcmp(d->path, full)) {
            return d;
        }
    }
    return NULL;
}

static bool
has_child(FsearchSmartDirty *dirty, const char *name, bool is_dir, int64_t size) {
    for (guint i = 0; i < dirty->children->len; ++i) {
        const FsearchSmartChild *c = &g_array_index(dirty->children, FsearchSmartChild, i);
        if (!strcmp(c->name, name) && c->is_dir == is_dir && (is_dir || c->size == size)) {
            return true;
        }
    }
    return false;
}

static void
test_nothing_changed(void) {
    build_tree();
    g_autoptr(GPtrArray) snapshot = take_snapshot();
    g_assert_cmpuint(snapshot->len, ==, 6); // root, a, a/b, a/c, a/c/d, e

    FsearchSmartScanResult *result = NULL;
    g_assert_cmpint(scan(snapshot, &result, NULL), ==, FSEARCH_SMART_SCAN_OK);
    g_assert_cmpuint(result->dirty_folders->len, ==, 0);
    g_assert_cmpuint(result->deleted_folders->len, ==, 0);
    g_assert_cmpuint(result->num_folders_checked, ==, 6);
    fsearch_smart_scan_result_free(result);
}

static void
test_added_and_removed_files(void) {
    build_tree();
    g_autoptr(GPtrArray) snapshot = take_snapshot();

    make_file("a/b/new.mkv", "4444"); // a/b changes
    g_autofree char *removed = path_of("e/three.txt");
    g_assert_cmpint(g_unlink(removed), ==, 0); // e changes
    make_dir("a/c/d/fresh");                   // a/c/d changes

    FsearchSmartScanResult *result = NULL;
    g_assert_cmpint(scan(snapshot, &result, NULL), ==, FSEARCH_SMART_SCAN_OK);
    g_assert_cmpuint(result->deleted_folders->len, ==, 0);
    g_assert_cmpuint(result->dirty_folders->len, ==, 3);

    FsearchSmartDirty *ab = find_dirty(result, "a/b");
    g_assert_nonnull(ab);
    g_assert_cmpuint(ab->children->len, ==, 2);
    g_assert_true(has_child(ab, "two.mp4", false, 2));
    g_assert_true(has_child(ab, "new.mkv", false, 4));

    FsearchSmartDirty *e = find_dirty(result, "e");
    g_assert_nonnull(e);
    g_assert_cmpuint(e->children->len, ==, 0);

    FsearchSmartDirty *acd = find_dirty(result, "a/c/d");
    g_assert_nonnull(acd);
    g_assert_true(has_child(acd, "fresh", true, 0));

    // folders which didn't change aren't read at all
    g_assert_null(find_dirty(result, "a"));
    g_assert_null(find_dirty(result, "a/c"));
    fsearch_smart_scan_result_free(result);
}

static void
test_deleted_folders(void) {
    build_tree();
    g_autoptr(GPtrArray) snapshot = take_snapshot();

    g_autofree char *ac = path_of("a/c");
    remove_tree(ac); // a/c and a/c/d are gone, a changes
    // a folder replaced by a file
    g_autofree char *e = path_of("e");
    remove_tree(e);
    make_file("e", "now a file");

    FsearchSmartScanResult *result = NULL;
    g_assert_cmpint(scan(snapshot, &result, NULL), ==, FSEARCH_SMART_SCAN_OK);
    // only the topmost deleted folder is reported, its subfolders are covered by it
    g_assert_cmpuint(result->deleted_folders->len, ==, 2);
    g_assert_true(list_contains(result->deleted_folders, "a/c"));
    g_assert_true(list_contains(result->deleted_folders, "e"));
    g_assert_false(list_contains(result->deleted_folders, "a/c/d"));
    g_assert_nonnull(find_dirty(result, "a"));
    g_assert_nonnull(find_dirty(result, "."));
    fsearch_smart_scan_result_free(result);
}

static void
test_root_missing_changes_nothing(void) {
    build_tree();
    g_autoptr(GPtrArray) snapshot = take_snapshot();
    remove_tree(tmp_dir); // like an unmounted share

    FsearchSmartScanResult *result = NULL;
    g_assert_cmpint(scan(snapshot, &result, NULL), ==, FSEARCH_SMART_SCAN_ROOT_UNAVAILABLE);
    g_assert_cmpuint(result->deleted_folders->len, ==, 0);
    fsearch_smart_scan_result_free(result);
}

static void
test_mass_deletion_is_not_trusted(void) {
    build_tree();
    g_autoptr(GPtrArray) snapshot = take_snapshot();
    // The index knows 300 more folders which aren't there: this looks like a broken or partly mounted share
    for (int i = 0; i < 300; ++i) {
        g_autofree char *name = g_strdup_printf("%s/ghost/%d", tmp_dir, i);
        g_ptr_array_add(snapshot, fsearch_smart_folder_new(name, 1000000000));
    }
    FsearchSmartScanResult *result = NULL;
    g_assert_cmpint(scan(snapshot, &result, NULL), ==, FSEARCH_SMART_SCAN_UNRELIABLE);
    g_assert_cmpuint(result->deleted_folders->len, ==, 0); // nothing may be removed
    fsearch_smart_scan_result_free(result);

    // A small amount of deleted folders is fine
    g_autoptr(GPtrArray) small = take_snapshot();
    g_autofree char *missing = g_strdup_printf("%s/missing", tmp_dir);
    g_ptr_array_add(small, fsearch_smart_folder_new(missing, 1));
    g_autofree char *gone = g_strdup_printf("%s/gone", tmp_dir);
    g_ptr_array_add(small, fsearch_smart_folder_new(gone, 1));
    FsearchSmartScanResult *result2 = NULL;
    g_assert_cmpint(scan(small, &result2, NULL), ==, FSEARCH_SMART_SCAN_OK);
    g_assert_cmpuint(result2->deleted_folders->len, ==, 2);
    fsearch_smart_scan_result_free(result2);
}

static void
test_cancelled(void) {
    build_tree();
    g_autoptr(GPtrArray) snapshot = take_snapshot();
    g_autoptr(GCancellable) cancellable = g_cancellable_new();
    g_cancellable_cancel(cancellable);
    FsearchSmartScanResult *result = NULL;
    g_assert_cmpint(scan(snapshot, &result, cancellable), ==, FSEARCH_SMART_SCAN_CANCELLED);
    fsearch_smart_scan_result_free(result);
}

static void
test_many_folders_in_parallel(void) {
    build_tree();
    // 2000 folders, so that the work is spread over several threads
    for (int i = 0; i < 2000; ++i) {
        g_autofree char *rel = g_strdup_printf("many/d%04d", i);
        make_dir(rel);
        age_dir(rel);
    }
    age_dir("many");
    g_autoptr(GPtrArray) snapshot = take_snapshot();
    g_assert_cmpuint(snapshot->len, ==, 2007);

    make_file("many/d0007/new.txt", "x");
    make_file("many/d1999/new.txt", "x");
    g_autofree char *rm = path_of("many/d1000");
    remove_tree(rm);

    FsearchSmartScanResult *result = NULL;
    g_assert_cmpint(scan(snapshot, &result, NULL), ==, FSEARCH_SMART_SCAN_OK);
    g_assert_cmpuint(result->deleted_folders->len, ==, 1);
    g_assert_true(list_contains(result->deleted_folders, "many/d1000"));
    g_assert_nonnull(find_dirty(result, "many/d0007"));
    g_assert_nonnull(find_dirty(result, "many/d1999"));
    g_assert_nonnull(find_dirty(result, "many")); // d1000 was removed from it
    g_assert_cmpuint(result->dirty_folders->len, ==, 3);
    fsearch_smart_scan_result_free(result);
}

int
main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("fsearch-smart-scan-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_test_add_func("/FSearch/smart_scan/nothing_changed", test_nothing_changed);
    g_test_add_func("/FSearch/smart_scan/added_and_removed_files", test_added_and_removed_files);
    g_test_add_func("/FSearch/smart_scan/deleted_folders", test_deleted_folders);
    g_test_add_func("/FSearch/smart_scan/root_missing_changes_nothing", test_root_missing_changes_nothing);
    g_test_add_func("/FSearch/smart_scan/mass_deletion_is_not_trusted", test_mass_deletion_is_not_trusted);
    g_test_add_func("/FSearch/smart_scan/cancelled", test_cancelled);
    g_test_add_func("/FSearch/smart_scan/many_folders_in_parallel", test_many_folders_in_parallel);
    return g_test_run();
}
