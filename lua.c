/* Lua language semantics as portable entries over the neutral value
 * machinery: the compiler lowers every Lua operation to a call into this
 * module, so the instruction set carries no Lua-specific instructions.
 * Engine primitives (zxv_table_*, packs, byte strings, metatable storage,
 * tail requests and call inspection) supply raw value access; everything
 * language-shaped lives here. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zx.h>
#include "../math/random.h"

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

static unsigned strlen_like(const char *text) {
  unsigned length = 0;
  while (text[length]) {
    length++;
  }
  return length;
}

static unsigned copy_chars(zx_value text, char *out, unsigned capacity);

/* Promises are userdata carrying the engine's Promise class, not a separate
 * public value kind. Language dispatch must recognize that representation. */
static int is_promise(zx_value value) {
  if (type_of(value) != T_USERDATA) {
    return 0;
  }
  char class_name[8];
  copy_chars(zxv_userdata_class(value), class_name, sizeof class_name);
  return strcmp(class_name, "Promise") == 0;
}

static zx_value index_value(zx_value object, zx_value key);
static zx_value index_entry(zx_value object, zx_value key, zx_value name);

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

/* "local 't' (a table value)" for named expressions, "a table value"
 * otherwise; names arrive as text arguments, empty when the instruction
 * carried none. */
static void describe(zx_value name, zx_value value, char *out) {
  char type_buffer[64];
  const char *kind = type_name(value, type_buffer);
  unsigned at = 0;
  if (type_of(name) != T_STRING || zxv_length(name) == 0.0) {
    out[at++] = 'a';
    out[at++] = ' ';
    for (unsigned i = 0; kind[i] && at < 250; i++) {
      out[at++] = kind[i];
    }
    out[at++] = ' ';
    out[at++] = 'v';
    out[at++] = 'a';
    out[at++] = 'l';
    out[at++] = 'u';
    out[at++] = 'e';
  } else {
    at = copy_chars(name, out, 200);
    out[at++] = ' ';
    out[at++] = '(';
    out[at++] = 'a';
    out[at++] = ' ';
    for (unsigned i = 0; kind[i] && at < 250; i++) {
      out[at++] = kind[i];
    }
    out[at++] = ' ';
    out[at++] = 'v';
    out[at++] = 'a';
    out[at++] = 'l';
    out[at++] = 'u';
    out[at++] = 'e';
    out[at++] = ')';
  }
  out[at] = 0;
}

static zx_value test_entry(zx_value value) {
  int type = type_of(value);
  return zxv_boolean(!(type == T_VOID || type == T_NULL ||
                       (type == T_BOOLEAN && zxv_as_number(value) == 0.0)));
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

static zx_value metamethod(zx_value value, const char *event) {
  zx_value metatable = zxv_value_meta(value);
  if (!is_kind(metatable, T_TABLE)) {
    return undefined();
  }
  return zxv_table_get(metatable, zxv_string(event));
}

static int sequence_of(zx_value value, double *length) {
  zx_value count = zxv_sequence_length(value);
  if (!is_kind(count, T_NUMBER)) {
    return 0;
  }
  *length = zxv_as_number(count);
  return 1;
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

/* Calls -------------------------------------------------------------------*/

/* ZX parameters typed as arrays or records receive a copy of a Lua table:
 * its sequence 1..#t as a zero-based array, or its string keys. */
static zx_value table_array(zx_value table) {
  double count = zxv_table_length(table);
  unsigned length = count > 0.0 ? (unsigned)count : 0;
  zx_value *items = malloc((length ? length : 1) * sizeof *items);
  for (unsigned i = 0; i < length; i++) {
    items[i] = zxv_as_text(zxv_table_get(table, zxv_number((double)i + 1.0)));
  }
  zx_value array = zxv_array_from(items, length);
  free(items);
  return array;
}

static zx_value table_record(zx_value table) {
  zx_value record = zxv_object();
  zx_value key = undefined();
  for (;;) {
    zx_value entry = zxv_table_entry(table, key);
    if (is_nothing(entry)) {
      return record;
    }
    key = zxv_get(entry, zxv_number(0.0));
    if (is_kind(key, T_STRING)) {
      zxv_set(record, zxv_as_text(key), zxv_as_text(zxv_get(entry, zxv_number(1.0))));
    }
  }
}

/* The body of a call: callable checks through __call chains, declared
 * parameter conversions, then the dispatch. Receiver dispatch follows the
 * ZX convention for host functions and keeps self as the first argument
 * for closures. Takes ownership of the caller's mutable argument buffer
 * and returns the raw result, packs included. */
static zx_value call(zx_value fn, zx_value *items, unsigned count, int receiver) {
  for (int depth = 0; !is_kind(fn, T_FUNCTION); depth++) {
    zx_value handler = metamethod(fn, "__call");
    if (is_nothing(handler) || depth > 100) {
      free(items);
      char what[256];
      describe(undefined(), fn, what);
      return fail("attempt to call ", what, "", "");
    }
    zx_value *shifted = malloc((count + 1) * sizeof *shifted);
    shifted[0] = fn;
    for (unsigned i = 0; i < count; i++) {
      shifted[i + 1] = items[i];
    }
    free(items);
    items = shifted;
    count++;
    fn = handler;
  }
  if (zxv_is_closure(fn)) {
    /* Only declared parameters request conversions. Argument packs, dynamic
     * values and any extra arguments retain their original representation. */
    for (unsigned i = 0; i < count; i++) {
      double parameter = zxv_parameter_type(fn, zxv_number((double)i));
      if (parameter < 0.0) {
        break;
      }
      if (parameter == 3.0 /* ZX_STRING */) {
        items[i] = zxv_as_text(items[i]);
      } else if (is_kind(items[i], T_TABLE)) {
        if (parameter == 4.0 /* ZX_ARRAY */) {
          items[i] = table_array(items[i]);
        } else if (parameter == 5.0 /* ZX_OBJECT */) {
          items[i] = table_record(items[i]);
        }
      }
    }
  }
  if (receiver && !zxv_is_closure(fn)) {
    /* Natives take the receiver through the explicit receiver primitive:
     * the runtime hands it to the callee as the first argument and argument
     * checks report it as self. Closures read self as a plain parameter. */
    zx_value self = items[0];
    zx_value rest = zxv_array_from(count ? items + 1 : items, count ? count - 1 : 0);
    free(items);
    return zxv_call_receiver(fn, self, rest);
  }
  zx_value arguments = zxv_array_from(items, count);
  free(items);
  return zxv_invoke_values(fn, arguments);
}

static zx_value call_indirect(zx_value arguments, int keep, int tail) {
  List list = list_of(arguments);
  if (list.total < 1) {
    return fail("attempt to call a ", "value", "", "");
  }
  zx_value fn = list_item(arguments, list.fixed, 0);
  /* Check a named call before the tail request leaves the source line. */
  if (tail && !is_kind(fn, T_FUNCTION)) {
    zx_value name = list.total > 1 ? list_item(arguments, list.fixed, 1) : undefined();
    zx_value handler = metamethod(fn, "__call");
    if (!is_nothing(handler)) {
      /* Callable through a metamethod: perform the call below. */
    } else if (!is_nothing(name) && zxv_length(name) != 0.0) {
      char what[256];
      describe(name, fn, what);
      return fail("attempt to call ", what, "", "");
    }
  }
  unsigned count = list.total > 2 ? list.total - 2 : 0;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list.fixed, i + 2);
  }
  zx_value result;
  if (tail && is_kind(fn, T_FUNCTION) && !zxv_is_closure(fn)) {
    /* Lua keeps the caller's frame when the callee is a C function. */
    result = call(fn, items, count, 0);
    return result;
  }
  result = call(fn, items, count, 0);
  return keep ? result : first(result);
}

