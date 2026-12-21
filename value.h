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
                                            : (int)zxv_value_type(value) == (type))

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

/*%.14g number formatting ---------------------------------------------------*/

/* Formats like C's "%.14g": fourteen significant digits, %e style when the
 * decimal exponent falls outside [-4, 14), trailing zeros removed, with
 * "nan", "inf" and signed zero. Guests cannot call snprintf, so digits
 * come exactly from the binary mantissa scaled in base-1e9 limbs. */
static unsigned format_number(double number, char *out) {
  union {
    double d;
    uint64_t u;
  } bits;

  bits.d = number;
  int negative = (int)(bits.u >> 63);
  if (number != number) {
    const char *text = negative ? "-nan" : "nan";
    unsigned length = 0;
    for (; text[length]; length++) {
      out[length] = text[length];
    }
    out[length] = 0;
    return length;
  }
  if (number != 0.0 && number * 2.0 == number) {
    const char *text = negative ? "-inf" : "inf";
    unsigned length = 0;
    for (; text[length]; length++) {
      out[length] = text[length];
    }
    out[length] = 0;
    return length;
  }
  if (number == 0.0) {
    out[0] = negative ? '-' : '0';
    out[1] = negative ? '0' : 0;
    out[2] = 0;
    return negative ? 2 : 1;
  }
  /* Exact fast path for integral values under 1e14: %.14g prints plain
     digits there, and such doubles hold the integer exactly, so the limb
     and 5^-exponent loops can be skipped for the common small-integer
     pieces of concatenation and tostring. */
  double integral = negative ? -number : number;
  if (integral < 1e14 && integral == floor(integral)) {
    uint64_t value = (uint64_t)integral;
    char reversed[24];
    unsigned n = 0;
    do {
      reversed[n++] = (char)('0' + (unsigned)(value % 10u));
      value /= 10u;
    } while (value);
    unsigned written = 0;
    if (negative) {
      out[written++] = '-';
    }
    while (n) {
      out[written++] = reversed[--n];
    }
    out[written] = 0;
    return written;
  }
  /* Exact form mantissa * 2^exponent. Halving and doubling are exact. */
  double scaled = negative ? -number : number;
  int exponent = 0;
  while (scaled >= 9007199254740992.0) {
    scaled *= 0.5;
    exponent++;
  }
  while (scaled < 4503599627370496.0) {
    scaled += scaled;
    exponent--;
  }
  uint64_t mantissa = (uint64_t)scaled;
  /* Decimal limbs, least significant first, nine digits each. */
  uint32_t limbs[96];
  unsigned count = 0;
  while (mantissa) {
    limbs[count++] = (uint32_t)(mantissa % 1000000000u);
    mantissa /= 1000000000u;
  }
  if (!count) {
    limbs[count++] = 0;
  }
  unsigned scale = 0;
  for (int step = 0; step < exponent; step++) {
    uint32_t carry = 0;
    for (unsigned j = 0; j < count; j++) {
      /* A limb reaches 999,999,999, so the product exceeds 32 bits. */
      uint64_t value = (uint64_t)limbs[j] * 2u + carry;
      limbs[j] = (uint32_t)(value % 1000000000u);
      carry = (uint32_t)(value / 1000000000u);
    }
    if (carry) {
      limbs[count++] = carry;
    }
  }
  for (int step = 0; step < -exponent; step++) {
    uint32_t carry = 0;
    for (unsigned j = 0; j < count; j++) {
      uint64_t value = (uint64_t)limbs[j] * 5u + carry;
      limbs[j] = (uint32_t)(value % 1000000000u);
      carry = (uint32_t)(value / 1000000000u);
    }
    if (carry) {
      limbs[count++] = carry;
    }
  }
  scale = exponent < 0 ? (unsigned)-exponent : 0;
  char digits[800];
  unsigned total = 0;
  {
    uint32_t top = limbs[count - 1];
    char reversed[10];
    unsigned n = 0;
    do {
      reversed[n++] = (char)('0' + top % 10u);
      top /= 10u;
    } while (top);
    while (n) {
      digits[total++] = reversed[--n];
    }
  }
  for (unsigned j = count - 1; j-- > 0;) {
    uint32_t limb = limbs[j];
    for (int k = 8; k >= 0; k--) {
      digits[total + (unsigned)k] = (char)('0' + limb % 10u);
      limb /= 10u;
    }
    total += 9;
  }
  /* Decimal exponent of the leading digit. */
  long point = (long)total - (long)scale;
  /* Round to fourteen digits, ties to even. */
  unsigned keep = total < 14 ? total : 14;
  int round_up = 0;
  if (total > keep) {
    char next = digits[keep];
    int sticky = 0;
    for (unsigned j = keep + 1; j < total; j++) {
      sticky |= digits[j] != '0';
    }
    round_up = next > '5' || (next == '5' && (sticky || (digits[keep - 1] & 1)));
  }
  if (round_up) {
    unsigned j = keep;
    int carry = 1;
    while (j && carry) {
      j--;
      if (digits[j] == '9') {
        digits[j] = '0';
      } else {
        digits[j]++;
        carry = 0;
      }
    }
    if (carry) {
      digits[0] = '1';
      for (unsigned t = 1; t < keep; t++) {
        digits[t] = '0';
      }
      point++;
    }
  }
  unsigned at = 0;
  if (negative) {
    out[at++] = '-';
  }
  if (point - 1 < -4 || point - 1 >= 14) {
    out[at++] = digits[0];
    unsigned last = keep;
    while (last > 1 && digits[last - 1] == '0') {
      last--;
    }
    if (last > 1) {
      out[at++] = '.';
      for (unsigned j = 1; j < last; j++) {
        out[at++] = digits[j];
      }
    }
    long value = point - 1;
    out[at++] = 'e';
    out[at++] = value < 0 ? '-' : '+';
    if (value < 0) {
      value = -value;
    }
    char exponent_text[12];
    unsigned n = 0;
    do {
      exponent_text[n++] = (char)('0' + (int)(value % 10));
      value /= 10;
    } while (value);
    while (n < 2) {
      exponent_text[n++] = '0';
    }
    while (n) {
      out[at++] = exponent_text[--n];
    }
  } else if (point >= 1) {
    long whole = point;
    for (unsigned j = 0; j < keep && (long)j < whole; j++) {
      out[at++] = digits[j];
    }
    unsigned last = keep;
    while (last > (unsigned)whole && digits[last - 1] == '0') {
      last--;
    }
    if (last > (unsigned)whole) {
      out[at++] = '.';
      for (unsigned j = (unsigned)whole; j < last; j++) {
        out[at++] = digits[j];
      }
    }
  } else {
    out[at++] = '0';
    out[at++] = '.';
    for (long zeros = -point; zeros > 0; zeros--) {
      out[at++] = '0';
    }
    unsigned last = keep;
    while (last > 1 && digits[last - 1] == '0') {
      last--;
    }
    for (unsigned j = 0; j < last; j++) {
      out[at++] = digits[j];
    }
  }
  out[at] = 0;
  return at;
}

