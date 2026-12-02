/* SPDX-License-Identifier: Apache-2.0 */
#ifndef LOG_H
#define LOG_H

#include <stdio.h>

extern int g_verbose;

#define LOG_ERR(fmt, ...)  fprintf(stderr, "vsockd: " fmt "\n", ##__VA_ARGS__)
#define LOG_INFO(fmt, ...) do { if (g_verbose >= 1) fprintf(stderr, "vsockd: " fmt "\n", ##__VA_ARGS__); } while (0)
#define LOG_DBG(fmt, ...)  do { if (g_verbose >= 2) fprintf(stderr, "vsockd: " fmt "\n", ##__VA_ARGS__); } while (0)

#endif
