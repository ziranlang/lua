/* Lua language semantics as portable entries over the neutral value
 * machinery: the compiler lowers every Lua operation to a call into this
 * module, so the instruction set carries no Lua-specific instructions.
 * Engine primitives (zxv_table_*, packs, byte strings, metatable storage,
 * tail requests and call inspection) supply raw value access; everything
 * language-shaped lives here. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <zx.h>

/* ZxValue type numbers, shared by every runner. */
enum {
  T_VOID = 0, T_NUMBER = 1, T_BOOLEAN = 2, T_STRING = 3, T_ARRAY = 4,
  T_OBJECT = 5, T_FUNCTION = 6, T_NULL = 7, T_CELL = 8, T_USERDATA = 9,
  T_TABLE = 10, T_PROMISE = 11
};

static int type_of(zx_value value) {
  return (int)zxv_value_type(value);
}

static zx_value undefined(void) {
  return zxv_undefined();
}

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

static zx_value index_value(zx_value object, zx_value key);
static zx_value index_named(zx_value object, zx_value key, zx_value name);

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

static int truth(zx_value value) {
  int type = type_of(value);
  return !(type == T_VOID || type == T_NULL ||
           (type == T_BOOLEAN && zxv_as_number(value) == 0.0));
}

static int is_kind(zx_value value, int type) {
  return type_of(value) == type;
}

static int is_nothing(zx_value value) {
  return type_of(value) == T_VOID;
}

/*strtod-equivalent decimal conversion -------------------------------------*/

/* Exact decimal powers of ten as doubles: 1e0 through 1e18, each exactly
 * representable and small enough for exact 64-bit scaling. */
static const double decimal_powers[19] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,
    1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17};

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
      unsigned digit = *hex <= '9' ? (unsigned)(*hex - '0')
                                   : (unsigned)((*hex | 32) - 'a' + 10);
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
    if (!kept) {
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

static zx_value key_of(zx_value key) {
  return is_kind(key, T_STRING) ? zxv_as_bytes(key) : key;
}

static zx_value first(zx_value result) {
  if (zxv_is_pack(result)) {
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

static int tonumber(zx_value value, double *out) {
  if (is_kind(value, T_NUMBER)) {
    *out = zxv_as_number(value);
    return 1;
  }
  if (is_kind(value, T_STRING)) {
    return lua_string_number(value, out);
  }
  return 0;
}

/* Argument lists ----------------------------------------------------------*/

/* The last call argument may be a result pack; single-value expressions
 * never hold packs, so expanding the trailing pack unconditionally matches
 * the compiler's ZX_LUA_EXPAND choice. Items borrow the argument array. */
typedef struct {
  const zx_value *values;
  const zx_value *extra;
  unsigned fixed;
  unsigned total;
  zx_value *owned;
} List;

static void list_free(List *list) {
  free(list->owned);
  list->owned = 0;
}

/* The item count of a result pack; anything else counts as none. */
static double pack_length(zx_value value) {
  /* The sequence length refuses packs, since ordinary Lua code must not
     see them; the module itself counts items through the value length. */
  return zxv_length(value);
}

/* Copies the argument array into a mallocated span and expands the trailing
 * pack into fresh storage. */
static List list_of(zx_value arguments) {
  List list = {0, 0, 0, 0, 0};
  double count = zxv_length(arguments);
  if (!(count >= 0.0) || count > 1000000.0) {
    return list;
  }
  unsigned length = (unsigned)count;
  list.owned = malloc((length ? length : 1) * sizeof *list.owned);
  for (unsigned i = 0; i < length; i++) {
    list.owned[i] = zxv_get(arguments, zxv_number((double)i));
  }
  list.values = list.owned;
  list.fixed = length;
  list.total = length;
  if (length && zxv_is_pack(list.owned[length - 1])) {
    double pack = pack_length(list.owned[length - 1]);
    if (pack >= 0.0 && pack <= 1000000.0) {
      list.fixed = length - 1;
      list.total = list.fixed + (unsigned)pack;
      unsigned extra_length = (unsigned)pack;
      list.extra = malloc((extra_length ? extra_length : 1) *
                          sizeof *list.extra);
      for (unsigned i = 0; i < extra_length; i++) {
        ((zx_value *)list.extra)[i] =
            zxv_get(list.owned[length - 1], zxv_number((double)i));
      }
    }
  }
  return list;
}

static zx_value list_item(List list, unsigned index) {
  zx_value item = index < list.fixed ? list.values[index]
                                     : list.extra[index - list.fixed];
  return is_kind(item, T_NULL) ? undefined() : item;
}

/* Builds a plain array from a borrowed span. */
static zx_value array_of(const zx_value *values, unsigned count) {
  return zxv_array_from(values, count);
}

/* Calls -------------------------------------------------------------------*/

/* ZX parameters typed as arrays or records receive a copy of a Lua table:
 * its sequence 1..#t as a zero-based array, or its string keys. */
static zx_value table_array(zx_value table) {
  double count = zxv_length(table);
  unsigned length = count > 0.0 ? (unsigned)count : 0;
  zx_value *items = malloc((length ? length : 1) * sizeof *items);
  for (unsigned i = 0; i < length; i++) {
    items[i] = zxv_as_text(zxv_table_get(table, zxv_number((double)i + 1.0)));
  }
  zx_value array = array_of(items, length);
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
      zxv_set(record, zxv_as_text(key),
              zxv_as_text(zxv_get(entry, zxv_number(1.0))));
    }
  }
}

/* The body of a call: callable checks through __call chains, declared
 * parameter conversions, then the dispatch. Receiver dispatch follows the
 * ZX convention for host functions and keeps self as the first argument
 * for closures. Returns the raw result, packs included. */
static zx_value call(zx_value fn, const zx_value *original, unsigned count,
                     int receiver) {
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = original[i];
  }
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
    zx_value self = items[0];
    zx_value rest = array_of(count ? items + 1 : items, count ? count - 1 : 0);
    free(items);
    return zxv_call_receiver(fn, self, rest);
  }
  zx_value arguments = array_of(items, count);
  free(items);
  return zxv_invoke_values(fn, arguments);
}

