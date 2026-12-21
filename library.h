/* Argument, result and registration conventions shared by the ziran/lua
 * standard library families. Each family is its own module, linked into a
 * program only when the Lua frontend finds the program can reach it, and
 * opened by the chunk prologue next to the math family. */
#ifndef ZIRAN_LUA_LIBRARY_H
#define ZIRAN_LUA_LIBRARY_H
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "value.h"

typedef struct {
  const char *name;
  zx_value (*function)(zx_value context, zx_value arguments);
} LuaLibraryEntry;

/* The argument at INDEX, or nothing past the end of the call. */
static zx_value library_argument(zx_value arguments, List list, unsigned index) {
  return index < list.total ? list_item(arguments, list.fixed, index) : undefined();
}

static int library_is_nil(zx_value value) {
  return is_nothing(value) || is_kind(value, T_NULL);
}

/* Appends text and returns the write position, truncating at the capacity. */
static unsigned library_write(char *out, unsigned at, unsigned capacity,
                              const char *text) {
  for (unsigned i = 0; text[i] && at < capacity - 1; i++) {
    out[at++] = text[i];
  }
  out[at] = 0;
  return at;
}

/* The library functions every family bound, keyed by function, with their
 * names. An argument error names and numbers its argument by the latest
 * call site (the ziran/lua site entry) when that site called one of them
 * under the same name, and names the function '?' when the site gives it no
 * name or did not call it, as Lua does. */
static zx_value library_names;

/* The names table shared by every family of the state: a closure's name
 * for argument errors and for telling library functions (C levels) from
 * adapter frames. state.c exports an empty cell; the first family to need
 * the table creates it in slot zero, and each family caches it. */
static zx_value library_shared_names(void) {
  if (!is_kind(library_names, T_TABLE)) {
    zx_value cell = zx_import("./state.c", "names");
    zx_value table =
        zxv_length(cell) >= 1.0 ? zxv_get(cell, zxv_number(0.0)) : undefined();
    if (!is_kind(table, T_TABLE)) {
      table = zxv_table_new(zxv_number(0.0), zxv_number(64.0));
      zxv_append(cell, table);
    }
    library_names = table;
  }
  return library_names;
}

/* "short_src:line: " of a Lua level, from levels.h, which this header
 * includes at its end. */
static zx_value lua_where(double level);
static zx_value library_text(const char *text);

/* Raises MESSAGE as luaL_error does: after the position of the Lua function
 * that called the library function (level 1), or as given when that caller
 * is not Lua. */
static zx_value library_raise(zx_value message) {
  zxv_throw(zxv_concat(lua_where(1.0), message));
  return undefined();
}

static zx_value library_error(const char *message) {
  return library_raise(library_text(message));
}

/* "bad argument #2 to 'name' (message)", the shape of every library
 * argument error, worded and positioned for the call site as luaL_argerror
 * does. */
