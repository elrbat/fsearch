#pragma once

#include "fsearch_database_entry.h"

#include <gio/gio.h>
#include <glib.h>
#include <stdbool.h>

G_BEGIN_DECLS

typedef enum {
    // Spreadsheet with all properties of the results, UTF-8 with BOM so that Excel and LibreOffice show Arabic names correctly
    FSEARCH_EXPORT_FORMAT_CSV,
    // Extended M3U8 playlist of all files in the results, to open them in a media player
    FSEARCH_EXPORT_FORMAT_M3U,
} FsearchExportFormat;

typedef struct _FsearchExportWriter FsearchExportWriter;

// Chooses the format by the extension of the file name (.m3u, .m3u8 -> playlist, otherwise CSV)
FsearchExportFormat
fsearch_export_format_from_filename(const char *filename);

FsearchExportWriter *
fsearch_export_writer_new(GFile *file, FsearchExportFormat format, GError **error);

// Appends one entry. Matches FsearchDatabaseForeachFunc, with the writer as user data.
void
fsearch_export_writer_add_entry(FsearchDatabaseEntry *entry, gpointer writer);

uint32_t
fsearch_export_writer_get_num_written(FsearchExportWriter *writer);

// Finishes the file. The writer is freed in any case; returns false (and sets `error`) if writing failed.
bool
fsearch_export_writer_close(FsearchExportWriter *writer, GError **error);

// Escapes a value for CSV. Values which a spreadsheet would run as a formula (starting with = + - @) get an
// apostrophe in front. Free with g_free.
char *
fsearch_export_csv_escape(const char *value);

// One CSV line (including the newline) / the header line for an entry; the media columns are filled from the
// media info cache (see fsearch_media_info.h), empty if the file wasn't analyzed. Free with g_free.
char *
fsearch_export_csv_header(void);

char *
fsearch_export_csv_line(FsearchDatabaseEntry *entry);

// "#EXTINF:duration,name\npath\n" of a file; NULL for folders. Free with g_free.
char *
fsearch_export_m3u_entry(FsearchDatabaseEntry *entry);

G_END_DECLS
