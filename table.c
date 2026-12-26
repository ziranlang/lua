/* The Lua table library: concat, insert, remove, sort, maxn and the Lua 5.1
 * compatibility entries foreach, foreachi, getn and setn, plus Ziran's
 * array and torecord, which hand Lua values to typed ZX parameters. Reads
 * and writes are raw, as in Lua. sort is Lua 5.1's own quicksort, so equal
 * elements and invalid order functions behave exactly as there. Linked only
 * into programs that can reach the table global. */
#include <stdint.h>
#include <zx.h>
#include "library.h"

static zx_value table_item(zx_value table, double index) {
  return zxv_table_get(table, zxv_number(index));
}

/* Item INDEX, counted from 1, of TABLE. Most items lie in the dense part DENSE. */
#define TABLE_ITEM(table, dense, index)                                                \
  (zxv_length(dense) >= (double)(index) && (index) > 0                                 \
       ? lua_slot(dense, (index) - 1)                                                  \
       : table_item(table, (double)(index)))

static void table_store(zx_value table, double index, zx_value value) {
  zxv_table_set(table, zxv_number(index), value);
}

/* luaL_checktype(L, index, LUA_TTABLE). */
static zx_value table_argument(zx_value arguments, List list, unsigned index,
                               const char *function) {
  zx_value value = library_argument(arguments, list, index);
  if (!is_kind(value, T_TABLE)) {
    return library_type_error(arguments, list, index, function, zxv_string("table"));
  }
  return value;
}

/* A Lua table, or a table with the items of a foreign collection. */
static zx_value table_readable(zx_value arguments, List list, const char *function) {
  zx_value value = library_argument(arguments, list, 0);
  if (is_kind(value, T_TABLE)) {
    return value;
  }
  return library_foreign(value) ? library_foreign_copy(value)
                                : table_argument(arguments, list, 0, function);
}

/* The border of a table, or the length of a foreign list. */
static double table_size(zx_value arguments, List list, zx_value table) {
  zx_value value = library_argument(arguments, list, 0);
  int kind = is_kind(value, T_TABLE) ? FOREIGN_NONE : library_foreign(value);
  return kind == FOREIGN_LIST || kind == FOREIGN_VIEW ? zxv_length(value)
                                                      : zxv_table_length(table);
}

/* luaL_checkint: a number truncated as the C cast to int does. */
static long long table_integer(zx_value arguments, List list, unsigned index,
                               const char *function) {
  double number = library_check_number(arguments, list, index, function);
  if (!(number > -2147483649.0 && number < 2147483648.0)) {
    return -2147483647LL - 1;
  }
  return (long long)number;
}

static long long table_optional(zx_value arguments, List list, unsigned index,
                                long long fallback, const char *function) {
  if (library_is_nil(library_argument(arguments, list, index))) {
    return fallback;
  }
  return table_integer(arguments, list, index, function);
}

/* Lua truth: everything but nil and false. */
static int table_truth(zx_value value) {
  return !(is_nothing(value) || is_kind(value, T_NULL) ||
           (is_kind(value, T_BOOLEAN) && !zxv_truth(value)));
}

/* Calls FUNCTION with up to two arguments and keeps its first result. */
static zx_value table_call2(zx_value function, zx_value a, zx_value b) {
  zx_value items[4] = {function, library_text(""), a, b};
  return zxv_call(zx_import("./lua.c", "call"), zxv_array_from(items, 4));
}

/* Move raw slots, including holes. Only a rightward overlap needs a
 * backwards traversal. Keep the span wider than LuaJIT's signed indices. */
