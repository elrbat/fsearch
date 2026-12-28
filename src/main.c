/*
   FSearch - A fast file search utility
   Copyright © 2026 Christian Boxdörfer

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, see <http://www.gnu.org/licenses/>.
   */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "fsearch.h"
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <locale.h>

static void
isolate_development_xdg_directories(void) {
    static const char * const variables[] = {
        "XDG_CONFIG_HOME",
        "XDG_DATA_HOME",
        "XDG_STATE_HOME",
    };
    static const char * const fallback_paths[] = {
        ".config",
        ".local/share",
        ".local/state",
    };

    for (guint i = 0; i < G_N_ELEMENTS(variables); ++i) {
        const char *base = g_getenv(variables[i]);
        g_autofree char *fallback = NULL;
        if (!base || !g_path_is_absolute(base)) {
            fallback = g_build_filename(g_get_home_dir(), fallback_paths[i], NULL);
            base = fallback;
        }
        g_autofree char *isolated = g_build_filename(base, "fsearch-dev", NULL);
        if (!g_setenv(variables[i], isolated, TRUE)) {
            g_warning("Failed to isolate %s for the development build", variables[i]);
        }
    }
}

int
main(int argc, char *argv[]) {
    isolate_development_xdg_directories();
    setlocale(LC_ALL, "");
    bindtextdomain(GETTEXT_PACKAGE, LOCALEDIR);
    bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");
    textdomain(GETTEXT_PACKAGE);

    g_set_application_name(PACKAGE_NAME);
    g_set_prgname(APP_ID);

    return g_application_run(G_APPLICATION(fsearch_application_new()), argc, argv);
}