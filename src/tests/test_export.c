#include "fsearch_database_entry.h"
#include "fsearch_export.h"
#include "fsearch_media_info.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

static char *tmp_dir = NULL;

static void
assert_escape(const char *input, const char *expected) {
    g_autofree char *got = fsearch_export_csv_escape(input);
    if (g_strcmp0(got, expected) != 0) {
        g_printerr("escape of [%s]: expected [%s] but got [%s]\n", input, expected, got);
    }
    g_assert_cmpstr(got, ==, expected);
}

static void
test_csv_escape(void) {
    assert_escape("", "");
    assert_escape("plain.mp4", "plain.mp4");
    assert_escape("a,b.mp4", "\"a,b.mp4\"");
    assert_escape("say \"hi\".txt", "\"say \"\"hi\"\".txt\"");
    assert_escape("two\nlines", "\"two\nlines\"");
    assert_escape("أحمد علي.mp4", "أحمد علي.mp4");
    // formulas: a file name must never be run as one by a spreadsheet
    assert_escape("=HYPERLINK(\"http://x\")", "\"'=HYPERLINK(\"\"http://x\"\")\"");
    assert_escape("+1+1", "\"'+1+1\"");
    assert_escape("-2", "\"'-2\"");
    assert_escape("@SUM(A1)", "\"'@SUM(A1)\"");
    assert_escape("a=b", "a=b"); // only at the start
}

static void
test_format_from_filename(void) {
    g_assert_cmpint(fsearch_export_format_from_filename("list.csv"), ==, FSEARCH_EXPORT_FORMAT_CSV);
    g_assert_cmpint(fsearch_export_format_from_filename("list"), ==, FSEARCH_EXPORT_FORMAT_CSV);
    g_assert_cmpint(fsearch_export_format_from_filename("list.m3u8"), ==, FSEARCH_EXPORT_FORMAT_M3U);
    g_assert_cmpint(fsearch_export_format_from_filename("list.M3U"), ==, FSEARCH_EXPORT_FORMAT_M3U);
}

static FsearchDatabaseEntry *
new_entry(const char *name, FsearchDatabaseEntry *parent, bool folder, int64_t size, int64_t mtime) {
    FsearchDatabaseIndexPropertyFlags flags = DATABASE_INDEX_PROPERTY_FLAG_SIZE | DATABASE_INDEX_PROPERTY_FLAG_MODIFICATION_TIME;
    return db_entry_new_with_attributes(flags,
                                        name,
                                        parent,
                                        folder ? DATABASE_ENTRY_TYPE_FOLDER : DATABASE_ENTRY_TYPE_FILE,
                                        DATABASE_INDEX_PROPERTY_SIZE,
                                        size,
                                        DATABASE_INDEX_PROPERTY_MODIFICATION_TIME,
                                        mtime,
                                        DATABASE_INDEX_PROPERTY_NONE);
}

static void
test_csv_line_and_m3u(void) {
    FsearchDatabaseEntry *root = new_entry("", NULL, true, 0, 0);
    FsearchDatabaseEntry *dir = new_entry("my videos", root, true, 0, 1700000000);
    FsearchDatabaseEntry *file = new_entry("a, \"b\".txt", dir, false, 1234, 1700000000);
    FsearchDatabaseEntry *arabic = new_entry("فيديو.mp4", dir, false, 99, 1700000000);

    g_autofree char *line = fsearch_export_csv_line(file);
    g_assert_true(g_str_has_prefix(line, "\"a, \"\"b\"\".txt\",/my videos,\"/my videos/a, \"\"b\"\".txt\",File,1234,20"));
    g_assert_true(g_str_has_suffix(line, ",,,,,\r\n")); // no media information for a text file
    g_assert_true(g_str_has_suffix(line, "\r\n"));

    g_autofree char *folder_line = fsearch_export_csv_line(dir);
    g_assert_true(g_str_has_prefix(folder_line, "my videos,/,/my videos,Folder,,20"));

    g_autofree char *header = fsearch_export_csv_header();
    g_assert_true(g_str_has_prefix(header, "Name,Path,Full path,Type,Size (bytes),Modified,Duration (s)"));

    // A playlist has only files; a video which isn't analyzed has the duration -1
    g_autofree char *m3u = fsearch_export_m3u_entry(arabic);
    g_assert_cmpstr(m3u, ==, "#EXTINF:-1,فيديو.mp4\n/my videos/فيديو.mp4\n");
    g_assert_null(fsearch_export_m3u_entry(dir));

    db_entry_free(arabic);
    db_entry_free(file);
    db_entry_free(dir);
    db_entry_free(root);
}

static char *
write_and_read(FsearchExportFormat format, const char *name, FsearchDatabaseEntry **entries, guint n, uint32_t *written) {
    g_autofree char *path = g_build_filename(tmp_dir, name, NULL);
    g_autoptr(GFile) file = g_file_new_for_path(path);
    GError *error = NULL;
    FsearchExportWriter *writer = fsearch_export_writer_new(file, format, &error);
    g_assert_no_error(error);
    g_assert_nonnull(writer);
    for (guint i = 0; i < n; ++i) {
        fsearch_export_writer_add_entry(entries[i], writer);
    }
    *written = fsearch_export_writer_get_num_written(writer);
    g_assert_true(fsearch_export_writer_close(writer, &error));
    g_assert_no_error(error);

    char *contents = NULL;
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    return contents;
}