/* Bind the result policy once. The callback can then handle the call without
 * an extra forwarding frame. Tail requests also preserve all results. */
enum { CALL_FIRST, CALL_ALL, CALL_TAIL };

/* The entries receive [fn, name_text, arguments...]. A short direct call
 * can read its fixed arguments from that array. Only the last expression
 * can expand to multiple values. Keep coercion and __call in call_indirect. */
static zx_value call_entry(zx_value mode, zx_value arguments) {
  int policy = (int)zxv_as_number(mode);
  int keep = policy != CALL_FIRST;
  int tail = policy == CALL_TAIL;
  double length = zxv_length(arguments);
  if (!(length >= 2.0 && length <= 6.0)) {
    return call_indirect(arguments, keep, tail);
  }
  zx_value fn = zxv_get(arguments, zxv_number(0));
  if (!is_kind(fn, T_FUNCTION)) {
    return call_indirect(arguments, keep, tail);
  }
  unsigned fixed = (unsigned)length - 2;
  unsigned count = fixed;
  zx_value pack = undefined();
  if (fixed) {
    zx_value last = zxv_get(arguments, zxv_number(length - 1.0));
    if (is_kind(last, T_ARRAY) && zxv_is_pack(last)) {
      double extra = zxv_length(last);
      if (!(extra >= 0.0 && extra <= 3.0)) {
        return call_indirect(arguments, keep, tail);
      }
      pack = last;
      fixed--;
      count = fixed + (unsigned)extra;
    }
  }
  if (count > 3 ||
      (count && zxv_is_closure(fn) && zxv_parameter_type(fn, zxv_number(0)) >= 0.0)) {
    return call_indirect(arguments, keep, tail);
  }
  zx_value result;
  if (count == 0) {
    result = zxv_call0(fn);
  } else {
    zx_value a =
        fixed ? zxv_get(arguments, zxv_number(2)) : zxv_get(pack, zxv_number(0));
    if (is_kind(a, T_NULL)) {
      a = undefined();
    }
    if (count == 1) {
      result = zxv_call1(fn, a);
    } else {
      zx_value b = fixed > 1 ? zxv_get(arguments, zxv_number(3))
                             : zxv_get(pack, zxv_number(1 - fixed));
      if (is_kind(b, T_NULL)) {
        b = undefined();
      }
      if (count == 2) {
        result = zxv_call2(fn, a, b);
      } else {
        zx_value c = fixed > 2 ? zxv_get(arguments, zxv_number(4))
                               : zxv_get(pack, zxv_number(2 - fixed));
        if (is_kind(c, T_NULL)) {
          c = undefined();
        }
        result = zxv_call3(fn, a, b, c);
      }
    }
  }
  return keep || !is_kind(result, T_ARRAY) ? result : first(result);
}

/* Builds the tail request [fn, arguments...] that the runner follows to
 * replace the calling frame. The entry's name text rides at index one and
 * is not an argument. */
static zx_value tail_body(zx_value arguments) {
  List list = list_of(arguments);
  if (list.total < 1) {
    return fail("attempt to call a ", "value", "", "");
  }
  zx_value fn = list_item(arguments, list.fixed, 0);
  unsigned count = list.total > 2 ? list.total - 2 : 0;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list.fixed, i + 2);
  }
  zx_value span = zxv_array_from(items, count);
  free(items);
  return zxv_tail_request(fn, span);
}

