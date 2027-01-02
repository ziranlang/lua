/* The Lua string library: byte, char, find, format, gmatch, gsub, len,
 * lower, match, rep, reverse, sub and upper over Lua byte strings, plus the
 * string metatable that gives every string these methods. Patterns run on
 * the shared matcher in ziran/text, and fixed-precision numbers on the exact
 * digits of the shared math core. Linked only into programs that can reach
 * the string global or a string method. */
#include <stdint.h>
#include <zx.h>
#include "library.h"
#include "../math/decimal.h"
#include "../text/pattern.h"

/* Arguments ----------------------------------------------------------------*/

/* Literal patterns and search alphabets recur at the same call sites.
 * Keep one immutable UTF-8 conversion per short text length. Raw byte
 * strings already have the required representation and never enter here. */
enum { SHORT_TEXT = 64 };

/* luaL_checkinteger: truncated toward zero and saturated near 2^63. */
static long long string_integer(zx_value arguments, List list, unsigned index,
                                const char *function) {
  double number = library_check_number(arguments, list, index, function);
  if (number != number) {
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

static long long string_optional(zx_value arguments, List list, unsigned index,
                                 long long fallback, const char *function) {
  if (library_is_nil(library_argument(arguments, list, index))) {
    return fallback;
  }
  return string_integer(arguments, list, index, function);
}

/* Bytes --------------------------------------------------------------------*/

/* A NUL-terminated copy of a byte string's bytes in one bulk operation.
 * Embedded NULs stay; LENGTH counts every byte. */
static char *string_copy(zx_value bytes, unsigned *length) {
  double count = zxv_length(bytes);
  char *data = zxv_utf8(bytes);
  if (!data) {
    fail("not enough memory", "", "", "");
    return NULL;
  }
  *length = (unsigned)count;
  return data;
}

/* The bytes of the latest searched subject. Strings are immutable, so a
 * search that moves through one long subject copies it once. The view stays
 * valid until the next string_view call, so a caller must not call back
 * into Lua while it holds the view. */
static zx_value view_value;
static char *view_data;
static unsigned view_length;

static const char *string_view(zx_value bytes, unsigned *length) {
  if (!view_data || !zxv_same(view_value, bytes)) {
    unsigned count;
    char *data = string_copy(bytes, &count);
    free(view_data);
    view_data = data;
    view_value = bytes;
    view_length = count;
  }
  *length = view_length;
  return view_data;
}

/* Lua string positions: negative ones count from the end, then the range
 * is clipped to the string. */
static void string_range(long long *start, long long *end, long long length) {
  if (*start < 0) {
    *start = length + *start + 1;
  }
  if (*end < 0) {
    *end = length + *end + 1;
  }
  if (*start < 1) {
    *start = 1;
  }
  if (*end > length) {
    *end = length;
  }
}

typedef struct {
  char *data;
  unsigned length, capacity;
} Buffer;

static void buffer_reserve(Buffer *b, unsigned extra) {
  if (extra > 0x7fffffffu - b->length) {
    fail("resulting string too large", "", "", "");
  }
  if (b->length + extra <= b->capacity) {
    return;
  }
  unsigned capacity = b->capacity ? b->capacity : 64;
  while (capacity < b->length + extra) {
    capacity = capacity > 0x3fffffffu ? 0x7fffffffu : capacity * 2;
  }
  char *data = realloc(b->data, capacity);
  if (!data) {
    free(b->data);
    b->data = NULL;
    fail("not enough memory", "", "", "");
  }
  b->data = data;
  b->capacity = capacity;
}

static void buffer_add(Buffer *b, const char *data, unsigned length) {
  buffer_reserve(b, length);
  memcpy(b->data + b->length, data, length);
  b->length += length;
}

static void buffer_fill(Buffer *b, char c, int count) {
  if (count <= 0) {
    return;
  }
  buffer_reserve(b, (unsigned)count);
  memset(b->data + b->length, c, (unsigned)count);
  b->length += (unsigned)count;
}

/* The buffer's bytes as a Lua string; the buffer is released. */
static zx_value buffer_string(Buffer *b) {
  zx_value result = zxv_bytes_from(b->data ? b->data : "", b->length);
  free(b->data);
  b->data = NULL;
  b->length = b->capacity = 0;
  return result;
}

/* Simple functions -----------------------------------------------------------*/

static zx_value len_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return zxv_number(zxv_length(library_check_string(arguments, list, 0, "len")));
}

LIBRARY_DIRECT(direct_len, "len", len_checked)

static zx_value string_len(zx_value bytes) {
  bytes = zxv_as_bytes(bytes);
  return (int)zxv_value_type(bytes) == T_STRING ? zxv_number(zxv_length(bytes))
                                                : direct_len_other(zxv_arguments());
}

static zx_value sub_range(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value bytes = library_check_string(arguments, list, 0, "sub");
  long long length = (long long)zxv_length(bytes);
  long long start = string_integer(arguments, list, 1, "sub");
  long long end = string_optional(arguments, list, 2, -1, "sub");
  string_range(&start, &end, length);
  if (start > end) {
    return library_text("");
  }
  return zxv_units(bytes, (double)(start - 1), (double)(end - start + 1));
}

LIBRARY_DIRECT(direct_sub, "sub", sub_range)

/* In-range positions on a byte string need no argument list or conversion.
 * Check the bounds before truncation. */
static zx_value string_sub(zx_value bytes, zx_value first, zx_value last) {
  bytes = zxv_as_bytes(bytes);
  if (zxv_is_bytes(bytes) && is_kind(first, T_NUMBER)) {
    double length = zxv_length(bytes);
    double start = zxv_as_number(first);
    double end = is_kind(last, T_NUMBER) ? zxv_as_number(last)
                 : is_kind(last, T_VOID) ? length
                                         : 0.0;
    if (start >= 1.0 && end >= start && end <= length) {
      unsigned at = (unsigned)start - 1;
      return zxv_units(bytes, (double)at, (double)((unsigned)end - at));
    }
  }
  return direct_sub_other(zxv_arguments());
}

static zx_value string_case(zx_value arguments, int upper, const char *function) {
  List list = list_of(arguments);
  zx_value bytes = library_check_string(arguments, list, 0, function);
  unsigned length;
  char *data = string_copy(bytes, &length);
  for (unsigned i = 0; i < length; i++) {
    char c = data[i];
    if (upper && c >= 'a' && c <= 'z') {
      data[i] = (char)(c - 'a' + 'A');
    } else if (!upper && c >= 'A' && c <= 'Z') {
      data[i] = (char)(c - 'A' + 'a');
    }
  }
  zx_value result = zxv_bytes_from(data, length);
  free(data);
  return result;
}

static zx_value string_upper(zx_value context, zx_value arguments) {
  (void)context;
  return string_case(arguments, 1, "upper");
}

static zx_value string_lower(zx_value context, zx_value arguments) {
  (void)context;
  return string_case(arguments, 0, "lower");
}

static zx_value fill_pattern, fill_bytes;
static unsigned fill_size;

static zx_value repeat_bytes(zx_value bytes, long long count, zx_value separator) {
  unsigned length = (unsigned)zxv_length(bytes);
  unsigned gap = is_nothing(separator) ? 0 : (unsigned)zxv_length(separator);
  if (count <= 0) {
    return library_text("");
  }
  if (count == 1 || (!length && !gap)) {
    return bytes;
  }
  const unsigned long long limit = 1ULL << 30;
  if (length > limit || gap > limit ||
      (unsigned long long)(count - 1) > (limit - length) / (length + gap)) {
    return fail("resulting string too large", "", "", "");
  }
  unsigned total = length + (unsigned)(count - 1) * (length + gap);
  /* Keep one bounded, immutable fill for repeated padding. Every prefix of
   * a whole number of periods is also a valid result for that pattern. */
  int fill = !gap && length <= SHORT_TEXT && total <= 256 * 1024;
  if (fill && fill_size >= total && zxv_same(fill_pattern, bytes)) {
    return total == fill_size ? fill_bytes : zxv_units(fill_bytes, 0, total);
  }
  char *out = malloc(total);
  if (!out) {
    return fail("not enough memory", "", "", "");
  }
  unsigned unit;
  char *data = string_copy(bytes, &unit);
  memcpy(out, data, length);
  free(data);
  if (gap) {
    char *between = string_copy(separator, &unit);
    memcpy(out + length, between, gap);
    free(between);
  }
  /* Doubling copies of the first period fill the rest. */
  unsigned filled = length + gap;
  while (filled < total) {
    unsigned step = filled <= total - filled ? filled : total - filled;
    memcpy(out + filled, out, step);
    filled += step;
  }
  zx_value result = zxv_bytes_from(out, total);
  free(out);
  if (fill && total >= 4096) {
    fill_pattern = bytes;
    fill_bytes = result;
    fill_size = total;
  }
  return result;
}

/* rep(s, n [, sep]): n copies joined by sep, LuaJIT's separator included. */
static zx_value rep_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value bytes = library_check_string(arguments, list, 0, "rep");
  long long count = string_integer(arguments, list, 1, "rep");
  zx_value separator = library_is_nil(library_argument(arguments, list, 2))
                           ? undefined()
                           : library_check_string(arguments, list, 2, "rep");
  return repeat_bytes(bytes, count, separator);
}

