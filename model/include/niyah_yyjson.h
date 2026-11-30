/* Build controls for the yyjson reader in third_party/yyjson.
 * Include this header instead of yyjson.h. It stops the build when a
 * translation unit is compiled without the controls from model/Makefile,
 * so the parser and its callers always agree on them. */
#ifndef NIYAH_YYJSON_H
#define NIYAH_YYJSON_H

#if !defined(YYJSON_DISABLE_FILE) || YYJSON_DISABLE_FILE != 1
#error "build yyjson with YYJSON_DISABLE_FILE=1"
#endif
#if !defined(YYJSON_DISABLE_NON_STANDARD) || YYJSON_DISABLE_NON_STANDARD != 1
#error "build yyjson with YYJSON_DISABLE_NON_STANDARD=1"
#endif
#if !defined(YYJSON_DISABLE_UTF8_VALIDATION) || YYJSON_DISABLE_UTF8_VALIDATION != 0
#error "build yyjson with YYJSON_DISABLE_UTF8_VALIDATION=0"
#endif
#if !defined(YYJSON_READER_DEPTH_LIMIT) || YYJSON_READER_DEPTH_LIMIT != 64
#error "build yyjson with YYJSON_READER_DEPTH_LIMIT=64"
#endif

#include "yyjson.h"

#endif