static zx_value tail_entry(zx_value context, zx_value arguments) {
  (void)context;
  zx_value fn = zxv_get(arguments, zxv_number(0.0));
  /* C functions keep the caller's frame, and an invalid named call is
   * reported while its caller still owns the source line. */
  if (is_kind(fn, T_FUNCTION) && !zxv_is_closure(fn)) {
    return call_entry(zxv_number(CALL_TAIL), arguments);
  }
  if (!is_kind(fn, T_FUNCTION)) {
    zx_value name = zxv_get(arguments, zxv_number(1.0));
    if (!is_nothing(name) && zxv_length(name) != 0.0 &&
        is_nothing(metamethod(fn, "__call"))) {
      return call_entry(zxv_number(CALL_TAIL), arguments);
    }
  }
  return tail_body(arguments);
}

/* Method entries receive [object, name_text, arguments...]. The method is
 * looked up on the object; self leads the argument list. */
static zx_value method_entry(zx_value mode, zx_value arguments) {
  int policy = (int)zxv_as_number(mode);
  int keep = policy != CALL_FIRST;
  int tail = policy == CALL_TAIL;
  List list = list_of(arguments);
  if (list.total < 2) {
    return fail("attempt to call a ", "value", "", "");
  }
  zx_value object = list_item(arguments, list.fixed, 0);
  zx_value name = list_item(arguments, list.fixed, 1);
  zx_value fn = index_value(object, name);
  if (is_nothing(fn)) {
    char text[200];
    copy_chars(name, text, sizeof text);
    return fail("attempt to call method '", text, "' (a nil", " value)");
  }
  unsigned count = list.total > 2 ? list.total - 2 : 0;
  zx_value *items = malloc((count + 1) * sizeof *items);
  items[0] = object;
  for (unsigned i = 0; i < count; i++) {
    items[i + 1] = list_item(arguments, list.fixed, i + 2);
  }
  count++;
  zx_value result;
  if (tail && is_kind(fn, T_FUNCTION) && !zxv_is_closure(fn)) {
    result = call(fn, items, count, 1);
    return result;
  }
  if (tail) {
    if (!is_kind(fn, T_FUNCTION) && is_nothing(metamethod(fn, "__call"))) {
      char what[256];
      describe(name, fn, what);
      free(items);
      return fail("attempt to call ", what, "", "");
    }
    /* tail_request prepends fn. The first argument must still be self. */
    zx_value span = zxv_array_from(items, count);
    free(items);
    return zxv_tail_request(fn, span);
  }
  result = call(fn, items, count, 1);
  return keep ? result : first(result);
}

/* Indexing ----------------------------------------------------------------*/

static zx_value sequence_item(zx_value object, zx_value key, double length) {
  double number = zxv_as_number(key);
  if (!is_kind(key, T_NUMBER) || floor(number) != number || number < 1.0 ||
      number > length) {
    return undefined();
  }
  return zxv_get(object, zxv_number(number - 1.0));
}

/* ZX prototype methods use a receiver, so indexing a promise wraps each
 * function-typed member for Lua calls. */
static zx_value promise_method(zx_value method, zx_value arguments) {
  double count = zxv_length(arguments);
  unsigned length = count > 0.0 ? (unsigned)count : 0;
  zx_value receiver = length ? zxv_get(arguments, zxv_number(0.0)) : undefined();
  unsigned rest = length ? length - 1 : 0;
  zx_value *items = malloc((rest ? rest : 1) * sizeof *items);
  for (unsigned i = 0; i < rest; i++) {
    items[i] = zxv_get(arguments, zxv_number((double)i + 1.0));
  }
  if (zxv_is_closure(method)) {
    /* Lua colon semantics for a closure member: the receiver leads the
     * argument list; the neutral primitive keeps it separate instead. */
    zx_value *prepended = malloc((rest + 1) * sizeof *prepended);
    prepended[0] = receiver;
    for (unsigned i = 0; i < rest; i++) {
      prepended[i + 1] = items[i];
    }
    free(items);
    zx_value packed = zxv_array_from(prepended, rest + 1);
    free(prepended);
    return zxv_invoke_values(method, packed);
  }
  zx_value span = zxv_array_from(items, rest);
  free(items);
  return zxv_call_receiver(method, receiver, span);
}

static zx_value index_value(zx_value object, zx_value key) {
  return index_entry(object, key, undefined());
}

/* The full read path; the name text names the expression in errors. */
static zx_value index_entry(zx_value object, zx_value key, zx_value name) {
  /* Portable constructors may carry explicit static fields. Ordinary
   * functions expose none of the synthesized JavaScript members. */
  if (is_kind(object, T_FUNCTION) && is_kind(key, T_STRING)) {
    zx_value field = zxv_function_field(object, key);
    if (!is_nothing(field)) {
      return field;
    }
  }
  for (int loop = 0; loop < 100; loop++) {
    zx_value handler = undefined();
    double length = 0.0;
    int type = type_of(object);
    if (type == T_TABLE) {
      zx_value value = zxv_table_get(object, key_of(key));
      if (!is_nothing(value)) {
        return value;
      }
      zx_value metatable = zxv_table_meta(object);
      if (!is_kind(metatable, T_TABLE)) {
        return value;
      }
      handler = zxv_table_get(metatable, zxv_string("__index"));
      if (is_nothing(handler)) {
        return value;
      }
    } else if (is_promise(object)) {
      zx_value method = zxv_get(object, zxv_as_text(key));
      return is_kind(method, T_FUNCTION) ? zxv_bind(promise_method, method) : method;
    } else if (sequence_of(object, &length)) {
      /* Named members (including a Buffer's own prototype) use normal ZX
       * lookup. Only numeric element access translates the index base. */
      if (is_kind(key, T_STRING)) {
        return zxv_get(object, zxv_as_text(key));
      }
      return sequence_item(object, key, length);
    } else if (type == T_OBJECT || (type == T_USERDATA && zxv_is_accessor(object))) {
      if (!is_kind(key, T_STRING)) {
        return undefined();
      }
      return zxv_get(object, zxv_as_text(key));
    } else if (type == T_USERDATA && !is_nothing(zxv_userdata_state(object))) {
      if (!is_kind(key, T_STRING)) {
        return undefined();
      }
      return zxv_get(zxv_userdata_state(object), zxv_as_text(key));
    } else {
      handler = metamethod(object, "__index");
      if (is_nothing(handler)) {
        char what[256];
        describe(name, object, what);
        return fail("attempt to index ", what, "", "");
      }
    }
    if (is_kind(handler, T_FUNCTION)) {
      return first(zxv_call2(handler, object, key));
    }
    object = handler;
  }
  return fail("loop in gettable", "", "", "");
}

