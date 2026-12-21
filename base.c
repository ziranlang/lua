/* Lua base library functions owned by the ziran/lua adapter. tonumber
 * converts through the same exact strtod rules as arithmetic coercion.
 * Linked only into programs that can reach one of these globals. */
#include <stdint.h>
#include <zx.h>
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

static int base_bound;

static zx_value base_open(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, base_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  zxv_table_set(environment, key_of(zxv_string("tonumber")),
                library_function("tonumber", base_tonumber));
  base_bound = 1;
  return environment;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(base_open, undefined()));
}