LIBRARY_DIRECT(direct_rep, "rep", rep_checked)

static zx_value string_rep(zx_value bytes, zx_value times, zx_value separator) {
  if (is_kind(bytes, T_STRING) && is_kind(times, T_NUMBER) &&
      library_is_nil(separator)) {
    double count = zxv_as_number(times);
    if (count >= -9.2e18 && count <= 9.2e18) {
      return repeat_bytes(zxv_as_bytes(bytes), (long long)count, undefined());
    }
  }
  return direct_rep_other(zxv_arguments());
}

static zx_value string_reverse(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value bytes = library_check_string(arguments, list, 0, "reverse");
  unsigned length;
  char *data = string_copy(bytes, &length);
  for (unsigned i = 0, j = length; i + 1 < j; i++, j--) {
    char c = data[i];
    data[i] = data[j - 1];
    data[j - 1] = c;
  }
  zx_value result = zxv_bytes_from(data, length);
  free(data);
  return result;
}

/* byte(s [, i [, j]]): the byte values from i through j, j defaulting to i. */
static zx_value byte_range(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value bytes = library_check_string(arguments, list, 0, "byte");
  long long length = (long long)zxv_length(bytes);
  long long start = string_optional(arguments, list, 1, 1, "byte");
  long long end = string_optional(arguments, list, 2, start, "byte");
  string_range(&start, &end, length);
  if (start > end) {
    return zxv_pack(zxv_array_from(NULL, 0));
  }
  if (start == end) {
    return zxv_number(zxv_char_code(bytes, (double)(start - 1)));
  }
  unsigned count = (unsigned)(end - start + 1);
  zx_value *items = malloc(count * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  if (count <= 8) {
    for (unsigned i = 0; i < count; i++) {
      items[i] = zxv_number(zxv_char_code(bytes, (double)(start - 1 + i)));
    }
  } else {
    unsigned viewed;
    const char *data = string_view(bytes, &viewed);
    for (unsigned i = 0; i < count; i++) {
      items[i] = zxv_number((double)(unsigned char)data[start - 1 + i]);
    }
  }
  zx_value result = zxv_pack(zxv_array_from(items, count));
  free(items);
  return result;
}

LIBRARY_DIRECT(direct_byte, "byte", byte_range)

/* One byte of a string needs no argument list. */
static zx_value string_byte(zx_value bytes, zx_value index, zx_value end) {
  bytes = zxv_as_bytes(bytes);
  if (zxv_is_bytes(bytes) && is_kind(index, T_NUMBER) && is_kind(end, T_VOID)) {
    double position = zxv_as_number(index);
    if (position >= 1.0 && position <= zxv_length(bytes)) {
      return zxv_number(zxv_char_code(bytes, (double)((unsigned)position - 1)));
    }
  }
  return direct_byte_other(zxv_arguments());
}

static zx_value char_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  char *data = malloc(list_total(list) ? list_total(list) : 1);
  if (!data) {
    return fail("not enough memory", "", "", "");
  }
  for (unsigned i = 0; i < list_total(list); i++) {
    long long c = string_integer(arguments, list, i, "char");
    if (c < 0 || c > 255) {
      free(data);
      return library_argument_error(i, "char", "invalid value");
    }
    data[i] = (char)c;
  }
  zx_value result = zxv_bytes_from(data, list_total(list));
  free(data);
  return result;
}