static zx_value table_move(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value source = table_argument(arguments, list, 0, "move");
  long long start = table_integer(arguments, list, 1, "move");
  long long end = table_integer(arguments, list, 2, "move");
  long long target = table_integer(arguments, list, 3, "move");
  zx_value destination = library_is_nil(library_argument(arguments, list, 4))
                             ? source
                             : table_argument(arguments, list, 4, "move");
  long long count = end - start + 1;
  if (count > 2147483647LL) {
    return library_argument_error(2, "move", "too many elements to move");
  }
  if (target + count - 1 > 2147483647LL) {
    return library_argument_error(3, "move", "destination wrap around");
  }
  int backwards = zxv_same(source, destination) && start < target && target <= end;
  for (long long i = 0; i < count; i++) {
    long long offset = backwards ? count - i - 1 : i;
    table_store(destination, (double)(target + offset),
                table_item(source, (double)(start + offset)));
  }
  return destination;
}

/* insert and remove ----------------------------------------------------------*/

/* insert into the foreign list itself, which keeps no holes. */
static zx_value foreign_insert(zx_value arguments, List list) {
  zx_value items = library_argument(arguments, list, 0);
  if (library_foreign(items) != FOREIGN_LIST) {
    return library_type_error(arguments, list, 0, "insert", zxv_string("table"));
  }
  double position = zxv_length(items) + 1.0;
  if (list_total(list) != 2 && list_total(list) != 3) {
    return fail("wrong number of arguments to 'insert'", "", "", "");
  }
  if (list_total(list) == 3) {
    double chosen = (double)table_integer(arguments, list, 1, "insert");
    if (!(chosen >= 1.0 && chosen <= position)) {
      return library_argument_error(1, "insert", "position out of bounds");
    }
    position = chosen;
  }
  zx_value value = zxv_call1(zx_import("./lua.c", "foreign"),
                             library_argument(arguments, list, list_total(list) - 1));
  zxv_splice(items, position - 1.0, 0.0, zxv_array_from(&value, 1));
  return library_none();
}

/* remove from the foreign list itself, which becomes shorter. */
static zx_value foreign_remove(zx_value arguments, List list) {
  zx_value items = library_argument(arguments, list, 0);
  if (library_foreign(items) != FOREIGN_LIST) {
    return library_type_error(arguments, list, 0, "remove", zxv_string("table"));
  }
  long long end = (long long)zxv_length(items);
  long long position = table_optional(arguments, list, 1, end, "remove");
  if (!(1 <= position && position <= end)) {
    return library_none();
  }
  zx_value removed = library_foreign_get(items, zxv_number((double)position));
  zxv_splice(items, (double)position - 1.0, 1.0, zxv_array_from(NULL, 0));
  return removed;
}

static zx_value insert_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  if (!is_kind(table, T_TABLE)) {
    return foreign_insert(arguments, list);
  }
  long long end = (long long)zxv_table_length(table) + 1;
  long long position;
  if (list_total(list) == 2) {
    position = end;
  } else if (list_total(list) == 3) {
    position = table_integer(arguments, list, 1, "insert");
    if (position > end) {
      end = position;
    }
    for (long long i = end; i > position; i--) {
      table_store(table, (double)i, table_item(table, (double)(i - 1)));
    }
  } else {
    return fail("wrong number of arguments to 'insert'", "", "", "");
  }
  table_store(table, (double)position,
              library_argument(arguments, list, list_total(list) - 1));
  return library_none();
}

static zx_value remove_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  if (!is_kind(table, T_TABLE)) {
    return foreign_remove(arguments, list);
  }
  long long end = (long long)zxv_table_length(table);
  long long position = table_optional(arguments, list, 1, end, "remove");
  if (!(1 <= position && position <= end)) {
    return library_none();
  }
  zx_value removed = table_item(table, (double)position);
  for (; position < end; position++) {
    table_store(table, (double)position, table_item(table, (double)(position + 1)));
  }
  table_store(table, (double)end, undefined());
  return removed;
}

LIBRARY_DIRECT(direct_insert, "insert", insert_checked)
LIBRARY_DIRECT(direct_remove, "remove", remove_checked)

/* insert(t, value) appends. Only the real argument count tells it from
 * insert(t, position, nil). */
