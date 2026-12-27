/*
 * The matching parts of a name are shown bold on a colored background, every word of the search with its
 * own color.
 */

#include "fsearch_database_entry.h"
#include "fsearch_smart_match.h"

#include <glib.h>
#include <pango/pango.h>
#include <src/fsearch_query.h>
#include <string.h>

typedef struct {
    guint start;
    guint end;
    guint16 red;
    guint16 green;
    guint16 blue;
} Colored;

static int
compare_colored(gconstpointer a, gconstpointer b) {
    return (int)((const Colored *)a)->start - (int)((const Colored *)b)->start;
}

// The colored backgrounds which the highlighting gives to the name, ordered by position
static GArray *
colored_parts(const char *query_text, const char *file_name, bool *matched) {
    FsearchFilterManager *manager = fsearch_filter_manager_new_with_defaults();
    FsearchQuery *query = fsearch_query_new(query_text, NULL, manager, 0, "test");
    FsearchQueryMatchData *match_data = fsearch_query_match_data_new(NULL, NULL);

    FsearchDatabaseEntry *root = db_entry_new(DATABASE_INDEX_PROPERTY_FLAG_NONE, "", NULL, DATABASE_ENTRY_TYPE_FOLDER);
    FsearchDatabaseEntry *entry = db_entry_new(DATABASE_INDEX_PROPERTY_FLAG_NONE, file_name, root, DATABASE_ENTRY_TYPE_FILE);
    fsearch_query_match_data_set_entry(match_data, entry);

    *matched = fsearch_query_match(query, match_data);
    GArray *parts = g_array_new(FALSE, FALSE, sizeof(Colored));
    if (*matched) {
        fsearch_query_highlight(query, match_data);
        PangoAttrList *attrs = fsearch_query_match_get_highlight(match_data, DATABASE_INDEX_PROPERTY_NAME);
        if (attrs) {
            GSList *list = pango_attr_list_get_attributes(attrs);
            for (GSList *l = list; l; l = l->next) {
                PangoAttribute *a = l->data;
                if (a->klass->type == PANGO_ATTR_BACKGROUND) {
                    PangoAttrColor *color = (PangoAttrColor *)a;
                    Colored c = {a->start_index, a->end_index, color->color.red, color->color.green, color->color.blue};
                    g_array_append_val(parts, c);
                }
            }
            g_slist_free_full(list, (GDestroyNotify)pango_attribute_destroy);
        }
    }
    g_array_sort(parts, compare_colored);

    db_entry_free(entry);
    db_entry_free(root);
    fsearch_query_match_data_free(match_data);
    fsearch_query_unref(query);
    fsearch_filter_manager_unref(manager);
    return parts;
}

static bool
same_color(const Colored *a, const Colored *b) {
    return a->red == b->red && a->green == b->green && a->blue == b->blue;
}

static void
test_every_word_has_its_own_color(void) {
    bool matched = false;
    g_autoptr(GArray) parts = colored_parts("movie 2025", "Big Movie 2025 final.mp4", &matched);
    g_assert_true(matched);
    g_assert_cmpuint(parts->len, ==, 2);
    const Colored *first = &g_array_index(parts, Colored, 0);
    const Colored *second = &g_array_index(parts, Colored, 1);
    // "Movie" and "2025" in "Big Movie 2025 final.mp4"
    g_assert_cmpuint(first->start, ==, 4);
    g_assert_cmpuint(first->end, ==, 9);
    g_assert_cmpuint(second->start, ==, 10);
    g_assert_cmpuint(second->end, ==, 14);
    g_assert_false(same_color(first, second));
    // the first word of the search is yellow, the second light green
    g_assert_cmpuint(first->red, ==, 0xFFFF);
    g_assert_cmpuint(first->green, ==, 0xE600);
    g_assert_cmpuint(second->green, ==, 0xE600);
    g_assert_cmpuint(second->red, ==, 0xA500);
}

