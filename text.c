/* Text conversion and argument errors shared by Lua library families. */
#include <zx.h>
#include "levels.h"
#include "argument.h"

/* tostring: a string's bytes, a number's %.14g text, the result of a
 * __tostring metamethod (a string, or a number as LuaJIT also takes), or the
 * type and identity, as "table: 0x..." */
static zx_value lua_tostring(zx_value value) {
  char text[96];
  if (is_kind(value, T_STRING)) {
    return zxv_as_bytes(value);
  }
  zx_value meta = zxv_value_meta(value);
  if (is_kind(meta, T_TABLE)) {
    zx_value handler = zxv_table_get(meta, key_of(zxv_string("__tostring")));
    if (!is_nothing(handler) && !is_kind(handler, T_NULL)) {
      zx_value items[3] = {handler, library_text(""), value};
      zx_value result =
          zxv_call(zx_import("./lua.c", "call"), zxv_array_from(items, 3));
      if (is_kind(result, T_NUMBER)) {
        format_number(zxv_as_number(result), text);
        return library_text(text);
      }
      if (!is_kind(result, T_STRING)) {
        return fail("'__tostring' must return a string", "", "", "");
      }
      return zxv_as_bytes(result);
    }
  }
  switch (type_of(value)) {
  case T_VOID:
  case T_NULL:
    return library_text("nil");
  case T_BOOLEAN:
    return library_text(zxv_truth(value) ? "true" : "false");
  case T_NUMBER:
    format_number(zxv_as_number(value), text);
    return library_text(text);
  default: {
    char kind[64];
    unsigned at = library_write(text, 0, sizeof text, type_name(value, kind));
    at = library_write(text, at, sizeof text, ": 0x");
    uint64_t address = (uint64_t)zxv_value_id(value) << 4;
    char digits[17];
    int count = 0;
    do {
      digits[count++] = "0123456789abcdef"[address & 15u];
      address >>= 4;
    } while (address);
    while (count && at < sizeof text - 1) {
      text[at++] = digits[--count];
    }
    text[at] = 0;
    return library_text(text);
  }
  }
}

/* Names, numbering and position of a library argument error. */
static zx_value lua_argument_error(zx_value index_value, zx_value function_value,
                                   zx_value message_value) {
  unsigned index = (unsigned)zxv_as_number(index_value);
  char *function = zxv_utf8(function_value);
  char *message = zxv_utf8(message_value);
  if (!function || !message) {
    free(function);
    free(message);
    return fail("not enough memory", "", "", "");
  }
  zx_value label = zxv_string("?");
  int method = 0;
  zx_value names = library_shared_names();
  if (is_kind(names, T_TABLE)) {
    /* Internal site metadata is a three-item tuple, not a tail request. */
    zx_value site = zxv_invoke(zx_import("./lua.c", "site"), undefined());
    zx_value callee = zxv_get(site, zxv_number(0.0));
    zx_value own =
        is_kind(callee, T_FUNCTION) ? zxv_table_get(names, callee) : undefined();
    char text[64];
    if (is_kind(own, T_STRING)) {
      copy_chars(own, text, sizeof text);
      if (!strcmp(text, function)) {
        zx_value named = zxv_get(site, zxv_number(1.0));
        label = is_kind(named, T_STRING) ? named : label;
        method = zxv_as_number(zxv_get(site, zxv_number(2.0))) != 0.0;
      }
    }
  }
  char text[512];
  argument_text(text, sizeof text, index, function, message, label, method);
  free(function);
  free(message);
  zxv_throw(zxv_concat(lua_where(1.0), library_text(text)));
  return undefined();
}

/* Families hand over their original argument array, including a trailing pack.
 * Keep the missing/nil distinction and collection wording in one formatter. */
static zx_value lua_type_error(zx_value arguments, zx_value list_value,
                               zx_value index_value, zx_value function_value,
                               zx_value expected_value) {
  unsigned index = (unsigned)zxv_as_number(index_value);
  List list = zxv_as_number(list_value);
  int present = index < list_total(list);
  zx_value value = present ? list_item(arguments, list, index) : undefined();
  char kind[64], message[160];
  const char *got = present ? type_name(value, kind) : "no value";
  unsigned at = copy_chars(expected_value, message, sizeof message);
  at = text_append(message, at, sizeof message, " expected, got ");
  if (present && zxv_same(expected_value, zxv_string("table"))) {
    int type = type_of(value);
    if (type == T_ARRAY || type == T_OBJECT) {
      got = type == T_ARRAY ? "a foreign list" : "a foreign record";
    } else if (type == T_USERDATA) {
      at = text_append(message, at, sizeof message, "a foreign ");
    }
  }
  text_append(message, at, sizeof message, got);
  return lua_argument_error(index_value, function_value,
                            zxv_bytes_from(message, strlen(message)));
}

static void zx_module_init(void) {
  zxv_export("tostring", zxv_callback(lua_tostring));
  zxv_export("argument_error", zxv_callback(lua_argument_error));
  zxv_export("type_error", zxv_callback(lua_type_error));
}
