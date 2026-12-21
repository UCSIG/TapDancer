/// @file parse.h
///
/// Strict parsing of command arguments.
#ifndef H_PARSE
#define H_PARSE

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Parse a whole base-10 integer within [min, max] into @p out.
/// @return false (leaving @p out untouched) if @p str is NULL, empty, has
/// trailing characters or is out of range.
bool parse_int(const char* str, long min, long max, long* out);

#ifdef __cplusplus
}
#endif

#endif // H_PARSE