static zx_value table_insert(zx_value table, zx_value value) {
  zx_value arguments = zxv_arguments();
  if (!lua_is_table(table) || zxv_length(arguments) != 2.0) {
    return direct_insert_other(arguments);
  }
  table_store(table, zxv_table_length(table) + 1.0, value);
  return library_none();
}

/* remove(t) takes the last item. */
static zx_value table_remove(zx_value table, zx_value position) {
  if (!lua_is_table(table) || (int)zxv_value_type(position) != T_VOID) {
    return direct_remove_other(zxv_arguments());
  }
  double end = zxv_table_length(table);
  if (end < 1.0) {
    return library_none();
  }
  zx_value removed = table_item(table, end);
  table_store(table, end, undefined());
  return removed;
}

/* concat -------------------------------------------------------------------*/

/* Strings joined in pairs of equal count, like the digits of a binary number: the
 * piece of level k holds 2^k strings. So no text is copied more than log2(count) times,
 * and the engine copies it. */
enum { PIECE_LEVELS = 32 };

static zx_value pieces_join(zx_value left, zx_value right) {
  if (zxv_length(left) + zxv_length(right) > 2147483647.0) {
    return fail("resulting string too large", "", "", "");
  }
  return zxv_concat(left, right);
}

static void pieces_add(zx_value *pieces, unsigned count, zx_value piece) {
  unsigned level = 0;
  for (; count & 1; count >>= 1) {
    piece = level < 4 ? zxv_concat(pieces[level], piece)
                      : pieces_join(pieces[level], piece);
    level++;
  }
  pieces[level] = piece;
}

/* The COUNT added strings followed by LAST. */
static zx_value pieces_end(zx_value *pieces, unsigned count, zx_value last) {
  for (unsigned level = 0; count; count >>= 1, level++) {
    if (count & 1) {
      last = pieces_join(pieces[level], last);
    }
  }
  return last;
}

/* A string's bytes, or a number's %.14g text. */
static zx_value concat_text(zx_value value) {
  if (is_kind(value, T_NUMBER)) {
    char text[40];
    format_number(zxv_as_number(value), text);
    return library_text(text);
  }
  return zxv_as_bytes(value);
}

static zx_value concat_invalid(zx_value value, long long index) {
  char digits[24], kind[64], message[160];
  format_number((double)index, digits);
  unsigned at = library_write(message, 0, sizeof message, "invalid value (");
  at = library_write(message, at, sizeof message, type_name(value, kind));
  at = library_write(message, at, sizeof message, ") at index ");
  library_write(message, at, sizeof message, digits);
  return fail(message, " in table for 'concat'", "", "");
}

/* Items FIRST to LAST of TABLE with SEPARATOR, a byte string or nil, between them. */
static zx_value concat_items(zx_value table, zx_value separator, long long first,
                             long long last) {
  zx_value pieces[PIECE_LEVELS], dense = lua_slot(table, 1);
  int separated = !is_nothing(separator) && zxv_length(separator) > 0.0;
  if (first > last) {
    return library_text("");
  }
  for (unsigned count = 0;; count++, first++) {
    zx_value value = TABLE_ITEM(table, dense, first);
    if (!((int)zxv_value_type(value) == T_STRING && zxv_is_bytes(value))) {
      if (!is_kind(value, T_STRING) && !is_kind(value, T_NUMBER)) {
        return concat_invalid(value, first);
      }
      value = concat_text(value);
    }
    if (first == last) {
      return pieces_end(pieces, count, value);
    }
    pieces_add(pieces, count, separated ? zxv_concat(value, separator) : value);
  }
}

/* concat(t [, sep [, i [, j]]]): checks the separator before the table, as
 * Lua 5.1 does, and accepts strings and numbers. */
