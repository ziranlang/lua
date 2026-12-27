#ifndef ZIRAN_LUA_RECORDS_H
#define ZIRAN_LUA_RECORDS_H

#include "dense.h"

/* Scoped to one column of a single read or update. Rows often have the
 * same layout, but each hit still checks its actual key and value. */
typedef struct {
  size_t index;
  ZxHeap *name;
} ZLuaFieldHint;

/* Resolve a present numeric field in the same raw hash storage read by
 * zlua_table_get. A sparse slot or metatable requires normal Lua dispatch. */
static inline double *zlua_number_field(ZxValue row, ZxValue key, ZLuaFieldHint *hint) {
  if (!zlua_is_table(row) || !zlua_nil(row.heap->items[4]) || key.type != ZX_STRING) {
    return NULL;
  }
  ZxValue keys = row.heap->items[2], values = row.heap->items[3];
  if (keys.type != ZX_ARRAY || values.type != ZX_ARRAY || keys.heap->data ||
      values.heap->data || keys.heap->length != values.heap->length) {
    return NULL;
  }
  if (hint->index < keys.heap->length) {
    ZxValue candidate = keys.heap->items[hint->index];
    if (candidate.type == ZX_STRING && candidate.heap == hint->name) {
      ZxValue *slot = values.heap->items + hint->index;
      return slot->type == ZX_NUMBER ? &slot->number : NULL;
    }
  }
  for (size_t i = 0; i < keys.heap->length; i++) {
    if (zx_same_value(keys.heap->items[i], key)) {
      *hint = (ZLuaFieldHint){i, keys.heap->items[i].heap};
      ZxValue *slot = values.heap->items + i;
      return slot->type == ZX_NUMBER ? &slot->number : NULL;
    }
  }
  return NULL;
}

/* The ordinary record constructor resolves hashes and collisions once.
 * Its values are one-based column numbers. Every row must still own its
 * dense array, keys and values so later Lua mutations stay independent. */
static inline int zlua_fill_records(ZxRuntime *r, ZxValue sequence, uint32_t count,
                                    ZxValue shape, const ZxSeries *columns,
                                    unsigned n) {
  ZxHeap *dense = zlua_dense_items(sequence);
  if (!dense || dense->length || !count || count > 16384 || !n || n > 8 ||
      !zlua_is_table(shape) || shape.heap->data || !zlua_nil(shape.heap->items[4])) {
    return 0;
  }
  ZxValue array = shape.heap->items[1], keys = shape.heap->items[2],
          values = shape.heap->items[3];
  if (array.type != ZX_ARRAY || array.heap->length || array.heap->data ||
      keys.type != ZX_ARRAY || keys.heap->data || values.type != ZX_ARRAY ||
      values.heap->data || keys.heap->length != values.heap->length ||
      keys.heap->length > 16) {
    return 0;
  }
  unsigned slots[8], seen = 0;
  for (size_t j = 0; j < keys.heap->length; j++) {
    ZxValue key = keys.heap->items[j], id = values.heap->items[j];
    if (zlua_nil(key) && zlua_nil(id)) {
      continue;
    }
    if (key.type != ZX_STRING || id.type != ZX_NUMBER ||
        !(id.number >= 1 && id.number <= n) || (unsigned)id.number != id.number) {
      return 0;
    }
    unsigned k = (unsigned)id.number - 1;
    if (seen & (1u << k)) {
      return 0;
    }
    seen |= 1u << k;
    slots[k] = j;
  }
  if (seen != (1u << n) - 1) {
    return 0;
  }
  ZxValue rows = zx_array(r, NULL, count);
  ZxRoots roots = {r->roots, &rows, 1};
  r->roots = &roots;
  for (uint32_t i = 0; i < count; i++) {
    ZxValue row = zx_array(r, shape.heap->items, 5);
    rows.heap->items[i] = row;
    row.heap->items[1] = zx_array(r, NULL, 0);
    row.heap->items[2] = zx_array(r, keys.heap->items, keys.heap->length);
    ZxValue data = zx_array(r, NULL, keys.heap->length);
    row.heap->items[3] = data;
    for (unsigned j = 0; j < n; j++) {
      data.heap->items[slots[j]] = zx_number(zx_series_at(columns[j], i));
    }
  }
  sequence.heap->items[1] = rows;
  r->roots = roots.parent;
  return 1;
}

/* A miss exposes no partial result. Preserve left-to-right addition even
 * for repeated fields, signed zero and values with very different scales. */
static inline ZxValue zlua_sum_fields(ZxValue sequence, uint32_t count, ZxValue seed,
                                      const ZxValue *keys, size_t n) {
  ZxHeap *dense = zlua_dense_items(sequence);
  if (!dense || count > dense->length || seed.type != ZX_NUMBER || !n || n > 8) {
    return zx_void();
  }
  ZLuaFieldHint hints[8] = {0};
  for (uint32_t i = 0; i < count; i++) {
    for (size_t j = 0; j < n; j++) {
      double *slot = zlua_number_field(dense->items[i], keys[j], hints + j);
      if (!slot) {
        return zx_void();
      }
      seed.number += *slot;
    }
  }
  return seed;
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
  ZLuaFieldHint hints[16] = {0};
  double **plan = malloc(slots * sizeof *plan);
  if (!plan) {
    return 0;
  }
  for (size_t i = 0; i < dense.heap->length; i++) {
    ZxValue row = dense.heap->items[i];
    for (size_t j = 0; j < count; j++) {
      double *slot = zlua_number_field(row, fields[j], hints + j);
      if (!slot) {
        free(plan);
        return 0;
      }
      plan[i * count + j] = slot;
    }
  }
  /* Combine repeated additions only when the increments are invariant,
   * destinations are distinct within each row and every intermediate is
   * an exact integer. Bound growth even if every index aliases one row. */
  int exact = passes > 1;
  for (size_t a = 0; exact && a < count; a += 2) {
    for (size_t b = 0; b < count; b++) {
      if (a != b && zx_same_value(fields[a], fields[b])) {
        exact = 0;
        break;
      }
    }
  }
  double bound = 0x1p51 / (passes * dense.heap->length);
  for (size_t i = 0; exact && i < slots; i += 2) {
    double v = *plan[i], step = *plan[i + 1];
    exact = fabs(v) <= 0x1p51 && fabs(step) <= bound && v == trunc(v) &&
            step == trunc(step);
  }
  if (exact) {
    for (size_t i = 0; i < slots; i += 2) {
      *plan[i] += passes * *plan[i + 1];
    }
    free(plan);
    return 1;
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
