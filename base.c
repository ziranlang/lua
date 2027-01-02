/* The Lua base library: assert, getmetatable, ipairs, next, pairs, pcall,
 * print, rawequal, rawget, rawset, select, setmetatable, tonumber,
 * tostring, type, unpack and error. tonumber converts through the same exact
 * strtod rules as arithmetic coercion. Linked only into programs that can
 * reach one of these globals. Error position prefixes, protected handlers, and
 * environment and collection controls live here. */
#include <stdint.h>
#include <zx.h>
#include "abi.h"
#include "library.h"

/* luaL_optint: a missing or nil argument takes the default, any other
 * value must convert to a number, which truncates like the C cast to int
 * (the x86 conversion yields INT_MIN outside the int range). */
static long long base_optional_int(zx_value arguments, List list, unsigned index,
                                   long long fallback, const char *function) {
  if (library_is_nil(library_argument(arguments, list, index))) {
    return fallback;
  }
  double number = library_check_number(arguments, list, index, function);
  if (!(number > -2147483649.0 && number < 2147483648.0)) {
    return -2147483647LL - 1;
  }
  return (long long)number;
}

static int base_space(int c) {
  return c == ' ' || (c >= '\t' && c <= '\r');
}

static int base_digit(int c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if ((c | 32) >= 'a' && (c | 32) <= 'z') {
    return (c | 32) - 'a' + 10;
  }
  return 99;
}

/* strtoul over the string's bytes up to the first NUL, as C sees a Lua
 * string (one bulk copy): leading whitespace, an optional sign, a 0x prefix in base 16,
 * at least one digit, saturation at 2^64 - 1 and modular negation. Only
 * trailing whitespace may follow. */
static zx_value base_unsigned(zx_value text, int base) {
  char *bytes = zxv_utf8(text);
  if (!bytes) {
    return fail("not enough memory", "", "", "");
  }
  const char *at = bytes;
  while (base_space(*at)) {
    at++;
  }
  int negative = *at == '-';
  if (*at == '-' || *at == '+') {
    at++;
  }
  if (base == 16 && at[0] == '0' && (at[1] | 32) == 'x' && base_digit(at[2]) < 16) {
    at += 2;
  }
  const char *first = at;
  uint64_t value = 0;
  int overflow = 0;
  for (; base_digit(*at) < base; at++) {
    unsigned digit = (unsigned)base_digit(*at);
    if (value > (UINT64_MAX - digit) / (unsigned)base) {
      overflow = 1;
    } else {
      value = value * (unsigned)base + digit;
    }
  }
  int valid = at != first;
  while (base_space(*at)) {
    at++;
  }
  valid = valid && !*at;
  free(bytes);
  if (!valid) {
    return undefined();
  }
  if (overflow) {
    value = UINT64_MAX;
  } else if (negative) {
    value = ~value + 1;
  }
  return zxv_number((double)value);
}

/* Lua 5.1 tonumber: base 10 needs an argument and converts numbers and
 * numeric strings; other bases need a string (a number converts to its
 * text first) and then a base from 2 to 36. Anything else is nil. */
static zx_value tonumber_checked(zx_value context, zx_value arguments) {
  (void)context;
  /* The common call, one number or numeric string, reads its argument
   * directly. Anything else, including a result pack, takes the full path. */
  if (zxv_length(arguments) == 1.0) {
    zx_value only = zxv_get(arguments, zxv_number(0.0));
    double converted;
    if (is_kind(only, T_NUMBER)) {
      return only;
    }
    if (is_kind(only, T_STRING) && lua_string_number(only, &converted)) {
      return zxv_number(converted);
    }
  }
  List list = list_of(arguments);
  long long base = base_optional_int(arguments, list, 1, 10, "tonumber");
  zx_value value = library_argument(arguments, list, 0);
  if (base == 10) {
    if (lua_cdata(value)) {
      return lua_slot(lua_slot(value, 0), DATA_NUMBER);
    }
    if (!list_total(list)) {
      return library_argument_error(0, "tonumber", "value expected");
    }
    double number;
    if (is_kind(value, T_NUMBER)) {
      return value;
    }
    if (is_kind(value, T_STRING) && lua_string_number(value, &number)) {
      return zxv_number(number);
    }
    return undefined();
  }
  zx_value text = value;
  if (is_kind(value, T_NUMBER)) {
    char digits[40];
    format_number(zxv_as_number(value), digits);
    text = library_text(digits);
  } else if (!is_kind(value, T_STRING)) {
    return library_type_error(arguments, list, 0, "tonumber", zxv_string("string"));
  }
  if (base < 2 || base > 36) {
    return library_argument_error(1, "tonumber", "base out of range");
  }
  return base_unsigned(text, (int)base);
}

LIBRARY_DIRECT(base_tonumber, "tonumber", tonumber_checked)

static zx_value base_tonumber(zx_value value, zx_value base) {
  double number;
  if ((int)zxv_value_type(base) == T_VOID) {
    int type = (int)zxv_value_type(value);
    if (type == T_NUMBER) {
      return value;
    }
    if (type == T_STRING && lua_string_number(value, &number)) {
      return zxv_number(number);
    }
  }
  return base_tonumber_other(zxv_arguments());
}

/* The other base functions ------------------------------------------------*/

static zx_value base_environment, base_tostring_function, base_next_function;

/* The state's global table, the thread environment of Lua 5.1: made by
 * globals() and replaced by setfenv(0, table). */
static zx_value base_globals;
static zx_value base_globals_entry(zx_value context, zx_value arguments);