LIBRARY_DIRECT(direct_char, "char", char_checked)

/* One byte. A second argument, nil included, takes the list. */
static zx_value string_char(zx_value code) {
  zx_value arguments = zxv_arguments();
  double number = zxv_length(arguments) == 1.0 && is_kind(code, T_NUMBER)
                      ? zxv_as_number(code)
                      : -1.0;
  if (number >= 0.0 && number < 256.0) {
    char byte = (char)(int)number;
    return zxv_bytes_from(&byte, 1);
  }
  return direct_char_other(arguments);
}

/* format ---------------------------------------------------------------------*/

typedef struct {
  int left, plus, space, alternate, zero, width, precision;
} Spec;

/* Writes the sign, the prefix and the body with the spec's padding. Zero
 * padding goes after the sign and prefix; a left flag pads on the right. */
static void format_pad(Buffer *out, const Spec *spec, char sign, const char *prefix,
                       const char *body, unsigned length, int zeros_allowed) {
  unsigned prefix_length = (unsigned)strlen(prefix);
  int padding = spec->width - (int)length - (int)prefix_length - (sign ? 1 : 0);
  if (!spec->left && !(spec->zero && zeros_allowed)) {
    buffer_fill(out, ' ', padding);
  }
  if (sign) {
    buffer_add(out, &sign, 1);
  }
  buffer_add(out, prefix, prefix_length);
  if (!spec->left && spec->zero && zeros_allowed) {
    buffer_fill(out, '0', padding);
  }
  buffer_add(out, body, length);
  if (spec->left) {
    buffer_fill(out, ' ', padding);
  }
}

static char format_sign(const Spec *spec, int negative) {
  return negative ? '-' : spec->plus ? '+' : spec->space ? ' ' : 0;
}

/* %d and %i, and %o %u %x %X over the 64-bit pattern of the integer. */
static void format_integer(Buffer *out, const Spec *spec, char conversion,
                           long long value) {
  int negative = (conversion == 'd' || conversion == 'i') && value < 0;
  unsigned long long magnitude =
      negative ? 0ULL - (unsigned long long)value : (unsigned long long)value;
  unsigned base = conversion == 'o'                        ? 8
                  : conversion == 'x' || conversion == 'X' ? 16
                                                           : 10;
  const char *alphabet = conversion == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
  char reversed[32];
  int count = 0;
  for (unsigned long long rest = magnitude; rest; rest /= base) {
    reversed[count++] = alphabet[rest % base];
  }
  int precision = spec->precision < 0 ? 1 : spec->precision;
  char body[160];
  int at = 0;
  int digits = count > precision ? count : precision;
  if (conversion == 'o' && spec->alternate && digits == count) {
    digits++;
  }
  for (int i = digits; i > count; i--) {
    body[at++] = '0';
  }
  while (count) {
    body[at++] = reversed[--count];
  }
  const char *prefix = "";
  if (spec->alternate && magnitude && conversion == 'x') {
    prefix = "0x";
  } else if (spec->alternate && magnitude && conversion == 'X') {
    prefix = "0X";
  }
  char sign = conversion == 'd' || conversion == 'i' ? format_sign(spec, negative) : 0;
  format_pad(out, spec, sign, prefix, body, (unsigned)at, spec->precision < 0);
}

/* Appends "e+XX": at least two exponent digits. */
static int format_exponent(char *body, int at, char marker, int exponent) {
  body[at++] = marker;
  body[at++] = exponent < 0 ? '-' : '+';
  int magnitude = exponent < 0 ? -exponent : exponent;
  char reversed[8];
  int count = 0;
  do {
    reversed[count++] = (char)('0' + magnitude % 10);
    magnitude /= 10;
  } while (magnitude);
  if (count < 2) {
    reversed[count++] = '0';
  }
  while (count) {
    body[at++] = reversed[--count];
  }
  return at;
}

/* Digits of 0.d1d2...dn * 10^point in %e form with PRECISION fraction
 * digits; COUNT may be zero for a zero value. */
static int format_e_body(char *body, const char *digits, int count, int point,
                         int precision, int alternate, char marker) {
  int at = 0;
  body[at++] = count ? digits[0] : '0';
  if (precision || alternate) {
    body[at++] = '.';
  }
  for (int i = 1; i <= precision; i++) {
    body[at++] = i < count ? digits[i] : '0';
  }
  return format_exponent(body, at, marker, count ? point - 1 : 0);
}

/* The same digits in %f form with PRECISION fraction digits. */
static int format_f_body(char *body, const char *digits, int count, int point,
                         int precision, int alternate) {
  int at = 0;
  if (!count || point <= 0) {
    body[at++] = '0';
  } else {
    for (int i = 0; i < point; i++) {
      body[at++] = i < count ? digits[i] : '0';
    }
  }
  if (precision || alternate) {
    body[at++] = '.';
  }
  for (int i = 0; i < precision; i++) {
    int k = point + i;
    body[at++] = count && k >= 0 && k < count ? digits[k] : '0';
  }
  return at;
}

/* %a: the significand in hexadecimal with a binary exponent: a leading 1
 * (0 for zero, and subnormals normalized as LuaJIT writes them), trailing
 * zeros dropped unless a precision keeps them, ties rounding to even and a
 * carry kept in the leading digit, as C prints 0x2p+0 for %.0a of 1.5. */
