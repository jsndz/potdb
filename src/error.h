#ifndef PTDB_ERROR_H
#define PTDB_ERROR_H

#include <stdio.h>

#define log_err(msg)       fprintf(stderr, "Error: %s\n", (msg))
#define log_errf(fmt, ...) fprintf(stderr, "Error: " fmt "\n", __VA_ARGS__)
#define log_sys(ctx)       perror(ctx)

#endif
