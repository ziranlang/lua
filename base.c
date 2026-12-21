/* The Lua base library: assert, getmetatable, ipairs, next, pairs, pcall,
 * print, rawequal, rawget, rawset, select, setmetatable, tonumber,
 * tostring, type, unpack and error. tonumber converts through the same exact
 * strtod rules as arithmetic coercion. Linked only into programs that can
 * reach one of these globals. error's position prefix, xpcall, getfenv, setfenv,
 * collectgarbage, gcinfo, newproxy and the chunk loaders follow once the
 * engine's reflection and loader builtins exist. */
#include <stdint.h>
#include <zx.h>
#include "levels.h"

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
static zx_value base_tonumber(zx_value context, zx_value arguments) {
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
    if (!list.total) {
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
    return library_type_error(arguments, list, 0, "tonumber", "string");
  }
  if (base < 2 || base > 36) {
    return library_argument_error(1, "tonumber", "base out of range");
  }
  return base_unsigned(text, (int)base);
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
  if (index >= list.total) {
    return library_argument_error(index, function, "value expected");
  }
  return library_argument(arguments, list, index);
}

static zx_value base_table(zx_value arguments, List list, unsigned index,
                           const char *function) {
  zx_value value = library_argument(arguments, list, index);
  if (!is_kind(value, T_TABLE)) {
    return library_type_error(arguments, list, index, function, "table");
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

static zx_value base_none(void) {
  return zxv_pack(zxv_array_from(NULL, 0));
}

static zx_value base_values(zx_value a, zx_value b) {
  zx_value items[2] = {a, b};
  return zxv_pack(zxv_array_from(items, 2));
}

static zx_value base_tostring(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return library_tostring(base_any(arguments, list, 0, "tostring"));
}

/* print calls the global tostring for each argument, as Lua 5.1 does, and
 * writes the results separated by tabs as one line of bytes. */
static zx_value base_print(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value tostring =
      is_kind(base_environment, T_TABLE)
          ? zxv_table_get(base_environment, key_of(zxv_string("tostring")))
          : undefined();
  int own = zxv_same(tostring, base_tostring_function);
  zx_value line = library_text("");
  for (unsigned i = 0; i < list.total; i++) {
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
  return base_none();
}

static zx_value base_type(zx_value context, zx_value arguments) {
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

static zx_value base_rawget(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_table(arguments, list, 0, "rawget");
  zx_value key = base_any(arguments, list, 1, "rawget");
  return zxv_table_get(table, key_of(key));
}

static zx_value base_rawset(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_table(arguments, list, 0, "rawset");
  zx_value key = base_any(arguments, list, 1, "rawset");
  zx_value value = base_any(arguments, list, 2, "rawset");
  if (base_nil(key)) {
    return fail("table index is nil", "", "", "");
  }
  if (is_kind(key, T_NUMBER) && zxv_as_number(key) != zxv_as_number(key)) {
    return fail("table index is NaN", "", "", "");
  }
  zxv_table_set(table, key_of(key), value);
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

static zx_value base_getmetatable(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value metatable = zxv_value_meta(base_any(arguments, list, 0, "getmetatable"));
  if (!is_kind(metatable, T_TABLE)) {
    return undefined();
  }
  zx_value guard = zxv_table_get(metatable, key_of(zxv_string("__metatable")));
  return base_nil(guard) ? metatable : guard;
}

static zx_value base_setmetatable(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value metatable = library_argument(arguments, list, 1);
  zx_value table = base_table(arguments, list, 0, "setmetatable");
  if (!base_nil(metatable) && !is_kind(metatable, T_TABLE)) {
    return library_argument_error(1, "setmetatable", "nil or table expected");
  }
  zx_value old = zxv_table_meta(table);
  if (is_kind(old, T_TABLE) &&
      !base_nil(zxv_table_get(old, key_of(zxv_string("__metatable"))))) {
    return library_error("cannot change a protected metatable");
  }
  zxv_table_set_meta(table, base_nil(metatable) ? undefined() : metatable);
  return table;
}

static zx_value base_next(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_table(arguments, list, 0, "next");
  zx_value key = library_argument(arguments, list, 1);
  zx_value entry = zxv_table_entry(table, base_nil(key) ? undefined() : key_of(key));
  if (is_nothing(entry)) {
    return undefined();
  }
  return base_values(zxv_get(entry, zxv_number(0.0)), zxv_get(entry, zxv_number(1.0)));
}

static zx_value base_pairs(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_table(arguments, list, 0, "pairs");
  zx_value items[3] = {base_next_function, table, undefined()};
  return zxv_pack(zxv_array_from(items, 3));
}

static zx_value ipairs_step(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_table(arguments, list, 0, "ipairs");
  double index = (double)base_int(arguments, list, 1, "ipairs") + 1;
  zx_value value = zxv_table_get(table, zxv_number(index));
  if (base_nil(value)) {
    return base_none();
  }
  return base_values(zxv_number(index), value);
}

static zx_value base_ipairs_step;

static zx_value base_ipairs(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_table(arguments, list, 0, "ipairs");
  zx_value items[3] = {base_ipairs_step, table, zxv_number(0.0)};
  return zxv_pack(zxv_array_from(items, 3));
}

/* select(n, ...): '#' as the first character counts the values; a negative
 * index counts from the end; Lua 5.1 clips a large one to the end. */
/* The collector's pacing values, which LuaJIT's incremental collector
 * reads and the engine's collector has no counterpart for: setpause and
 * setstepmul keep and report them, with LuaJIT's defaults. */
static double base_gc_pause = 200.0, base_gc_stepmul = 200.0;
static int base_gc_running = 1;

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
      return library_type_error(arguments, list, 0, "collectgarbage", "string");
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
    zxv_gc_collect();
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
  long long n = (long long)list.total;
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

/* unpack(t [, i [, j]]): raw reads, at most what Lua 5.1's C stack allows. */
static zx_value base_unpack(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = base_table(arguments, list, 0, "unpack");
  long long first = base_nil(library_argument(arguments, list, 1))
                        ? 1
                        : base_int(arguments, list, 1, "unpack");
  long long last = base_nil(library_argument(arguments, list, 2))
                       ? (long long)zxv_table_length(table)
                       : base_int(arguments, list, 2, "unpack");
  if (first > last) {
    return base_none();
  }
  long long count = last - first + 1;
  if (count <= 0 || count + (long long)list.total > 8000) {
    return library_error("too many results to unpack");
  }
  zx_value *items = malloc((size_t)count * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (long long k = 0; k < count; k++) {
    items[k] = zxv_table_get(table, zxv_number((double)(first + k)));
  }
  zx_value result = zxv_pack(zxv_array_from(items, (unsigned)count));
  free(items);
  return result;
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
    if (list.total < 2) {
      return library_error("assertion failed!");
    }
    if (is_kind(message, T_STRING) || is_kind(message, T_NUMBER)) {
      return library_raise(library_tostring(message));
    }
    zxv_throw(message);
    return undefined();
  }
  /* Every argument comes back as the results, a trailing pack expanded. */
  zx_value *items = malloc(list.total * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (unsigned i = 0; i < list.total; i++) {
    items[i] = library_argument(arguments, list, i);
  }
  zx_value result = zxv_pack(zxv_array_from(items, list.total));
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
    return base_none();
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

/* pcall(f, ...): true and every result, or false and the raised value. */
static zx_value base_pcall(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value function = base_any(arguments, list, 0, "pcall");
  zx_value *items = malloc((list.total + 1) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  items[0] = function;
  items[1] = library_text("");
  for (unsigned i = 1; i < list.total; i++) {
    items[i + 1] = library_argument(arguments, list, i);
  }
  zx_value state = zxv_array_from(items, list.total + 1);
  free(items);
  zx_value outcome = zxv_protect(zxv_bind(pcall_body, state));
  zx_value ok = zxv_get(outcome, zxv_number(0.0));
  zx_value result = zxv_get(outcome, zxv_number(1.0));
  if (!zxv_truth(ok)) {
    return base_values(zxv_boolean(0), result);
  }
  if (!(is_kind(result, T_ARRAY) && zxv_is_pack(result))) {
    return base_values(zxv_boolean(1), result);
  }
  unsigned count = (unsigned)zxv_length(result);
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

static const LuaLibraryEntry base_functions[] = {
    {"assert", base_assert},     {"collectgarbage", base_collectgarbage},
    {"error", base_error},       {"gcinfo", base_gcinfo},
    {"getfenv", base_getfenv},   {"getmetatable", base_getmetatable},
    {"ipairs", base_ipairs},     {"pairs", base_pairs},
    {"pcall", base_pcall},       {"print", base_print},
    {"rawequal", base_rawequal}, {"rawget", base_rawget},
    {"rawset", base_rawset},     {"select", base_select},
    {"setfenv", base_setfenv},   {"setmetatable", base_setmetatable},
    {"tonumber", base_tonumber}, {"type", base_type},
    {"unpack", base_unpack},
};

static int base_bound;

/* The bound functions, made once and kept in one table by name: the
 * globals, other families and other modules all see the same values, so
 * print can tell whether tostring was replaced. (Guest C keeps engine
 * values in scalar statics and tables, never in static arrays.) */
static zx_value base_function_table;

static void base_make_functions(void) {
  if (is_kind(base_function_table, T_TABLE)) {
    return;
  }
  zx_value table = zxv_table_new(zxv_number(0.0), zxv_number(32.0));
  base_next_function = library_function("next", base_next);
  base_tostring_function = library_function("tostring", base_tostring);
  base_ipairs_step = zxv_bind(ipairs_step, undefined());
  zxv_table_set(table, key_of(zxv_string("next")), base_next_function);
  zxv_table_set(table, key_of(zxv_string("tostring")), base_tostring_function);
  for (unsigned i = 0; i < sizeof base_functions / sizeof base_functions[0]; i++) {
    zxv_table_set(table, key_of(zxv_string(base_functions[i].name)),
                  library_function(base_functions[i].name, base_functions[i].function));
  }
  base_function_table = table;
}

static zx_value base_function(const char *name) {
  base_make_functions();
  return zxv_table_get(base_function_table, key_of(zxv_string(name)));
}

static void base_bind(zx_value environment) {
  base_make_functions();
  base_environment = environment;
  zxv_table_set(environment, key_of(zxv_string("next")), base_next_function);
  zxv_table_set(environment, key_of(zxv_string("tostring")), base_tostring_function);
  for (unsigned i = 0; i < sizeof base_functions / sizeof base_functions[0]; i++) {
    zxv_table_set(environment, key_of(zxv_string(base_functions[i].name)),
                  base_function(base_functions[i].name));
  }
  base_bound = 1;
}

/* Binds the base functions into the globals, as the standard library open
 * does. next and tostring are shared with pairs and print. */
static zx_value base_open(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, base_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  base_bind(environment);
  return environment;
}

/* The state's global table: created on the first call with _G naming
 * itself and the base functions bound, then the same table every time.
 * The chunk prologue starts from it before opening the other families. */
static zx_value base_globals_entry(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  if (!is_kind(base_globals, T_TABLE)) {
    base_globals = zxv_table_new(zxv_number(0.0), zxv_number(64.0));
    zxv_table_set(base_globals, key_of(zxv_string("_G")), base_globals);
    if (!base_bound) {
      base_bind(base_globals);
    }
  }
  return base_globals;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(base_open, undefined()));
  zxv_export("globals", zxv_bind(base_globals_entry, undefined()));
  /* Stable entries for host modules that work on Lua values. */
  zxv_export("rawset", base_function("rawset"));
  zxv_export("tonumber", base_function("tonumber"));
  base_make_functions();
  zxv_export("tostring", base_tostring_function);
}