static int format_a_body(char *body, double magnitude, int precision, int alternate,
                         int upper) {
  union {
    double value;
    uint64_t bits;
  } number = {magnitude};

  int biased = (int)((number.bits >> 52) & 0x7ff);
  uint64_t fraction = number.bits & ((UINT64_C(1) << 52) - 1);
  unsigned lead = biased || fraction ? 1 : 0;
  int exponent = biased ? biased - 1023 : fraction ? -1022 : 0;
  /* LuaJIT writes a subnormal normalized, as 0x1p-1074. */
  if (!biased && fraction) {
    while (!(fraction >> 52)) {
      fraction <<= 1;
      exponent--;
    }
    fraction &= (UINT64_C(1) << 52) - 1;
  }
  int digits = 13;
  if (precision >= 0 && precision < 13) {
    int drop = 4 * (13 - precision);
    uint64_t kept = fraction >> drop;
    uint64_t rest = fraction & ((UINT64_C(1) << drop) - 1);
    uint64_t half = UINT64_C(1) << (drop - 1);
    unsigned odd = precision ? (unsigned)(kept & 1) : lead & 1;
    if (rest > half || (rest == half && odd)) {
      kept++;
    }
    if (precision ? kept >> (4 * precision) : kept) {
      lead++;
      kept &= precision ? (UINT64_C(1) << (4 * precision)) - 1 : 0;
    }
    fraction = kept;
    digits = precision;
  }
  const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  char hex[16];
  for (int i = digits; i-- > 0;) {
    hex[i] = alphabet[fraction & 15u];
    fraction >>= 4;
  }
  if (precision < 0) {
    while (digits && hex[digits - 1] == '0') {
      digits--;
    }
  }
  int at = 0;
  body[at++] = alphabet[lead];
  int fraction_digits = precision > digits ? precision : digits;
  if (fraction_digits || alternate) {
    body[at++] = '.';
  }
  for (int i = 0; i < fraction_digits; i++) {
    body[at++] = i < digits ? hex[i] : '0';
  }
  body[at++] = upper ? 'P' : 'p';
  body[at++] = exponent < 0 ? '-' : '+';
  int value = exponent < 0 ? -exponent : exponent;
  char reversed[8];
  int count = 0;
  do {
    reversed[count++] = (char)('0' + value % 10);
    value /= 10;
  } while (value);
  while (count) {
    body[at++] = reversed[--count];
  }
  return at;
}

/* %e %E %f %g %G %a %A as C's printf writes them. */
static void format_float(Buffer *out, const Spec *spec, char conversion,
                         double number) {
  union {
    double value;
    uint64_t bits;
  } raw = {number};

  int negative = (int)(raw.bits >> 63);
  double magnitude = negative ? -number : number;
  int upper = conversion == 'E' || conversion == 'G' || conversion == 'A';
  char sign = format_sign(spec, negative);
  if (number != number || (magnitude != 0.0 && magnitude * 2.0 == magnitude)) {
    const char *word =
        number != number ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
    format_pad(out, spec, sign, "", word, 3, 0);
    return;
  }
  char *body = malloc(ZIRAN_EXACT_DIGITS + 200);
  char *digits = malloc(ZIRAN_EXACT_DIGITS);
  if (!body || !digits) {
    free(body);
    free(digits);
    fail("not enough memory", "", "", "");
    return;
  }
  int point = 0, count = 0;
  if (magnitude != 0.0) {
    count = ziran_exact_digits(magnitude, digits, &point);
  }
  int precision = spec->precision < 0 ? 6 : spec->precision;
  int length;
  const char *prefix = "";
  if (conversion == 'a' || conversion == 'A') {
    prefix = upper ? "0X" : "0x";
    length = format_a_body(body, magnitude, spec->precision, spec->alternate, upper);
  } else if (conversion == 'e' || conversion == 'E') {
    if (count) {
      count = ziran_round_digits(digits, count, precision + 1, &point);
    }
    length = format_e_body(body, digits, count, point, precision, spec->alternate,
                           upper ? 'E' : 'e');
  } else if (conversion == 'f') {
    if (count) {
      count = ziran_round_digits(digits, count, point + precision, &point);
    }
    length = format_f_body(body, digits, count, point, precision, spec->alternate);
  } else {
    int significant = precision ? precision : 1;
    if (count) {
      count = ziran_round_digits(digits, count, significant, &point);
    }
    int exponent = count ? point - 1 : 0;
    if (exponent < -4 || exponent >= significant) {
      length = format_e_body(body, digits, count, point, significant - 1,
                             spec->alternate, upper ? 'E' : 'e');
    } else {
      length = format_f_body(body, digits, count, point, significant - 1 - exponent,
                             spec->alternate);
    }
    if (!spec->alternate) {
      /* Drop trailing fraction zeros and a bare point, before any exponent. */
      int mark = 0;
      while (mark < length && body[mark] != 'e' && body[mark] != 'E') {
        mark++;
      }
      int dot = 0;
      while (dot < mark && body[dot] != '.') {
        dot++;
      }
      if (dot < mark) {
        int cut = mark;
        while (cut > dot + 1 && body[cut - 1] == '0') {
          cut--;
        }
        if (cut == dot + 1) {
          cut = dot;
        }
        memmove(body + cut, body + mark, (unsigned)(length - mark));
        length -= mark - cut;
      }
    }
  }
  format_pad(out, spec, sign, prefix, body, (unsigned)length, 1);
  free(body);
  free(digits);
}

/* %q: a double-quoted string Lua reads back: quotes, backslashes and
 * newlines escaped, carriage returns as \r and NULs as \000. */
static void format_quoted(Buffer *out, const char *data, unsigned length) {
  buffer_add(out, "\"", 1);
  for (unsigned i = 0; i < length; i++) {
    char c = data[i];
    if (c == '"' || c == '\\' || c == '\n') {
      buffer_add(out, "\\", 1);
      buffer_add(out, &c, 1);
    } else if (c == '\r') {
      buffer_add(out, "\\r", 2);
    } else if (c == 0) {
      buffer_add(out, "\\000", 4);
    } else {
      buffer_add(out, &c, 1);
    }
  }
  buffer_add(out, "\"", 1);
}

static zx_value string_dump(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value fn = library_argument(arguments, list, 0);
  if (!is_kind(fn, T_FUNCTION)) {
    return library_type_error(arguments, list, 0, "dump", zxv_string("function"));
  }
  zx_value bytes = zxv_get(fn, zxv_string("@lua.dump"));
  if (!is_kind(bytes, T_STRING)) {
    return library_error("unable to dump given function");
  }
  return zxv_as_bytes(bytes);
}