static void
test_writer(void) {
    FsearchDatabaseEntry *root = new_entry("", NULL, true, 0, 0);
    FsearchDatabaseEntry *dir = new_entry("d", root, true, 0, 0);
    FsearchDatabaseEntry *f1 = new_entry("one.mp4", dir, false, 10, 1700000000);
    FsearchDatabaseEntry *f2 = new_entry("two.mkv", dir, false, 20, 1700000000);
    FsearchDatabaseEntry *entries[] = {dir, f1, f2};

    uint32_t written = 0;
    g_autofree char *csv = write_and_read(FSEARCH_EXPORT_FORMAT_CSV, "out.csv", entries, 3, &written);
    g_assert_cmpuint(written, ==, 3);
    g_assert_true(g_str_has_prefix(csv, "\xEF\xBB\xBFName,Path,"));
    g_auto(GStrv) lines = g_strsplit(csv, "\r\n", -1);
    g_assert_cmpuint(g_strv_length(lines), ==, 5); // header, 3 rows and the empty rest after the last newline
    g_assert_true(g_str_has_prefix(lines[1], "d,/,/d,Folder,"));
    g_assert_true(g_str_has_prefix(lines[2], "one.mp4,/d,/d/one.mp4,File,10,"));

    g_autofree char *m3u = write_and_read(FSEARCH_EXPORT_FORMAT_M3U, "out.m3u8", entries, 3, &written);
    g_assert_cmpuint(written, ==, 2); // the folder isn't part of a playlist
    g_assert_cmpstr(m3u, ==, "#EXTM3U\n#EXTINF:-1,one.mp4\n/d/one.mp4\n#EXTINF:-1,two.mkv\n/d/two.mkv\n");

    // an unwritable destination is reported, not ignored
    g_autoptr(GFile) bad = g_file_new_for_path("/proc/does/not/exist/out.csv");
    GError *error = NULL;
    g_assert_null(fsearch_export_writer_new(bad, FSEARCH_EXPORT_FORMAT_CSV, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);

    db_entry_free(f2);
    db_entry_free(f1);
    db_entry_free(dir);
    db_entry_free(root);
}

static void
test_media_columns(void) {
    g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
    if (!ffmpeg) {
        g_test_skip("ffmpeg is needed to create a test video");
        return;
    }
    g_autofree char *path = g_build_filename(tmp_dir, "clip.mp4", NULL);
    const char *argv[] = {ffmpeg, "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=size=320x180:rate=25", "-t", "6", "-pix_fmt", "yuv420p",
                          "-c:v", "libx264", "-preset", "ultrafast", path, NULL};
    gint status = 0;
    if (!g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, NULL)
        || !g_spawn_check_wait_status(status, NULL)) {
        g_test_skip("ffmpeg can't create the test video");
        return;
    }
    GStatBuf st;
    g_assert_cmpint(g_stat(path, &st), ==, 0);

    // entries for /<tmp_dir>/clip.mp4
    g_auto(GStrv) parts = g_strsplit(tmp_dir + 1, "/", -1);
    FsearchDatabaseEntry *parent = new_entry("", NULL, true, 0, 0);
    for (guint i = 0; parts[i]; ++i) {
        parent = new_entry(parts[i], parent, true, 0, 0);
    }
    FsearchDatabaseEntry *clip = new_entry("clip.mp4", parent, false, st.st_size, st.st_mtime);

    // before the file is analyzed the media columns are empty
    g_autofree char *before = fsearch_export_csv_line(clip);
    g_assert_true(g_str_has_suffix(before, ",,,,,\r\n"));

    FsearchMediaJob job = {.path = path, .mtime = st.st_mtime, .size = st.st_size};
    fsearch_media_info_probe_jobs(&job, 1, NULL);

    g_autofree char *after = fsearch_export_csv_line(clip);
    g_assert_nonnull(strstr(after, ",6.0,320x180,h264,25.000,"));
    g_autofree char *m3u = fsearch_export_m3u_entry(clip);
    g_assert_true(g_str_has_prefix(m3u, "#EXTINF:6,clip.mp4\n"));
}

int
main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);

    tmp_dir = g_dir_make_tmp("fsearch-export-XXXXXX", NULL);
    g_assert_nonnull(tmp_dir);
    g_autofree char *data_home = g_build_filename(tmp_dir, "xdg-data", NULL);
    g_setenv("XDG_DATA_HOME", data_home, TRUE);

    g_test_add_func("/FSearch/export/csv_escape", test_csv_escape);
    g_test_add_func("/FSearch/export/format_from_filename", test_format_from_filename);
    g_test_add_func("/FSearch/export/csv_line_and_m3u", test_csv_line_and_m3u);
    g_test_add_func("/FSearch/export/writer", test_writer);
    g_test_add_func("/FSearch/export/media_columns", test_media_columns);
    return g_test_run();
}
