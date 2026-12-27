/* Native consumers of ziran/lua. These are module data adapters, never
 * runtime tags: tables are [brand, dense, keys, values, meta], and packs
 * are ordinary arrays with an own boolean property. Language operations
 * cross the same exported entries used by compiled Lua programs. */
#ifndef ZIRAN_LUA_NATIVE_H
#define ZIRAN_LUA_NATIVE_H
#include "zx/runtime.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static inline int zlua_nil(ZxValue value) {
  return value.type == ZX_VOID || value.type == ZX_NULL;
}

static inline int zlua_truth(ZxValue value) {
  return !zlua_nil(value) && !(value.type == ZX_BOOLEAN && !value.number);
}

static inline int zlua_is_table(ZxValue value) {
  return value.type == ZX_ARRAY && value.heap->length == 5 &&
         value.heap->items[0].type == ZX_NUMBER &&
         value.heap->items[0].number == 1515736149;
}

static inline int zlua_named(ZxValue value, const char *name) {
  if (value.type != ZX_STRING || value.heap->length != strlen(name)) {
    return 0;
  }
  for (size_t i = 0; i < value.heap->length; i++) {
    if (value.heap->text[i] != (unsigned char)name[i]) {
      return 0;
    }
  }
  return 1;
}

/* Ordinary arrays may store distant indexes and logical length in their
 * own property record. Module spans use data properties, never accessors. */
static inline ZxValue zlua_array_field(ZxValue array, const char *name) {
  ZxHeap *fields = array.heap->data;
  if (fields) {
    for (size_t i = 0; i < fields->length; i++) {
      if (zlua_named(fields->keys[i], name)) {
        return fields->items[i];
      }
    }
  }
  return zx_void();
}

static inline size_t zlua_array_length(ZxValue array) {
  ZxValue length = zlua_array_field(array, "length");
  return length.type == ZX_NUMBER ? (size_t)length.number : array.heap->length;
}

static inline ZxValue zlua_array_item(ZxValue array, size_t index) {
  if (index < array.heap->length) {
    ZxValue item = array.heap->items[index];
    return item.type == ZX_VOID ? zx_void() : item;
  }
  char key[32];
  snprintf(key, sizeof key, "%zu", index);
  return zlua_array_field(array, key);
}

/* The adapter uses ASCII module and export names. Match only a complete
 * terminal lua/<entry>.c path, regardless of the image's directory prefix. */
static inline int zlua_module_name(ZxValue id, const char *entry, size_t length) {
  if (id.type != ZX_STRING || id.heap->length < length + 6) {
    return 0;
  }
  size_t start = id.heap->length - length - 6;
  const uint16_t *text = id.heap->text + start;
  if ((start && text[-1] != '/') || text[0] != 'l' || text[1] != 'u' ||
      text[2] != 'a' || text[3] != '/' || text[4 + length] != '.' ||
      text[5 + length] != 'c') {
    return 0;
  }
  for (size_t i = 0; i < length; i++) {
    if (text[4 + i] != (unsigned char)entry[i]) {
      return 0;
    }
  }
  return 1;
}

static inline ZxValue zlua_export(ZxRuntime *r, const char *entry, const char *name) {
  /* Initialization may append modules. Resolve the live slot only afterwards,
   * without allocating UTF-8 copies of every path and export on every call. */
  zx_initialize(r);
  size_t length = strlen(entry);
  for (uint32_t i = 0; i < r->program.module_count; i++) {
    const ZxModule *module = r->program.modules + i;
    if (!zlua_module_name(r->program.strings[module->id], entry, length)) {
      continue;
    }
    for (uint32_t j = 0; j < module->export_count; j++) {
      const ZxExport *item = module->exports + j;
      if (zlua_named(r->program.strings[item->name], name)) {
        return *zx_global(r, i, item->slot);
      }
    }
    zx_error("ziran/lua/%s has no export %s", entry, name);
  }
  zx_error("ziran/lua/%s export %s is not linked", entry, name);
}

static inline ZxValue zlua_entry(ZxRuntime *r, const char *entry, const char *name,
                                 const ZxValue *args, size_t n) {
  ZxRoots roots = {r->roots, (ZxValue *)args, n};
  r->roots = &roots;
  ZxValue fn = zlua_export(r, entry, name);
  ZxValue result = zx_call(r, fn, args, n);
  r->roots = roots.parent;
  return result;
}

static inline ZxValue zlua_bytes(ZxRuntime *r, ZxValue value) {
  if (value.type != ZX_STRING || value.heap->builtin == 1) {
    return value;
  }
  size_t length;
  char *bytes = zx_to_utf8_bytes(r, value, &length);
  ZxValue result = zx_byte_string(r, bytes, length);
  free(bytes);
  return result;
}

