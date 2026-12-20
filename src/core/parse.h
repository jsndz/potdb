#ifndef PTDB_PARSE_H
#define PTDB_PARSE_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

static inline bool parse_float(const char *s, float *out)
{
    if (!s || *s == '\0') return false;
    errno = 0;
    char *end = NULL;
    float val = strtof(s, &end);
    if (errno != 0 || end == s || *end != '\0' || val != val) return false;
    *out = val;
    return true;
}

static inline bool parse_i64(const char *s, int64_t *out)
{
    if (!s || *s == '\0') return false;
    errno = 0;
    char *end = NULL;
    long long val = strtoll(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return false;
    *out = (int64_t)val;
    return true;
}

static inline bool parse_u8(const char *s, uint8_t *out)
{
    int64_t val = 0;
    if (!parse_i64(s, &val) || val < 0 || val > 255) return false;
    *out = (uint8_t)val;
    return true;
}

#endif