static int base_nil(zx_value value) {
  return is_nothing(value) || is_kind(value, T_NULL);
}

/* luaL_checkany: any value, nil included, but not an absent argument. */
static zx_value base_any(zx_value arguments, List list, unsigned index,
                         const char *function) {
  if (index >= list_total(list)) {
    return library_argument_error(index, function, "value expected");
  }
  return library_argument(arguments, list, index);
}

static zx_value base_table(zx_value arguments, List list, unsigned index,
                           const char *function) {
  zx_value value = library_argument(arguments, list, index);
  if (!is_kind(value, T_TABLE)) {
    return library_type_error(arguments, list, index, function, zxv_string("table"));
  }
  return value;
}

/* A Lua table or a foreign collection. */
static zx_value base_collection(zx_value arguments, List list, const char *function) {
  zx_value value = library_argument(arguments, list, 0);
  if (!is_kind(value, T_TABLE) && !library_foreign(value)) {
    return library_type_error(arguments, list, 0, function, zxv_string("table"));
  }
  return value;
}

/* luaL_checkint: a number truncated as the C cast to int does. */
static long long base_int(zx_value arguments, List list, unsigned index,
                          const char *function) {
  double number = library_check_number(arguments, list, index, function);
  if (!(number > -2147483649.0 && number < 2147483648.0)) {
    return -2147483647LL - 1;
  }
  return (long long)number;
}

static zx_value base_values(zx_value a, zx_value b) {
  return zxv_pack(zxv_list(a, b));
}

static zx_value tostring_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return library_tostring(base_any(arguments, list, 0, "tostring"));
}

LIBRARY_DIRECT(base_tostring, "tostring", tostring_checked)

static zx_value base_tostring(zx_value value) {
  int type = (int)zxv_value_type(value);
  return type == T_STRING ? zxv_as_bytes(value)
         : type == T_VOID ? base_tostring_other(zxv_arguments())
                          : library_tostring(value);
}

/* print calls the global tostring for each argument, as Lua 5.1 does, and
 * writes the results separated by tabs as one line of bytes. */
static zx_value base_print(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value tostring = is_kind(base_environment, T_TABLE)
                          ? zxv_table_get(base_environment, library_text("tostring"))
                          : undefined();
  int own = zxv_same(tostring, base_tostring_function);
  zx_value line = library_text("");
  for (unsigned i = 0; i < list_total(list); i++) {
    zx_value value = library_argument(arguments, list, i);
    zx_value text;
    if (own) {
      text = library_tostring(value);
    } else {
      zx_value items[3] = {tostring, library_text(""), value};
      text = zxv_call(zx_import("./lua.c", "call"), zxv_array_from(items, 3));
      if (is_kind(text, T_NUMBER)) {
        char digits[40];
        format_number(zxv_as_number(text), digits);
        text = library_text(digits);
      } else if (!is_kind(text, T_STRING)) {
        return library_error("'tostring' must return a string to 'print'");
      }
    }
    if (i) {
      line = zxv_concat(line, library_text("\t"));
    }
    line = zxv_concat(line, zxv_as_bytes(text));
  }
  zxv_print(zxv_as_literal_bytes(line));
  return library_none();
}

static zx_value type_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value value = base_any(arguments, list, 0, "type");
  if (is_kind(value, T_USERDATA)) {
    char name[64];
    copy_chars(zxv_userdata_class(value), name, sizeof name);
    /* The engine's fibers carry Lua coroutines, which Lua calls threads. */
    int thread = !strcmp(name, "thread") || !strcmp(name, "fiber");
    return library_text(thread ? "thread" : "userdata");
  }
  char kind[64];
  const char *name = type_name(value, kind);
  return library_text(strcmp(name, "value") ? name : "userdata");
}

LIBRARY_DIRECT(base_type, "type", type_checked)

static zx_value base_type(zx_value value) {
  switch (lua_value_type(value)) {
  case T_BOOLEAN:
    return library_text("boolean");
  case T_NUMBER:
    return library_text("number");
  case T_STRING:
    return library_text("string");
  case T_TABLE:
    return library_text("table");
  case T_FUNCTION:
    return library_text("function");
  }
  return base_type_other(zxv_arguments());
}

static zx_value rawget_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_collection(arguments, list, "rawget");
  zx_value key = base_any(arguments, list, 1, "rawget");
  return is_kind(table, T_TABLE) ? zxv_table_get(table, key_of(key))
                                 : library_foreign_get(table, key);
}

LIBRARY_DIRECT(base_rawget, "rawget", rawget_checked)

static zx_value base_rawget(zx_value table, zx_value key) {
  int type = (int)zxv_value_type(key);
  if (!lua_is_table(table) || type == T_VOID || type == T_NULL) {
    return base_rawget_other(zxv_arguments());
  }
  return zxv_table_get(table, type == T_STRING ? zxv_as_bytes(key) : key);
}

static zx_value base_rawset(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_collection(arguments, list, "rawset");
  zx_value key = base_any(arguments, list, 1, "rawset");
  zx_value value = base_any(arguments, list, 2, "rawset");
  if (base_nil(key)) {
    return fail("table index is nil", "", "", "");
  }
  if (is_kind(key, T_NUMBER) && zxv_as_number(key) != zxv_as_number(key)) {
    return fail("table index is NaN", "", "", "");
  }
  if (is_kind(table, T_TABLE)) {
    zxv_table_set(table, key_of(key), value);
  } else {
    library_foreign_set(table, key, value);
  }
  return table;
}

/* Primitive equality: nil equals nil, numbers and strings by value, other
 * values by identity; no __eq. */