static zx_value concat_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value separator = library_argument(arguments, list, 1);
  if (library_is_nil(separator)) {
    separator = undefined();
  } else if (!is_kind(separator, T_STRING) && !is_kind(separator, T_NUMBER)) {
    return library_type_error(arguments, list, 1, "concat", zxv_string("string"));
  } else {
    separator = concat_text(separator);
  }
  zx_value table = table_readable(arguments, list, "concat");
  long long first = table_optional(arguments, list, 2, 1, "concat");
  long long last = library_is_nil(library_argument(arguments, list, 3))
                       ? (long long)table_size(arguments, list, table)
                       : table_integer(arguments, list, 3, "concat");
  return concat_items(table, separator, first, last);
}

/* The usual call: a table, and a string between its items or nothing. */
LIBRARY_DIRECT(direct_concat, "concat", concat_checked)

static zx_value table_concat(zx_value table, zx_value separator, zx_value first,
                             zx_value last) {
  int type = (int)zxv_value_type(separator);
  if (lua_is_table(table) && (type == T_VOID || type == T_STRING) &&
      (int)zxv_value_type(first) == T_VOID && (int)zxv_value_type(last) == T_VOID) {
    return concat_items(table, type == T_STRING ? zxv_as_bytes(separator) : separator,
                        1, (long long)lua_table_length(table));
  }
  return direct_concat_other(zxv_arguments());
}

/* sort -----------------------------------------------------------------------*/

typedef struct {
  zx_value table, compare;
} Sort;

/* The order function may change the table, so every read finds its dense part again. */
static zx_value sort_item(zx_value table, long index) {
  zx_value dense = lua_slot(table, 1);
  return TABLE_ITEM(table, dense, index);
}

/* a < b by the order function, or by Lua's < with its metamethods. */
static int sort_less(Sort *s, zx_value a, zx_value b) {
  if (!is_nothing(s->compare)) {
    /* Two arguments, one result. */
    return table_truth(zxv_invoke(zx_import("./lua.c", "call_fixed"), zxv_number(2),
                                  s->compare, undefined(), a, b, undefined()));
  }
  if (is_kind(a, T_NUMBER) && is_kind(b, T_NUMBER)) {
    return zxv_as_number(a) < zxv_as_number(b);
  }
  return table_truth(zxv_call3(zx_import("./lua.c", "compare"), zxv_number(2), a, b));
}

static void sort_invalid(void) {
  fail("invalid order function for sorting", "", "", "");
}

/* Lua 5.1's auxsort on the table itself: median of three, a pivot at u-1
 * and recursion into the smaller part. The order function may run
 * between any two raw reads and writes, as in Lua. */
static void sort_range(Sort *s, long l, long u) {
  zx_value t = s->table;
  while (l < u) {
    zx_value a = sort_item(t, l), b = sort_item(t, u);
    if (sort_less(s, b, a)) {
      table_store(t, (double)l, b);
      table_store(t, (double)u, a);
    }
    if (u - l == 1) {
      break;
    }
    long i = (l + u) / 2;
    a = sort_item(t, i);
    b = sort_item(t, l);
    if (sort_less(s, a, b)) {
      table_store(t, (double)i, b);
      table_store(t, (double)l, a);
    } else {
      zx_value c = sort_item(t, u);
      if (sort_less(s, c, a)) {
        table_store(t, (double)i, c);
        table_store(t, (double)u, a);
      }
    }
    if (u - l == 2) {
      break;
    }
    zx_value pivot = sort_item(t, i);
    zx_value next = sort_item(t, u - 1);
    table_store(t, (double)i, next);
    table_store(t, (double)(u - 1), pivot);
    i = l;
    long j = u - 1;
    for (;;) {
      zx_value low, high;
      while (low = sort_item(t, ++i), sort_less(s, low, pivot)) {
        if (i > u) {
          sort_invalid();
        }
      }
      while (high = sort_item(t, --j), sort_less(s, pivot, high)) {
        if (j < l) {
          sort_invalid();
        }
      }
      if (j < i) {
        break;
      }
      table_store(t, (double)i, high);
      table_store(t, (double)j, low);
    }
    zx_value last = sort_item(t, u - 1);
    zx_value middle = sort_item(t, i);
    table_store(t, (double)(u - 1), middle);
    table_store(t, (double)i, last);
    if (i - l < u - i) {
      j = l;
      i = i - 1;
      l = i + 2;
    } else {
      j = i + 1;
      i = u;
      u = j - 2;
    }
    sort_range(s, j, i);
  }
}

