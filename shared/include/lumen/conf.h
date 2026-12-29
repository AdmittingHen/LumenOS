/* SPDX-License-Identifier: MIT
 * libconf — INI-style configuration files used across Lumen (PLAN.md §5.3).
 *
 *   # comment            ; also a comment
 *   top_level = value    (keys before any section live in section "")
 *   [Section name]       (names may contain spaces: "[Own lumen.Foo]")
 *   key = plain value with spaces
 *   quoted = "text with \"escapes\" \n and trailing spaces  "
 *
 * Keys are case-sensitive; a repeated key replaces the earlier value. Order is preserved when writing.
 */
#ifndef LUMEN_CONF_H
#define LUMEN_CONF_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct conf_doc conf_doc;

/* Parse; on error returns NULL and, if err is non-NULL, a malloc'd "file:line: message". */
conf_doc *conf_parse_string(const char *text, const char *name, char **err);
conf_doc *conf_parse_file(const char *path, char **err);
conf_doc *conf_new(void);
void conf_free(conf_doc *d);

/* Lookups (section "" for top-level keys). Returned strings are owned by the document. */
const char *conf_get(const conf_doc *d, const char *section, const char *key);
const char *conf_get_default(const conf_doc *d, const char *section, const char *key, const char *dflt);
bool conf_get_bool(const conf_doc *d, const char *section, const char *key, bool dflt);   /* true/yes/on/1 */
int64_t conf_get_int(const conf_doc *d, const char *section, const char *key, int64_t dflt);
bool conf_has_section(const conf_doc *d, const char *section);

/* Iteration */
size_t conf_section_count(const conf_doc *d);
const char *conf_section_name(const conf_doc *d, size_t index);
size_t conf_key_count(const conf_doc *d, const char *section);
const char *conf_key_name(const conf_doc *d, const char *section, size_t index);

/* Editing and writing (comments are not preserved). */
int conf_set(conf_doc *d, const char *section, const char *key, const char *value);
int conf_remove(conf_doc *d, const char *section, const char *key);
char *conf_to_string(const conf_doc *d);                     /* malloc'd */
int conf_write_file(const conf_doc *d, const char *path);    /* atomic: temp file + rename */

/* Split a command line or list into words: whitespace-separated, with "double" and 'single' quotes
 * and backslash escapes in double quotes. Returns argc, or -1 on unterminated quotes. *argv is a
 * NULL-terminated malloc'd array; free it with conf_free_words. */
int conf_split_words(const char *s, char ***argv);
void conf_free_words(char **argv);
/* Split a comma-separated list, trimming spaces around items. Same return/free rules. */
int conf_split_list(const char *s, char ***items);
#endif