static zx_value library_argument_error(unsigned index, const char *function,
                                       const char *message) {
  zx_value label = zxv_string("?");
  int method = 0;
  if (is_kind(library_shared_names(), T_TABLE)) {
    zx_value site = zxv_call1(zx_import("./lua.c", "site"), undefined());
    zx_value callee = zxv_get(site, zxv_number(0.0));
    zx_value own = is_kind(callee, T_FUNCTION) ? zxv_table_get(library_names, callee)
                                               : undefined();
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
  return library_raise(library_text(text));
}

/* "number expected, got string". An argument past the end of the call is
 * "no value"; an explicit nil is "nil". */
static zx_value library_type_error(zx_value arguments, List list, unsigned index,
                                   const char *function, const char *expected) {
  char kind[64];
  const char *got = index >= list.total
                        ? "no value"
                        : type_name(library_argument(arguments, list, index), kind);
  char message[160];
  unsigned at = library_write(message, 0, sizeof message, expected);
  at = library_write(message, at, sizeof message, " expected, got ");
  library_write(message, at, sizeof message, got);
  return library_argument_error(index, function, message);
}

/* A number, or a string that converts to one. */
static double library_check_number(zx_value arguments, List list, unsigned index,
                                   const char *function) {
  zx_value value = library_argument(arguments, list, index);
  double number;
  if (is_kind(value, T_NUMBER)) {
    return zxv_as_number(value);
  }
  if (is_kind(value, T_STRING) && lua_string_number(value, &number)) {
    return number;
  }
  library_type_error(arguments, list, index, function, "number");
  return 0.0;
}

/* Several results travel as a pack; one result travels as itself. */
static zx_value library_values(const zx_value *items, unsigned count) {
  if (count == 1) {
    return items[0];
  }
  return zxv_pack(zxv_array_from(items, count));
}

/* A Lua string with the bytes of NUL-terminated ASCII text. */
static zx_value library_text(const char *text) {
  return zxv_as_bytes(zxv_string(text));
}

/* A Lua string with exactly these bytes, whatever their encoding. */
static zx_value library_bytes(const char *data, size_t length) {
  if (length > UINT_MAX || length > SIZE_MAX / sizeof(zx_value)) {
    return fail("string length overflow", "", "", "");
  }
  zx_value *items = malloc((length ? length : 1) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (size_t i = 0; i < length; i++) {
    items[i] = zxv_number((double)(unsigned char)data[i]);
  }
  zx_value bytes = zxv_bytes_of(zxv_array_from(items, (unsigned)length));
  free(items);
  return bytes;
}

/* tostring: a string's bytes, a number's %.14g text, the result of a
 * __tostring metamethod (a string, or a number as LuaJIT also takes), or the
 * type and identity, as "table: 0x..." */
static zx_value library_tostring(zx_value value) {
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

/* A library table: byte keys like every Lua library table and functions
 * bound to this module. */
/* FUNCTION bound to this module and registered under NAME for its argument
 * errors. */
static zx_value library_function(const char *name,
                                 zx_value (*function)(zx_value context,
                                                      zx_value arguments)) {
  zx_value bound = zxv_bind(function, undefined());
  zxv_table_set(library_shared_names(), bound, zxv_string(name));
  return bound;
}

static zx_value library_table(const LuaLibraryEntry *entries, unsigned count) {
  zx_value table = zxv_table_new(zxv_number(0.0), zxv_number((double)count));
  for (unsigned i = 0; i < count; i++) {
    zxv_table_set(table, key_of(zxv_string(entries[i].name)),
                  library_function(entries[i].name, entries[i].function));
  }
  return table;
}

/* Binds a family into the standard globals once per state, as the
 * standard library open does before any program code runs: raw stores, so
 * a globals metatable installed by earlier modules never intercepts them,
 * and package.loaded records the same table. Provided environments are
 * reused verbatim. The prologue passes the environment and the chunk's
 * pre-open environment capture; this returns the environment to open, or
 * nothing when the family stays as it is. */
static zx_value library_opening(zx_value arguments, int bound) {
  List list = list_of(arguments);
  zx_value environment = library_argument(arguments, list, 0);
  zx_value provided = library_argument(arguments, list, 1);
  if (bound || is_kind(provided, T_TABLE) || !is_kind(environment, T_TABLE)) {
    return undefined();
  }
  return environment;
}

static void library_register(zx_value environment, const char *name, zx_value table) {
  zx_value key = key_of(zxv_string(name));
  zxv_table_set(environment, key, table);
  zx_value package = zxv_table_get(environment, key_of(zxv_string("package")));
  if (is_kind(package, T_TABLE)) {
    zx_value loaded = zxv_table_get(package, key_of(zxv_string("loaded")));
    if (is_kind(loaded, T_TABLE)) {
      zxv_table_set(loaded, key, table);
    }
  }
}

#include "levels.h"

#endif