/* The same algorithm over plain numbers in memory: with no order function
 * and only numbers other than NaN, no comparison can run Lua or see the
 * table, and the median of three keeps both scans inside the range, so the
 * result is the same as sorting the table in place. Index 0 is unused, so
 * the indices match Lua's. */
static void sort_numbers(double *v, long l, long u) {
  while (l < u) {
    if (v[u] < v[l]) {
      double x = v[l];
      v[l] = v[u];
      v[u] = x;
    }
    if (u - l == 1) {
      break;
    }
    long i = (l + u) / 2;
    if (v[i] < v[l]) {
      double x = v[i];
      v[i] = v[l];
      v[l] = x;
    } else if (v[u] < v[i]) {
      double x = v[i];
      v[i] = v[u];
      v[u] = x;
    }
    if (u - l == 2) {
      break;
    }
    double pivot = v[i];
    v[i] = v[u - 1];
    v[u - 1] = pivot;
    i = l;
    long j = u - 1;
    for (;;) {
      while (v[++i] < pivot) {
      }
      while (pivot < v[--j]) {
      }
      if (j < i) {
        break;
      }
      double x = v[i];
      v[i] = v[j];
      v[j] = x;
    }
    double x = v[u - 1];
    v[u - 1] = v[i];
    v[i] = x;
    if (i - l < u - i) {
      j = l;
      i = i - 1;
      l = i + 2;
    } else {
      j = i + 1;
      i = u;
      u = j - 2;
    }
    sort_numbers(v, j, i);
  }
}

static void sort_table(zx_value table, long count, zx_value compare) {
  Sort s = {table, library_is_nil(compare) ? undefined() : compare};
  if (is_nothing(s.compare) && count > 1) {
    double *values = malloc(((size_t)count + 2) * sizeof *values);
    if (!values) {
      fail("not enough memory", "", "", "");
      return;
    }
    zx_value dense = lua_slot(table, 1);
    long i = 1, ordered = 1;
    for (; i <= count; i++) {
      zx_value item = TABLE_ITEM(table, dense, i);
      if ((int)zxv_value_type(item) != T_NUMBER) {
        break;
      }
      double value = zxv_as_number(item);
      /* NaN breaks the order, and Lua's scans can then run past the range
         and fail; leave that to the table path. */
      if (value != value) {
        break;
      }
      values[i] = value;
      ordered += i > 1 && values[i - 1] < value;
    }
    if (i > count) {
      if (ordered < count) {
        sort_numbers(values, 1, count);
        for (long k = 1; k <= count; k++) {
          if (zxv_length(dense) >= (double)k) {
            lua_store(dense, k - 1, zxv_number(values[k]));
          } else {
            table_store(table, (double)k, zxv_number(values[k]));
          }
        }
      }
      free(values);
      return;
    }
    free(values);
  }
  sort_range(&s, 1, count);
}

/* A foreign list is ordered in a table, then written back in one go, so an order
 * function that fails leaves it as it was. */
static zx_value sort_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  int kind = is_kind(table, T_TABLE) ? FOREIGN_NONE : library_foreign(table);
  int copied = kind == FOREIGN_LIST || kind == FOREIGN_VIEW;
  if (!copied) {
    table = table_argument(arguments, list, 0, "sort");
  }
  zx_value compare = library_argument(arguments, list, 1);
  if (!library_is_nil(compare) && !is_kind(compare, T_FUNCTION)) {
    return library_type_error(arguments, list, 1, "sort", zxv_string("function"));
  }
  if (!copied) {
    sort_table(table, (long)zxv_table_length(table), compare);
    return library_none();
  }
  zx_value sorted = library_foreign_copy(table);
  long count = (long)zxv_length(table);
  sort_table(sorted, count, compare);
  for (long i = 1; i <= count; i++) {
    library_foreign_set(table, zxv_number((double)i), table_item(sorted, (double)i));
  }
  return library_none();
}

