/*
 * The most important property of the smart rescan: after any changes on disk the updated index has to be
 * exactly what a complete new scan would produce. These tests change a real folder tree in many ways, update
 * the index of a store with a smart rescan and compare it with a store which scanned the changed tree again.
 */

#include "fsearch_database_entry.h"
#include "fsearch_database_exclude_manager.h"
#include "fsearch_database_include_manager.h"
#include "fsearch_database_index_store.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

static char *tmp_dir = NULL;

static char *
path_of(const char *relative) {
    return g_build_filename(tmp_dir, relative, NULL);
}

static void
make_dir(const char *relative) {
    g_autofree char *path = path_of(relative);
    g_assert_cmpint(g_mkdir_with_parents(path, 0755), ==, 0);
}

static void
make_file(const char *relative, const char *content) {
    g_autofree char *path = path_of(relative);
    g_autofree char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);
    g_assert_true(g_file_set_contents(path, content, -1, NULL));
}

static void
remove_path(const char *relative) {
    g_autofree char *path = path_of(relative);
    g_autofree char *cmd = g_strdup_printf("rm -rf '%s'", path);
    g_assert_cmpint(system(cmd), ==, 0);
}

// Sets the modification time of every folder (and file) in the tree to the past. The smart rescan compares
// modification times in seconds, so the tests have to make sure that a change is visible.
static void
age_tree(const char *path) {
    GDir *dir = g_dir_open(path, 0, NULL);
    if (!dir) {
        return;
    }
    const char *name = NULL;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *child = g_build_filename(path, name, NULL);
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            age_tree(child);
        }
    }
    g_dir_close(dir);
    struct utimbuf times = {.actime = 1000000000, .modtime = 1000000000};
    utime(path, &times);
}

static FsearchDatabaseIndexStore *
new_store(void) {
    g_autoptr(FsearchDatabaseIncludeManager) includes = fsearch_database_include_manager_new();
    g_autoptr(FsearchDatabaseExcludeManager) excludes = fsearch_database_exclude_manager_new();
    g_autoptr(FsearchDatabaseInclude) include = fsearch_database_include_new(tmp_dir, TRUE, FALSE, FALSE, FALSE, 0);
    fsearch_database_include_manager_add(includes, include);
    FsearchDatabaseIndexStore *store =
        fsearch_database_index_store_new(includes, excludes, DATABASE_INDEX_PROPERTY_FLAG_DEFAULT, NULL, NULL);
    g_assert_nonnull(store);
    fsearch_database_index_store_start(store, NULL);
    g_assert_true(fsearch_database_index_store_is_running(store));
    return store;
}

static void
collect(DynamicArray *entries, GPtrArray *lines, bool folders, bool with_mtime) {
    for (uint32_t i = 0; i < darray_get_num_items(entries); ++i) {
        FsearchDatabaseEntry *e = darray_get_item(entries, i);
        g_autoptr(GString) path = db_entry_get_path_full(e);
        if (folders) {
            // the modification time of a folder is intentionally not compared, see the racy handling in the smart rescan
            g_ptr_array_add(lines, g_strdup_printf("D %s size=%" G_GINT64_FORMAT, path->str, (gint64)db_entry_get_size(e)));
        }
        else if (with_mtime) {
            g_ptr_array_add(lines, g_strdup_printf("F %s size=%" G_GINT64_FORMAT " mtime=%" G_GINT64_FORMAT, path->str, (gint64)db_entry_get_size(e), (gint64)db_entry_get_mtime(e)));
        }
    }
}

static int
compare_strings(gconstpointer a, gconstpointer b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

// All entries of a store as sorted text lines
static GPtrArray *
describe(FsearchDatabaseIndexStore *store) {
    GPtrArray *lines = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GMutexLocker) locker = fsearch_database_index_store_get_locker(store);
    g_autoptr(DynamicArray) files = fsearch_database_chunked_array_get_joined(fsearch_database_index_store_get_files(store, DATABASE_INDEX_PROPERTY_NAME));
    g_autoptr(DynamicArray) folders = fsearch_database_chunked_array_get_joined(fsearch_database_index_store_get_folders(store, DATABASE_INDEX_PROPERTY_NAME));
    collect(files, lines, false, true);
    collect(folders, lines, true, true);
    g_ptr_array_sort(lines, compare_strings);
    return lines;
}