static void
test_colors_follow_the_order_in_the_search(void) {
    bool matched = false;
    // The same file with the words in the other order: the first word of the search is still yellow
    g_autoptr(GArray) parts = colored_parts("2025 movie", "Big Movie 2025 final.mp4", &matched);
    g_assert_true(matched);
    g_assert_cmpuint(parts->len, ==, 2);
    const Colored *movie = &g_array_index(parts, Colored, 0);
    const Colored *year = &g_array_index(parts, Colored, 1);
    g_assert_cmpuint(movie->start, ==, 4);
    g_assert_cmpuint(year->start, ==, 10);
    g_assert_cmpuint(year->red, ==, 0xFFFF);   // "2025" is the first word: yellow
    g_assert_cmpuint(movie->red, ==, 0xA500);  // "movie" the second: light green
}

static void
test_words_next_to_each_other(void) {
    bool matched = false;
    g_autoptr(GArray) parts = colored_parts("move 2025", "Move2025.mkv", &matched);
    g_assert_true(matched);
    g_assert_cmpuint(parts->len, ==, 2);
    g_assert_cmpuint(g_array_index(parts, Colored, 0).end, ==, g_array_index(parts, Colored, 1).start);
    g_assert_false(same_color(&g_array_index(parts, Colored, 0), &g_array_index(parts, Colored, 1)));
}

static void
test_excluded_words_and_functions_have_no_color(void) {
    bool matched = false;
    g_autoptr(GArray) parts = colored_parts("movie !2020 ext:mkv", "Big Movie 2025.mkv", &matched);
    g_assert_true(matched);
    g_assert_cmpuint(parts->len, ==, 1); // only "movie"
    g_assert_cmpuint(g_array_index(parts, Colored, 0).start, ==, 4);
    g_assert_cmpuint(g_array_index(parts, Colored, 0).red, ==, 0xFFFF);

    g_autoptr(GArray) none = colored_parts("ext:mkv size:>0", "Big Movie 2025.mkv", &matched);
    g_assert_cmpuint(none->len, ==, 0);
}

static void
test_smart_matching_words_are_colored_too(void) {
    bool matched = false;
    g_autofree char *smart = fsearch_smart_match_rewrite("movie.name 2025");
    g_autoptr(GArray) parts = colored_parts(smart, "The Movie_Name 2025.mp4", &matched);
    g_assert_true(matched);
    g_assert_cmpuint(parts->len, ==, 2);
    g_assert_cmpuint(g_array_index(parts, Colored, 0).start, ==, 4);
    g_assert_cmpuint(g_array_index(parts, Colored, 0).end, ==, 14); // "Movie_Name"
    g_assert_false(same_color(&g_array_index(parts, Colored, 0), &g_array_index(parts, Colored, 1)));
}

static void
test_colors_repeat_after_six_words(void) {
    bool matched = false;
    g_autoptr(GArray) parts = colored_parts("a b c d e f g", "a b c d e f g.txt", &matched);
    g_assert_true(matched);
    g_assert_cmpuint(parts->len, ==, 7);
    g_assert_true(same_color(&g_array_index(parts, Colored, 0), &g_array_index(parts, Colored, 6)));
    g_assert_false(same_color(&g_array_index(parts, Colored, 0), &g_array_index(parts, Colored, 5)));
}

int
main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/FSearch/highlight/every_word_has_its_own_color", test_every_word_has_its_own_color);
    g_test_add_func("/FSearch/highlight/colors_follow_the_order_in_the_search", test_colors_follow_the_order_in_the_search);
    g_test_add_func("/FSearch/highlight/words_next_to_each_other", test_words_next_to_each_other);
    g_test_add_func("/FSearch/highlight/excluded_words_and_functions_have_no_color", test_excluded_words_and_functions_have_no_color);
    g_test_add_func("/FSearch/highlight/smart_matching_words_are_colored_too", test_smart_matching_words_are_colored_too);
    g_test_add_func("/FSearch/highlight/colors_repeat_after_six_words", test_colors_repeat_after_six_words);
    return g_test_run();
}