/* The entries receive [fn, name_text, arguments...] with the name text
 * empty when the instruction carried none. */
static zx_value call_body(zx_value arguments, int keep, int tail) {
  List list = list_of(arguments);
  if (list.total < 1) {
    list_free(&list);
    return fail("attempt to call a ", "value", "", "");
  }
  zx_value fn = list_item(list, 0);
  zx_value name = list.total > 1 ? list_item(list, 1) : undefined();
  /* Check a named call before the tail request leaves the source line. */
  if (tail && !is_kind(fn, T_FUNCTION)) {
    zx_value handler = metamethod(fn, "__call");
    if (!is_nothing(handler)) {
      /* Callable through a metamethod: perform the call below. */
    } else if (!is_nothing(name) && zxv_length(name) != 0.0) {
      char what[256];
      describe(name, fn, what);
      list_free(&list);
      return fail("attempt to call ", what, "", "");
    }
  }
  unsigned count = list.total > 2 ? list.total - 2 : 0;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(list, i + 2);
  }
  zx_value result;
  if (tail && is_kind(fn, T_FUNCTION) && !zxv_is_closure(fn)) {
    /* Lua keeps the caller's frame when the callee is a C function. */
    result = call(fn, items, count, 0);
    list_free(&list);
    free(items);
    return result;
  }
  result = call(fn, items, count, 0);
  free(items);
  list_free(&list);
  return keep ? result : first(result);
}

static zx_value call_entry(zx_value context, zx_value arguments) {
  (void)context;
  return call_body(arguments, 0, 0);
}

static zx_value call_keep_entry(zx_value context, zx_value arguments) {
  (void)context;
  return call_body(arguments, 1, 0);
}