static zx_value set_index_entry(zx_value object, zx_value key, zx_value value) {
  for (int loop = 0; loop < 100; loop++) {
    zx_value handler = undefined();
    double length = 0.0;
    int type = type_of(object);
    if (type == T_TABLE) {
      key = key_of(key);
      zx_value metatable = zxv_table_meta(object);
      if (!is_kind(metatable, T_TABLE) || !is_nothing(zxv_table_get(object, key))) {
        zxv_table_set(object, key, value);
        return undefined();
      }
      handler = zxv_table_get(metatable, zxv_string("__newindex"));
      if (is_nothing(handler)) {
        zxv_table_set(object, key, value);
        return undefined();
      }
    } else if (type == T_OBJECT || (type == T_USERDATA && zxv_is_accessor(object) &&
                                    !sequence_of(object, &length))) {
      if (!is_kind(key, T_STRING)) {
        char buffer[64];
        return fail("attempt to use a ", type_name(key, buffer), " key on a ZX record",
                    "");
      }
      zxv_set(object, zxv_as_text(key), value);
      return undefined();
    } else if (sequence_of(object, &length)) {
      if (type == T_USERDATA && is_kind(key, T_STRING)) {
        zxv_set(object, zxv_as_text(key), value);
        return undefined();
      }
      double number = zxv_as_number(key);
      if (!is_kind(key, T_NUMBER) || number != number || number - number != 0.0 ||
          floor(number) != number || number < 1.0) {
        return fail("ZX arrays take positive integer keys", "", "", "");
      }
      zxv_set(object, zxv_number(number - 1.0), value);
      return undefined();
    } else {
      handler = metamethod(object, "__newindex");
      if (is_nothing(handler)) {
        char what[256];
        describe(undefined(), object, what);
        return fail("attempt to index ", what, "", "");
      }
    }
    if (is_kind(handler, T_FUNCTION)) {
      zxv_call3(handler, object, key, value);
      return undefined();
    }
    object = handler;
  }
  return fail("loop in settable", "", "", "");
}

/* Arithmetic, comparison and concatenation --------------------------------*/

static const char *const arith_events[6] = {"__add", "__sub", "__mul",
                                            "__div", "__mod", "__pow"};

static zx_value parsed_operand(zx_value value) {
  double number;
  if (is_kind(value, T_STRING) && lua_string_number(value, &number)) {
    return zxv_number(number);
  }
  return undefined();
}

static zx_value arith_metamethod(unsigned op, zx_value a, zx_value b, zx_value name,
                                 zx_value operand) {
  if (op > 5) {
    return fail("invalid arithmetic operation", "", "", "");
  }
  const char *event = arith_events[op];
  zx_value handler = metamethod(a, event);
  if (is_nothing(handler)) {
    handler = metamethod(b, event);
  }
  if (is_nothing(handler)) {
    char what[256];
    describe(name, operand, what);
    return fail("attempt to perform arithmetic on ", what, "", "");
  }
  return first(zxv_call2(handler, a, b));
}

static zx_value arith_entry(zx_value op_value, zx_value a, zx_value b, zx_value name_a,
                            zx_value name_b) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  /* Keep the common numeric path in registers. Parsing a string needs an
   * addressable double, and a failed conversion must preserve both inputs. */
  zx_value left = is_kind(a, T_NUMBER) ? a : parsed_operand(a);
  if (is_nothing(left)) {
    return arith_metamethod(op, a, b, name_a, a);
  }
  zx_value right = is_kind(b, T_NUMBER) ? b : parsed_operand(b);
  if (is_nothing(right)) {
    return arith_metamethod(op, a, b, name_b, b);
  }
  double x = zxv_as_number(left), y = zxv_as_number(right);
  switch (op) {
  case 0:
    return zxv_number(x + y);
  case 1:
    return zxv_number(x - y);
  case 2:
    return zxv_number(x * y);
  case 3:
    return zxv_number(x / y);
  case 4:
    return zxv_number(x - floor(x / y) * y);
  case 5:
    return zxv_number(pow(x, y));
  default:
    return fail("invalid arithmetic operation", "", "", "");
  }
}