static zx_value base_rawequal(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value a = base_any(arguments, list, 0, "rawequal");
  zx_value b = base_any(arguments, list, 1, "rawequal");
  if (base_nil(a) || base_nil(b)) {
    return zxv_boolean(base_nil(a) && base_nil(b));
  }
  if (is_kind(a, T_STRING) && is_kind(b, T_STRING)) {
    return zxv_boolean(zxv_same(zxv_as_bytes(a), zxv_as_bytes(b)));
  }
  return zxv_boolean(zxv_same(a, b));
}

static zx_value getmetatable_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value metatable = zxv_value_meta(base_any(arguments, list, 0, "getmetatable"));
  if (!is_kind(metatable, T_TABLE)) {
    return undefined();
  }
  zx_value guard = zxv_table_get(metatable, library_text("__metatable"));
  return base_nil(guard) ? metatable : guard;
}

LIBRARY_DIRECT(base_getmetatable, "getmetatable", getmetatable_checked)

static zx_value base_getmetatable(zx_value value) {
  if (!lua_is_table(value)) {
    return base_getmetatable_other(zxv_arguments());
  }
  zx_value metatable = lua_slot(value, 4);
  if (!lua_is_table(metatable)) {
    return undefined();
  }
  zx_value guard = zxv_table_get(metatable, zxv_as_bytes(zxv_string("__metatable")));
  return base_nil(guard) ? metatable : guard;
}

static zx_value setmetatable_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value metatable = library_argument(arguments, list, 1);
  zx_value table = base_table(arguments, list, 0, "setmetatable");
  if (!base_nil(metatable) && !is_kind(metatable, T_TABLE)) {
    return library_argument_error(1, "setmetatable", "nil or table expected");
  }
  zx_value old = zxv_table_meta(table);
  if (is_kind(old, T_TABLE) &&
      !base_nil(zxv_table_get(old, library_text("__metatable")))) {
    return library_error("cannot change a protected metatable");
  }
  zxv_table_set_meta(table, base_nil(metatable) ? undefined() : metatable);
  return table;
}

LIBRARY_DIRECT(base_setmetatable, "setmetatable", setmetatable_checked)

static zx_value base_setmetatable(zx_value table, zx_value metatable) {
  if (!lua_is_table(table) || !lua_is_table(metatable) ||
      !is_nothing(lua_slot(table, 4))) {
    return base_setmetatable_other(zxv_arguments());
  }
  zxv_table_set_meta(table, metatable);
  return table;
}

/* The entry at INDEX of a foreign list, from 0, or nothing past its end. */
static zx_value foreign_item(zx_value object, double index) {
  if (index >= zxv_length(object)) {
    return undefined();
  }
  zx_value key = zxv_number(index + 1.0);
  return base_values(key, library_foreign_get(object, key));
}

/* The entry after KEY of a foreign record. KEYS holds its field names, and the
 * place where the last step ended, which is where a loop goes on. */
static zx_value foreign_field(zx_value object, zx_value keys, zx_value key) {
  zx_value names = zxv_get(keys, zxv_number(0.0));
  unsigned count = (unsigned)zxv_length(names), at = 0;
  if (!base_nil(key)) {
    if (!is_kind(key, T_STRING)) {
      return fail("invalid key to 'next'", "", "", "");
    }
    zx_value name = zxv_as_text(key);
    at = (unsigned)zxv_as_number(zxv_get(keys, zxv_number(1.0)));
    if (!at || at > count || !zxv_same(lua_slot(names, at - 1), name)) {
      at = 0;
      while (at < count && !zxv_same(lua_slot(names, at), name)) {
        at++;
      }
      at++;
    }
  }
  if (at >= count) {
    return undefined();
  }
  zxv_set(keys, zxv_number(1.0), zxv_number((double)at + 1.0));
  zx_value next = lua_slot(names, at);
  return base_values(zxv_as_bytes(next), library_foreign_get(object, next));
}

static zx_value foreign_keys(zx_value object) {
  zx_value items[2] = {zxv_keys(object), zxv_number(0.0)};
  return zxv_array_from(items, 2);
}

static zx_value foreign_next(zx_value object, zx_value key) {
  if (library_foreign(object) == FOREIGN_RECORD) {
    return foreign_field(object, foreign_keys(object), key);
  }
  if (base_nil(key)) {
    return foreign_item(object, 0.0);
  }
  double index = is_kind(key, T_NUMBER) ? zxv_as_number(key) : 0.0;
  if (!(index >= 1.0 && floor(index) == index)) {
    return fail("invalid key to 'next'", "", "", "");
  }
  return foreign_item(object, index);
}

/* The step of pairs over a foreign record: its field names are read once. */
static zx_value foreign_step(zx_value keys, zx_value arguments) {
  List list = list_of(arguments);
  return foreign_field(library_argument(arguments, list, 0), keys,
                       library_argument(arguments, list, 1));
}

static zx_value next_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  zx_value key = library_argument(arguments, list, 1);
  if (!is_kind(table, T_TABLE)) {
    return foreign_next(base_collection(arguments, list, "next"), key);
  }
  zx_value entry = zxv_table_entry(table, base_nil(key) ? undefined() : key_of(key));
  if (is_nothing(entry)) {
    return undefined();
  }
  return base_values(zxv_get(entry, zxv_number(0.0)), zxv_get(entry, zxv_number(1.0)));
}

LIBRARY_DIRECT(base_next, "next", next_checked)

