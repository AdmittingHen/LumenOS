// SPDX-License-Identifier: MIT
// Appearance settings: theme and accent from the environment or appearance.conf.
#define _GNU_SOURCE
#include <lumen/conf.h>
#include <lumen/theme.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

int lumen_theme_from_id(const char *id)
{
    if (!id)
        return -1;
    for (int i = 0; i < LUMEN_THEME_COUNT; i++)
        if (strcasecmp(id, LUMEN_THEME_IDS[i]) == 0)
            return i;
    return -1;
}

int lumen_accent_from_id(const char *id)
{
    if (!id)
        return -1;
    for (int i = 0; i < LUMEN_ACCENT_COUNT; i++)
        if (strcasecmp(id, LUMEN_ACCENTS[i].id) == 0)
            return i;
    return -1;
}

static void apply_ids(const char *theme, const char *accent, lumen_appearance *a)
{
    int t = lumen_theme_from_id(theme), c = lumen_accent_from_id(accent);
    if (t >= 0)
        a->theme = (lumen_theme_id)t;
    if (c >= 0)
        a->accent = (lumen_accent_id)c;
}

void lumen_appearance_parse(const char *conf_text, lumen_appearance *a)
{
    if (!conf_text || !a)
        return;
    conf_doc *d = conf_parse_string(conf_text, "appearance.conf", NULL);
    if (!d)
        return;
    apply_ids(conf_get(d, "appearance", "theme"), conf_get(d, "appearance", "accent"), a);
    conf_free(d);
}

char *lumen_appearance_path(char *buf, size_t n)
{
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    int r;
    if (xdg && xdg[0] == '/')
        r = snprintf(buf, n, "%s/lumen/appearance.conf", xdg);
    else if (home && home[0])
        r = snprintf(buf, n, "%s/.config/lumen/appearance.conf", home);
    else
        return NULL;
    return r > 0 && (size_t)r < n ? buf : NULL;
}

lumen_appearance lumen_appearance_load(void)
{
    lumen_appearance a = { LUMEN_THEME_DEFAULT, LUMEN_ACCENT_DEFAULT };
    char path[1024];
    if (lumen_appearance_path(path, sizeof(path))) {
        conf_doc *d = conf_parse_file(path, NULL);
        if (d) {
            apply_ids(conf_get(d, "appearance", "theme"), conf_get(d, "appearance", "accent"), &a);
            conf_free(d);
        }
    }
    apply_ids(getenv("LUMEN_THEME"), getenv("LUMEN_ACCENT"), &a);
    return a;
}

static int mkdir_p(char *path)
{
    for (char *p = path + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = 0;
        int r = mkdir(path, 0755);
        *p = '/';
        if (r < 0 && errno != EEXIST)
            return -errno;
    }
    return 0;
}

int lumen_appearance_save(const lumen_appearance *a)
{
    char path[1024];
    if (!a || !lumen_appearance_path(path, sizeof(path)))
        return -EINVAL;
    int r = mkdir_p(path);
    if (r < 0)
        return r;
    conf_doc *d = conf_parse_file(path, NULL);
    if (!d)
        d = conf_new();
    if (!d)
        return -ENOMEM;
    unsigned t = (unsigned)a->theme < LUMEN_THEME_COUNT ? (unsigned)a->theme : LUMEN_THEME_DEFAULT;
    unsigned c = (unsigned)a->accent < LUMEN_ACCENT_COUNT ? (unsigned)a->accent : LUMEN_ACCENT_DEFAULT;
    conf_set(d, "appearance", "theme", LUMEN_THEME_IDS[t]);
    conf_set(d, "appearance", "accent", LUMEN_ACCENTS[c].id);
    r = conf_write_file(d, path);
    conf_free(d);
    return r;
}