static zx_value unary_entry(zx_value op_value, zx_value a) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  if (op == 0 /* UNM */) {
    zx_value value = is_kind(a, T_NUMBER) ? a : parsed_operand(a);
    if (!is_nothing(value)) {
      return zxv_number(-zxv_as_number(value));
    }
    zx_value handler = metamethod(a, "__unm");
    if (is_nothing(handler)) {
      char what[256];
      describe(undefined(), a, what);
      return fail("attempt to perform arithmetic on ", what, "", "");
    }
    return first(zxv_call2(handler, a, a));
  }
  if (op == 1 /* NOT */) {
    return zxv_boolean(!zxv_as_number(test_entry(a)));
  }
  if (op == 2 /* LEN */) {
    if (is_kind(a, T_STRING)) {
      return zxv_number(zxv_length(zxv_as_bytes(a)));
    }
    if (is_kind(a, T_TABLE)) {
      return zxv_number(zxv_table_length(a));
    }
    double length;
    if (sequence_of(a, &length)) {
      return zxv_number(length);
    }
    zx_value handler = metamethod(a, "__len");
    if (!is_nothing(handler)) {
      return first(zxv_call2(handler, a, undefined()));
    }
    char buffer[64];
    return fail("attempt to get length of a ", type_name(a, buffer), " value", "");
  }
  return fail("invalid unary operation", "", "", "");
}

/* Byte order compare of two strings, normalized to bytes. Equal content
 * orders as zero. */
static int string_order(zx_value a, zx_value b) {
  a = zxv_as_bytes(a);
  b = zxv_as_bytes(b);
  if (zxv_same(a, b)) {
    return 0;
  }
  return zxv_less_equal(a, b) ? -1 : 1;
}

/* Lua equality under a strict tagged same-value primitive: every nothing is
 * nil, so null and undefined compare equal, while the primitive keeps its
 * distinctions for live values. */
static int lua_same(zx_value a, zx_value b) {
  if (is_nothing(a) || is_kind(a, T_NULL)) {
    return is_nothing(b) || is_kind(b, T_NULL);
  }
  return zxv_same(a, b);
}

static int equal_metamethod(zx_value a, zx_value b) {
  zx_value first_handler = metamethod(a, "__eq");
  zx_value second_handler = metamethod(b, "__eq");
  if (is_nothing(first_handler) || !zxv_same(first_handler, second_handler)) {
    return 0;
  }
  return (int)zxv_as_number(test_entry(first(zxv_call2(first_handler, a, b))));
}

static int less(zx_value a, zx_value b, int or_equal) {
  if (is_kind(a, T_STRING) && is_kind(b, T_STRING)) {
    int order = string_order(a, b);
    return or_equal ? order <= 0 : order < 0;
  }
  const char *event = or_equal ? "__le" : "__lt";
  zx_value handler = metamethod(a, event);
  if (is_nothing(handler)) {
    handler = metamethod(b, event);
  }
  if (!is_nothing(handler)) {
    return (int)zxv_as_number(test_entry(first(zxv_call2(handler, a, b))));
  }
  if (or_equal) {
    handler = metamethod(a, "__lt");
    if (is_nothing(handler)) {
      handler = metamethod(b, "__lt");
    }
    if (!is_nothing(handler)) {
      return !(int)zxv_as_number(test_entry(first(zxv_call2(handler, b, a))));
    }
  }
  char left[64], right[64];
  if (type_of(a) == type_of(b)) {
    fail("attempt to compare two ", type_name(a, left), " values", "");
  }
  fail("attempt to compare ", type_name(a, left), " with ", type_name(b, right));
  return 0;
}

static zx_value compare_entry(zx_value op_value, zx_value a, zx_value b) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  int type = type_of(a);
  if (type == T_NUMBER && is_kind(b, T_NUMBER)) {
    double x = zxv_as_number(a), y = zxv_as_number(b);
    switch (op) {
    case 0:
      return zxv_boolean(x == y);
    case 1:
      return zxv_boolean(x != y);
    case 2:
      return zxv_boolean(x < y);
    case 3:
      return zxv_boolean(x <= y);
    case 4:
      return zxv_boolean(x > y);
    case 5:
      return zxv_boolean(x >= y);
    }
  }
  if (op <= 1) {
    int equal;
    if (type == T_STRING && is_kind(b, T_STRING) &&
        zxv_is_bytes(a) != zxv_is_bytes(b)) {
      equal = !string_order(a, b);
    } else {
      equal = lua_same(a, b);
      if (!equal && (type == T_TABLE || type == T_USERDATA) && type == type_of(b)) {
        equal = equal_metamethod(a, b);
      }
    }
    return zxv_boolean(op == 0 ? equal : !equal);
  }
  switch (op) {
  case 2:
    return zxv_boolean(less(a, b, 0));
  case 3:
    return zxv_boolean(less(a, b, 1));
  case 4:
    return zxv_boolean(less(b, a, 0));
  case 5:
    return zxv_boolean(less(b, a, 1));
  default:
    return fail("invalid comparison", "", "", "");
  }
}

/* Concatenation -----------------------------------------------------------*/

static int concatenable(zx_value value) {
  int type = type_of(value);
  return type == T_STRING || type == T_NUMBER;
}

/* Builds the byte string for a maximal run of concatenable pieces with a
 * callback result in the last slot. */
static zx_value join(const zx_value *values, unsigned count, zx_value last) {
  char number_text[40];
  zx_value result = zxv_string("");
  for (unsigned i = 0; i < count; i++) {
    zx_value value = i + 1 == count ? last : values[i];
    zx_value part;
    if (is_kind(value, T_NUMBER)) {
      format_number(zxv_as_number(value), number_text);
      part = zxv_as_bytes(zxv_string(number_text));
    } else {
      part = zxv_as_bytes(value);
    }
    result = zxv_concat(result, part);
  }
  return result;
}