static zx_value base_next(zx_value table, zx_value key) {
  if (!lua_is_table(table)) {
    return base_next_other(zxv_arguments());
  }
  zx_value entry = zxv_table_entry(
      table, (int)zxv_value_type(key) == T_STRING ? zxv_as_bytes(key) : key);
  return is_nothing(entry) ? entry : zxv_pack(entry);
}

static zx_value pairs_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_collection(arguments, list, "pairs");
  zx_value items[3] = {base_next_function, table, undefined()};
  if ((int)zxv_value_type(table) == T_OBJECT) {
    items[0] = library_iterator(zxv_bind(foreign_step, foreign_keys(table)));
  }
  return zxv_pack(zxv_array_from(items, 3));
}

LIBRARY_DIRECT(base_pairs, "pairs", pairs_checked)

static zx_value base_pairs(zx_value table) {
  return lua_is_table(table)
             ? zxv_pack(zxv_list(base_next_function, table, undefined()))
             : base_pairs_other(zxv_arguments());
}

static zx_value step_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  int foreign = !is_kind(table, T_TABLE);
  if (foreign) {
    table = base_collection(arguments, list, "ipairs");
  }
  zx_value index = zxv_number((double)base_int(arguments, list, 1, "ipairs") + 1);
  zx_value value =
      foreign ? library_foreign_get(table, index) : zxv_table_get(table, index);
  if (base_nil(value)) {
    return library_none();
  }
  return base_values(index, value);
}

LIBRARY_DIRECT(ipairs_step, "", step_checked)

static zx_value ipairs_step(zx_value table, zx_value index) {
  if (!lua_is_table(table) || (int)zxv_value_type(index) != T_NUMBER) {
    return ipairs_step_other(zxv_arguments());
  }
  double number = zxv_as_number(index);
  if (!(number >= 0.0 && number < 2147483647.0 && floor(number) == number)) {
    return ipairs_step_other(zxv_arguments());
  }
  zx_value at = zxv_number(number + 1.0);
  zx_value value = zxv_table_get(table, at);
  return base_nil(value) ? library_none() : zxv_pack(zxv_list(at, value));
}

/* Made on first use: a guest static starts as the number 0, not nothing. */
static zx_value base_ipairs_step;
static int base_ipairs_ready;

static zx_value ipairs_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_collection(arguments, list, "ipairs");
  if (!base_ipairs_ready) {
    base_ipairs_step = zxv_callback(ipairs_step);
    zxv_table_set(library_shared_names(), base_ipairs_step, zxv_string(""));
    zxv_call2(zx_import("./lua.c", "loop_function"), zxv_number(1.0), base_ipairs_step);
    base_ipairs_ready = 1;
  }
  zx_value items[3] = {base_ipairs_step, table, zxv_number(0.0)};
  return zxv_pack(zxv_array_from(items, 3));
}

LIBRARY_DIRECT(base_ipairs, "ipairs", ipairs_checked)

static zx_value base_ipairs(zx_value table) {
  if (!lua_is_table(table) || !base_ipairs_ready) {
    return base_ipairs_other(zxv_arguments());
  }
  return zxv_pack(zxv_list(base_ipairs_step, table, zxv_number(0.0)));
}

/* select(n, ...): '#' as the first character counts the values; a negative
 * index counts from the end; Lua 5.1 clips a large one to the end. */
/* The collector's pacing values, which LuaJIT's incremental collector
 * reads and the engine's collector has no counterpart for: setpause and
 * setstepmul keep and report them, with LuaJIT's defaults. */
static double base_gc_pause = 200.0, base_gc_stepmul = 200.0;
static int base_gc_running = 1;

/* Weak handles let the ZX collector decide reachability. Keep the state
 * separately so a finalizer can retain its userdata without running twice. */
static zx_value proxy_records;

static zx_value proxy_object(zx_value state) {
  zx_value proxy = zxv_list(state);
  zxv_set(proxy, zxv_string("[[ziran/lua:proxy]]"), zxv_boolean(1));
  return proxy;
}

static zx_value base_newproxy(zx_value context, zx_value arguments) {
  (void)context;
  zx_value option = library_argument(arguments, list_of(arguments), 0);
  zx_value meta = undefined();
  if (is_kind(option, T_BOOLEAN)) {
    if (zxv_truth(option)) {
      meta = zxv_table_new(zxv_number(0), zxv_number(2));
    }
  } else if (!base_nil(option)) {
    meta = lua_is_proxy(option) ? zxv_value_meta(option) : undefined();
    if (!lua_is_table(meta)) {
      return library_argument_error(0, "newproxy", "boolean or proxy expected");
    }
  }
  zx_value state = zxv_list(meta);
  zx_value proxy = proxy_object(state);
  if (!is_kind(proxy_records, T_ARRAY)) {
    proxy_records = zxv_array();
  }
  lua_store(proxy_records, zxv_length(proxy_records),
            zxv_list(weak_handle(proxy), state));
  return proxy;
}

static void finalize_proxies(void) {
  if (!is_kind(proxy_records, T_ARRAY)) {
    return;
  }
  zx_value pending = zxv_array(), live = zxv_array();
  unsigned count = (unsigned)zxv_length(proxy_records);
  for (unsigned i = 0; i < count; i++) {
    zx_value record = lua_slot(proxy_records, i);
    if (is_nothing(zxv_method0(lua_slot(record, 0), "deref"))) {
      lua_store(pending, zxv_length(pending), lua_slot(record, 1));
    } else {
      lua_store(live, zxv_length(live), record);
    }
  }
  proxy_records = live;
  for (unsigned i = (unsigned)zxv_length(pending); i > 0; i--) {
    zx_value state = lua_slot(pending, i - 1);
    zx_value handler = zxv_table_get(lua_slot(state, 0), library_text("__gc"));
    if (!base_nil(handler)) {
      zxv_call1(handler, proxy_object(state));
    }
  }
}

