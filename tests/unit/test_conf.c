// SPDX-License-Identifier: MIT
// Unit tests for libconf.
#define _GNU_SOURCE
#include "unit/check.h"
#include <lumen/conf.h>
#include <stdlib.h>
#include <unistd.h>

static void test_parse(void)
{
    const char *text =
        "# a comment\n"
        "top = level\n"
        "\n"
        "[Service]\n"
        "Name = lumen.Example\n"
        "Exec = /usr/bin/thing --flag \"quoted arg\"\n"
        "; another comment\n"
        "Quoted = \"  spaces kept \\\"and escapes\\\" \\n\"   # trailing comment\n"
        "Empty =\n"
        "Bool = Yes\n"
        "Num = 0x10\n"
        "Name = lumen.Replaced\n"
        "[Own lumen.Foo]\n"
        "Users = 0, 1000\n";
    char *err = NULL;
    conf_doc *d = conf_parse_string(text, "test.conf", &err);
    CHECK(d != NULL);
    CHECK(err == NULL);
    CHECK_STR(conf_get(d, "", "top"), "level");
    CHECK_STR(conf_get(d, "Service", "Name"), "lumen.Replaced");
    CHECK_STR(conf_get(d, "Service", "Quoted"), "  spaces kept \"and escapes\" \n");
    CHECK_STR(conf_get(d, "Service", "Empty"), "");
    CHECK(conf_get_bool(d, "Service", "Bool", false));
    CHECK_EQ(conf_get_int(d, "Service", "Num", 0), 16);
    CHECK_EQ(conf_get_int(d, "Service", "Name", 5), 5);
    CHECK(conf_get(d, "Service", "Missing") == NULL);
    CHECK_STR(conf_get_default(d, "Nope", "x", "dflt"), "dflt");
    CHECK(conf_has_section(d, "Own lumen.Foo"));
    CHECK_EQ(conf_section_count(d), 3);
    CHECK_STR(conf_section_name(d, 1), "Service");
    CHECK_STR(conf_key_name(d, "Service", 1), "Exec");

    char **argv;
    int argc = conf_split_words(conf_get(d, "Service", "Exec"), &argv);
    CHECK_EQ(argc, 3);
    if (argc == 3) {
        CHECK_STR(argv[0], "/usr/bin/thing");
        CHECK_STR(argv[2], "quoted arg");
        CHECK(argv[3] == NULL);
    }
    conf_free_words(argv);
    char **items;
    CHECK_EQ(conf_split_list(conf_get(d, "Own lumen.Foo", "Users"), &items), 2);
    CHECK_STR(items[1], "1000");
    conf_free_words(items);
    conf_free(d);
}

static void test_errors(void)
{
    const char *bad[] = { "[unterminated\n", "novalue\n", " = x\n", "a b = c\n", "k = \"open\n",
                          "k = \"x\" junk\n", "[]\n", "k = \"bad \\q\"\n" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char *err = NULL;
        conf_doc *d = conf_parse_string(bad[i], "bad.conf", &err);
        CHECK_MSG(d == NULL, "'%s' should fail", bad[i]);
        CHECK_MSG(err && strstr(err, "bad.conf:1:"), "error message for '%s': %s", bad[i], err ? err : "(none)");
        free(err);
        conf_free(d);
    }
    char **argv;
    CHECK_EQ(conf_split_words("a \"unterminated", &argv), -1);
    CHECK_EQ(conf_split_words("   ", &argv), 0);
    CHECK(argv && argv[0] == NULL);
    conf_free_words(argv);
}

static void test_roundtrip(void)
{
    conf_doc *d = conf_new();
    conf_set(d, "", "version", "1");
    conf_set(d, "Appearance", "theme", "Lumen Dark");
    conf_set(d, "Appearance", "tricky", " lead\"ing\\ \n");
    conf_set(d, "Appearance", "comment-like", "# not a comment");
    conf_set(d, "Appearance", "temp", "x");
    CHECK_EQ(conf_remove(d, "Appearance", "temp"), 0);
    char path[] = "/tmp/lumen-conf-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    CHECK_EQ(conf_write_file(d, path), 0);
    char *err = NULL;
    conf_doc *back = conf_parse_file(path, &err);
    CHECK(back != NULL);
    CHECK_STR(conf_get(back, "", "version"), "1");
    CHECK_STR(conf_get(back, "Appearance", "theme"), "Lumen Dark");
    CHECK_STR(conf_get(back, "Appearance", "tricky"), " lead\"ing\\ \n");
    CHECK_STR(conf_get(back, "Appearance", "comment-like"), "# not a comment");
    CHECK(conf_get(back, "Appearance", "temp") == NULL);
    unlink(path);
    conf_free(back);
    conf_free(d);
    free(err);
}

int main(void)
{
    RUN(test_parse);
    RUN(test_errors);
    RUN(test_roundtrip);
    return check_report("unit.conf");
}