/* The entries receive the values as arguments; the last may be a pack. */
static zx_value concat_body(zx_value arguments) {
  List list = list_of(arguments);
  unsigned count = list.total;
  if (!count) {
    return zxv_as_bytes(zxv_string(""));
  }
  /* Copy into a contiguous span so runs can borrow neighbouring pieces. */
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list.fixed, i);
  }
  zx_value right = items[count - 1];
  unsigned at = count - 1;
  while (at > 0) {
    zx_value left = items[at - 1];
    if (concatenable(left) && concatenable(right)) {
      unsigned start = at - 1;
      while (start > 0 && concatenable(items[start - 1])) {
        start--;
      }
      right = join(items + start, at - start + 1, right);
      at = start;
      continue;
    }
    zx_value handler = metamethod(left, "__concat");
    if (is_nothing(handler)) {
      handler = metamethod(right, "__concat");
    }
    if (is_nothing(handler)) {
      char buffer[64];
      free(items);
      return fail("attempt to concatenate a ",
                  type_name(concatenable(left) ? right : left, buffer), " value", "");
    }
    right = first(zxv_call2(handler, left, right));
    at--;
  }
  free(items);
  return is_kind(right, T_NUMBER) ? join(&right, 1, right) : right;
}

static zx_value concat_entry(zx_value context, zx_value arguments) {
  (void)context;
  return concat_body(arguments);
}

/* Tables, value lists and literals ----------------------------------------*/

/* Receives [array_hint, positional..., key, value, ...]. Keyed fields are
 * stored first like Lua 5.1, so a positional field wins over [n]. */
static zx_value table_entry(zx_value context, zx_value arguments) {
  (void)context;
  double arguments_length = zxv_length(arguments);
  unsigned count = arguments_length > 0.0 ? (unsigned)arguments_length - 1 : 0;
  double hint =
      arguments_length > 0.0 ? zxv_as_number(zxv_get(arguments, zxv_number(0.0))) : 0.0;
  unsigned array = hint >= 0.0 && hint <= 1000000.0 ? (unsigned)hint : 0;
  if ((double)array > (double)count || (count - array) % 2) {
    return fail("invalid table constructor", "", "", "");
  }
  /* The positional span expands its last pack. */
  unsigned fixed = array, extra_length = 0;
  zx_value last = array ? zxv_get(arguments, zxv_number((double)array)) : undefined();
  if (array && zxv_is_pack(last)) {
    double pack = zxv_length(last);
    if (pack >= 0.0 && pack <= 1000000.0) {
      fixed = array - 1;
      extra_length = (unsigned)pack;
    }
  }
  unsigned total = fixed + extra_length;
  zx_value table = zxv_table_new(zxv_number((double)total),
                                 zxv_number((double)((count - array) / 2)));
  for (unsigned i = array; i < count; i += 2) {
    zx_value value = zxv_get(arguments, zxv_number((double)i + 2.0));
    if (!is_kind(value, T_VOID)) {
      zx_value key = zxv_get(arguments, zxv_number((double)i + 1.0));
      zxv_table_set(table, key_of(key), value);
    }
  }
  for (unsigned i = 0; i < total; i++) {
    zx_value item = i < fixed ? zxv_get(arguments, zxv_number((double)i + 1.0))
                              : zxv_get(last, zxv_number((double)(i - fixed)));
    zxv_table_set(table, zxv_number((double)i + 1.0),
                  is_kind(item, T_NULL) ? undefined() : item);
  }
  return table;
}

/* Receives the value list; returns it as a result pack. */
static zx_value values_entry(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  unsigned count = list.total;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list.fixed, i);
  }
  zx_value span = zxv_array_from(items, count);
  free(items);
  return zxv_pack(span);
}

/* Selects one result from a pack by the instruction's zero-based index. */
static zx_value select_entry(zx_value values, zx_value index_argument) {
  double index = zxv_as_number(index_argument);
  if (zxv_is_pack(values)) {
    double length = zxv_length(values);
    return index >= 0.0 && index < length ? zxv_get(values, zxv_number(index))
                                          : undefined();
  }
  return index != 0.0 ? undefined() : values;
}

/* The engine interns text and byte strings by content, so normalizing the
 * literal returns the shared heap and repeated evaluations stay stable. */
static zx_value literal_entry(zx_value text) {
  return zxv_as_literal_bytes(text);
}

/* The numeric for loop coerces its start, limit and step like tonumber and
 * names the offending part when one is not a number. */
static zx_value for_number(zx_value value, zx_value which_value) {
  double number;
  if (zxv_is_number(value)) {
    return zxv_number(zxv_as_number(value));
  }
  if (zxv_is_string(value) && lua_string_number(value, &number)) {
    return zxv_number(number);
  }
  double which = zxv_as_number(which_value);
  static const char *const names[3] = {"initial value", "limit", "step"};
  const char *name = names[which >= 0.0 && which < 3.0 ? (int)which : 0];
  return fail("'for' ", name, " must be", " a number");
}

/* Lua math library ----------------------------------------------------------*/

/* The math family is portable entries over libm and the shared-core PRNG;
 * Lua compatibility owns argument handling, defaults, errors and result
 * packs, carrying the exact semantics the native library had. */

static zx_value math_arg(zx_value arguments, List list, unsigned index) {
  return index < list.total ? list_item(arguments, list.fixed, index)
                            : undefined();
}

static int math_is_nil(zx_value value) {
  return is_nothing(value) || is_kind(value, T_NULL);
}

/* Appends text and returns the write position, truncating like the
 * engine's snprintf-sized message buffers. */
static unsigned math_write(char *out, unsigned at, unsigned capacity,
                           const char *text) {
  for (unsigned i = 0; text[i] && at < capacity - 1; i++) {
    out[at++] = text[i];
  }
  return at;
}

