#ifndef ZIRAN_LUA_DENSE_H
#define ZIRAN_LUA_DENSE_H

#include "native.h"
#include "sort_numbers.h"
#include "zx/heap.h"
#include "zx/series.h"

/* Only ordinary, unaliased storage slots are accessed here. Even retained
 * hash keys rule out this path, so no sparse integer can change the border. */
static inline ZxHeap *zlua_dense_items(ZxValue table) {
  if (!zlua_is_table(table) || table.heap->data || !zlua_nil(table.heap->items[4])) {
    return NULL;
  }
  ZxValue dense = table.heap->items[1], keys = table.heap->items[2];
  if (dense.type != ZX_ARRAY || dense.heap->data || keys.type != ZX_ARRAY ||
      keys.heap->data || dense.heap->length > 1000000) {
    return NULL;
  }
  for (size_t i = 0; i < keys.heap->length; i++) {
    if (!zlua_nil(keys.heap->items[i])) {
      return NULL;
    }
  }
  return dense.heap;
}

/* Write a series into an empty Lua table, or select between two string
 * literals at each step. Do not expose a partially built backing array. */
static inline int zlua_fill_series(ZxRuntime *r, ZxValue table, uint32_t count,
                                   ZxSeries series, uint32_t remainder, ZxValue test,
                                   ZxValue yes, ZxValue no) {
  ZxHeap *dense = zlua_dense_items(table);
  if (!dense || dense->length || !count || count > 1000000 ||
      (!zlua_nil(test) &&
       (test.type != ZX_NUMBER || yes.type != ZX_STRING || no.type != ZX_STRING))) {
    return 0;
  }
  /* Only reduce products that are exact nonnegative 32-bit integers. */
  if (remainder &&
      (series.operation != ZX_SERIES_MULTIPLY || series.modulus || series.operand < 0 ||
       series.operand > UINT32_MAX || (uint32_t)series.operand != series.operand ||
       zx_series_at(series, count - 1) > UINT32_MAX)) {
    return 0;
  }
  ZxValue items = zx_array(r, NULL, count);
  uint32_t period = zx_series_period(series);
  uint32_t span = period && period < count ? period : count;
  for (uint32_t i = 0; i < span; i++) {
    double v = zx_series_at(series, i);
    if (remainder) {
      v = (uint32_t)v % remainder;
    }
    items.heap->items[i] = zlua_nil(test) ? zx_number(v) : v == test.number ? yes : no;
  }
  while (span < count) {
    uint32_t take = count - span < span ? count - span : span;
    memcpy(items.heap->items + span, items.heap->items, take * sizeof(ZxValue));
    span += take;
  }
  table.heap->items[1] = items;
  return 1;
}

static inline int zlua_check_series(ZxValue table, uint32_t count, ZxSeries series) {
  ZxHeap *dense = zlua_dense_items(table);
  if (!dense || count > dense->length) {
    return 0;
  }
  for (uint32_t i = 0; i < count; i++) {
    ZxValue item = dense->items[i];
    if (item.type != ZX_NUMBER || item.number != zx_series_at(series, i)) {
      return 0;
    }
  }
  return 1;
}

/* Use exactly the library's partition and swap order, including equal keys
 * and the two signs of zero. NaNs require Lua's checked comparison path. */
static inline int zlua_sort_dense(ZxValue table) {
  ZxHeap *dense = zlua_dense_items(table);
  if (!dense || dense->length < 2) {
    return 0;
  }
  double *values = malloc((dense->length + 2) * sizeof *values);
  if (!values) {
    return 0;
  }
  int ordered = 1;
  for (size_t i = 0; i < dense->length; i++) {
    ZxValue item = dense->items[i];
    if (item.type != ZX_NUMBER || isnan(item.number)) {
      free(values);
      return 0;
    }
    values[i + 1] = item.number;
    if (i && values[i] >= item.number) {
      ordered = 0;
    }
  }
  if (!ordered) {
    sort_numbers(values, 1, (long)dense->length);
    for (size_t i = 0; i < dense->length; i++) {
      dense->items[i].number = values[i + 1];
    }
  }
  free(values);
  return 1;
}

/* Join a sequence of byte strings or ASCII text in one allocation. General
 * UTF-16 text and numeric conversions belong to the library. */
static inline ZxValue zlua_concat_dense(ZxRuntime *r, ZxValue table) {
  ZxHeap *dense = zlua_dense_items(table);
  if (!dense || dense->length < 2) {
    return zx_void();
  }
  size_t size = 0, prefix = dense->length;
  for (size_t i = 0; i < dense->length; i++) {
    ZxValue item = dense->items[i];
    if (item.type != ZX_STRING || item.heap->length > 16777216 - size) {
      return zx_void();
    }
    size += item.heap->length;
    /* A repeated run of identical string handles needs encoding only once.
     * A failed candidate merely lengthens the prefix, including that item. */
    if (i >= prefix && item.heap != dense->items[i - prefix].heap) {
      prefix = dense->length;
    }
    if (i && prefix == dense->length && item.heap == dense->items[0].heap) {
      prefix = i;
      /* A dense fill copies complete runs of handles. Equality of the full
       * storage proves all remaining tags and pointers match the checked
       * prefix. Different padding only misses this shortcut. */
      if (i <= 8 && dense->length >= 64 && dense->length % i == 0 &&
          !memcmp(dense->items, dense->items + i,
                  (dense->length - i) * sizeof *dense->items)) {
        size_t repeats = dense->length / i;
        size -= item.heap->length;
        if (size > 16777216 / repeats) {
          return zx_void();
        }
        size *= repeats;
        break;
      }
    }
  }
  char *bytes = malloc(size ? size : 1);
  if (!bytes) {
    return zx_void();
  }
  size_t at = 0;
  for (size_t i = 0; i < prefix; i++) {
    ZxHeap *item = dense->items[i].heap;
    for (size_t j = 0; j < item->length; j++) {
      if (item->text[j] >= 128 && item->builtin != ZX_HEAP_BYTES) {
        free(bytes);
        return zx_void();
      }
      bytes[at++] = (char)item->text[j];
    }
  }
  while (at < size) {
    size_t take = size - at < at ? size - at : at;
    memcpy(bytes + at, bytes, take);
    at += take;
  }
  ZxValue result = zx_byte_string(r, bytes, size);
  free(bytes);
  return result;
}
#endif
