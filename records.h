#ifndef ZIRAN_LUA_RECORDS_H
#define ZIRAN_LUA_RECORDS_H

#include "native.h"

/* Resolve a present numeric field in the same raw hash storage read by
 * zlua_table_get. A sparse slot or metatable requires normal Lua dispatch. */
static inline double *zlua_number_field(ZxValue row, ZxValue key) {
  if (!zlua_is_table(row) || !zlua_nil(row.heap->items[4]) || key.type != ZX_STRING) {
    return NULL;
  }
  ZxValue keys = row.heap->items[2], values = row.heap->items[3];
  if (keys.type != ZX_ARRAY || values.type != ZX_ARRAY || keys.heap->data ||
      values.heap->data || keys.heap->length != values.heap->length) {
    return NULL;
  }
  for (size_t i = 0; i < keys.heap->length; i++) {
    if (zx_same_value(keys.heap->items[i], key)) {
      ZxValue *slot = values.heap->items + i;
      return slot->type == ZX_NUMBER ? &slot->number : NULL;
    }
  }
  return NULL;
}

/* Execute repeated field additions over a sequence of plain records. Validate
 * every access first, then keep Lua's exact loop and assignment order, even
 * when a record occurs twice or a later addition reads an earlier write.
 * No allocation, GC or callback can move a slot during the update. */
static inline int zlua_add_fields(ZxValue sequence, const ZxValue *fields, size_t count,
                                  uint32_t passes) {
  if (!zlua_is_table(sequence) || !zlua_nil(sequence.heap->items[4]) || !count ||
      count > 16 || count % 2 || !passes) {
    return 0;
  }
  ZxValue dense = sequence.heap->items[1];
  if (dense.type != ZX_ARRAY || dense.heap->data || !dense.heap->length ||
      dense.heap->length > 131072 / count ||
      zlua_table_length(sequence) != dense.heap->length) {
    return 0;
  }
  size_t slots = dense.heap->length * count;
  if (passes > 33554432 / slots) {
    return 0;
  }
  double **plan = malloc(slots * sizeof *plan);
  if (!plan) {
    return 0;
  }
  for (size_t i = 0; i < dense.heap->length; i++) {
    ZxValue row = dense.heap->items[i];
    for (size_t j = 0; j < count; j++) {
      double *slot = zlua_number_field(row, fields[j]);
      if (!slot) {
        free(plan);
        return 0;
      }
      plan[i * count + j] = slot;
    }
  }
  for (uint32_t pass = 0; pass < passes; pass++) {
    for (size_t i = 0; i < slots; i += 2) {
      *plan[i] += *plan[i + 1];
    }
  }
  free(plan);
  return 1;
}
#endif