static inline ZxValue zlua_text(ZxRuntime *r, ZxValue value) {
  if (value.type != ZX_STRING || value.heap->builtin != 1) {
    return value;
  }
  size_t length;
  char *bytes = zx_to_utf8_bytes(r, value, &length);
  ZxValue result = zx_utf8_bytes(r, bytes, length);
  free(bytes);
  return result;
}

static inline ZxValue zlua_table(ZxRuntime *r, size_t dense, size_t hash) {
  if (dense > 1000000 || hash > 1000000) {
    zx_error("table size overflow");
  }
  size_t capacity = 4;
  while (capacity / 2 < hash) {
    capacity *= 2;
  }
  ZxValue fields[] = {zx_number(1515736149), zx_void(), zx_void(), zx_void(),
                      zx_void()};
  ZxRoots roots = {r->roots, fields, 5};
  r->roots = &roots;
  /* zx_array initializes each slot to void when no items are supplied. */
  fields[1] = zx_array(r, NULL, dense);
  fields[2] = zx_array(r, NULL, capacity);
  fields[3] = zx_array(r, NULL, capacity);
  ZxValue result = zx_array(r, fields, 5);
  r->roots = roots.parent;
  return result;
}

/* Reads need no runtime or allocation. Scanning retained hash keys also
 * works when the module grows its hash span or changes its hash function. */
static inline ZxValue zlua_table_get(ZxValue table, ZxValue key) {
  if (!zlua_is_table(table) || zlua_nil(key)) {
    return zx_void();
  }
  ZxValue dense = table.heap->items[1];
  if (key.type == ZX_NUMBER && key.number >= 1 &&
      key.number <= zlua_array_length(dense) && floor(key.number) == key.number) {
    return zlua_array_item(dense, (size_t)key.number - 1);
  }
  ZxValue keys = table.heap->items[2], values = table.heap->items[3];
  size_t capacity = zlua_array_length(keys);
  for (size_t i = 0; i < capacity; i++) {
    if (zx_same_value(zlua_array_item(keys, i), key)) {
      return zlua_array_item(values, i);
    }
  }
  return zx_void();
}

static inline void zlua_table_set(ZxRuntime *r, ZxValue table, ZxValue key,
                                  ZxValue value) {
  ZxValue args[] = {table, key, value};
  zlua_entry(r, "base", "rawset", args, 3);
}

static inline size_t zlua_table_length(ZxValue table) {
  if (!zlua_is_table(table)) {
    return 0;
  }
  size_t high = zlua_array_length(table.heap->items[1]), low = 0;
  if (!high || !zlua_nil(zlua_table_get(table, zx_number((double)high)))) {
    low = high;
    high = high ? high * 2 : 1;
    while (!zlua_nil(zlua_table_get(table, zx_number((double)high)))) {
      low = high;
      if (high > 1073741823u) {
        return low;
      }
      high *= 2;
    }
  }
  while (high - low > 1) {
    size_t middle = low + (high - low) / 2;
    if (zlua_nil(zlua_table_get(table, zx_number((double)middle)))) {
      high = middle;
    } else {
      low = middle;
    }
  }
  return low;
}

static inline int zlua_table_next(ZxValue table, ZxValue *key, ZxValue *value) {
  if (!zlua_is_table(table)) {
    zx_error("table expected");
  }
  ZxValue dense = table.heap->items[1], keys = table.heap->items[2];
  ZxValue values = table.heap->items[3];
  size_t length = zlua_array_length(dense), capacity = zlua_array_length(keys), at = 0;
  if (!zlua_nil(*key)) {
    if (key->type == ZX_NUMBER && key->number >= 1 && key->number <= length &&
        floor(key->number) == key->number) {
      at = (size_t)key->number;
    } else {
      size_t i = 0;
      while (i < capacity && !zx_same_value(zlua_array_item(keys, i), *key)) {
        i++;
      }
      if (i == capacity) {
        zx_error("invalid key to 'next'");
      }
      at = length + i + 1;
    }
  }
  for (; at < length + capacity; at++) {
    ZxValue next =
        at < length ? zx_number((double)at + 1) : zlua_array_item(keys, at - length);
    ZxValue item =
        at < length ? zlua_array_item(dense, at) : zlua_array_item(values, at - length);
    if (!zlua_nil(next) && !zlua_nil(item)) {
      *key = next;
      *value = item;
      return 1;
    }
  }
  return 0;
}

static inline void zlua_table_set_meta(ZxValue table, ZxValue meta) {
  if (!zlua_is_table(table)) {
    zx_error("table expected");
  }
  table.heap->items[4] = meta;
}