static zx_value string_format(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  unsigned length;
  char *format =
      string_copy(library_check_string(arguments, list, 0, "format"), &length);
  Buffer out = {0};
  unsigned argument = 1;
  for (unsigned i = 0; i < length; i++) {
    if (format[i] != '%') {
      unsigned run = i;
      while (run < length && format[run] != '%') {
        run++;
      }
      buffer_add(&out, format + i, run - i);
      i = run - 1;
      continue;
    }
    if (i + 1 < length && format[i + 1] == '%') {
      buffer_add(&out, "%", 1);
      i++;
      continue;
    }
    /* As in Lua 5.1, every conversion first needs its argument. */
    if (argument >= list_total(list)) {
      free(format);
      free(out.data);
      return library_argument_error(argument, "format", "no value");
    }
    if (++i >= length) {
      free(format);
      free(out.data);
      return fail("invalid option '%' to 'format'", "", "", "");
    }
    Spec spec = {0, 0, 0, 0, 0, 0, -1};
    for (int flags = 0; i < length && flags < 5 && strchr("-+ #0", format[i]);
         flags++) {
      char flag = format[i++];
      spec.left |= flag == '-';
      spec.plus |= flag == '+';
      spec.space |= flag == ' ';
      spec.alternate |= flag == '#';
      spec.zero |= flag == '0';
    }
    for (int digits = 0; i < length && isdigit((unsigned char)format[i]) && digits < 2;
         digits++) {
      spec.width = spec.width * 10 + (format[i++] - '0');
    }
    if (i < length && format[i] == '.') {
      i++;
      spec.precision = 0;
      for (int digits = 0;
           i < length && isdigit((unsigned char)format[i]) && digits < 2; digits++) {
        spec.precision = spec.precision * 10 + (format[i++] - '0');
      }
    }
    if (i >= length || isdigit((unsigned char)format[i])) {
      free(format);
      free(out.data);
      return fail("invalid format (width or precision too long)", "", "", "");
    }
    char conversion = format[i];
    switch (conversion) {
    case 'c': {
      char c = (char)string_integer(arguments, list, argument++, "format");
      format_pad(&out, &spec, 0, "", &c, 1, 0);
      break;
    }
    case 'd':
    case 'i':
    case 'o':
    case 'u':
    case 'x':
    case 'X':
      format_integer(&out, &spec, conversion,
                     string_integer(arguments, list, argument++, "format"));
      break;
    case 'e':
    case 'E':
    case 'f':
    case 'g':
    case 'G':
    case 'a':
    case 'A':
      format_float(&out, &spec, conversion,
                   library_check_number(arguments, list, argument++, "format"));
      break;
    case 'q': {
      unsigned value_length;
      char *value = string_copy(
          library_check_string(arguments, list, argument++, "format"), &value_length);
      format_quoted(&out, value, value_length);
      free(value);
      break;
    }
    case 's': {
      zx_value text = library_tostring(library_argument(arguments, list, argument++));
      unsigned value_length;
      char *value = string_copy(text, &value_length);
      if (spec.width == 0 && spec.precision < 0 && !spec.left && !spec.plus &&
          !spec.space && !spec.alternate && !spec.zero) {
        buffer_add(&out, value, value_length);
      } else {
        /* With a width or precision, C stops the string at its first NUL. */
        unsigned shown = (unsigned)strlen(value);
        if (spec.precision >= 0 && shown > (unsigned)spec.precision) {
          shown = (unsigned)spec.precision;
        }
        format_pad(&out, &spec, 0, "", value, shown, 0);
      }
      free(value);
      break;
    }
    default: {
      char option[2] = {conversion, 0};
      free(format);
      free(out.data);
      return fail("invalid option '%", option, "' to 'format'", "");
    }
    }
  }
  free(format);
  return buffer_string(&out);
}

/* Patterns -------------------------------------------------------------------*/

/* Raises the error a pattern status names, after releasing OWNED. */
static void pattern_check(ZxTextPattern *m, char *owned) {
  const char *message = NULL;
  switch (m->error) {
  case ZXP_OK:
    return;
  case ZXP_BAD_CAPTURE:
    message = "invalid capture index";
    break;
  case ZXP_UNBALANCED_CAPTURE:
    message = "invalid pattern capture";
    break;
  case ZXP_TRAILING_ESCAPE:
    message = "malformed pattern (ends with '%')";
    break;
  case ZXP_UNCLOSED_SET:
    message = "malformed pattern (missing ']')";
    break;
  case ZXP_BALANCE_ARGS:
    message = "unbalanced pattern";
    break;
  case ZXP_CAPTURE_LIMIT:
    message = "too many captures";
    break;
  case ZXP_DEPTH_LIMIT:
    message = "pattern too complex";
    break;
  case ZXP_FRONTIER_SET:
    message = "missing '[' after '%f' in pattern";
    break;
  }
  free(owned);
  fail(message ? message : "invalid pattern status", "", "", "");
}

static const char *pattern_match(ZxTextPattern *m, const char *s, const char *p,
                                 char *owned) {
  m->level = 0;
  m->depth = 0;
  const char *end = zx_text_pattern_at(m, s, p);
  pattern_check(m, owned);
  return end;
}

/* Capture I of a match from S to E: the whole match when the pattern has no
 * captures, a position as a number, otherwise the captured bytes. */
static zx_value pattern_capture(ZxTextPattern *m, int i, const char *s, const char *e,
                                char *owned) {
  if (i >= m->level) {
    if (i == 0) {
      return zxv_bytes_from(s, (unsigned)(e - s));
    }
    free(owned);
    return fail("invalid capture index", "", "", "");
  }
  ptrdiff_t length = m->capture[i].length;
  if (length == ZXP_CAPTURE_UNFINISHED) {
    free(owned);
    return fail("unfinished capture", "", "", "");
  }
  if (length == ZXP_CAPTURE_POSITION) {
    return zxv_number((double)(m->capture[i].start - m->source_start + 1));
  }
  return zxv_bytes_from(m->capture[i].start, (unsigned)length);
}

/* Writes the captures into OUT and returns their count; with no captures
 * the whole match counts as one when WHOLE is set. */
