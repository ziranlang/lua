/* Numeric coercion uses the one shared Lua parser, preserving failed reads. */
#ifndef ZIRAN_LUA_NUMBER_H
#define ZIRAN_LUA_NUMBER_H
#include <zx.h>

static int lua_string_number(zx_value value, double *out) {
  /* Up to fifteen unsigned decimal digits fit exactly in a double. Read
   * those ASCII units in place. Leave signs, embedded NULs, other radices
   * and non-ASCII input to the complete byte parser. */
  double length = zxv_length(value);
  if (length >= 1.0 && length <= 15.0) {
    double integer = 0.0;
    unsigned i = 0;
    for (; i < (unsigned)length; i++) {
      double digit = zxv_char_code(value, (double)i) - '0';
      if (!(digit >= 0.0 && digit <= 9.0)) {
        break;
      }
      integer = integer * 10.0 + digit;
    }
    if (i == (unsigned)length) {
      *out = integer;
      return 1;
    }
  }
  zx_value number = zxv_call1(zx_import("./number_parse.c", "parse"), value);
  if (!zxv_is_number(number)) {
    return 0;
  }
  *out = zxv_as_number(number);
  return 1;
}

#endif