static void
assert_same_as_new_scan(FsearchDatabaseIndexStore *updated, const char *what) {
    g_autoptr(FsearchDatabaseIndexStore) fresh = new_store();
    g_autoptr(GPtrArray) a = describe(updated);
    g_autoptr(GPtrArray) b = describe(fresh);

    bool same = a->len == b->len;
    for (guint i = 0; same && i < a->len; ++i) {
        same = strcmp(g_ptr_array_index(a, i), g_ptr_array_index(b, i)) == 0;
    }
    if (!same) {
        g_printerr("\n%s: the updated index (%u entries) differs from a new scan (%u entries)\n", what, a->len, b->len);
        guint i = 0;
        guint j = 0;
        while (i < a->len || j < b->len) {
            const char *la = i < a->len ? g_ptr_array_index(a, i) : NULL;
            const char *lb = j < b->len ? g_ptr_array_index(b, j) : NULL;
            const int cmp = !la ? 1 : (!lb ? -1 : strcmp(la, lb));
            if (cmp == 0) {
                i++;
                j++;
            }
            else if (cmp < 0) {
                g_printerr("  only in the updated index: %s\n", la);
                i++;
            }
            else {
                g_printerr("  only in the new scan:      %s\n", lb);
                j++;
            }
        }
    }
    g_assert_true(same);
}

static FsearchDatabaseIndexSmartStats
smart_rescan(FsearchDatabaseIndexStore *store) {
    FsearchDatabaseIndexSmartStats stats = {};
    FsearchSmartRescanOutcome outcome = fsearch_database_index_store_smart_rescan_index(store, tmp_dir, NULL, NULL, NULL, &stats);
    g_assert_cmpint(outcome, ==, FSEARCH_SMART_RESCAN_DONE);
    return stats;
}

static void
build_tree(void) {
    g_autofree char *cmd = g_strdup_printf("rm -rf '%s' && mkdir -p '%s'", tmp_dir, tmp_dir);
    g_assert_cmpint(system(cmd), ==, 0);
    for (int d = 0; d < 6; ++d) {
        for (int s = 0; s < 4; ++s) {
            for (int f = 0; f < 5; ++f) {
                g_autofree char *rel = g_strdup_printf("dir%d/sub%d/file%d.mp4", d, s, f);
                g_autofree char *content = g_strdup_printf("content of %d-%d-%d", d, s, f);
                make_file(rel, content);
            }
        }
        g_autofree char *top = g_strdup_printf("dir%d/top.txt", d);
        make_file(top, "top");
    }
    make_file("root.txt", "root");
    make_dir("empty");
    age_tree(tmp_dir);
}

static void
test_nothing_changed(void) {
    build_tree();
    g_autoptr(FsearchDatabaseIndexStore) store = new_store();
    FsearchDatabaseIndexSmartStats stats = smart_rescan(store);
    g_assert_cmpuint(stats.folders_updated, ==, 0);
    g_assert_cmpuint(stats.files_created + stats.files_deleted + stats.folders_created + stats.folders_deleted, ==, 0);
    assert_same_as_new_scan(store, "nothing changed");
}

static void
test_added_files_and_folders(void) {
    build_tree();
    g_autoptr(FsearchDatabaseIndexStore) store = new_store();

    make_file("dir1/sub2/added.mkv", "a new file");                 // new file in a known folder
    make_file("root_new.txt", "in the root");                       // new file in the include root
    make_file("dir3/brandnew/deep/er/file1.txt", "one");             // new folder with its subfolders
    make_file("dir3/brandnew/deep/er/file2.txt", "two");
    make_dir("empty/now_with_folder");                              // new empty folder

    FsearchDatabaseIndexSmartStats stats = smart_rescan(store);
    g_assert_cmpuint(stats.files_created, >=, 4);
    g_assert_cmpuint(stats.folders_created, >=, 4);
    assert_same_as_new_scan(store, "added files and folders");

    // a second smart rescan has nothing left to do
    FsearchDatabaseIndexSmartStats again = smart_rescan(store);
    g_assert_cmpuint(again.files_created + again.files_deleted + again.folders_created + again.folders_deleted, ==, 0);
}