static unsigned pattern_captures(ZxTextPattern *m, const char *s, const char *e,
                                 zx_value *out, int whole, char *owned) {
  unsigned count = m->level == 0 && whole ? 1u : (unsigned)m->level;
  for (unsigned i = 0; i < count; i++) {
    out[i] = pattern_capture(m, (int)i, s, e, owned);
  }
  return count;
}

static int pattern_special(const char *p, unsigned length) {
  for (unsigned i = 0; i < length; i++) {
    if (strchr("^$*+?.([%-", p[i]) && p[i]) {
      return 1;
    }
  }
  return 0;
}

static zx_value find_positions(double start, double width) {
  zx_value positions[2] = {zxv_number(start + 1.0), zxv_number(start + width)};
  return library_values(positions, 2);
}

/* A single unanchored bracket class has no captures or backtracking.
 * Ask the shared matcher once for each distinct byte encountered. Only
 * the most recent short class is retained. No subject pointers escape. */
static zx_value cached_set;
static char cached_class[SHORT_TEXT];
static unsigned char membership[256];

/* The first byte from START in the class, or LENGTH. */
static unsigned seek_set(zx_value key, const char *p, unsigned width, const char *s,
                         unsigned start, unsigned length) {
  if (!zxv_same(cached_set, key)) {
    memset(membership, 0, sizeof membership);
    memcpy(cached_class, p, width);
    cached_set = key;
  }
  for (unsigned i = start; i < length; i++) {
    unsigned byte = (unsigned char)s[i];
    if (!membership[byte]) {
      membership[byte] = zxp_match_set(byte, p, p + width - 1) ? 2 : 1;
    }
    if (membership[byte] == 2) {
      return i;
    }
  }
  return length;
}

/* Whether the pattern is one short bracket class and nothing else. */
static int single_set(ZxTextPattern *m, const char *p, unsigned length) {
  return *p == '[' && length <= SHORT_TEXT && zxp_class_end(m, p) == m->pattern_end;
}

/* The first match in SUBJECT from INIT, both strings as bytes. */
static zx_value search(zx_value subject, zx_value pattern_value, double init, int plain,
                       int find) {
  unsigned length = (unsigned)zxv_length(subject);
  /* The start clips to the string, so an empty match can still follow it. */
  if (init < 0.0) {
    init = (double)length + init + 1.0;
  }
  if (init < 1.0) {
    init = 1.0;
  }
  if (init > (double)length + 1.0) {
    init = (double)length + 1.0;
  }
  unsigned start = (unsigned)init - 1;
  unsigned pattern_length = (unsigned)zxv_length(pattern_value);
  char *p = plain ? NULL : string_copy(pattern_value, &pattern_length);
  if (find && (plain || !pattern_special(p, pattern_length))) {
    free(p);
    double at = zxv_find(subject, pattern_value, (double)start);
    return at < 0.0 ? undefined() : find_positions(at, (double)pattern_length);
  }
  const char *s = string_view(subject, &length);
  ZxTextPattern m;
  m.source_start = s;
  m.source_end = s + length;
  m.pattern_end = p + pattern_length;
  if (single_set(&m, p, pattern_length)) {
    unsigned at = seek_set(pattern_value, p, pattern_length, s, start, length);
    free(p);
    if (at == length) {
      return undefined();
    }
    return find ? find_positions((double)at, 1.0) : zxv_bytes_from(s + at, 1);
  }
  const char *pattern = p;
  int anchor = *pattern == '^' && pattern_length;
  if (anchor) {
    pattern++;
  }
  const char *cursor = s + start;
  zx_value result = undefined();
  do {
    const char *end = pattern_match(&m, cursor, pattern, p);
    if (end) {
      zx_value values[ZXP_MAX_CAPTURES + 2];
      unsigned count = 0;
      if (find) {
        values[count++] = zxv_number((double)(cursor - s) + 1);
        values[count++] = zxv_number((double)(end - s));
        count += pattern_captures(&m, cursor, end, values + count, 0, p);
      } else {
        count = pattern_captures(&m, cursor, end, values, 1, p);
      }
      result = count == 1 ? values[0] : library_values(values, count);
      break;
    }
  } while (cursor++ < m.source_end && !anchor);
  free(p);
  return result;
}

static zx_value find_or_match(zx_value arguments, int find, const char *function) {
  List list = list_of(arguments);
  zx_value subject = library_check_string(arguments, list, 0, function);
  zx_value pattern_value = library_check_string(arguments, list, 1, function);
  long long init = string_optional(arguments, list, 2, 1, function);
  zx_value flag = find ? library_argument(arguments, list, 3) : undefined();
  int plain = !lua_absent(flag) && !zxv_same(flag, zxv_boolean(0));
  return search(subject, pattern_value, (double)init, plain, find);
}

static zx_value find_checked(zx_value context, zx_value arguments) {
  (void)context;
  return find_or_match(arguments, 1, "find");
}

LIBRARY_DIRECT(direct_find, "find", find_checked)

/* A plain search, or the byte class used last, from an in-range position
 * needs no argument list and no copy of the pattern. */
static zx_value string_find(zx_value subject, zx_value pattern, zx_value init,
                            zx_value plain) {
  if (zxv_is_bytes(pattern) || is_kind(pattern, T_STRING)) {
    double width = zxv_length(pattern);
    double size = is_kind(subject, T_STRING) ? zxv_length(subject) : 0.0;
    double start = is_kind(init, T_NUMBER) ? zxv_as_number(init) : 0.0;
    if (is_kind(init, T_VOID)) {
      start = 1.0;
    }
    if (width <= (double)SHORT_TEXT && start >= 1.0 && start <= size &&
        start == (double)(unsigned)start &&
        (zxv_is_bytes(subject) || size <= (double)SHORT_TEXT)) {
      if (!zxv_is_bytes(subject)) {
        subject = zxv_as_bytes(subject);
      }
      if (!zxv_is_bytes(pattern)) {
        pattern = zxv_as_bytes(pattern);
      }
      unsigned from = (unsigned)start - 1;
      if (zxv_same(plain, zxv_boolean(1))) {
        double at = zxv_find(subject, pattern, (double)from);
        return at < 0.0 ? undefined() : find_positions(at, width);
      }
      if (is_kind(plain, T_VOID) && zxv_same(cached_set, pattern)) {
        unsigned length;
        const char *s = string_view(subject, &length);
        unsigned at = seek_set(pattern, cached_class, (unsigned)width, s, from, length);
        return at == length ? undefined() : find_positions((double)at, 1.0);
      }
      if (is_kind(plain, T_VOID)) {
        return search(subject, pattern, start, 0, 1);
      }
    }
  }
  return direct_find_other(zxv_arguments());
}

