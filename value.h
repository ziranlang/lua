/* Shared ziran/lua value helpers: engine type numbers, error throwing,
 * Lua type names, string-to-number conversion, %.14g formatting and
 * argument lists. The semantics module and every standard library family
 * include this header, so each compiled module carries the same rules. */
#ifndef ZIRAN_LUA_VALUE_H
#define ZIRAN_LUA_VALUE_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <zx.h>
#include "../math/decimal.h"

/* ZxValue type numbers, shared by every runner. */
enum {
  T_VOID = 0,
  T_NUMBER = 1,
  T_BOOLEAN = 2,
  T_STRING = 3,
  T_ARRAY = 4,
  T_OBJECT = 5,
  T_FUNCTION = 6,
  T_NULL = 7,
  T_CELL = 8,
  T_USERDATA = 9,
  T_TABLE = 10,
  T_PROMISE = 11
};

#include "storage.h"

/* Only arrays can carry the Lua table brand. Keep scalar checks on the
 * value intrinsic, without a pair of image calls for every argument.
 * Pass side-effect-free values and constant type tags to these macros. */
#define type_of(value)                                                                 \
  ((int)zxv_value_type(value) == T_ARRAY && lua_is_table(value)                        \
       ? T_TABLE                                                                       \
       : (int)zxv_value_type(value))
#define undefined() zxv_undefined()
#define is_nothing(value) (zxv_value_type(value) == T_VOID)
#define is_kind(value, type)                                                           \
  (((type) == T_TABLE || (type) == T_ARRAY) ? type_of(value) == (type)                 \
                                            : zxv_value_type(value) == (double)(type))

/* Throws a message assembled from up to four parts, skipping empty ones. */
static zx_value fail(const char *head, const char *body, const char *mid,
                     const char *tail) {
  zx_value text = zxv_string(head);
  if (body[0]) {
    text = zxv_concat(text, zxv_string(body));
  }
  if (mid[0]) {
    text = zxv_concat(text, zxv_string(mid));
  }
  if (tail[0]) {
    text = zxv_concat(text, zxv_string(tail));
  }
  zxv_throw(text);
  return undefined();
}

/* Copies string units into a NUL-terminated buffer, truncating at the
 * capacity like the engine's snprintf-based messages. */
static unsigned copy_chars(zx_value text, char *out, unsigned capacity) {
  double length = zxv_length(text);
  if (!(length >= 0.0)) {
    out[0] = 0;
    return 0;
  }
  if (length > (double)(capacity - 1)) {
    length = capacity - 1;
  }
  for (unsigned i = 0; i < (unsigned)length; i++) {
    double unit = zxv_char_code(text, (double)i);
    out[i] = unit >= 1.0 && unit <= 255.0 ? (char)unit : '?';
  }
  out[(unsigned)length] = 0;
  return (unsigned)length;
}

/* Appends text and returns the write position, truncating at the capacity. */
static unsigned text_append(char *out, unsigned at, unsigned capacity,
                            const char *text) {
  for (unsigned i = 0; text[i] && at < capacity - 1; i++) {
    out[at++] = text[i];
  }
  out[at] = 0;
  return at;
}

/* Writes into TEXT the argument error for argument INDEX (from 0) of
 * FUNCTION as luaL_argerror words it for its call site. LABEL is the name the
 * site gives the function, or nil to keep FUNCTION. A method call counts self
 * as argument 0, so the arguments after it number from 1 and a bad self reads
 * "calling 'name' on bad self". */
static void argument_text(char *text, unsigned capacity, unsigned index,
                          const char *function, const char *message, zx_value label,
                          int method) {
  char name[128];
  if (is_kind(label, T_STRING)) {
    copy_chars(label, name, sizeof name);
  } else {
    text_append(name, 0, sizeof name, function);
  }
  unsigned at;
  if (method && index == 0) {
    at = text_append(text, 0, capacity, "calling '");
    at = text_append(text, at, capacity, name);
    at = text_append(text, at, capacity, "' on bad self (");
  } else {
    unsigned number = method ? index : index + 1;
    char digits[16];
    unsigned count = 0;
    do {
      digits[count++] = (char)('0' + (int)(number % 10));
      number /= 10;
    } while (number && count < sizeof digits);
    at = text_append(text, 0, capacity, "bad argument #");
    while (count && at < capacity - 1) {
      text[at++] = digits[--count];
    }
    text[at] = 0;
    at = text_append(text, at, capacity, " to '");
    at = text_append(text, at, capacity, name);
    at = text_append(text, at, capacity, "' (");
  }
  at = text_append(text, at, capacity, message);
  text_append(text, at, capacity, ")");
}

