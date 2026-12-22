/* One Lua tostring implementation, shared by base and string libraries. */
#include <zx.h>
#include "context.h"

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

static void zx_module_init(void) {
  zxv_export("tostring", zxv_callback(lua_tostring));
}
