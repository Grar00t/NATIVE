/* The only translation unit that compiles the yyjson reader, so each binary
 * links one copy. niyah_yyjson.h checks the build controls first. */
#include "niyah_yyjson.h"
#include "../../third_party/yyjson/yyjson.c"
