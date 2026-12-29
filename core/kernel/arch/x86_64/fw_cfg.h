/* SPDX-License-Identifier: MIT */
#ifndef LUMEN_FW_CFG_H
#define LUMEN_FW_CFG_H
#include <lumen/types.h>
bool fw_cfg_present(void);
/* Copies the named fw_cfg file into buf (NUL-terminated). Returns its length, or -1. */
int fw_cfg_read_file(const char *name, char *buf, size_t bufsize);
#endif