/* Throws that argument error, with no position. */
static zx_value argument_error(unsigned index, const char *function,
                               const char *message, zx_value label, int method) {
  char text[512];
  argument_text(text, sizeof text, index, function, message, label, method);
  return fail(text, "", "", "");
}

/* Lua type names for error text. The caller supplies the buffer used for
 * userdata class names, because one message can name two values. */
static const char *type_name(zx_value value, char *buffer) {
  switch (type_of(value)) {
  case T_VOID:
  case T_NULL:
    return "nil";
  case T_NUMBER:
    return "number";
  case T_BOOLEAN:
    return "boolean";
  case T_STRING:
    return "string";
  case T_ARRAY:
  case T_OBJECT:
  case T_TABLE:
    return "table";
  case T_FUNCTION:
    return "function";
  case T_USERDATA:
    copy_chars(zxv_userdata_class(value), buffer, 64);
    /* The engine's fibers carry Lua coroutines, which Lua calls threads. */
    return strcmp(buffer, "fiber") ? buffer : "thread";
  default:
    return "value";
  }
}

/*strtod-equivalent conversion ---------------------------------------------*/

static int lua_number_space(int c) {
  return c == ' ' || (c >= '\t' && c <= '\r');
}

static int lua_number_digit(int c, int hex) {
  return (c >= '0' && c <= '9') || (hex && (c | 32) >= 'a' && (c | 32) <= 'f');
}

/* Case-insensitive prefix match of a lowercase word. */
static int lua_number_word(const char *text, const char *word) {
  unsigned i = 0;
  for (; word[i]; i++) {
    if ((text[i] | 32) != word[i]) {
      return 0;
    }
  }
  return (int)i;
}

/* Exact powers of ten: every one up to 10^22 is a double. */
static const double lua_number_powers[23] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

/* Clinger's fast path: at most fifteen significant digits form an exact
 * double, and so does 10^|exponent| up to 22, so one IEEE multiplication or
 * division rounds the exact quotient correctly. Other inputs return 0. */
static int lua_number_exact(const char *digits, size_t count, int64_t exponent,
                            double *out) {
  while (count && *digits == '0') {
    digits++;
    count--;
  }
  /* Trailing zeros move into the exponent, as 1500e-2 is 15e0. */
  while (count && digits[count - 1] == '0' && exponent < 22) {
    count--;
    exponent++;
  }
  if (count > 15 || exponent > 22 || exponent < -22) {
    return 0;
  }
  uint64_t mantissa = 0;
  for (size_t i = 0; i < count; i++) {
    mantissa = mantissa * 10 + (uint64_t)(digits[i] - '0');
  }
  *out = exponent >= 0 ? (double)mantissa * lua_number_powers[exponent]
                       : (double)mantissa / lua_number_powers[-exponent];
  return 1;
}

/* The common decimal form in one pass, without helper calls: blanks, a
 * sign, at most fifteen significant digits with an optional fraction and an
 * exponent leaving the scale within 22, blanks. Such a number is exact in
 * one IEEE operation. Returns 0 for anything else, which the full grammar
 * then reads. */