static zx_value match_checked(zx_value context, zx_value arguments) {
  (void)context;
  return find_or_match(arguments, 0, "match");
}

LIBRARY_DIRECT(direct_match, "match", match_checked)

static zx_value string_match(zx_value subject, zx_value pattern, zx_value init) {
  if (is_kind(subject, T_STRING) && is_kind(pattern, T_STRING) &&
      is_kind(init, T_VOID)) {
    double size = zxv_length(subject), width = zxv_length(pattern);
    if ((zxv_is_bytes(subject) || size <= (double)SHORT_TEXT) &&
        (zxv_is_bytes(pattern) || width <= (double)SHORT_TEXT)) {
      if (!zxv_is_bytes(subject)) {
        subject = zxv_as_bytes(subject);
      }
      if (!zxv_is_bytes(pattern)) {
        pattern = zxv_as_bytes(pattern);
      }
      return search(subject, pattern, 1.0, 0, 0);
    }
  }
  return direct_match_other(zxv_arguments());
}

/* The gmatch iterator: its state table holds the subject, the pattern and
 * the next start offset at keys 1, 2 and 3. */
static zx_value gmatch_step(zx_value state, zx_value arguments) {
  (void)arguments;
  zx_value subject = zxv_table_get(state, zxv_number(1));
  zx_value pattern_value = zxv_table_get(state, zxv_number(2));
  unsigned position = (unsigned)zxv_as_number(zxv_table_get(state, zxv_number(3)));
  unsigned pattern_length;
  char *p = string_copy(pattern_value, &pattern_length);
  unsigned length;
  const char *s = string_view(subject, &length);
  ZxTextPattern m;
  m.source_start = s;
  m.source_end = s + length;
  m.pattern_end = p + pattern_length;
  zx_value result = undefined();
  for (const char *cursor = s + position; cursor <= m.source_end; cursor++) {
    const char *end = pattern_match(&m, cursor, p, p);
    if (end) {
      unsigned next = (unsigned)(end - s);
      if (end == cursor) {
        next++;
      }
      zxv_table_set(state, zxv_number(3), zxv_number((double)next));
      zx_value values[ZXP_MAX_CAPTURES];
      unsigned count = pattern_captures(&m, cursor, end, values, 1, p);
      result = library_values(values, count);
      break;
    }
  }
  if (is_nothing(result)) {
    zxv_table_set(state, zxv_number(3), zxv_number((double)length + 1));
  }
  free(p);
  return result;
}

static zx_value string_gmatch(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value subject = library_check_string(arguments, list, 0, "gmatch");
  zx_value pattern = library_check_string(arguments, list, 1, "gmatch");
  zx_value state = zxv_table_new(zxv_number(3), zxv_number(0));
  zxv_table_set(state, zxv_number(1), subject);
  zxv_table_set(state, zxv_number(2), pattern);
  zxv_table_set(state, zxv_number(3), zxv_number(0));
  return library_iterator(zxv_bind(gmatch_step, state));
}

/* Appends what replaces one match: the original text for nil or false,
 * else a string or number value. */
static void gsub_value(Buffer *out, zx_value value, const char *s, const char *e) {
  if (!zxv_truth(value) || is_kind(value, T_NULL)) {
    buffer_add(out, s, (unsigned)(e - s));
    return;
  }
  if (!is_kind(value, T_STRING) && !is_kind(value, T_NUMBER)) {
    char kind[64];
    free(out->data);
    out->data = NULL;
    fail("invalid replacement value (a ", type_name(value, kind), ")", "");
    return;
  }
  zx_value text = library_tostring(value);
  unsigned length;
  char *data = string_copy(text, &length);
  buffer_add(out, data, length);
  free(data);
}

static zx_value string_gsub(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value subject = library_check_string(arguments, list, 0, "gsub");
  zx_value pattern_value = library_check_string(arguments, list, 1, "gsub");
  zx_value replacement = library_argument(arguments, list, 2);
  int replace_text = is_kind(replacement, T_STRING) || is_kind(replacement, T_NUMBER);
  int replace_table =
      is_kind(replacement, T_TABLE) || library_foreign(replacement) == FOREIGN_RECORD;
  if (!replace_text && !replace_table && !is_kind(replacement, T_FUNCTION)) {
    return library_argument_error(2, "gsub", "string/function/table expected");
  }
  zx_value replacement_text =
      replace_text ? library_check_string(arguments, list, 2, "gsub") : undefined();
  /* The subject, pattern and replacement are copies, since a replacement
     function may search other strings while these are in use. */
  unsigned length, pattern_length, text_length = 0;
  char *s = string_copy(subject, &length);
  long long limit = string_optional(arguments, list, 3, (long long)length + 1, "gsub");
  char *p = string_copy(pattern_value, &pattern_length);
  char *text = replace_text ? string_copy(replacement_text, &text_length) : NULL;
  const char *pattern = p;
  int anchor = *pattern == '^' && pattern_length;
  if (anchor) {
    pattern++;
  }
  ZxTextPattern m;
  m.source_start = s;
  m.source_end = s + length;
  m.pattern_end = p + pattern_length;
  Buffer out = {0};
  const char *cursor = s;
  long long count = 0;
  int set = single_set(&m, p, pattern_length);
  while (count < limit) {
    const char *end;
    if (set) {
      unsigned from = (unsigned)(cursor - s);
      unsigned at = seek_set(pattern_value, p, pattern_length, s, from, length);
      buffer_add(&out, cursor, at - from);
      cursor = s + at;
      if (at == length) {
        break;
      }
      m.level = 0;
      end = cursor + 1;
    } else {
      end = pattern_match(&m, cursor, pattern, NULL);
    }
    if (end) {
      count++;
      if (text) {
        for (unsigned i = 0; i < text_length; i++) {
          if (text[i] != '%') {
            buffer_add(&out, text + i, 1);
            continue;
          }
          /* A trailing % reads the terminating NUL, as in Lua 5.1. */
          if (++i >= text_length) {
            buffer_add(&out, "", 1);
            continue;
          }
          if (!isdigit((unsigned char)text[i])) {
            buffer_add(&out, text + i, 1);
          } else if (text[i] == '0') {
            buffer_add(&out, cursor, (unsigned)(end - cursor));
          } else {
            zx_value capture = pattern_capture(&m, text[i] - '1', cursor, end, NULL);
            gsub_value(&out, capture, cursor, end);
          }
        }
      } else if (replace_table) {
        zx_value key = pattern_capture(&m, 0, cursor, end, NULL);
        zx_value value = zxv_call3(zx_import("./lua.c", "index"), replacement, key,
                                   library_text(""));
        gsub_value(&out, value, cursor, end);
      } else {
        zx_value values[ZXP_MAX_CAPTURES + 2];
        values[0] = replacement;
        values[1] = library_text("");
        unsigned total = pattern_captures(&m, cursor, end, values + 2, 1, NULL);
        zx_value value =
            zxv_call(zx_import("./lua.c", "call"), zxv_array_from(values, total + 2));
        gsub_value(&out, value, cursor, end);
      }
    }
    if (end && end > cursor) {
      cursor = end;
    } else if (cursor < m.source_end) {
      buffer_add(&out, cursor, 1);
      cursor++;
    } else {
      break;
    }
    if (anchor) {
      break;
    }
  }
  buffer_add(&out, cursor, (unsigned)(m.source_end - cursor));
  free(s);
  free(p);
  free(text);
  zx_value results[2] = {buffer_string(&out), zxv_number((double)count)};
  return library_values(results, 2);
}