/* Builds the tail request [fn, arguments...] that the runner follows to
 * replace the calling frame. */
static zx_value tail_body(zx_value arguments) {
  List list = list_of(arguments);
  if (list.total < 1) {
    list_free(&list);
    return fail("attempt to call a ", "value", "", "");
  }
  zx_value fn = list_item(list, 0);
  unsigned count = list.total > 1 ? list.total - 1 : 0;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(list, i + 1);
  }
  zx_value span = array_of(items, count);
  free(items);
  list_free(&list);
  return zxv_tail_request(fn, span);
}

static zx_value tail_entry(zx_value context, zx_value arguments) {
  (void)context;
  zx_value fn = zxv_get(arguments, zxv_number(0.0));
  /* C functions keep the caller's frame, and an invalid named call is
   * reported while its caller still owns the source line. */
  if (is_kind(fn, T_FUNCTION) && !zxv_is_closure(fn)) {
    return call_body(arguments, 1, 1);
  }
  if (!is_kind(fn, T_FUNCTION)) {
    zx_value name = zxv_get(arguments, zxv_number(1.0));
    if (!is_nothing(name) && zxv_length(name) != 0.0 &&
        is_nothing(metamethod(fn, "__call"))) {
      return call_body(arguments, 1, 1);
    }
  }
  return tail_body(arguments);
}

/* Method entries receive [object, name_text, arguments...]. The method is
 * looked up on the object; self leads the argument list. */
static zx_value method_body(zx_value arguments, int keep, int tail) {
  List list = list_of(arguments);
  if (list.total < 2) {
    list_free(&list);
    return fail("attempt to call a ", "value", "", "");
  }
  zx_value object = list_item(list, 0);
  zx_value name = list_item(list, 1);
  zx_value fn = index_value(object, name);
  if (is_nothing(fn)) {
    char text[200];
    copy_chars(name, text, sizeof text);
    list_free(&list);
    return fail("attempt to call method '", text, "' (a nil", " value)");
  }
  unsigned count = list.total > 2 ? list.total - 2 : 0;
  zx_value *items = malloc((count + 1) * sizeof *items);
  items[0] = object;
  for (unsigned i = 0; i < count; i++) {
    items[i + 1] = list_item(list, i + 2);
  }
  count++;
  zx_value result;
  if (tail && is_kind(fn, T_FUNCTION) && !zxv_is_closure(fn)) {
    result = call(fn, items, count, 1);
    list_free(&list);
    free(items);
    return result;
  }
  if (tail) {
    if (!is_kind(fn, T_FUNCTION) && is_nothing(metamethod(fn, "__call"))) {
      char what[256];
      describe(name, fn, what);
      list_free(&list);
      free(items);
      return fail("attempt to call ", what, "", "");
    }
    /* The tail request leads with the resolved method. */
    zx_value *request = malloc(count * sizeof *request);
    request[0] = fn;
    for (unsigned i = 1; i < count; i++) {
      request[i] = items[i];
    }
    zx_value span = array_of(request, count);
    free(request);
    free(items);
    list_free(&list);
    return zxv_tail_request(fn, span);
  }
  result = call(fn, items, count, 1);
  free(items);
  list_free(&list);
  return keep ? result : first(result);
}

static zx_value method_entry(zx_value context, zx_value arguments) {
  (void)context;
  return method_body(arguments, 0, 0);
}

static zx_value method_keep_entry(zx_value context, zx_value arguments) {
  (void)context;
  return method_body(arguments, 1, 0);
}

static zx_value method_tail_entry(zx_value context, zx_value arguments) {
  (void)context;
  return method_body(arguments, 1, 1);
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
  zx_value span = array_of(items, rest);
  free(items);
  return zxv_call_receiver(method, receiver, span);
}

static zx_value index_value(zx_value object, zx_value key) {
  return index_named(object, key, undefined());
}

