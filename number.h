/* Numeric coercion uses the one shared Lua parser, preserving failed reads. */
#ifndef ZIRAN_LUA_NUMBER_H
#define ZIRAN_LUA_NUMBER_H
#include <zx.h>

static int lua_string_number(zx_value value, double *out) {
  zx_value number = zxv_call1(zx_import("./number_parse.c", "parse"), value);
  if (!zxv_is_number(number)) {
    return 0;
  }
  *out = zxv_as_number(number);
  return 1;
}

#endif
