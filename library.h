/* Argument, result and registration conventions shared by the ziran/lua
 * standard library families. Each family is its own module, linked into a
 * program only when the Lua frontend finds the program can reach it, and
 * opened by the chunk prologue next to the math family. */
#ifndef ZIRAN_LUA_LIBRARY_H
#define ZIRAN_LUA_LIBRARY_H
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "levels.h"

typedef struct {
  const char *name;
  zx_value (*function)(zx_value context, zx_value arguments);
} LuaLibraryEntry;

/* The argument at INDEX, or nothing past the end of the call. */
static zx_value library_argument(zx_value arguments, List list, unsigned index) {
  return index < list_total(list) ? list_item(arguments, list, index) : undefined();
}

static int library_is_nil(zx_value value) {
  return is_nothing(value) || is_kind(value, T_NULL);
}

/* Raises MESSAGE as luaL_error does: after the position of the Lua function
 * that called the library function (level 1), or as given when that caller
 * is not Lua. */
static zx_value library_raise(zx_value message) {
  zxv_throw(zxv_concat(lua_where(1.0), message));
  return undefined();
}

/* The error a protected call hands to Lua. The engine throws an object for a
 * call that is too deep. Lua gets its message after the position of the
 * function that made the call, like the error of any other operation. */
static zx_value library_caught(zx_value error) {
  if (!is_kind(error, T_OBJECT)) {
    return error;
  }
  char text[640];
  zx_value message = zxv_get(error, zxv_string("message"));
  if (!is_kind(message, T_STRING)) {
    return error;
  }
  copy_chars(message, text, sizeof text);
  if (strcmp(text, "stack overflow (function call depth exceeded)")) {
    return error;
  }
  /* The first frame is a line of the form "    at name (file:line)". */
  copy_chars(zxv_get(error, zxv_string("stack")), text, sizeof text);
  char *frame = strstr(text, "\n    at ");
  char *start = frame ? strchr(frame, '(') : NULL;
  char *end = start ? strchr(start, ')') : NULL;
  if (!end) {
    return zxv_as_bytes(message);
  }
  *end = 0;
  return zxv_concat(zxv_concat(library_text(start + 1), library_text(": ")),
                    zxv_as_bytes(message));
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
  zx_value names = library_shared_names();
  if (is_kind(names, T_TABLE)) {
    zx_value site = zxv_call1(zx_import("./lua.c", "site"), undefined());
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
  return library_raise(library_text(text));
}

/* The results of a function that returns nothing, shared with the call sites. */
static zx_value library_nothing;

static zx_value library_none(void) {
  if (!is_kind(library_nothing, T_ARRAY)) {
    library_nothing = zx_import("./lua.c", "no_values");
  }
  return library_nothing;
}

/* Collections of other languages -------------------------------------------*/

/* The collections of other languages that Lua reads like a table: lists, records
 * and number views. The library functions change the collection itself. */
enum { FOREIGN_NONE, FOREIGN_LIST, FOREIGN_RECORD, FOREIGN_VIEW };

static int library_foreign(zx_value value) {
  switch (type_of(value)) {
  case T_ARRAY:
    return zxv_is_pack(value) ? FOREIGN_NONE : FOREIGN_LIST;
  case T_OBJECT:
    return FOREIGN_RECORD;
  case T_USERDATA:
    return is_nothing(zxv_sequence_length(value)) ? FOREIGN_NONE : FOREIGN_VIEW;
  default:
    return FOREIGN_NONE;
  }
}

/* The item at KEY of a foreign collection, as OBJECT[KEY] reads it. */
static zx_value library_foreign_get(zx_value object, zx_value key) {
  return zxv_call3(zx_import("./lua.c", "index"), object, key, undefined());
}

static void library_foreign_set(zx_value object, zx_value key, zx_value value) {
  zxv_call3(zx_import("./lua.c", "set_index"), object, key, value);
}

/* The field names of a record, in its own order, or nothing for a list. */
static zx_value library_foreign_keys(zx_value object) {
  return library_foreign(object) == FOREIGN_RECORD ? zxv_keys(object) : undefined();
}

static zx_value library_foreign_key(zx_value keys, unsigned index) {
  return is_nothing(keys) ? zxv_number((double)index + 1.0)
                          : zxv_as_bytes(lua_slot(keys, index));
}

/* A Lua table with the items of a foreign list or the fields of a record. */
static zx_value library_foreign_copy(zx_value object) {
  zx_value table = zxv_table_new(zxv_number(0.0), zxv_number(0.0));
  zx_value keys = library_foreign_keys(object);
  unsigned count = (unsigned)zxv_length(is_nothing(keys) ? object : keys);
  for (unsigned i = 0; i < count; i++) {
    zx_value key = library_foreign_key(keys, i);
    zxv_table_set(table, key, library_foreign_get(object, key));
  }
  return table;
}

/* "number expected, got string". An argument past the end of the call is
 * "no value"; an explicit nil is "nil". A collection of another language is
 * named as such where a Lua table is required. */
static zx_value library_type_error(zx_value arguments, List list, unsigned index,
                                   const char *function, const char *expected) {
  char kind[64];
  const char *got = index >= list_total(list)
                        ? "no value"
                        : type_name(library_argument(arguments, list, index), kind);
  char message[160];
  unsigned at = library_write(message, 0, sizeof message, expected);
  at = library_write(message, at, sizeof message, " expected, got ");
  if (index < list_total(list) && !strcmp(expected, "table")) {
    int type = type_of(library_argument(arguments, list, index));
    if (type == T_ARRAY || type == T_OBJECT) {
      got = type == T_ARRAY ? "a foreign list" : "a foreign record";
    } else if (type == T_USERDATA) {
      at = library_write(message, at, sizeof message, "a foreign ");
    }
  }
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

/* A library function that takes its arguments as parameters, so a call site can
 * enter it like a Lua function. It handles only the common arguments. NAME_other
 * turns every other call into a tail request for the checked version, which
 * reads the argument list and names what is wrong. */
#define LIBRARY_DIRECT(name, label, checked)                                           \
  static zx_value name##_checked;                                                      \
  static zx_value name##_other(zx_value arguments) {                                   \
    if (!is_kind(name##_checked, T_FUNCTION)) {                                        \
      name##_checked = library_function(label, checked);                               \
    }                                                                                  \
    return zxv_tail_request(name##_checked, arguments);                                \
  }

/* Adds such a function to its family. */
static void library_add(zx_value table, const char *name, zx_value function) {
  zxv_table_set(library_shared_names(), function, zxv_string(name));
  zxv_table_set(table, key_of(zxv_string(name)), function);
}

/* The function that steps a library's loop. It has no name, and like every
 * library function it takes Lua's own values. */
static zx_value library_iterator(zx_value function) {
  zxv_set(function, zxv_string(LUA_ITERATOR), zxv_boolean(1));
  return function;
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

#endif
