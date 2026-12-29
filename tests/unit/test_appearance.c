// SPDX-License-Identifier: MIT
// libtheme appearance settings: ids, config parsing, load precedence, save round trip.
#define _GNU_SOURCE
#include "unit/check.h"
#include <lumen/theme.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void ids(void)
{
    CHECK_EQ(lumen_theme_from_id("warm"), LUMEN_THEME_WARM);
    CHECK_EQ(lumen_theme_from_id("DARK"), LUMEN_THEME_DARK);
    CHECK_EQ(lumen_theme_from_id("light"), LUMEN_THEME_LIGHT);
    CHECK_EQ(lumen_theme_from_id("solarized"), -1);
    CHECK_EQ(lumen_theme_from_id(NULL), -1);
    CHECK_EQ(lumen_accent_from_id("Graphite"), LUMEN_ACCENT_GRAPHITE);
    CHECK_EQ(lumen_accent_from_id(""), -1);
}

static void parse(void)
{
    lumen_appearance a = { LUMEN_THEME_WARM, LUMEN_ACCENT_AMBER };
    lumen_appearance_parse("[appearance]\ntheme = dark\naccent = jade\n", &a);
    CHECK_EQ(a.theme, LUMEN_THEME_DARK);
    CHECK_EQ(a.accent, LUMEN_ACCENT_JADE);
    lumen_appearance_parse("[appearance]\ntheme = neon\n", &a); // unknown keeps the old value
    CHECK_EQ(a.theme, LUMEN_THEME_DARK);
    lumen_appearance_parse("not [valid", &a);
    CHECK_EQ(a.accent, LUMEN_ACCENT_JADE);
}

static void load_save(void)
{
    char dir[] = "/tmp/lumen-appearance-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("XDG_CONFIG_HOME", dir, 1);
    unsetenv("LUMEN_THEME");
    unsetenv("LUMEN_ACCENT");
    lumen_appearance a = lumen_appearance_load();
    CHECK_EQ(a.theme, LUMEN_THEME_DEFAULT);
    CHECK_EQ(a.accent, LUMEN_ACCENT_DEFAULT);
    lumen_appearance s = { LUMEN_THEME_LIGHT, LUMEN_ACCENT_VIOLET };
    CHECK_EQ(lumen_appearance_save(&s), 0);
    a = lumen_appearance_load();
    CHECK_EQ(a.theme, LUMEN_THEME_LIGHT);
    CHECK_EQ(a.accent, LUMEN_ACCENT_VIOLET);
    setenv("LUMEN_THEME", "dark", 1); // the environment wins over the file
    a = lumen_appearance_load();
    CHECK_EQ(a.theme, LUMEN_THEME_DARK);
    CHECK_EQ(a.accent, LUMEN_ACCENT_VIOLET);
    unsetenv("LUMEN_THEME");
    char path[1024];
    CHECK(lumen_appearance_path(path, sizeof(path)) != NULL);
    unlink(path);
    char sub[1100];
    snprintf(sub, sizeof(sub), "%s/lumen", dir);
    rmdir(sub);
    rmdir(dir);
}

int main(void)
{
    RUN(ids);
    RUN(parse);
    RUN(load_save);
    return check_report("unit.appearance");
}
