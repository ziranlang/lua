/* Lua language semantics as portable entries: the numeric for loop's
 * number coercions first, with the remaining Lua library families moving
 * here family by family. */
#include <stdint.h>
#include <zx.h>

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
  zxv_throw(zxv_concat(zxv_concat(zxv_string("'for' "), zxv_string(name)),
                       zxv_string(" must be a number")));
  return zxv_undefined();
}

static void zx_module_init(void) {
  zxv_export("for_number", zxv_callback(for_number),
             "(value: any, which: number) => number");
}