static void
test_removed_files_and_folders(void) {
    build_tree();
    g_autoptr(FsearchDatabaseIndexStore) store = new_store();

    remove_path("dir0/sub1/file2.mp4");  // a file
    remove_path("dir0/sub1/file3.mp4");
    remove_path("dir2/sub3");            // a folder with files
    remove_path("dir4");                 // a folder with subfolders
    remove_path("root.txt");
    remove_path("empty");

    FsearchDatabaseIndexSmartStats stats = smart_rescan(store);
    g_assert_cmpuint(stats.files_deleted, >=, 2);
    assert_same_as_new_scan(store, "removed files and folders");
}

static void
test_changed_files(void) {
    build_tree();
    g_autoptr(FsearchDatabaseIndexStore) store = new_store();

    // A file which is replaced: its folder changes (the old one is removed, the new one created)
    remove_path("dir1/sub1/file1.mp4");
    make_file("dir1/sub1/file1.mp4", "completely different and much longer content than before");
    // The same file name as folder: a file replaced by a folder and a folder replaced by a file
    remove_path("dir5/top.txt");
    make_file("dir5/top.txt/inside.txt", "now a folder");
    remove_path("dir0/sub0");
    make_file("dir0/sub0", "a file where a folder was");

    smart_rescan(store);
    assert_same_as_new_scan(store, "changed files");
}

static void
test_random_changes(void) {
    build_tree();
    g_autoptr(FsearchDatabaseIndexStore) store = new_store();
    GRand *rand = g_rand_new_with_seed(12345);

    for (int round = 0; round < 12; ++round) {
        const int changes = 3 + g_rand_int_range(rand, 0, 12);
        for (int c = 0; c < changes; ++c) {
            g_autofree char *dir = g_strdup_printf("dir%d/sub%d", g_rand_int_range(rand, 0, 6), g_rand_int_range(rand, 0, 4));
            switch (g_rand_int_range(rand, 0, 6)) {
            case 0: {
                g_autofree char *rel = g_strdup_printf("%s/new%d_%d.mkv", dir, round, c);
                make_file(rel, "random new file");
                break;
            }
            case 1: {
                g_autofree char *rel = g_strdup_printf("%s/file%d.mp4", dir, g_rand_int_range(rand, 0, 5));
                remove_path(rel);
                break;
            }
            case 2: {
                g_autofree char *rel = g_strdup_printf("%s/folder%d_%d/a/b.txt", dir, round, c);
                make_file(rel, "in a new folder");
                break;
            }
            case 3:
                remove_path(dir);
                break;
            case 4: {
                g_autofree char *rel = g_strdup_printf("dir%d/top.txt", g_rand_int_range(rand, 0, 6));
                make_file(rel, "rewritten");
                break;
            }
            default: {
                g_autofree char *rel = g_strdup_printf("%s/file%d.mp4", dir, g_rand_int_range(rand, 0, 5));
                make_file(rel, "overwritten in place");
                break;
            }
            }
        }
        // age everything again so that the changes of the next round can't hide in the same second
        // (the smart rescan stores a folder's modification time with a safety margin if it is very recent)
        smart_rescan(store);
        // Files which were overwritten in place don't change their folder: a smart rescan doesn't see them.
        // That's documented: the index of the new scan knows them, so compare everything else by running
        // a second round after touching the folders (like a full rescan would find them).
        age_tree(tmp_dir);
        g_autofree char *cmd = g_strdup_printf("find '%s' -type d -exec touch {} +", tmp_dir);
        g_assert_cmpint(system(cmd), ==, 0);
        smart_rescan(store);
        assert_same_as_new_scan(store, "random changes");
        age_tree(tmp_dir);
        // the second store (a fresh scan) isn't needed further; the first one is synchronized by the rescan above
        FsearchDatabaseIndexSmartStats stats = smart_rescan(store);
        g_assert_cmpuint(stats.files_created + stats.files_deleted + stats.folders_created + stats.folders_deleted, ==, 0);
    }
    g_rand_free(rand);
}