/* Ordinary table operations use raw slots. At an explicit collection,
 * exchange only collectable entries for weak handles in a separate list.
 * Strings, numbers and booleans remain strong, as Lua 5.1 requires. */
static void weaken_span(zx_value entries, zx_value span, zx_value hash) {
  unsigned length = (unsigned)zxv_length(span);
  for (unsigned i = 0; i < length; i++) {
    zx_value value = lua_slot(span, i);
    int kind = (int)zxv_value_type(value);
    if (kind == T_ARRAY || kind == T_OBJECT || kind == T_FUNCTION ||
        kind == T_USERDATA) {
      zx_value entry = zxv_list(span, zxv_number(i), weak_handle(value), hash);
      lua_store(entries, zxv_length(entries), entry);
      lua_store(span, i, undefined());
    }
  }
}

static zx_value weaken_tables(void) {
  zx_value registry = zx_import("./state.c", "weak_tables");
  zx_value handles = lua_slot(registry, 0);
  zx_value entries = zxv_array(), keyed = zxv_array(), live = zxv_array();
  unsigned count = (unsigned)zxv_length(handles);
  for (unsigned i = 0; i < count; i++) {
    zx_value handle = lua_slot(handles, i);
    zx_value table = zxv_method0(handle, "deref");
    if (is_nothing(table)) {
      continue;
    }
    zx_value meta = lua_slot(table, 4);
    if (!lua_is_table(meta)) {
      zxv_set(table, zxv_string("[[ziran/lua:weak]]"), undefined());
      continue;
    }
    lua_store(live, zxv_length(live), handle);
    zx_value mode = zxv_table_get(meta, library_text("__mode"));
    if (!is_kind(mode, T_STRING)) {
      continue;
    }
    int keys = zxv_find(mode, library_text("k"), 0) >= 0;
    int values = zxv_find(mode, library_text("v"), 0) >= 0;
    if (!keys && !values) {
      continue;
    }
    zx_value hash = zxv_list(handle, zxv_boolean(0));
    lua_store(keyed, zxv_length(keyed), hash);
    if (keys) {
      weaken_span(entries, lua_slot(table, 2), hash);
    }
    if (values) {
      weaken_span(entries, lua_slot(table, 1), undefined());
      weaken_span(entries, lua_slot(table, 3), hash);
    }
  }
  lua_store(registry, 0, live);
  lua_store(registry, 1, zxv_number(256 + 2 * zxv_length(live)));
  return zxv_list(entries, keyed);
}

static void restore_tables(zx_value work) {
  zx_value entries = lua_slot(work, 0), keyed = lua_slot(work, 1);
  unsigned count = (unsigned)zxv_length(entries);
  for (unsigned i = 0; i < count; i++) {
    zx_value entry = lua_slot(entries, i);
    zx_value value = zxv_method0(lua_slot(entry, 2), "deref");
    zxv_set(lua_slot(entry, 0), lua_slot(entry, 1), value);
    /* With __mode = "kv" both halves can disappear together, leaving
     * an apparently empty slot in the middle of a probe chain. */
    if (is_nothing(value) && !is_nothing(lua_slot(entry, 3))) {
      lua_store(lua_slot(entry, 3), 1, zxv_boolean(1));
    }
  }
  /* Removing keys can break linear probing. Reinsert surviving pairs. */
  for (unsigned i = 0; i < (unsigned)zxv_length(keyed); i++) {
    zx_value hash = lua_slot(keyed, i);
    if (!zxv_truth(lua_slot(hash, 1))) {
      continue;
    }
    zx_value table = zxv_method0(lua_slot(hash, 0), "deref");
    if (is_nothing(table)) {
      continue;
    }
    zx_value keys = lua_slot(table, 2), values = lua_slot(table, 3);
    /* A collected value must release its strong key, too. Rehash only
     * when a pair was lost, preserving traversal order on live tables. */
    for (unsigned j = 0; j < (unsigned)zxv_length(keys); j++) {
      if (lua_absent(lua_slot(keys, j))) {
        lua_store(values, j, undefined());
      }
    }
    lua_hash_grow(table);
  }
}

/* collectgarbage([option [, value]]), with LuaJIT 2.1's options and result
 * types: an integer for stop, restart, collect, setpause and setstepmul, the
 * heap estimate in KiB for count, a boolean for step and isrunning. */
static zx_value base_collectgarbage(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value option = library_argument(arguments, list, 0);
  char name[16] = "collect";
  if (!base_nil(option)) {
    if (!is_kind(option, T_STRING)) {
      return library_type_error(arguments, list, 0, "collectgarbage",
                                zxv_string("string"));
    }
    copy_chars(option, name, sizeof name);
  }
  double value = base_nil(library_argument(arguments, list, 1))
                     ? 0.0
                     : (double)base_int(arguments, list, 1, "collectgarbage");
  if (!strcmp(name, "count")) {
    return zxv_number(zxv_gc_count());
  }
  if (!strcmp(name, "collect") || !strcmp(name, "step")) {
    zx_value work = weaken_tables();
    zxv_gc_collect();
    restore_tables(work);
    finalize_proxies();
    return name[0] == 's' ? zxv_boolean(1) : zxv_number(0.0);
  }
  if (!strcmp(name, "stop") || !strcmp(name, "restart")) {
    base_gc_running = name[0] == 'r';
    zxv_gc_automatic(base_gc_running);
    return zxv_number(0.0);
  }
  if (!strcmp(name, "isrunning")) {
    return zxv_boolean(base_gc_running);
  }
  if (!strcmp(name, "setpause") || !strcmp(name, "setstepmul")) {
    double *setting = name[3] == 'p' ? &base_gc_pause : &base_gc_stepmul;
    double previous = *setting;
    *setting = value;
    return zxv_number(previous);
  }
  char message[48];
  unsigned at = library_write(message, 0, sizeof message, "invalid option '");
  at = library_write(message, at, sizeof message, name);
  library_write(message, at, sizeof message, "'");
  return library_argument_error(0, "collectgarbage", message);
}

