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

static unsigned library_write_integer(char *out, unsigned at, unsigned capacity,
                                      long long value) {
  char digits[24];
  unsigned count = 0;
  unsigned long long magnitude =
      value < 0 ? (unsigned long long)(-(value + 1)) + 1 : (unsigned long long)value;
  do {
    digits[count++] = (char)('0' + (int)(magnitude % 10));
    magnitude /= 10;
  } while (magnitude);
  if (value < 0 && at < capacity - 1) {
    out[at++] = '-';
  }
  while (count && at < capacity - 1) {
    out[at++] = digits[--count];
  }
  out[at] = 0;
  return at;
}

/* "bad argument #2 to 'name' (message)", the shape of every library
 * argument error. */
static zx_value library_argument_error(unsigned index, const char *function,
                                       const char *message) {
  char text[320];
  unsigned at = library_write(text, 0, sizeof text, "bad argument #");
  at = library_write_integer(text, at, sizeof text, (long long)index + 1);
  at = library_write(text, at, sizeof text, " to '");
  at = library_write(text, at, sizeof text, function);
  at = library_write(text, at, sizeof text, "' (");
  at = library_write(text, at, sizeof text, message);
  at = library_write(text, at, sizeof text, ")");
  return fail(text, "", "", "");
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

/* A library table: byte keys like every Lua library table and functions
 * bound to this module. */
static zx_value library_table(const LuaLibraryEntry *entries, unsigned count) {
  zx_value table = zxv_table_new(zxv_number(0.0), zxv_number((double)count));
  for (unsigned i = 0; i < count; i++) {
    zxv_table_set(table, key_of(zxv_string(entries[i].name)),
                  zxv_bind(entries[i].function, undefined()));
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

#endif
