/// @file parse.c
#include "parse.h"
#include <errno.h>
#include <stdlib.h>

bool parse_int(const char* str, long min, long max, long* out) {
    if (str == NULL || *str == '\0') {
        return false;
    }

    char* end = NULL;
    errno = 0;
    long value = strtol(str, &end, 10);
    if (errno != 0 || end == str || *end != '\0' || value < min || value > max) {
        return false;
    }

    *out = value;
    return true;
}