/* The family ----------------------------------------------------------------*/

/* Member installation is shared across chunks and never restores deletions. */
static zx_value string_installed, string_table;

static zx_value string_prepare(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, 0);
  if (is_nothing(environment)) {
    return undefined();
  }
  if (is_kind(string_installed, T_TABLE)) {
    return string_table;
  }
  string_installed = zxv_table_new(zxv_number(0), zxv_number(16));
  zx_value table = zxv_table_new(zxv_number(0), zxv_number(16));
  string_table = table;
  zx_value previous = zxv_table_get(environment, library_text("string"));
  if (is_kind(previous, T_TABLE)) {
    zx_value dump = zxv_table_get(previous, library_text("dump"));
    if (!is_nothing(dump)) {
      zxv_table_set(table, library_text("dump"), dump);
    }
  }
  zx_value metatable = zxv_table_new(zxv_number(0.0), zxv_number(1.0));
  zxv_table_set(metatable, library_text("__index"), table);
  zxv_value_set_meta(library_text(""), metatable);
  library_register(environment, "string", table);
  return table;
}

static zx_value string_install(zx_value context, zx_value arguments) {
  (void)context;
  zx_value table = string_prepare(undefined(), arguments);
  if (is_nothing(table)) {
    return undefined();
  }
  zx_value name = zxv_get(arguments, zxv_number(2));
  zx_value function = zxv_get(arguments, zxv_number(3));
  zx_value key = key_of(name);
  if (!is_nothing(zxv_table_get(string_installed, key))) {
    return undefined();
  }
  zxv_table_set(string_installed, key, zxv_boolean(1));
  zxv_table_set(library_shared_names(), function, name);
  zxv_table_set(table, key, function);
  return undefined();
}

static void string_add(zx_value arguments, const char *name, zx_value function) {
  zx_value items[4] = {zxv_get(arguments, zxv_number(0)),
                       zxv_get(arguments, zxv_number(1)), zxv_string(name), function};
  string_install(undefined(), zxv_array_from(items, 4));
}

static zx_value string_open(zx_value context, zx_value arguments) {
  zx_value table = string_prepare(context, arguments);
  if (is_nothing(table)) {
    return undefined();
  }
  string_add(arguments, "byte", zxv_callback(string_byte));
  string_add(arguments, "char", zxv_callback(string_char));
  string_add(arguments, "find", zxv_callback(string_find));
  string_add(arguments, "dump", library_function("dump", string_dump));
  string_add(arguments, "format", library_function("format", string_format));
  zx_value iterator = library_function("gmatch", string_gmatch);
  string_add(arguments, "gfind", iterator);
  string_add(arguments, "gmatch", iterator);
  string_add(arguments, "gsub", library_function("gsub", string_gsub));
  string_add(arguments, "len", zxv_callback(string_len));
  string_add(arguments, "lower", library_function("lower", string_lower));
  string_add(arguments, "match", zxv_callback(string_match));
  string_add(arguments, "rep", zxv_callback(string_rep));
  string_add(arguments, "reverse", library_function("reverse", string_reverse));
  string_add(arguments, "sub", zxv_callback(string_sub));
  string_add(arguments, "upper", library_function("upper", string_upper));
  return table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(string_open, undefined()));
  zxv_export("prepare", zxv_bind(string_prepare, undefined()));
  zxv_export("install", zxv_bind(string_install, undefined()));
  zxv_export("byte", zxv_callback(string_byte));
  zxv_export("char", zxv_callback(string_char));
  zxv_export("find", zxv_callback(string_find));
  zxv_export("dump", zxv_bind(string_dump, undefined()));
  zxv_export("format", zxv_bind(string_format, undefined()));
  zxv_export("gmatch", zxv_bind(string_gmatch, undefined()));
  zxv_export("gsub", zxv_bind(string_gsub, undefined()));
  zxv_export("len", zxv_callback(string_len));
  zxv_export("lower", zxv_bind(string_lower, undefined()));
  zxv_export("match", zxv_callback(string_match));
  zxv_export("rep", zxv_callback(string_rep));
  zxv_export("reverse", zxv_bind(string_reverse, undefined()));
  zxv_export("sub", zxv_callback(string_sub));
  zxv_export("upper", zxv_bind(string_upper, undefined()));
}