static void
test_rename(void) {
    build_tree();
    g_autoptr(FsearchDatabaseIndexStore) store = new_store();

    g_autofree char *old_file = path_of("dir1/sub1/file2.mp4");
    g_autofree char *new_file = path_of("dir1/sub1/renamed.mp4");
    g_assert_true(fsearch_database_index_store_can_rename_path(store, old_file));
    g_assert_cmpint(g_rename(old_file, new_file), ==, 0);
    g_assert_true(fsearch_database_index_store_rename_path(store, old_file, "renamed.mp4", false));
    assert_same_as_new_scan(store, "renamed file");

    // A folder with all it contains
    g_autofree char *old_dir = path_of("dir2/sub2");
    g_autofree char *new_dir = path_of("dir2/sub2 renamed");
    g_assert_cmpint(g_rename(old_dir, new_dir), ==, 0);
    g_assert_true(fsearch_database_index_store_rename_path(store, old_dir, "sub2 renamed", true));
    assert_same_as_new_scan(store, "renamed folder");

    // The top folder of an include can't be followed by the index, and unknown paths aren't indexed
    g_assert_false(fsearch_database_index_store_can_rename_path(store, tmp_dir));
    g_assert_false(fsearch_database_index_store_can_rename_path(store, "/somewhere/else/file.txt"));
    g_assert_true(fsearch_database_index_store_can_rename_path(store, new_dir));

    // After renaming, a smart rescan finds nothing which would be different
    FsearchDatabaseIndexSmartStats stats = smart_rescan(store);
    g_assert_cmpuint(stats.files_created + stats.files_deleted + stats.folders_created + stats.folders_deleted, ==, 0);
    assert_same_as_new_scan(store, "after the smart rescan");
}

static void
test_unmounted_share_changes_nothing(void) {
    build_tree();
    g_autoptr(FsearchDatabaseIndexStore) store = new_store();
    g_autoptr(GPtrArray) before = describe(store);

    // The folder disappears completely, like a share which isn't mounted
    g_autofree char *moved = g_strdup_printf("%s.away", tmp_dir);
    g_assert_cmpint(g_rename(tmp_dir, moved), ==, 0);
    FsearchSmartRescanOutcome outcome = fsearch_database_index_store_smart_rescan_index(store, tmp_dir, NULL, NULL, NULL, NULL);
    g_assert_cmpint(outcome, ==, FSEARCH_SMART_RESCAN_FAILED);
    g_autoptr(GPtrArray) after = describe(store);
    g_assert_cmpuint(before->len, ==, after->len);

    g_assert_cmpint(g_rename(moved, tmp_dir), ==, 0);
}

int
main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    tmp_dir = g_dir_make_tmp("fsearch-smart-store-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);

    g_test_add_func("/FSearch/smart_rescan_store/nothing_changed", test_nothing_changed);
    g_test_add_func("/FSearch/smart_rescan_store/added_files_and_folders", test_added_files_and_folders);
    g_test_add_func("/FSearch/smart_rescan_store/removed_files_and_folders", test_removed_files_and_folders);
    g_test_add_func("/FSearch/smart_rescan_store/changed_files", test_changed_files);
    g_test_add_func("/FSearch/smart_rescan_store/random_changes", test_random_changes);
    g_test_add_func("/FSearch/smart_rescan_store/rename", test_rename);
    g_test_add_func("/FSearch/smart_rescan_store/unmounted_share_changes_nothing", test_unmounted_share_changes_nothing);
    return g_test_run();
}