/* The usual call: a table, and an order function or nothing. */
LIBRARY_DIRECT(direct_sort, "sort", sort_checked)

static zx_value table_sort(zx_value table, zx_value compare) {
  int type = (int)zxv_value_type(compare);
  if (lua_is_table(table) && (type == T_VOID || type == T_FUNCTION)) {
    sort_table(table, (long)lua_table_length(table), compare);
    return zxv_pack(zxv_array_from(NULL, 0));
  }
  return direct_sort_other(zxv_arguments());
}

/* maxn and the Lua 5.1 compatibility entries --------------------------------*/

static zx_value table_maxn(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_readable(arguments, list, "maxn");
  double maximum = 0.0;
  zx_value key = undefined();
  for (;;) {
    zx_value entry = zxv_table_entry(table, key);
    if (is_nothing(entry)) {
      break;
    }
    key = zxv_get(entry, zxv_number(0.0));
    if (is_kind(key, T_NUMBER) && zxv_as_number(key) > maximum) {
      maximum = zxv_as_number(key);
    }
  }
  return zxv_number(maximum);
}

static zx_value table_foreach(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  int foreign = is_kind(table, T_TABLE) ? FOREIGN_NONE : library_foreign(table);
  if (!foreign) {
    table = table_argument(arguments, list, 0, "foreach");
  }
  zx_value function = library_argument(arguments, list, 1);
  if (!is_kind(function, T_FUNCTION)) {
    return library_type_error(arguments, list, 1, "foreach", zxv_string("function"));
  }
  if (foreign) {
    zx_value keys = library_foreign_keys(table);
    unsigned count = (unsigned)zxv_length(is_nothing(keys) ? table : keys);
    for (unsigned i = 0; i < count; i++) {
      zx_value key = library_foreign_key(keys, i);
      zx_value result = table_call2(function, key, library_foreign_get(table, key));
      if (!library_is_nil(result)) {
        return result;
      }
    }
    return undefined();
  }
  zx_value key = undefined();
  for (;;) {
    zx_value entry = zxv_table_entry(table, key);
    if (is_nothing(entry)) {
      return undefined();
    }
    key = zxv_get(entry, zxv_number(0.0));
    zx_value result = table_call2(function, key, zxv_get(entry, zxv_number(1.0)));
    if (!library_is_nil(result)) {
      return result;
    }
  }
}

static zx_value table_foreachi(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_readable(arguments, list, "foreachi");
  double count = table_size(arguments, list, table);
  zx_value function = library_argument(arguments, list, 1);
  if (!is_kind(function, T_FUNCTION)) {
    return library_type_error(arguments, list, 1, "foreachi", zxv_string("function"));
  }
  for (double i = 1; i <= count; i++) {
    zx_value result = table_call2(function, zxv_number(i), table_item(table, i));
    if (!library_is_nil(result)) {
      return result;
    }
  }
  return undefined();
}

static zx_value table_getn(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_readable(arguments, list, "getn");
  return zxv_number(table_size(arguments, list, table));
}

static zx_value table_setn(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  table_argument(arguments, list, 0, "setn");
  return fail("'setn' is obsolete", "", "", "");
}

/* Ziran's typed hand-off ----------------------------------------------------*/

/* array(...): a zero-based ZX array of the arguments, nil slots kept, Lua
 * strings handed over as text. */