static int lua_number_simple(const char *p, double *out) {
  while (*p == ' ' || (*p >= '\t' && *p <= '\r')) {
    p++;
  }
  int negative = *p == '-';
  if (*p == '-' || *p == '+') {
    p++;
  }
  double mantissa = 0.0;
  int significant = 0, scale = 0, seen = 0;
  for (; *p >= '0' && *p <= '9'; p++) {
    seen = 1;
    if (mantissa != 0.0 || *p != '0') {
      mantissa = mantissa * 10.0 + (double)(*p - '0');
      significant++;
    }
  }
  if (*p == '.') {
    for (p++; *p >= '0' && *p <= '9'; p++) {
      seen = 1;
      if (mantissa != 0.0 || *p != '0') {
        mantissa = mantissa * 10.0 + (double)(*p - '0');
        significant++;
      }
      scale--;
    }
  }
  if (seen && (*p == 'e' || *p == 'E')) {
    const char *look = p + 1;
    int sign = *look == '-' ? -1 : 1;
    if (*look == '+' || *look == '-') {
      look++;
    }
    if (*look >= '0' && *look <= '9') {
      int exponent = 0;
      for (; *look >= '0' && *look <= '9'; look++) {
        if (exponent < 10000) {
          exponent = exponent * 10 + (*look - '0');
        }
      }
      scale += sign * exponent;
      p = look;
    }
  }
  while (*p == ' ' || (*p >= '\t' && *p <= '\r')) {
    p++;
  }
  if (!seen || *p || significant > 15 || scale < -22 || scale > 22) {
    return 0;
  }
  double magnitude = scale >= 0 ? mantissa * lua_number_powers[scale]
                                : mantissa / lua_number_powers[-scale];
  *out = negative ? -magnitude : magnitude;
  return 1;
}

/* Parses one C-locale strtod number at TEXT: decimal or hexadecimal
 * significands with optional fractions and exponents, inf, infinity and
 * nan with an optional (n-char-sequence). Digits convert exactly through the
 * shared math core. Returns the end of the number, or TEXT when none
 * starts there. DIGITS has room for every character of TEXT. */
static const char *lua_number_scan(const char *text, char *digits, double *out) {
  const char *at = text;
  int negative = *at == '-';
  if (*at == '-' || *at == '+') {
    at++;
  }
  /* LuaJIT's binary integers: 0b and at most 64 significant digits. */
  if (at[0] == '0' && (at[1] | 32) == 'b' && (at[2] == '0' || at[2] == '1')) {
    at += 2;
    while (*at == '0') {
      at++;
    }
    uint64_t bits = 0;
    unsigned count = 0;
    for (; *at == '0' || *at == '1'; at++, count++) {
      bits = (bits << 1) | (uint64_t)(*at - '0');
    }
    if (count > 64) {
      return text;
    }
    *out = negative ? -(double)bits : (double)bits;
    return at;
  }
  int hex =
      at[0] == '0' && (at[1] | 32) == 'x' &&
      (lua_number_digit(at[2], 1) || (at[2] == '.' && lua_number_digit(at[3], 1)));
  if (!hex && !lua_number_digit(*at, 0) &&
      !(*at == '.' && lua_number_digit(at[1], 0))) {
    int length = lua_number_word(at, "infinity");
    if (!length) {
      length = lua_number_word(at, "inf");
    }
    if (length) {
      *out = negative ? -INFINITY : INFINITY;
      return at + length;
    }
    if (lua_number_word(at, "nan")) {
      at += 3;
      if (*at == '(') {
        const char *close = at + 1;
        while (lua_number_digit(*close, 0) ||
               ((*close | 32) >= 'a' && (*close | 32) <= 'z') || *close == '_') {
          close++;
        }
        if (*close == ')') {
          at = close + 1;
        }
      }

      /* The C library's quiet NaN has a clear sign bit; NAN in some C
         headers is 0.0/0.0, which x86 produces with the sign set. */
      union {
        uint64_t bits;
        double value;
      } nan = {UINT64_C(0x7ff8000000000000)};

      *out = negative ? -nan.value : nan.value;
      return at;
    }
    return text;
  }
  if (hex) {
    at += 2;
  }
  size_t count = 0;
  int64_t fraction = 0;
  for (; lua_number_digit(*at, hex); at++) {
    digits[count++] = *at;
  }
  if (*at == '.') {
    for (at++; lua_number_digit(*at, hex); at++) {
      digits[count++] = *at;
      fraction++;
    }
  }
  /* The exponent counts only when at least one digit follows its marker. */
  int64_t exponent = 0;
  if ((*at | 32) == (hex ? 'p' : 'e')) {
    const char *look = at + 1;
    int sign = *look == '-' ? -1 : 1;
    if (*look == '+' || *look == '-') {
      look++;
    }
    if (lua_number_digit(*look, 0)) {
      for (; lua_number_digit(*look, 0); look++) {
        if (exponent < 1000000000) {
          exponent = exponent * 10 + (*look - '0');
        }
      }
      exponent *= sign;
      at = look;
    }
  }
  double magnitude;
  if (hex) {
    magnitude = ziran_radix_scaled(digits, count, 4, exponent - 4 * fraction);
  } else if (!lua_number_exact(digits, count, exponent - fraction, &magnitude)) {
    magnitude = ziran_decimal(digits, count, exponent - fraction);
  }
  *out = negative ? -magnitude : magnitude;
  return at;
}

