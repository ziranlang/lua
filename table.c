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

static void table_store(zx_value table, double index, zx_value value) {
  zxv_table_set(table, zxv_number(index), value);
}

/* luaL_checktype(L, index, LUA_TTABLE). */
static zx_value table_argument(zx_value arguments, List list, unsigned index,
                               const char *function) {
  zx_value value = library_argument(arguments, list, index);
  if (!is_kind(value, T_TABLE)) {
    return library_type_error(arguments, list, index, function, "table");
  }
  return value;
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

/* insert and remove ----------------------------------------------------------*/

static zx_value table_insert(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_argument(arguments, list, 0, "insert");
  long long end = (long long)zxv_table_length(table) + 1;
  long long position;
  if (list.total == 2) {
    position = end;
  } else if (list.total == 3) {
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
              library_argument(arguments, list, list.total - 1));
  return zxv_pack(zxv_array_from(NULL, 0));
}

static zx_value table_remove(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_argument(arguments, list, 0, "remove");
  long long end = (long long)zxv_table_length(table);
  long long position = table_optional(arguments, list, 1, end, "remove");
  if (!(1 <= position && position <= end)) {
    return zxv_pack(zxv_array_from(NULL, 0));
  }
  zx_value removed = table_item(table, (double)position);
  for (; position < end; position++) {
    table_store(table, (double)position, table_item(table, (double)(position + 1)));
  }
  table_store(table, (double)end, undefined());
  return removed;
}

/* concat -------------------------------------------------------------------*/

typedef struct {
  char *data;
  unsigned length, capacity;
} Buffer;

static void buffer_add(Buffer *b, const char *data, unsigned length) {
  if (length > 0x7fffffffu - b->length) {
    free(b->data);
    b->data = NULL;
    fail("resulting string too large", "", "", "");
  }
  if (b->length + length > b->capacity) {
    unsigned capacity = b->capacity ? b->capacity : 64;
    while (capacity < b->length + length) {
      capacity = capacity > 0x3fffffffu ? 0x7fffffffu : capacity * 2;
    }
    char *data_ = realloc(b->data, capacity);
    if (!data_) {
      free(b->data);
      b->data = NULL;
      fail("not enough memory", "", "", "");
    }
    b->data = data_;
    b->capacity = capacity;
  }
  memcpy(b->data + b->length, data, length);
  b->length += length;
}

/* Appends a string's bytes or a number's %.14g text. */
static void buffer_value(Buffer *b, zx_value value) {
  if (is_kind(value, T_NUMBER)) {
    char text[40];
    unsigned length = format_number(zxv_as_number(value), text);
    buffer_add(b, text, length);
    return;
  }
  zx_value bytes = zxv_as_bytes(value);
  unsigned length = (unsigned)zxv_length(bytes);
  char *data = zxv_utf8(bytes);
  if (!data) {
    free(b->data);
    b->data = NULL;
    fail("not enough memory", "", "", "");
    return;
  }
  buffer_add(b, data, length);
  free(data);
}

static void concat_field(Buffer *b, zx_value table, long long index) {
  zx_value value = table_item(table, (double)index);
  if (!is_kind(value, T_STRING) && !is_kind(value, T_NUMBER)) {
    char digits[24];
    unsigned count = 0;
    unsigned long long magnitude =
        index < 0 ? 0ULL - (unsigned long long)index : (unsigned long long)index;
    char reversed[24];
    do {
      reversed[count++] = (char)('0' + (int)(magnitude % 10));
      magnitude /= 10;
    } while (magnitude);
    unsigned written = 0;
    if (index < 0) {
      digits[written++] = '-';
    }
    while (count) {
      digits[written++] = reversed[--count];
    }
    digits[written] = 0;
    free(b->data);
    b->data = NULL;
    char kind[64];
    char message[160];
    unsigned at = library_write(message, 0, sizeof message, "invalid value (");
    at = library_write(message, at, sizeof message, type_name(value, kind));
    at = library_write(message, at, sizeof message, ") at index ");
    library_write(message, at, sizeof message, digits);
    fail(message, " in table for 'concat'", "", "");
    return;
  }
  buffer_value(b, value);
}

/* concat(t [, sep [, i [, j]]]): checks the separator before the table, as
 * Lua 5.1 does, and accepts strings and numbers. */
static zx_value table_concat(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  Buffer separator = {0};
  zx_value sep = library_argument(arguments, list, 1);
  if (!library_is_nil(sep)) {
    if (!is_kind(sep, T_STRING) && !is_kind(sep, T_NUMBER)) {
      return library_type_error(arguments, list, 1, "concat", "string");
    }
    buffer_value(&separator, sep);
  }
  zx_value table = table_argument(arguments, list, 0, "concat");
  long long first = table_optional(arguments, list, 2, 1, "concat");
  long long last = library_is_nil(library_argument(arguments, list, 3))
                       ? (long long)zxv_table_length(table)
                       : table_integer(arguments, list, 3, "concat");
  Buffer out = {0};
  for (; first < last; first++) {
    concat_field(&out, table, first);
    if (separator.length) {
      buffer_add(&out, separator.data, separator.length);
    }
  }
  if (first == last) {
    concat_field(&out, table, first);
  }
  free(separator.data);
  zx_value result = zxv_bytes_from(out.data ? out.data : "", out.length);
  free(out.data);
  return result;
}

/* sort -----------------------------------------------------------------------*/

typedef struct {
  zx_value table, compare;
} Sort;

/* a < b by the order function, or by Lua's < with its metamethods. */
static int sort_less(Sort *s, zx_value a, zx_value b) {
  if (!is_nothing(s->compare)) {
    return table_truth(table_call2(s->compare, a, b));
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
    zx_value a = table_item(t, (double)l), b = table_item(t, (double)u);
    if (sort_less(s, b, a)) {
      table_store(t, (double)l, b);
      table_store(t, (double)u, a);
    }
    if (u - l == 1) {
      break;
    }
    long i = (l + u) / 2;
    a = table_item(t, (double)i);
    b = table_item(t, (double)l);
    if (sort_less(s, a, b)) {
      table_store(t, (double)i, b);
      table_store(t, (double)l, a);
    } else {
      zx_value c = table_item(t, (double)u);
      if (sort_less(s, c, a)) {
        table_store(t, (double)i, c);
        table_store(t, (double)u, a);
      }
    }
    if (u - l == 2) {
      break;
    }
    zx_value pivot = table_item(t, (double)i);
    zx_value next = table_item(t, (double)(u - 1));
    table_store(t, (double)i, next);
    table_store(t, (double)(u - 1), pivot);
    i = l;
    long j = u - 1;
    for (;;) {
      zx_value low, high;
      while (low = table_item(t, (double)++i), sort_less(s, low, pivot)) {
        if (i > u) {
          sort_invalid();
        }
      }
      while (high = table_item(t, (double)--j), sort_less(s, pivot, high)) {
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
    zx_value last = table_item(t, (double)(u - 1));
    zx_value middle = table_item(t, (double)i);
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

static zx_value table_sort(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_argument(arguments, list, 0, "sort");
  long count = (long)zxv_table_length(table);
  zx_value compare = library_argument(arguments, list, 1);
  if (!library_is_nil(compare) && !is_kind(compare, T_FUNCTION)) {
    return library_type_error(arguments, list, 1, "sort", "function");
  }
  Sort s = {table, library_is_nil(compare) ? undefined() : compare};
  if (is_nothing(s.compare) && count > 1) {
    double *values = malloc(((size_t)count + 2) * sizeof *values);
    if (!values) {
      return fail("not enough memory", "", "", "");
    }
    long i = 1;
    for (; i <= count; i++) {
      zx_value item = table_item(table, (double)i);
      if (!is_kind(item, T_NUMBER)) {
        break;
      }
      values[i] = zxv_as_number(item);
    }
    if (i > count) {
      /* NaN breaks the order, and Lua's scans can then run past the range
         and fail; leave that to the table path. */
      int clean = 1;
      for (long k = 1; k <= count; k++) {
        clean &= values[k] == values[k];
      }
      if (clean) {
        sort_numbers(values, 1, count);
        for (long k = 1; k <= count; k++) {
          table_store(table, (double)k, zxv_number(values[k]));
        }
        free(values);
        return zxv_pack(zxv_array_from(NULL, 0));
      }
    }
    free(values);
  }
  sort_range(&s, 1, count);
  return zxv_pack(zxv_array_from(NULL, 0));
}

/* maxn and the Lua 5.1 compatibility entries --------------------------------*/

static zx_value table_maxn(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_argument(arguments, list, 0, "maxn");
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
  zx_value table = table_argument(arguments, list, 0, "foreach");
  zx_value function = library_argument(arguments, list, 1);
  if (!is_kind(function, T_FUNCTION)) {
    return library_type_error(arguments, list, 1, "foreach", "function");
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
  zx_value table = table_argument(arguments, list, 0, "foreachi");
  double count = zxv_table_length(table);
  zx_value function = library_argument(arguments, list, 1);
  if (!is_kind(function, T_FUNCTION)) {
    return library_type_error(arguments, list, 1, "foreachi", "function");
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
  return zxv_number(zxv_table_length(table_argument(arguments, list, 0, "getn")));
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
  zx_value *items = malloc((list.total ? list.total : 1) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (unsigned i = 0; i < list.total; i++) {
    items[i] = zxv_call1(foreign, library_argument(arguments, list, i));
  }
  zx_value array = zxv_array_from(items, list.total);
  free(items);
  return array;
}

/* torecord(t): a ZX record of the table's string keys, as text. */
static zx_value table_torecord(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = table_argument(arguments, list, 0, "torecord");
  zx_value foreign = zx_import("./lua.c", "foreign");
  zx_value record = zxv_object();
  zx_value key = undefined();
  for (;;) {
    zx_value entry = zxv_table_entry(table, key);
    if (is_nothing(entry)) {
      return record;
    }
    key = zxv_get(entry, zxv_number(0.0));
    if (is_kind(key, T_STRING)) {
      zxv_set(record, zxv_as_text(key),
              zxv_call1(foreign, zxv_get(entry, zxv_number(1.0))));
    }
  }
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

static void table_add(zx_value arguments, const char *name,
                      zx_value (*function)(zx_value, zx_value)) {
  zx_value items[4] = {zxv_get(arguments, zxv_number(0)),
                       zxv_get(arguments, zxv_number(1)), zxv_string(name),
                       library_function(name, function)};
  table_install(undefined(), zxv_array_from(items, 4));
}

static zx_value table_open(zx_value context, zx_value arguments) {
  zx_value table = table_prepare(context, arguments);
  if (is_nothing(table)) {
    return undefined();
  }
  table_add(arguments, "array", table_array);
  table_add(arguments, "concat", table_concat);
  table_add(arguments, "foreach", table_foreach);
  table_add(arguments, "foreachi", table_foreachi);
  table_add(arguments, "getn", table_getn);
  table_add(arguments, "insert", table_insert);
  table_add(arguments, "maxn", table_maxn);
  table_add(arguments, "remove", table_remove);
  table_add(arguments, "setn", table_setn);
  table_add(arguments, "sort", table_sort);
  table_add(arguments, "torecord", table_torecord);
  return table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(table_open, undefined()));
  zxv_export("prepare", zxv_bind(table_prepare, undefined()));
  zxv_export("install", zxv_bind(table_install, undefined()));
  zxv_export("array", zxv_bind(table_array, undefined()));
  zxv_export("concat", zxv_bind(table_concat, undefined()));
  zxv_export("foreach", zxv_bind(table_foreach, undefined()));
  zxv_export("foreachi", zxv_bind(table_foreachi, undefined()));
  zxv_export("getn", zxv_bind(table_getn, undefined()));
  zxv_export("insert", zxv_bind(table_insert, undefined()));
  zxv_export("maxn", zxv_bind(table_maxn, undefined()));
  zxv_export("remove", zxv_bind(table_remove, undefined()));
  zxv_export("setn", zxv_bind(table_setn, undefined()));
  zxv_export("sort", zxv_bind(table_sort, undefined()));
  zxv_export("torecord", zxv_bind(table_torecord, undefined()));
}