static inline int zlua_is_pack(ZxValue value) {
  if (value.type != ZX_ARRAY || !value.heap->data) {
    return 0;
  }
  ZxHeap *fields = value.heap->data;
  const char tag[] = "[[ziran/lua:pack]]";
  for (size_t i = 0; i < fields->length; i++) {
    ZxValue key = fields->keys[i], item = fields->items[i];
    if (key.type != ZX_STRING || key.heap->length != sizeof tag - 1) {
      continue;
    }
    size_t j = 0;
    while (j < sizeof tag - 1 && key.heap->text[j] == (unsigned char)tag[j]) {
      j++;
    }
    if (j == sizeof tag - 1) {
      return item.type == ZX_BOOLEAN && item.number == 1;
    }
  }
  return 0;
}

static inline ZxValue zlua_pack(ZxRuntime *r, const ZxValue *items, size_t n) {
  ZxValue pack = zx_array(r, items, n);
  ZxRoots roots = {r->roots, &pack, 1};
  r->roots = &roots;
  zx_set(r, pack, zx_utf8(r, "[[ziran/lua:pack]]"), zx_boolean(1));
  r->roots = roots.parent;
  return pack;
}

static inline size_t zlua_unpack(ZxValue pack, const ZxValue **items) {
  if (!zlua_is_pack(pack)) {
    *items = NULL;
    return 0;
  }
  *items = pack.heap->items;
  return pack.heap->length;
}

static inline ZxValue zlua_select(ZxValue value, size_t index) {
  if (zlua_is_pack(value)) {
    return index < value.heap->length ? value.heap->items[index] : zx_void();
  }
  return index ? zx_void() : value;
}

static inline ZxValue zlua_first(ZxValue value) {
  return zlua_select(value, 0);
}

enum { ZLUA_KEEP = 1 };

/* LÖVE callbacks commonly pass up to six arguments. Keep these frames on
 * the stack while allowing larger calls to use the same layout. */
enum { ZLUA_CALL_SLOTS = 8 };

static inline ZxValue *zlua_call_items(ZxValue *local, ZxValue function,
                                       const ZxValue *args, size_t n) {
  if (n > SIZE_MAX / sizeof(ZxValue) - 2) {
    zx_error("too many call arguments");
  }
  ZxValue *items = n + 2 <= ZLUA_CALL_SLOTS ? local : malloc((n + 2) * sizeof *items);
  if (!items) {
    zx_error("out of memory");
  }
  items[0] = function;
  items[1] = zx_void();
  if (n) {
    memcpy(items + 2, args, n * sizeof *args);
  }
  return items;
}

static inline ZxValue zlua_call(ZxRuntime *r, int keep, ZxValue function,
                                const ZxValue *args, size_t n) {
  ZxValue local[ZLUA_CALL_SLOTS];
  ZxValue *items = zlua_call_items(local, function, args, n);
  ZxValue result = zlua_entry(r, "lua", keep ? "call_keep" : "call", items, n + 2);
  if (items != local) {
    free(items);
  }
  return result;
}

/* Like zlua_call, but returns 0 with the raised value in RESULT after an error.
 * A Lua function called with zx_protected_call returns its first result only. */
static inline int zlua_protected_call(ZxRuntime *r, int keep, ZxValue function,
                                      const ZxValue *args, size_t n, ZxValue *result) {
  ZxValue entry = zlua_export(r, "lua", keep ? "call_keep" : "call");
  ZxValue local[ZLUA_CALL_SLOTS];
  ZxValue *items = zlua_call_items(local, function, args, n);
  int ok = zx_protected_call(r, entry, items, n + 2, result);
  if (items != local) {
    free(items);
  }
  return ok;
}

static inline ZxValue zlua_index(ZxRuntime *r, ZxValue object, ZxValue key) {
  ZxValue args[] = {object, key, zx_void()};
  return zlua_entry(r, "lua", "index", args, 3);
}

static inline ZxValue zlua_concat(ZxRuntime *r, const ZxValue *args, size_t n) {
  return zlua_entry(r, "lua", "concat", args, n);
}

static inline ZxValue zlua_globals(ZxRuntime *r) {
  return zlua_entry(r, "base", "globals", NULL, 0);
}

static inline ZxValue zlua_tostring(ZxRuntime *r, ZxValue value) {
  return zlua_entry(r, "base", "tostring", &value, 1);
}

static inline int zlua_tonumber(ZxRuntime *r, ZxValue value, double *number) {
  if (value.type != ZX_NUMBER) {
    value = zlua_entry(r, "base", "tonumber", &value, 1);
  }
  if (value.type != ZX_NUMBER) {
    return 0;
  }
  *number = value.number;
  return 1;
}

static inline int zlua_raw_equal(ZxValue a, ZxValue b) {
  return (zlua_nil(a) && zlua_nil(b)) || zx_same_value(a, b);
}
#endif