/* gcinfo(): the heap estimate in whole KiB. */
static zx_value base_gcinfo(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return zxv_number((double)(long long)zxv_gc_count());
}

static zx_value base_select(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  long long n = (long long)list_total(list);
  zx_value which = library_argument(arguments, list, 0);
  if (is_kind(which, T_STRING) && zxv_length(which) >= 1.0 &&
      zxv_char_code(zxv_as_bytes(which), 0.0) == '#') {
    return zxv_number((double)(n - 1));
  }
  long long i = base_int(arguments, list, 0, "select");
  if (i < 0) {
    i = n + i;
  } else if (i > n) {
    i = n;
  }
  if (i < 1) {
    return library_argument_error(0, "select", "index out of range");
  }
  unsigned count = (unsigned)(n - i);
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (unsigned k = 0; k < count; k++) {
    items[k] = library_argument(arguments, list, (unsigned)i + k);
  }
  zx_value result = zxv_pack(zxv_array_from(items, count));
  free(items);
  return result;
}

/* Copy raw slots, including nil holes, into an independent result pack.
 * The caller proves the entire one-based interval is in dense storage. */
static zx_value unpack_dense(zx_value dense, unsigned first, unsigned last) {
  zx_value result = zxv_array();
  for (unsigned i = first - 1; i < last; i++) {
    zxv_append(result, lua_slot(dense, i));
  }
  return zxv_pack(result);
}

/* unpack(t [, i [, j]]): raw reads, at most what Lua 5.1's C stack allows. */
static zx_value unpack_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_collection(arguments, list, "unpack");
  int kind = is_kind(table, T_TABLE) ? FOREIGN_NONE : library_foreign(table);
  if (kind == FOREIGN_RECORD) {
    return library_type_error(arguments, list, 0, "unpack", zxv_string("table"));
  }
  long long first = base_nil(library_argument(arguments, list, 1))
                        ? 1
                        : base_int(arguments, list, 1, "unpack");
  long long last = base_nil(library_argument(arguments, list, 2))
                       ? (long long)(kind ? zxv_length(table) : zxv_table_length(table))
                       : base_int(arguments, list, 2, "unpack");
  if (first > last) {
    return library_none();
  }
  long long count = last - first + 1;
  if (count <= 0 || count + (long long)list_total(list) > 8000) {
    return library_error("too many results to unpack");
  }
  if (kind == FOREIGN_NONE && first >= 1) {
    zx_value dense = lua_slot(table, 1);
    if ((double)last <= zxv_length(dense)) {
      return unpack_dense(dense, (unsigned)first, (unsigned)last);
    }
  }
  zx_value *items = malloc((size_t)count * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (long long k = 0; k < count; k++) {
    zx_value key = zxv_number((double)(first + k));
    items[k] = kind ? library_foreign_get(table, key) : zxv_table_get(table, key);
  }
  zx_value result = zxv_pack(zxv_array_from(items, (unsigned)count));
  free(items);
  return result;
}

LIBRARY_DIRECT(base_unpack, "unpack", unpack_checked)

static zx_value base_unpack(zx_value table, zx_value first, zx_value last) {
  if (lua_is_table(table) && (int)zxv_value_type(first) == T_VOID &&
      (int)zxv_value_type(last) == T_VOID) {
    zx_value dense = lua_slot(table, 1);
    double count = zxv_length(dense);
    /* Without a hole at its end, the dense part is the whole sequence, unless
     * the next index follows elsewhere. */
    if (count > 0.0 && count < 8000.0 && zxv_table_length(table) == count) {
      return unpack_dense(dense, 1, (unsigned)count);
    }
  }
  return base_unpack_other(zxv_arguments());
}

static int base_truth(zx_value value) {
  return !(base_nil(value) || (is_kind(value, T_BOOLEAN) && !zxv_truth(value)));
}

/* assert(v [, message]): all arguments when v is true; otherwise raises the
 * message value, or "assertion failed!". */
