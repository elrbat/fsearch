#include "fsearch_export.h"

#include "fsearch_media_info.h"

#include <string.h>

#define FLUSH_THRESHOLD (1024 * 1024)

struct _FsearchExportWriter {
    GFileOutputStream *stream;
    GString *buffer;
    FsearchExportFormat format;
    uint32_t num_written;
    GError *error;
};

FsearchExportFormat
fsearch_export_format_from_filename(const char *filename) {
    g_return_val_if_fail(filename, FSEARCH_EXPORT_FORMAT_CSV);
    if (g_str_has_suffix(filename, ".m3u8") || g_str_has_suffix(filename, ".m3u") || g_str_has_suffix(filename, ".M3U8")
        || g_str_has_suffix(filename, ".M3U")) {
        return FSEARCH_EXPORT_FORMAT_M3U;
    }
    return FSEARCH_EXPORT_FORMAT_CSV;
}

char *
fsearch_export_csv_escape(const char *value) {
    g_return_val_if_fail(value, NULL);
    GString *out = g_string_new(NULL);
    // Spreadsheets run values which start with these characters as formulas: a file called "=HYPERLINK(...)" must stay text
    const bool formula = value[0] == '=' || value[0] == '+' || value[0] == '-' || value[0] == '@';
    const bool needs_quotes = formula || strpbrk(value, ",\"\r\n") != NULL;

    if (needs_quotes) {
        g_string_append_c(out, '"');
    }
    if (formula) {
        g_string_append_c(out, '\'');
    }
    for (const char *p = value; *p; ++p) {
        if (*p == '"') {
            g_string_append_c(out, '"');
        }
        g_string_append_c(out, *p);
    }
    if (needs_quotes) {
        g_string_append_c(out, '"');
    }
    return g_string_free(out, FALSE);
}

char *
fsearch_export_csv_header(void) {
    return g_strdup("Name,Path,Full path,Type,Size (bytes),Modified,Duration (s),Resolution,Video codec,FPS,Bit rate (kb/s)\r\n");
}

static void
append_field(GString *line, const char *value, bool last) {
    g_autofree char *escaped = fsearch_export_csv_escape(value ? value : "");
    g_string_append(line, escaped);
    g_string_append(line, last ? "\r\n" : ",");
}

char *
fsearch_export_csv_line(FsearchDatabaseEntry *entry) {
    g_return_val_if_fail(entry, NULL);
    GString *line = g_string_new(NULL);

    const bool is_folder = db_entry_is_folder(entry);
    g_autoptr(GString) full_path = db_entry_get_path_full(entry);
    g_autoptr(GString) parent_path = g_string_new(NULL);
    if (db_entry_get_parent(entry)) {
        db_entry_append_full_path(db_entry_get_parent(entry), parent_path);
    }

    append_field(line, db_entry_get_name_raw(entry), false);
    append_field(line, parent_path->str, false);
    append_field(line, full_path->str, false);
    append_field(line, is_folder ? "Folder" : "File", false);

    g_autofree char *size = is_folder ? g_strdup("") : g_strdup_printf("%" G_GINT64_FORMAT, (gint64)db_entry_get_size(entry));
    append_field(line, size, false);

    g_autofree char *modified = NULL;
    const time_t mtime = db_entry_get_mtime(entry);
    if (mtime > 0) {
        g_autoptr(GDateTime) dt = g_date_time_new_from_unix_local((gint64)mtime);
        if (dt) {
            modified = g_date_time_format(dt, "%Y-%m-%d %H:%M:%S");
        }
    }
    append_field(line, modified, false);

    FsearchMediaInfo info;
    const bool has_media = !is_folder && db_entry_get_cached_media_info(entry, &info) && info.duration_ms >= 0;
    g_autofree char *duration = has_media ? g_strdup_printf("%.1f", (double)info.duration_ms / 1000.0) : g_strdup("");
    g_autofree char *resolution = has_media ? fsearch_media_info_format_resolution(info.width, info.height) : g_strdup("");
    g_autofree char *fps = has_media && info.frame_rate > 0 ? g_strdup_printf("%.3f", info.frame_rate) : g_strdup("");
    g_autofree char *bit_rate = has_media && info.bit_rate > 0 ? g_strdup_printf("%" G_GINT64_FORMAT, (info.bit_rate + 500) / 1000) : g_strdup("");
    append_field(line, duration, false);
    append_field(line, resolution, false);
    append_field(line, has_media ? info.video_codec : "", false);
    append_field(line, fps, false);
    append_field(line, bit_rate, true);

    return g_string_free(line, FALSE);
}

