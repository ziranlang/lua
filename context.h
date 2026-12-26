/* Shared per-image Lua library metadata and text helpers. Kept below the
 * library API so stack inspection can use them without importing lua.c. */
#ifndef ZIRAN_LUA_CONTEXT_H
#define ZIRAN_LUA_CONTEXT_H
#include <stdlib.h>
#include <string.h>
#include "value.h"

/* Marks a function that steps a library's loop. */
#define LUA_ITERATOR "[[ziran/lua:iterator]]"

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
/* The names table shared by every family of the state: a closure's name
 * for argument errors and for telling library functions (C levels) from
 * adapter frames. state.c exports an empty cell; the first family to need
 * the table creates it in slot zero. Read that one cell directly: per-family
 * caches duplicate both the reference and all helpers that depend on it. */
static zx_value library_shared_names(void) {
  zx_value cell = zx_import("./state.c", "names");
  zx_value table =
      zxv_length(cell) >= 1.0 ? zxv_get(cell, zxv_number(0.0)) : undefined();
  if (!is_kind(table, T_TABLE)) {
    table = zxv_table_new(zxv_number(0.0), zxv_number(64.0));
    zxv_append(cell, table);
  }
  return table;
}

/* A Lua string with the bytes of NUL-terminated ASCII text. */
static zx_value library_text(const char *text) {
  return zxv_bytes_from(text, strlen(text));
}

#endif