static zx_value base_assert(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value value = base_any(arguments, list, 0, "assert");
  if (!base_truth(value)) {
    zx_value message = library_argument(arguments, list, 1);
    if (list_total(list) < 2) {
      return library_error("assertion failed!");
    }
    if (is_kind(message, T_STRING) || is_kind(message, T_NUMBER)) {
      return library_raise(library_tostring(message));
    }
    zxv_throw(message);
    return undefined();
  }
  /* A single result travels directly. For the common value and message
   * pair, build the result pack without a temporary C allocation. Use the
   * expanded list length so a trailing call still contributes every result. */
  if (list_total(list) == 1) {
    return value;
  }
  if (list_total(list) == 2) {
    return zxv_pack(zxv_list(value, library_argument(arguments, list, 1)));
  }
  zx_value *items = malloc(list_total(list) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (unsigned i = 0; i < list_total(list); i++) {
    items[i] = library_argument(arguments, list, i);
  }
  zx_value result = zxv_pack(zxv_array_from(items, list_total(list)));
  free(items);
  return result;
}

/* error(message [, level]): raises the message. Lua prefixes a string
 * message with the position of the function at LEVEL (1 by default; 0 for
 * none); that prefix needs the engine's frame builtin, so this raises the
 * message as given until it exists. */
/* error(message [, level]): raises the message. A string or number message
 * first gets "short_src:line: " of the function LEVEL levels up (1, the
 * caller of error, by default), joined with .. as luaB_error prepends
 * luaL_where; level 0, a library-function level and any other value raise
 * the message as given. */
static zx_value base_error(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  long long level = 1;
  if (!base_nil(library_argument(arguments, list, 1))) {
    level = base_int(arguments, list, 1, "error");
  }
  zx_value message = library_argument(arguments, list, 0);
  if (level > 0 && (is_kind(message, T_STRING) || is_kind(message, T_NUMBER))) {
    zx_value parts[2] = {lua_where((double)level), message};
    message = zxv_call(zx_import("./lua.c", "concat"), zxv_array_from(parts, 2));
  }
  zxv_throw(message);
  return undefined();
}

/* The function getfenv and setfenv act on, as Lua 5.1's getfunc picks it: a
 * function argument, or the function at a stack level (1, the caller, when
 * OPTIONAL and the argument is nil or absent). *LEVEL is that level, or -1
 * for a function argument. */
static zx_value base_fenv_function(zx_value arguments, List list, int optional,
                                   const char *name, double *level) {
  zx_value value = library_argument(arguments, list, 0);
  *level = -1.0;
  if (is_kind(value, T_FUNCTION)) {
    return value;
  }
  long long wanted =
      optional && base_nil(value) ? 1 : base_int(arguments, list, 0, name);
  LuaLevel found;
  if (wanted < 0 || !lua_level((double)wanted, &found)) {
    return library_argument_error(0, name, "invalid level");
  }
  *level = (double)wanted;
  return found.function;
}

/* getfenv([f]): a Lua function's environment; a library (C) function and
 * level 0 report the state's global table. */
static zx_value base_getfenv(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double level;
  zx_value environment =
      lua_environment(base_fenv_function(arguments, list, 1, "getfenv", &level));
  return is_kind(environment, T_TABLE) ? environment
                                       : base_globals_entry(undefined(), undefined());
}

/* setfenv(f, table): replaces a Lua function's environment and returns the
 * function; setfenv(0, table) replaces the state's global table and returns
 * nothing. A library function's environment cannot change. */
static zx_value base_setfenv(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value environment = base_table(arguments, list, 1, "setfenv");
  double level;
  zx_value function = base_fenv_function(arguments, list, 0, "setfenv", &level);
  if (level == 0.0) {
    base_globals = environment;
    return library_none();
  }
  if (!lua_set_environment(function, environment)) {
    return library_error("'setfenv' cannot change environment of given object");
  }
  return function;
}

/* The protected body: calls the function with the remaining values and
 * keeps every result. */
static zx_value pcall_body(zx_value state, zx_value arguments) {
  (void)arguments;
  return zxv_call(zx_import("./lua.c", "call_keep"), state);
}

/* A protected call keeps every successful result, including nil slots. */
static zx_value base_protected_results(zx_value outcome) {
  zx_value ok = zxv_get(outcome, zxv_number(0.0));
  zx_value result = zxv_get(outcome, zxv_number(1.0));
  if (!zxv_truth(ok)) {
    return base_values(zxv_boolean(0), library_caught(result));
  }
  if (!zxv_is_pack(result)) {
    return base_values(zxv_boolean(1), result);
  }
  unsigned count = (unsigned)zxv_length(result);
  if (count <= 1) {
    return count ? base_values(zxv_boolean(1), lua_slot(result, 0))
                 : zxv_pack(zxv_list(zxv_boolean(1)));
  }
  zx_value *values = malloc((count + 1) * sizeof *values);
  if (!values) {
    return fail("not enough memory", "", "", "");
  }
  values[0] = zxv_boolean(1);
  for (unsigned i = 0; i < count; i++) {
    values[i + 1] = zxv_get(result, zxv_number((double)i));
  }
  zx_value packed = zxv_pack(zxv_array_from(values, count + 1));
  free(values);
  return packed;
}

/* pcall(f, ...): true and every result, or false and the raised value. */
static zx_value base_pcall(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value function = base_any(arguments, list, 0, "pcall");
  unsigned total = list_total(list);
  zx_value state;
  if (total <= 3) {
    zx_value a = library_argument(arguments, list, 1);
    zx_value b = library_argument(arguments, list, 2);
    state = total == 1   ? zxv_list(function, library_text(""))
            : total == 2 ? zxv_list(function, library_text(""), a)
                         : zxv_list(function, library_text(""), a, b);
  } else {
    zx_value *items = malloc((total + 1) * sizeof *items);
    if (!items) {
      return fail("not enough memory", "", "", "");
    }
    items[0] = function;
    items[1] = library_text("");
    for (unsigned i = 1; i < total; i++) {
      items[i + 1] = library_argument(arguments, list, i);
    }
    state = zxv_array_from(items, total + 1);
    free(items);
  }
  zx_value outcome = zxv_protect(zxv_bind(pcall_body, state));
  return base_protected_results(outcome);
}

/* The handler uses Lua call conventions but returns only its first result.
 * A handler failure becomes Lua's fixed error value. This nested protection
 * unwinds handler frames while keeping the original failing body visible. */
static zx_value xpcall_handler(zx_value handler, zx_value arguments) {
  zx_value items[] = {handler, library_text(""),
                      library_caught(zxv_get(arguments, zxv_number(0.0)))};
  zx_value state = zxv_array_from(items, 3);
  zx_value outcome = zxv_protect(zxv_bind(pcall_body, state));
  if (!zxv_truth(zxv_get(outcome, zxv_number(0.0)))) {
    return library_text("error in error handling");
  }
  return first(zxv_get(outcome, zxv_number(1.0)));
}

/* xpcall(f, handler, ...): the handler observes the failing Lua frames. */
static zx_value base_xpcall(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value function = base_any(arguments, list, 0, "xpcall");
  zx_value handler = library_argument(arguments, list, 1);
  if (!is_kind(handler, T_FUNCTION)) {
    return library_type_error(arguments, list, 1, "xpcall", zxv_string("function"));
  }
  zx_value *items = malloc(list_total(list) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  items[0] = function;
  items[1] = library_text("");
  for (unsigned i = 2; i < list_total(list); i++) {
    items[i] = library_argument(arguments, list, i);
  }
  zx_value state = zxv_array_from(items, list_total(list));
  free(items);
  return base_protected_results(
      zxv_handle_call(zxv_bind(pcall_body, state), zxv_bind(xpcall_handler, handler)));
}

/* The names each chunk prologue has bound, once per state: a later chunk
 * never restores a function the program deleted. */
static zx_value base_installed;

/* install(environment, name, function): binds one base global into the
 * state's globals with a raw store, as the standard library open does
 * before any program code runs. Each function is its own export, so an
 * image keeps only the functions its chunks name; print and pairs also
 * receive tostring and next. */
static zx_value base_install(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = zxv_get(arguments, zxv_number(0.0));
  zx_value name = zxv_get(arguments, zxv_number(1.0));
  zx_value function = zxv_get(arguments, zxv_number(2.0));
  if (!is_kind(base_installed, T_TABLE)) {
    base_installed = zxv_table_new(zxv_number(0.0), zxv_number(32.0));
  }
  zx_value key = key_of(name);
  if (!is_nothing(zxv_table_get(base_installed, key))) {
    return undefined();
  }
  zxv_table_set(base_installed, key, zxv_boolean(1));
  if (is_kind(function, T_FUNCTION)) {
    zxv_table_set(library_shared_names(), function, name);
  }
  if (zxv_same(name, zxv_string("tostring"))) {
    base_tostring_function = function;
  } else if (zxv_same(name, zxv_string("next"))) {
    base_next_function = function;
    zxv_call2(zx_import("./lua.c", "loop_function"), zxv_number(0.0), function);
  }
  base_environment = environment;
  zxv_table_set(environment, key, function);
  return undefined();
}

/* The state's global table: created on the first call with _G naming
 * itself, then the same table every time. Each chunk prologue starts from
 * it, installs the base functions it can reach and opens the families. */
static zx_value base_globals_entry(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  if (!is_kind(base_globals, T_TABLE)) {
    base_globals = zxv_table_new(zxv_number(0.0), zxv_number(64.0));
    zxv_table_set(base_globals, library_text("_G"), base_globals);
  }
  return base_globals;
}

#include "load.h"

/* Only claim Lua tables. Other modules can throw arrays in the same image. */
static zx_value base_error_text(zx_value error) {
  return lua_is_table(error) ? library_text("(error object is not a string)")
                             : undefined();
}

static void zx_module_init(void) {
  zxv_error_text(zxv_callback(base_error_text));
  zxv_export("load", zxv_bind(base_load, zxv_number(1)));
  zxv_export("loadstring", zxv_bind(base_load, zxv_number(0)));
  zxv_export("loadfile", zxv_bind(base_loadfile, undefined()));
  zxv_export("dofile", zxv_bind(base_dofile, undefined()));
  zxv_export("globals", zxv_bind(base_globals_entry, undefined()));
  zxv_export("install", zxv_bind(base_install, undefined()));
  zxv_export("_VERSION", library_text("Lua 5.1"));
  zxv_export("assert", zxv_bind(base_assert, undefined()));
  zxv_export("collectgarbage", zxv_bind(base_collectgarbage, undefined()));
  zxv_export("error", zxv_bind(base_error, undefined()));
  zxv_export("newproxy", zxv_bind(base_newproxy, undefined()));
  zxv_export("gcinfo", zxv_bind(base_gcinfo, undefined()));
  zxv_export("getfenv", zxv_bind(base_getfenv, undefined()));
  zxv_export("getmetatable", zxv_callback(base_getmetatable));
  zxv_export("ipairs", zxv_callback(base_ipairs));
  zxv_export("next", zxv_callback(base_next));
  zxv_export("pairs", zxv_callback(base_pairs));
  zxv_export("pcall", zxv_bind(base_pcall, undefined()));
  zxv_export("print", zxv_bind(base_print, undefined()));
  zxv_export("rawequal", zxv_bind(base_rawequal, undefined()));
  zxv_export("rawget", zxv_callback(base_rawget));
  zxv_export("rawset", zxv_bind(base_rawset, undefined()));
  zxv_export("select", zxv_bind(base_select, undefined()));
  zxv_export("setfenv", zxv_bind(base_setfenv, undefined()));
  zxv_export("setmetatable", zxv_callback(base_setmetatable));
  zxv_export("tonumber", zxv_callback(base_tonumber));
  zxv_export("tostring", zxv_callback(base_tostring));
  zxv_export("type", zxv_callback(base_type));
  zxv_export("unpack", zxv_callback(base_unpack));
  zxv_export("xpcall", zxv_bind(base_xpcall, undefined()));
}