/* Lua's string-to-number conversion (luaO_str2d over the C library strtod):
 * optional surrounding whitespace around one complete strtod number in the
 * C locale, plus LuaJIT's 0b binary integers. The string arrives as C text
 * in one bulk copy, so a NUL byte ends it as Lua 5.1 reads C strings, and
 * any byte outside ASCII ends the number. Unsigned decimal integers of at
 * most fifteen digits take a direct exact path. */
static int lua_string_number(zx_value value, double *out) {
  char *text = zxv_utf8(value);
  if (!text) {
    fail("not enough memory", "", "", "");
    return 0;
  }
  size_t length = 0;
  uint64_t integer = 0;
  for (; text[length] >= '0' && text[length] <= '9'; length++) {
    integer = integer * 10 + (uint64_t)(text[length] - '0');
  }
  if (length && length <= 15 && !text[length]) {
    free(text);
    *out = (double)integer;
    return 1;
  }
  if (lua_number_simple(text, out)) {
    free(text);
    return 1;
  }
  length += strlen(text + length);
  char small[201];
  char *digits = length < sizeof small ? small : malloc(length + 1);
  if (!digits) {
    free(text);
    fail("not enough memory", "", "", "");
    return 0;
  }
  const char *start = text;
  while (lua_number_space(*start)) {
    start++;
  }
  double number = 0.0;
  const char *end = lua_number_scan(start, digits, &number);
  int ok = end != start;
  while (lua_number_space(*end)) {
    end++;
  }
  ok = ok && !*end;
  if (digits != small) {
    free(digits);
  }
  free(text);
  if (ok) {
    *out = number;
  }
  return ok;
}

/* Lua's number formatting is linked once across all library families. */
static unsigned format_number(double number, char *out) {
  zx_value text =
      zxv_call1(zx_import("./number_format.c", "format"), zxv_number(number));
  return copy_chars(text, out, 40);
}

/* Value helpers -----------------------------------------------------------*/

/* Only pass local values. The key expression must have no side effects. */
#define key_of(key) (is_kind(key, T_STRING) ? zxv_as_bytes(key) : (key))

static zx_value first(zx_value result) {
  if (zxv_is_pack(result)) {
    return zxv_length(result) ? zxv_get(result, zxv_number(0.0)) : undefined();
  }
  return result;
}

/* Argument lists ----------------------------------------------------------*/

/* Borrow the original argument array and its optional final result pack.
 * Both stay rooted in the caller until the last item has been consumed. One
 * number says how many arguments there are; it is negative, and one less, when
 * the last item of the array is a pack. */
typedef double List;

#define list_total(list) ((unsigned)((list) < 0.0 ? -(list) - 1.0 : (list)))

static List list_of(zx_value arguments) {
  double count = zxv_length(arguments);
  if (!(count > 0.0 && count <= 1000000.0)) {
    return 0.0;
  }
  zx_value last = zxv_get(arguments, zxv_number(count - 1.0));
  if ((int)zxv_value_type(last) == T_ARRAY && zxv_is_pack(last)) {
    double length = zxv_length(last);
    if (length >= 0.0 && length <= 1000000.0) {
      return -(count + length);
    }
  }
  return count;
}

static zx_value list_item(zx_value arguments, List list, unsigned index) {
  double at = (double)index;
  if (list < 0.0) {
    double fixed = zxv_length(arguments) - 1.0;
    if (at >= fixed) {
      arguments = zxv_get(arguments, zxv_number(fixed));
      at -= fixed;
    }
  }
  zx_value item = zxv_get(arguments, zxv_number(at));
  return (int)zxv_value_type(item) == T_NULL ? undefined() : item;
}

#endif