/* Value helpers -----------------------------------------------------------*/

/* Only pass local values. The key expression must have no side effects. */
#define key_of(key) (is_kind(key, T_STRING) ? zxv_as_bytes(key) : (key))

static zx_value first(zx_value result) {
  if (is_kind(result, T_ARRAY) && zxv_is_pack(result)) {
    return zxv_length(result) ? zxv_get(result, zxv_number(0.0)) : undefined();
  }
  return result;
}

/* Argument lists ----------------------------------------------------------*/

/* Borrow the original argument array and its optional final result pack.
 * Both stay rooted in the caller until the last item has been consumed. */
typedef struct {
  unsigned fixed;
  unsigned total;
} List;

static List list_of(zx_value arguments) {
  List list = {0, 0};
  double count = zxv_length(arguments);
  if (!(count >= 0.0) || count > 1000000.0) {
    return list;
  }
  list.fixed = list.total = (unsigned)count;
  if (list.fixed) {
    zx_value last = zxv_get(arguments, zxv_number(count - 1.0));
    if (is_kind(last, T_ARRAY) && zxv_is_pack(last)) {
      double length = zxv_length(last);
      if (length >= 0.0 && length <= 1000000.0) {
        list.fixed--;
        list.total = list.fixed + (unsigned)length;
      }
    }
  }
  return list;
}

static zx_value list_item(zx_value arguments, unsigned fixed, unsigned index) {
  if (index >= fixed) {
    arguments = zxv_get(arguments, zxv_number((double)fixed));
    index -= fixed;
  }
  zx_value item = zxv_get(arguments, zxv_number((double)index));
  return is_kind(item, T_NULL) ? undefined() : item;
}

#endif