/* The full read path; the name text names the expression in errors. */
static zx_value index_named(zx_value object, zx_value key, zx_value name) {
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
    } else if (type == T_PROMISE) {
      zx_value method = zxv_get(object, zxv_as_text(key));
      return is_kind(method, T_FUNCTION) ? zxv_bind(promise_method, method)
                                         : method;
    } else if (sequence_of(object, &length)) {
      /* Named members (including a Buffer's own prototype) use normal ZX
       * lookup. Only numeric element access translates the index base. */
      if (is_kind(key, T_STRING)) {
        return zxv_get(object, zxv_as_text(key));
      }
      return sequence_item(object, key, length);
    } else if (type == T_OBJECT ||
               (type == T_USERDATA && zxv_is_accessor(object))) {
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

static zx_value index_entry(zx_value object, zx_value key, zx_value name) {
  return index_named(object, key, name);
}

static zx_value set_index_entry(zx_value object, zx_value key, zx_value value) {
  for (int loop = 0; loop < 100; loop++) {
    zx_value handler = undefined();
    double length = 0.0;
    int type = type_of(object);
    if (type == T_TABLE) {
      key = key_of(key);
      zx_value metatable = zxv_table_meta(object);
      if (!is_kind(metatable, T_TABLE) ||
          !is_nothing(zxv_table_get(object, key))) {
        zxv_table_set(object, key, value);
        return undefined();
      }
      handler = zxv_table_get(metatable, zxv_string("__newindex"));
      if (is_nothing(handler)) {
        zxv_table_set(object, key, value);
        return undefined();
      }
    } else if (type == T_OBJECT ||
               (type == T_USERDATA && zxv_is_accessor(object) &&
                !sequence_of(object, &length))) {
      if (!is_kind(key, T_STRING)) {
        char buffer[64];
        return fail("attempt to use a ", type_name(key, buffer),
                    " key on a ZX record", "");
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

static zx_value arith_entry(zx_value op_value, zx_value a, zx_value b,
                            zx_value name_a, zx_value name_b) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  double x, y;
  if (tonumber(a, &x) && tonumber(b, &y)) {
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
  if (op > 5) {
    return fail("invalid arithmetic operation", "", "", "");
  }
  double unused;
  zx_value operand = tonumber(a, &unused) ? b : a;
  const char *event = arith_events[op];
  zx_value handler = metamethod(a, event);
  if (is_nothing(handler)) {
    handler = metamethod(b, event);
  }
  if (is_nothing(handler)) {
    zx_value name =
        zxv_same(operand, a) && type_of(operand) == type_of(a) ? name_a : name_b;
    char what[256];
    describe(name, operand, what);
    return fail("attempt to perform arithmetic on ", what, "", "");
  }
  return first(zxv_call2(handler, a, b));
}

static zx_value unary_entry(zx_value op_value, zx_value a) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  if (op == 0 /* UNM */) {
    double x;
    if (tonumber(a, &x)) {
      return zxv_number(-x);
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
    return zxv_boolean(!truth(a));
  }
  if (op == 2 /* LEN */) {
    if (is_kind(a, T_STRING)) {
      return zxv_number(zxv_length(zxv_as_bytes(a)));
    }
    if (is_kind(a, T_TABLE)) {
      return zxv_number(zxv_length(a));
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

static int values_equal(zx_value a, zx_value b) {
  if (is_kind(a, T_STRING) && is_kind(b, T_STRING)) {
    if (zxv_is_bytes(a) != zxv_is_bytes(b)) {
      return !string_order(a, b);
    }
    return zxv_same(a, b);
  }
  if (zxv_same(a, b)) {
    return 1;
  }
  int type = type_of(a);
  if (type != type_of(b) || (type != T_TABLE && type != T_USERDATA)) {
    return 0;
  }
  zx_value first_handler = metamethod(a, "__eq");
  zx_value second_handler = metamethod(b, "__eq");
  if (is_nothing(first_handler) || !zxv_same(first_handler, second_handler)) {
    return 0;
  }
  return truth(first(zxv_call2(first_handler, a, b)));
}

static int less(zx_value a, zx_value b, int or_equal) {
  if (is_kind(a, T_NUMBER) && is_kind(b, T_NUMBER)) {
    double x = zxv_as_number(a), y = zxv_as_number(b);
    return or_equal ? x <= y : x < y;
  }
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
    return truth(first(zxv_call2(handler, a, b)));
  }
  if (or_equal) {
    handler = metamethod(a, "__lt");
    if (is_nothing(handler)) {
      handler = metamethod(b, "__lt");
    }
    if (!is_nothing(handler)) {
      return !truth(first(zxv_call2(handler, b, a)));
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
  switch (op) {
  case 0:
    return zxv_boolean(values_equal(a, b));
  case 1:
    return zxv_boolean(!values_equal(a, b));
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

static zx_value test_entry(zx_value value) {
  return zxv_boolean(truth(value));
}

/* Concatenation -----------------------------------------------------------*/

static int concatenable(zx_value value) {
  int type = type_of(value);
  return type == T_STRING || type == T_NUMBER;
}

/* Byte length of one piece; a number formats into the given buffer. */
static unsigned piece_length(zx_value value, char *number_text) {
  if (is_kind(value, T_NUMBER)) {
    return format_number(zxv_as_number(value), number_text);
  }
  return (unsigned)zxv_length(zxv_as_bytes(value));
}

/* Appends one piece's bytes into the value array. */
static unsigned emit_piece(zx_value *bytes, unsigned at, zx_value value,
                           char *number_text) {
  if (is_kind(value, T_NUMBER)) {
    format_number(zxv_as_number(value), number_text);
    for (unsigned j = 0; number_text[j]; j++) {
      bytes[at + j] = zxv_number((double)(unsigned char)number_text[j]);
    }
    return at + (unsigned)strlen_like(number_text);
  }
  zx_value text = zxv_as_bytes(value);
  double length = zxv_length(text);
  for (double j = 0; j < length; j++) {
    bytes[at + (unsigned)j] =
        zxv_number(zxv_char_code(text, j));
  }
  return at + (unsigned)length;
}

/* Builds the byte string for a maximal run of concatenable pieces with a
 * callback result in the last slot. */
static zx_value join(const zx_value *values, unsigned count, zx_value last) {
  char number_text[40];
  unsigned total = 0;
  for (unsigned i = 0; i < count; i++) {
    total += piece_length(i + 1 == count ? last : values[i], number_text);
  }
  zx_value *bytes = malloc((total ? total : 1) * sizeof *bytes);
  unsigned at = 0;
  for (unsigned i = 0; i < count; i++) {
    at = emit_piece(bytes, at, i + 1 == count ? last : values[i], number_text);
  }
  zx_value array = array_of(bytes, total);
  free(bytes);
  return zxv_bytes_of(array);
}

/* The entries receive the values as arguments; the last may be a pack. */
static zx_value concat_body(zx_value arguments) {
  List list = list_of(arguments);
  unsigned count = list.total;
  if (!count) {
    list_free(&list);
    return zxv_as_bytes(zxv_string(""));
  }
  /* Copy into a contiguous span so runs can borrow neighbouring pieces. */
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(list, i);
  }
  list_free(&list);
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
                  type_name(concatenable(left) ? right : left, buffer),
                  " value", "");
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
  double hint = arguments_length > 0.0
                    ? zxv_as_number(zxv_get(arguments, zxv_number(0.0)))
                    : 0.0;
  unsigned array = hint >= 0.0 && hint <= 1000000.0 ? (unsigned)hint : 0;
  if ((double)array > (double)count || (count - array) % 2) {
    return fail("invalid table constructor", "", "", "");
  }
  /* The positional span expands its last pack. */
  unsigned fixed = array, extra_length = 0;
  const zx_value *extra = 0;
  zx_value *extra_owned = 0;
  zx_value last = array ? zxv_get(arguments, zxv_number((double)array)) : undefined();
  if (array && zxv_is_pack(last)) {
    double pack = pack_length(last);
    if (pack >= 0.0 && pack <= 1000000.0) {
      fixed = array - 1;
      extra_length = (unsigned)pack;
      extra_owned = malloc((extra_length ? extra_length : 1) * sizeof *extra_owned);
      for (unsigned i = 0; i < extra_length; i++) {
        extra_owned[i] = zxv_get(last, zxv_number((double)i));
      }
      extra = extra_owned;
    }
  }
  unsigned total = fixed + extra_length;
  zx_value *items = malloc((total ? total : 1) * sizeof *items);
  for (unsigned i = 0; i < fixed; i++) {
    items[i] = zxv_get(arguments, zxv_number((double)i + 1.0));
  }
  for (unsigned i = 0; i < extra_length; i++) {
    items[fixed + i] = extra[i];
  }
  free(extra_owned);
  zx_value table = zxv_table_new(zxv_number((double)total),
                                 zxv_number((double)((count - array) / 2)));
  if (array == count) {
    /* No keyed fields: keep the full positional span, holes included. */
    for (unsigned i = 0; i < total; i++) {
      zx_value item = items[i];
      zxv_table_set(table, zxv_number((double)i + 1.0),
                    is_kind(item, T_NULL) ? undefined() : item);
    }
    free(items);
    return table;
  }
  for (unsigned i = array; i < count; i += 2) {
    zx_value value = zxv_get(arguments, zxv_number((double)i + 2.0));
    if (!is_kind(value, T_VOID)) {
      zxv_table_set(table, key_of(zxv_get(arguments, zxv_number((double)i + 1.0))),
                    value);
    }
  }
  for (unsigned i = 0; i < total; i++) {
    zx_value item = items[i];
    zxv_table_set(table, zxv_number((double)i + 1.0),
                  is_kind(item, T_NULL) ? undefined() : item);
  }
  free(items);
  return table;
}

/* Receives the value list; returns it as a result pack. */
static zx_value values_entry(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  unsigned count = list.total;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(list, i);
  }
  list_free(&list);
  zx_value span = array_of(items, count);
  free(items);
  return zxv_pack(span);
}

/* Selects one result from a pack by the instruction's zero-based index. */
static zx_value select_entry(zx_value values, zx_value index_argument) {
  double index = zxv_as_number(index_argument);
  if (zxv_is_pack(values)) {
    double length = zxv_length(values);
    return index >= 0.0 && index < length
               ? zxv_get(values, zxv_number(index))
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

static void zx_module_init(void) {
  zxv_export("for_number", zxv_callback(for_number),
             "(value: any, which: number) => number");
  zxv_export("index", zxv_callback(index_entry),
             "(object: any, key: any, name: any) => any");
  zxv_export("set_index", zxv_callback(set_index_entry),
             "(object: any, key: any, value: any) => void");
  zxv_export("arith", zxv_callback(arith_entry),
             "(op: number, a: any, b: any, name_a: any, name_b: any) => any");
  zxv_export("unary", zxv_callback(unary_entry), "(op: number, a: any) => any");
  zxv_export("compare", zxv_callback(compare_entry),
             "(op: number, a: any, b: any) => any");
  zxv_export("test", zxv_callback(test_entry), "(value: any) => any");
  zxv_export("literal", zxv_callback(literal_entry), "(text: any) => any");
  zxv_export("select", zxv_callback(select_entry),
             "(values: any, index: number) => any");
  zxv_export("call", zxv_bind(call_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("call_keep", zxv_bind(call_keep_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("tail", zxv_bind(tail_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("method", zxv_bind(method_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("method_keep", zxv_bind(method_keep_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("method_tail", zxv_bind(method_tail_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("table", zxv_bind(table_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("values", zxv_bind(values_entry, undefined()),
             "(...args: any[]) => any");
  zxv_export("concat", zxv_bind(concat_entry, undefined()),
             "(...args: any[]) => any");
}
