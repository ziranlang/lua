/* Shared ziran/lua value helpers: engine type numbers, error throwing,
 * Lua type names, string-to-number conversion, %.14g formatting and
 * argument lists. The semantics module and every standard library family
 * include this header, so each compiled module carries the same rules. */
#ifndef ZIRAN_LUA_VALUE_H
#define ZIRAN_LUA_VALUE_H
#include <stdint.h>
#include <zx.h>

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

/* The helpers cross a full image-function protocol per call (argument
 * packing, polling, boxing), which dominates compiled self-time: the game
 * passes through them ~76M times per run. Each expands to one value
 * intrinsic per expansion; every call site passes side-effect-free values. */
#define type_of(value) ((int)zxv_value_type(value))
#define undefined() zxv_undefined()
#define is_nothing(value) (zxv_value_type(value) == T_VOID)
#define is_kind(value, type) ((int)zxv_value_type(value) == (type))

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
    return buffer;
  default:
    return "value";
  }
}

/*strtod-equivalent decimal conversion -------------------------------------*/

/* Exact decimal powers of ten as doubles: 1e0 through 1e18, each exactly
 * representable and small enough for exact 64-bit scaling. */
static const double decimal_powers[19] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,
                                          1e7,  1e8,  1e9,  1e10, 1e11, 1e12, 1e13,
                                          1e14, 1e15, 1e16, 1e17, 1e18};

/* Correctly rounds a decimal of at most nineteen significant digits,
 * times a power of ten, to the nearest double. Small exponents scale the
 * 64-bit mantissa exactly and round once. Large exponents scale the
 * already-rounded mantissa through exact power-of-ten doubles, which
 * saturates past the double range as the C library conversion does. */
static double decimal_to_double(uint64_t mantissa, int exponent) {
  if (!mantissa) {
    return 0.0;
  }
  uint64_t scaled = mantissa;
  while (exponent > 0) {
    int step = exponent > 18 ? 18 : exponent;
    uint64_t factor = (uint64_t)decimal_powers[step];
    if (scaled > UINT64_MAX / factor) {
      break;
    }
    scaled *= factor;
    exponent -= step;
  }
  double value = (double)scaled;
  while (exponent > 0) {
    int step = exponent > 18 ? 18 : exponent;
    value *= decimal_powers[step];
    exponent -= step;
  }
  while (exponent < 0) {
    int step = exponent < -18 ? 18 : -exponent;
    value /= decimal_powers[step];
    exponent += step;
  }
  return value;
}

/* Lua tonumber on engine semantics: numbers pass; strings of at most 200
 * units of ASCII text parse as plain decimal integers of at most fifteen
 * digits, hex integers with libc saturation and sign handling, or decimal
 * fractions and exponents through a correctly rounded conversion. */
static int lua_string_number(zx_value value, double *out) {
  double length_value = zxv_length(value);
  if (!(length_value >= 0.0) || length_value > 200.0) {
    return 0;
  }
  unsigned length = (unsigned)length_value;
  char text[201];
  for (unsigned i = 0; i < length; i++) {
    double unit = zxv_char_code(value, (double)i);
    if (!(unit >= 1.0 && unit <= 127.0)) {
      return 0;
    }
    text[i] = (char)unit;
  }
  text[length] = 0;
  /* Unsigned decimal integers of at most fifteen digits are exact. */
  if (length && length <= 15) {
    uint64_t integer = 0;
    unsigned i = 0;
    for (; i < length; i++) {
      unsigned digit = (unsigned)text[i] - '0';
      if (digit > 9) {
        break;
      }
      integer = integer * 10 + digit;
    }
    if (i == length) {
      *out = (double)integer;
      return 1;
    }
  }
  const char *start = text;
  while (*start == ' ' || (*start >= '\t' && *start <= '\r')) {
    start++;
  }
  const char *digits = start + (*start == '-' || *start == '+');
  int negative = *start == '-';
  double number = 0.0;
  const char *end = text;
  if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
    /* The C library conversion in base 16: its own whitespace and sign,
     * one nested 0x prefix, saturation while consuming every hex digit. */
    const char *hex = digits + 2;
    while (*hex == ' ' || (*hex >= '\t' && *hex <= '\r')) {
      hex++;
    }
    int flip = *hex == '-';
    if (*hex == '+' || *hex == '-') {
      hex++;
    }
    if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
      hex += 2;
    }
    uint64_t integer = 0;
    int saturated = 0;
    for (; (*hex >= '0' && *hex <= '9') || ((*hex | 32) >= 'a' && (*hex | 32) <= 'f');
         hex++) {
      unsigned digit =
          *hex <= '9' ? (unsigned)(*hex - '0') : (unsigned)((*hex | 32) - 'a' + 10);
      if (integer > (UINT64_MAX - digit) / 16) {
        saturated = 1;
      } else {
        integer = integer * 16 + digit;
      }
    }
    if (hex == digits + 2) {
      return 0;
    }
    if (saturated) {
      integer = UINT64_MAX;
    }
    if (flip) {
      integer = ~integer + 1;
    }
    number = (double)integer;
    if (negative) {
      number = -number;
    }
    end = hex;
  } else {
    if (!((*digits >= '0' && *digits <= '9') || *digits == '.')) {
      return 0;
    }
    /* Decimal digits with an optional fraction and exponent. The mantissa
       keeps nineteen significant digits; later digits round half up into
       the nineteenth, which keeps every double round trip exact. */
    const char *at = digits;
    uint64_t mantissa = 0;
    unsigned kept = 0;
    int sticky = 0, exponent = 0;
    for (; *at >= '0' && *at <= '9'; at++) {
      unsigned digit = (unsigned)(*at - '0');
      if (mantissa || digit) {
        if (kept < 19) {
          mantissa = mantissa * 10 + digit;
          kept++;
        } else {
          sticky |= digit != 0;
          exponent++;
        }
      }
    }
    if (*at == '.') {
      at++;
      for (; *at >= '0' && *at <= '9'; at++) {
        unsigned digit = (unsigned)(*at - '0');
        if (mantissa || digit) {
          if (kept < 19) {
            mantissa = mantissa * 10 + digit;
            kept++;
            exponent--;
          } else {
            sticky |= digit != 0;
          }
        } else {
          exponent--;
        }
      }
    }
    /* A zero mantissa is valid when there was at least one digit. */
    if (!kept && at == digits + 1 && *digits == '.') {
      return 0;
    }
    if (sticky) {
      mantissa++;
      if (mantissa == 10000000000000000000ULL) {
        mantissa /= 10;
        exponent++;
      }
    }
    if (*at == 'e' || *at == 'E') {
      const char *look = at + 1;
      int exponent_sign = 1;
      if (*look == '+' || *look == '-') {
        exponent_sign = *look == '-' ? -1 : 1;
        look++;
      }
      if (*look >= '0' && *look <= '9') {
        long extra = 0;
        for (; *look >= '0' && *look <= '9'; look++) {
          if (extra < 100000) {
            extra = extra * 10 + (*look - '0');
          }
        }
        exponent += exponent_sign * (int)extra;
        at = look;
      }
    }
    end = at;
    number = decimal_to_double(mantissa, exponent);
    if (negative) {
      number = -number;
    }
  }
  while (*end == ' ' || (*end >= '\t' && *end <= '\r')) {
    end++;
  }
  if (*end) {
    return 0;
  }
  *out = number;
  return 1;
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
    out[0] = negative ? '-' : 0;
    out[1] = 'n';
    out[2] = 'a';
    out[3] = 'n';
    out[4] = 0;
    return negative ? 4 : 3;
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
