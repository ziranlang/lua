/* Shared ziran/lua value helpers: engine type numbers, error throwing,
 * Lua type names, shared number formatting and
 * argument lists. The semantics module and every standard library family
 * include this header, so each compiled module carries the same rules. */
#ifndef ZIRAN_LUA_VALUE_H
#define ZIRAN_LUA_VALUE_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <zx.h>

/* ZxValue type numbers, shared by every runner. */
enum {
  T_VOID = 0,
  T_NUMBER = 1,
  T_BOOLEAN = 2,
  T_STRING = 3,
  T_ARRAY = 4,
  T_OBJECT = 5,
  T_FUNCTION = 6,
  T_NULL = 7,
  T_CELL = 8,
  T_USERDATA = 9,
  T_TABLE = 10,
  T_PROMISE = 11
};

#include "storage.h"

/* Only arrays can carry the Lua table brand. Keep scalar checks on the
 * value intrinsic, without a pair of image calls for every argument.
 * Pass side-effect-free values and constant type tags to these macros. */
#define type_of(value)                                                                 \
  ((int)zxv_value_type(value) == T_ARRAY && lua_is_table(value)                        \
       ? T_TABLE                                                                       \
       : (int)zxv_value_type(value))
#define undefined() zxv_undefined()
#define is_nothing(value) (zxv_value_type(value) == T_VOID)
#define is_kind(value, type)                                                           \
  (((type) == T_TABLE || (type) == T_ARRAY) ? type_of(value) == (type)                 \
                                            : zxv_value_type(value) == (double)(type))

/* Throws a message assembled from up to four parts, skipping empty ones. */
static zx_value fail(const char *head, const char *body, const char *mid,
                     const char *tail) {
  zx_value text = zxv_string(head);
  if (body[0]) {
    text = zxv_concat(text, zxv_string(body));
  }
  if (mid[0]) {
    text = zxv_concat(text, zxv_string(mid));
  }
  if (tail[0]) {
    text = zxv_concat(text, zxv_string(tail));
  }
  zxv_throw(text);
  return undefined();
}

/* Copies string units into a NUL-terminated buffer, truncating at the
 * capacity like the engine's snprintf-based messages. */
static unsigned copy_chars(zx_value text, char *out, unsigned capacity) {
  double length = zxv_length(text);
  if (!(length >= 0.0)) {
    out[0] = 0;
    return 0;
  }
  if (length > (double)(capacity - 1)) {
    length = capacity - 1;
  }
  for (unsigned i = 0; i < (unsigned)length; i++) {
    double unit = zxv_char_code(text, (double)i);
    out[i] = unit >= 1.0 && unit <= 255.0 ? (char)unit : '?';
  }
  out[(unsigned)length] = 0;
  return (unsigned)length;
}

/* Lua type names for error text. The caller supplies the buffer used for
 * userdata class names, because one message can name two values. */
static const char *type_name(zx_value value, char *buffer) {
  switch (type_of(value)) {
  case T_VOID:
  case T_NULL:
    return "nil";
  case T_NUMBER:
    return "number";
  case T_BOOLEAN:
    return "boolean";
  case T_STRING:
    return "string";
  case T_ARRAY:
  case T_OBJECT:
  case T_TABLE:
    return "table";
  case T_FUNCTION:
    return "function";
  case T_USERDATA:
    copy_chars(zxv_userdata_class(value), buffer, 64);
    /* The engine's fibers carry Lua coroutines, which Lua calls threads. */
    return strcmp(buffer, "fiber") ? buffer : "thread";
  default:
    return "value";
  }
}

/* Lua's number formatting is linked once across all library families. */
static unsigned format_number(double number, char *out) {
  zx_value text =
      zxv_call1(zx_import("./number_format.c", "format"), zxv_number(number));
  return copy_chars(text, out, 40);
}

/* Value helpers -----------------------------------------------------------*/

/* Only pass local values. The key expression must have no side effects. */
#define key_of(key) (is_kind(key, T_STRING) ? zxv_as_bytes(key) : (key))

static zx_value first(zx_value result) {
  if (zxv_is_pack(result)) {
    return zxv_length(result) ? zxv_get(result, zxv_number(0.0)) : undefined();
  }
  return result;
}

/* Argument lists ----------------------------------------------------------*/

/* Borrow the original argument array and its optional final result pack.
 * Both stay rooted in the caller until the last item has been consumed. One
 * number says how many arguments there are; it is negative, and one less, when
 * the last item of the array is a pack. */
typedef double List;

#define list_total(list) ((unsigned)((list) < 0.0 ? -(list) - 1.0 : (list)))

static List list_of(zx_value arguments) {
  double count = zxv_length(arguments);
  if (!(count > 0.0 && count <= 1000000.0)) {
    return 0.0;
  }
  zx_value last = zxv_get(arguments, zxv_number(count - 1.0));
  if ((int)zxv_value_type(last) == T_ARRAY && zxv_is_pack(last)) {
    double length = zxv_length(last);
    if (length >= 0.0 && length <= 1000000.0) {
      return -(count + length);
    }
  }
  return count;
}

static zx_value list_item(zx_value arguments, List list, unsigned index) {
  double at = (double)index;
  if (list < 0.0) {
    double fixed = zxv_length(arguments) - 1.0;
    if (at >= fixed) {
      arguments = zxv_get(arguments, zxv_number(fixed));
      at -= fixed;
    }
  }
  zx_value item = zxv_get(arguments, zxv_number(at));
  return (int)zxv_value_type(item) == T_NULL ? undefined() : item;
}

#endif