static unsigned math_write_number(char *out, unsigned at, unsigned capacity,
                                  long long value) {
  char digits[24];
  unsigned count = 0;
  unsigned long long magnitude =
      value < 0 ? (unsigned long long)(-(value + 1)) + 1 : (unsigned long long)value;
  do {
    digits[count++] = (char)('0' + (int)(magnitude % 10));
    magnitude /= 10;
  } while (magnitude);
  if (value < 0 && at < capacity - 1) {
    out[at++] = '-';
  }
  while (count && at < capacity - 1) {
    out[at++] = digits[--count];
  }
  return at;
}

/* "bad argument #1 to 'sin' (number expected, got table)" — the message
 * shape every Lua library function carries. */
static double math_number(zx_value arguments, List list, unsigned index,
                          const char *name) {
  zx_value value = math_arg(arguments, list, index);
  if (is_kind(value, T_NUMBER)) {
    return zxv_as_number(value);
  }
  char kind[64];
  const char *got = math_is_nil(value) ? "no value" : type_name(value, kind);
  char text[200];
  unsigned at = math_write(text, 0, sizeof text, "bad argument #");
  at = math_write_number(text, at, sizeof text, (long long)(index + 1));
  at = math_write(text, at, sizeof text, " to '");
  at = math_write(text, at, sizeof text, name);
  at = math_write(text, at, sizeof text, "' (number expected, got ");
  at = math_write(text, at, sizeof text, got);
  text[at++] = ')';
  text[at] = 0;
  fail(text, "", "", "");
  return 0.0;
}

static long long math_integer(double number) {
  if (isnan(number)) {
    return 0;
  }
  if (number >= 9.2e18) {
    return 9200000000000000000LL;
  }
  if (number <= -9.2e18) {
    return -9200000000000000000LL;
  }
  return (long long)number;
}

static zx_value math_pack2(zx_value first_value, zx_value second) {
  zx_value items[2] = {first_value, second};
  return zxv_pack(zxv_array_from(items, 2));
}

static double math_degrees(double x) { return x * (180.0 / M_PI); }

static double math_radians(double x) { return x * (M_PI / 180.0); }