static zx_value table_array(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value foreign = zx_import("./lua.c", "foreign");
  zx_value *items = malloc((list_total(list) ? list_total(list) : 1) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (unsigned i = 0; i < list_total(list); i++) {
    items[i] = zxv_call1(foreign, library_argument(arguments, list, i));
  }
  zx_value array = zxv_array_from(items, list_total(list));
  free(items);
  return array;
}

/* torecord(t): a ZX record of the table's string keys, as text. The shorter keys
 * come first, and keys of one length in alphabetical order. */
static zx_value table_torecord(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_argument(arguments, list, 0, "torecord");
  return zxv_call1(zx_import("./lua.c", "foreign_record"), table);
}

/* The family -----------------------------------------------------------------*/

/* Member installation is shared across chunks and never restores deletions. */
static zx_value table_installed, table_table;

static zx_value table_prepare(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, 0);
  if (is_nothing(environment)) {
    return undefined();
  }
  if (is_kind(table_installed, T_TABLE)) {
    return table_table;
  }
  table_installed = zxv_table_new(zxv_number(0), zxv_number(16));
  zx_value table = zxv_table_new(zxv_number(0), zxv_number(16));
  table_table = table;
  library_register(environment, "table", table);
  return table;
}

static zx_value table_install(zx_value context, zx_value arguments) {
  (void)context;
  zx_value table = table_prepare(undefined(), arguments);
  if (is_nothing(table)) {
    return undefined();
  }
  zx_value name = zxv_get(arguments, zxv_number(2));
  zx_value function = zxv_get(arguments, zxv_number(3));
  zx_value key = key_of(name);
  if (!is_nothing(zxv_table_get(table_installed, key))) {
    return undefined();
  }
  zxv_table_set(table_installed, key, zxv_boolean(1));
  zxv_table_set(library_shared_names(), function, name);
  zxv_table_set(table, key, function);
  return undefined();
}

static void table_add(zx_value arguments, const char *name, zx_value function) {
  zx_value items[4] = {zxv_get(arguments, zxv_number(0)),
                       zxv_get(arguments, zxv_number(1)), zxv_string(name), function};
  table_install(undefined(), zxv_array_from(items, 4));
}

static zx_value table_open(zx_value context, zx_value arguments) {
  zx_value table = table_prepare(context, arguments);
  if (is_nothing(table)) {
    return undefined();
  }
  table_add(arguments, "array", library_function("array", table_array));
  table_add(arguments, "concat", zxv_callback(table_concat));
  table_add(arguments, "foreach", library_function("foreach", table_foreach));
  table_add(arguments, "foreachi", library_function("foreachi", table_foreachi));
  table_add(arguments, "getn", library_function("getn", table_getn));
  table_add(arguments, "insert", zxv_callback(table_insert));
  table_add(arguments, "maxn", library_function("maxn", table_maxn));
  table_add(arguments, "move", library_function("move", table_move));
  table_add(arguments, "remove", zxv_callback(table_remove));
  table_add(arguments, "setn", library_function("setn", table_setn));
  table_add(arguments, "sort", zxv_callback(table_sort));
  table_add(arguments, "torecord", library_function("torecord", table_torecord));
  return table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(table_open, undefined()));
  zxv_export("prepare", zxv_bind(table_prepare, undefined()));
  zxv_export("install", zxv_bind(table_install, undefined()));
  zxv_export("array", zxv_bind(table_array, undefined()));
  zxv_export("concat", zxv_callback(table_concat));
  zxv_export("foreach", zxv_bind(table_foreach, undefined()));
  zxv_export("foreachi", zxv_bind(table_foreachi, undefined()));
  zxv_export("getn", zxv_bind(table_getn, undefined()));
  zxv_export("insert", zxv_callback(table_insert));
  zxv_export("maxn", zxv_bind(table_maxn, undefined()));
  zxv_export("move", zxv_bind(table_move, undefined()));
  zxv_export("remove", zxv_callback(table_remove));
  zxv_export("setn", zxv_bind(table_setn, undefined()));
  zxv_export("sort", zxv_callback(table_sort));
  zxv_export("torecord", zxv_bind(table_torecord, undefined()));
}