char *
fsearch_export_m3u_entry(FsearchDatabaseEntry *entry) {
    g_return_val_if_fail(entry, NULL);
    if (db_entry_is_folder(entry)) {
        return NULL;
    }
    g_autoptr(GString) full_path = db_entry_get_path_full(entry);

    FsearchMediaInfo info;
    const bool has_media = db_entry_get_cached_media_info(entry, &info) && info.duration_ms >= 0;
    const gint64 seconds = has_media ? (info.duration_ms + 500) / 1000 : -1;

    // The title must stay on one line
    g_autofree char *name = g_strdup(db_entry_get_name_raw(entry));
    g_strdelimit(name, "\r\n", ' ');
    return g_strdup_printf("#EXTINF:%" G_GINT64_FORMAT ",%s\n%s\n", seconds, name, full_path->str);
}

static void
writer_flush(FsearchExportWriter *writer) {
    if (!writer->stream || writer->error || writer->buffer->len == 0) {
        return;
    }
    g_output_stream_write_all(G_OUTPUT_STREAM(writer->stream), writer->buffer->str, writer->buffer->len, NULL, NULL, &writer->error);
    g_string_truncate(writer->buffer, 0);
}

FsearchExportWriter *
fsearch_export_writer_new(GFile *file, FsearchExportFormat format, GError **error) {
    g_return_val_if_fail(G_IS_FILE(file), NULL);
    // Replacing the file atomically keeps the old file if something goes wrong
    GFileOutputStream *stream = g_file_replace(file, NULL, FALSE, G_FILE_CREATE_REPLACE_DESTINATION, NULL, error);
    if (!stream) {
        return NULL;
    }
    FsearchExportWriter *writer = g_new0(FsearchExportWriter, 1);
    writer->stream = stream;
    writer->format = format;
    writer->buffer = g_string_new(NULL);

    if (format == FSEARCH_EXPORT_FORMAT_CSV) {
        // UTF-8 byte order mark: spreadsheets use it to detect the encoding
        g_string_append(writer->buffer, "\xEF\xBB\xBF");
        g_autofree char *header = fsearch_export_csv_header();
        g_string_append(writer->buffer, header);
    }
    else {
        g_string_append(writer->buffer, "#EXTM3U\n");
    }
    return writer;
}

void
fsearch_export_writer_add_entry(FsearchDatabaseEntry *entry, gpointer data) {
    FsearchExportWriter *writer = data;
    g_return_if_fail(writer);
    if (!entry || writer->error) {
        return;
    }
    g_autofree char *text = writer->format == FSEARCH_EXPORT_FORMAT_CSV ? fsearch_export_csv_line(entry) : fsearch_export_m3u_entry(entry);
    if (!text) {
        return;
    }
    g_string_append(writer->buffer, text);
    writer->num_written++;
    if (writer->buffer->len >= FLUSH_THRESHOLD) {
        writer_flush(writer);
    }
}

uint32_t
fsearch_export_writer_get_num_written(FsearchExportWriter *writer) {
    g_return_val_if_fail(writer, 0);
    return writer->num_written;
}

bool
fsearch_export_writer_close(FsearchExportWriter *writer, GError **error) {
    g_return_val_if_fail(writer, false);
    writer_flush(writer);
    bool ok = writer->error == NULL;
    if (ok) {
        ok = g_output_stream_close(G_OUTPUT_STREAM(writer->stream), NULL, &writer->error);
    }
    if (!ok && error) {
        g_propagate_error(error, g_steal_pointer(&writer->error));
    }
    g_clear_error(&writer->error);
    g_clear_object(&writer->stream);
    g_string_free(writer->buffer, TRUE);
    g_free(writer);
    return ok;
}