#define MATH_UNARY(name, function)                                                     \
  static zx_value math_##name(zx_value context, zx_value arguments) {                  \
    (void)context;                                                                     \
    List list = list_of(arguments);                                                    \
    return zxv_number(function(math_number(arguments, list, 0, #name)));               \
  }

MATH_UNARY(abs, fabs)
MATH_UNARY(acos, acos)
MATH_UNARY(asin, asin)
MATH_UNARY(atan, atan)
MATH_UNARY(ceil, ceil)
MATH_UNARY(cos, cos)
MATH_UNARY(cosh, cosh)
MATH_UNARY(exp, exp)
MATH_UNARY(floor, floor)
MATH_UNARY(log10, log10)
MATH_UNARY(sin, sin)
MATH_UNARY(sinh, sinh)
MATH_UNARY(sqrt, sqrt)
MATH_UNARY(tan, tan)
MATH_UNARY(tanh, tanh)
MATH_UNARY(deg, math_degrees)
MATH_UNARY(rad, math_radians)

static zx_value math_log(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double x = math_number(arguments, list, 0, "log");
  if (math_is_nil(math_arg(arguments, list, 1))) {
    return zxv_number(log(x));
  }
  double base = math_number(arguments, list, 1, "log");
  if (base == 2.0) {
    return zxv_number(log2(x));
  }
  if (base == 10.0) {
    return zxv_number(log10(x));
  }
  return zxv_number(log(x) / log(base));
}

static zx_value math_atan2(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return zxv_number(atan2(math_number(arguments, list, 0, "atan2"),
                          math_number(arguments, list, 1, "atan2")));
}

static zx_value math_pow(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return zxv_number(pow(math_number(arguments, list, 0, "pow"),
                        math_number(arguments, list, 1, "pow")));
}

static zx_value math_fmod(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return zxv_number(fmod(math_number(arguments, list, 0, "fmod"),
                         math_number(arguments, list, 1, "fmod")));
}

static zx_value math_modf(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double whole;
  double fraction = modf(math_number(arguments, list, 0, "modf"), &whole);
  return math_pack2(zxv_number(whole), zxv_number(fraction));
}

static zx_value math_frexp(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  int exponent;
  double mantissa = frexp(math_number(arguments, list, 0, "frexp"), &exponent);
  return math_pack2(zxv_number(mantissa), zxv_number((double)exponent));
}

static zx_value math_ldexp(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return zxv_number(ldexp(math_number(arguments, list, 0, "ldexp"),
                          (int)math_integer(math_number(arguments, list, 1, "ldexp"))));
}

static zx_value math_extreme(zx_value context, zx_value arguments, int maximum,
                             const char *name) {
  (void)context;
  List list = list_of(arguments);
  double best = math_number(arguments, list, 0, name);
  for (unsigned i = 1; i < list.total; i++) {
    double value = math_number(arguments, list, i, name);
    if (maximum ? value > best : value < best) {
      best = value;
    }
  }
  return zxv_number(best);
}

static zx_value math_max(zx_value context, zx_value arguments) {
  return math_extreme(context, arguments, 1, "max");
}

static zx_value math_min(zx_value context, zx_value arguments) {
  return math_extreme(context, arguments, 0, "min");
}

/* The random state lives at unit level: every chunk in the process shares
 * it, and the shared-core PRNG keeps the exact sequences the native
 * library carried, including the fixed first-use seed. */
static ZxRandom math_random_state;
static int math_random_seeded;

static double math_random_unit(void) {
  if (!math_random_seeded) {
    zx_random_seed(&math_random_state, 0x5eed);
    math_random_seeded = 1;
  }
  return zx_random_unit(&math_random_state);
}

static zx_value math_random(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double unit = math_random_unit();
  if (list.total == 0) {
    return zxv_number(unit);
  }
  long long low = 1, high;
  if (list.total == 1) {
    high = math_integer(math_number(arguments, list, 0, "random"));
  } else {
    low = math_integer(math_number(arguments, list, 0, "random"));
    high = math_integer(math_number(arguments, list, 1, "random"));
  }
  if (low > high) {
    char text[80];
    unsigned at = math_write(text, 0, sizeof text, "bad argument #");
    at = math_write_number(text, at, sizeof text, list.total == 1 ? 1 : 2);
    at = math_write(text, at, sizeof text, " to 'random' (interval is empty)");
    text[at++] = ')';
    text[at] = 0;
    fail(text, "", "", "");
    return undefined();
  }
  /* Wide ranges compute the span in the double domain: high - low + 1 in
     the integer domain overflows signed arithmetic for extreme arguments. */
  double span = (double)high - (double)low + 1.0;
  return zxv_number(floor(unit * span) + (double)low);
}

static zx_value math_randomseed(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double value = math_number(arguments, list, 0, "randomseed");
  uint64_t bits;
  memcpy(&bits, &value, sizeof bits);
  zx_random_seed(&math_random_state, bits);
  math_random_seeded = 1;
  zx_value *items = malloc(sizeof *items);
  zx_value span = zxv_array_from(items, 0);
  free(items);
  return zxv_pack(span);
}

static const struct {
  const char *name;
  zx_value (*function)(zx_value, zx_value);
} math_functions[] = {
    {"abs", math_abs},       {"acos", math_acos},   {"asin", math_asin},
    {"atan", math_atan},     {"atan2", math_atan2}, {"ceil", math_ceil},
    {"cos", math_cos},       {"cosh", math_cosh},   {"deg", math_deg},
    {"exp", math_exp},       {"floor", math_floor}, {"fmod", math_fmod},
    {"frexp", math_frexp},   {"ldexp", math_ldexp}, {"log", math_log},
    {"log10", math_log10},   {"max", math_max},     {"min", math_min},
    {"modf", math_modf},     {"pow", math_pow},     {"rad", math_rad},
    {"random", math_random}, {"randomseed", math_randomseed},
    {"sin", math_sin},       {"sinh", math_sinh},   {"sqrt", math_sqrt},
    {"tan", math_tan},       {"tanh", math_tanh},
};

/* Builds the family table: byte keys like every Lua library table,
 * module-bound function values, pi and huge as numbers. */
static zx_value math_table(void) {
  zx_value table = zxv_table_new(zxv_number(30.0), zxv_number(30.0));
  for (size_t i = 0; i < sizeof math_functions / sizeof math_functions[0]; i++) {
    zxv_table_set(table, key_of(zxv_string(math_functions[i].name)),
                  zxv_bind(math_functions[i].function, undefined()));
  }
  zxv_table_set(table, key_of(zxv_string("pi")), zxv_number(M_PI));
  zxv_table_set(table, key_of(zxv_string("huge")), zxv_number(HUGE_VAL));
  return table;
}

/* The chunk prologue passes the environment and the chunk's pre-open
 * environment capture. The once-per-unit gate mirrors the standard library
 * open: the first setup binds math into the standard globals exactly once
 * and records it in package.loaded; provided environments reuse verbatim,
 * later chunks sharing the globals keep the same table (identity across
 * chunks), and deleting the global or package.loaded.math does not
 * resurrect it because the gate has already fired. */
static int math_bound;

static zx_value math_open(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value environment = math_arg(arguments, list, 0);
  zx_value provided = math_arg(arguments, list, 1);
  if (math_bound || is_kind(provided, T_TABLE) || !is_kind(environment, T_TABLE)) {
    return undefined();
  }
  zx_value table = math_table();
  set_index_entry(environment, zxv_string("math"), table);
  zx_value package = index_value(environment, zxv_string("package"));
  if (is_kind(package, T_TABLE)) {
    zx_value loaded = index_value(package, zxv_string("loaded"));
    if (is_kind(loaded, T_TABLE)) {
      set_index_entry(loaded, zxv_string("math"), table);
    }
  }
  math_bound = 1;
  return table;
}

static void zx_module_init(void) {
  zxv_export("for_number", zxv_callback(for_number));
  zxv_export("index", zxv_callback(index_entry));
  zxv_export("set_index", zxv_callback(set_index_entry));
  zxv_export("arith", zxv_callback(arith_entry));
  zxv_export("unary", zxv_callback(unary_entry));
  zxv_export("compare", zxv_callback(compare_entry));
  zxv_export("test", zxv_callback(test_entry));
  zxv_export("literal", zxv_callback(literal_entry));
  zxv_export("select", zxv_callback(select_entry));
  zxv_export("call", zxv_bind(call_entry, zxv_number(CALL_FIRST)));
  zxv_export("call_keep", zxv_bind(call_entry, zxv_number(CALL_ALL)));
  zxv_export("tail", zxv_bind(tail_entry, undefined()));
  zxv_export("method", zxv_bind(method_entry, zxv_number(CALL_FIRST)));
  zxv_export("method_keep", zxv_bind(method_entry, zxv_number(CALL_ALL)));
  zxv_export("method_tail", zxv_bind(method_entry, zxv_number(CALL_TAIL)));
  zxv_export("table", zxv_bind(table_entry, undefined()));
  zxv_export("values", zxv_bind(values_entry, undefined()));
  zxv_export("concat", zxv_bind(concat_entry, undefined()));
  zxv_export("math_open", zxv_bind(math_open, undefined()));
}
