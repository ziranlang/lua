/* Lua 5.1 number-to-text rules, shared by the portable formatting module. */
#ifndef ZIRAN_LUA_NUMBER_FORMAT_H
#define ZIRAN_LUA_NUMBER_FORMAT_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

/*%.14g number formatting ---------------------------------------------------*/

/* The exact decimal digits of a positive NUMBER in DIGITS, which holds 800, from
 * its binary mantissa scaled in base-1e9 limbs. POINT receives the place of the
 * decimal point. Returns the digit count. */
static unsigned exact_digits(double number, char *digits, long *point) {
  /* Exact form mantissa * 2^exponent. Halving and doubling are exact. */
  double scaled = number;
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
  unsigned scale = exponent < 0 ? (unsigned)-exponent : 0;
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
  *point = (long)total - (long)scale;
  return total;
}

/* The shortest digits that read back as the positive NUMBER, from the runtime's
 * own text. Rounding them to fourteen gives the same as rounding the exact value:
 * a halfway point between the two would itself be the shortest text. Returns 0
 * when the digits end exactly halfway, and for numbers below the normal range,
 * whose shortest text has too few digits. */
static unsigned shortest_digits(double number, char *digits, long *point) {
  if (number < 2.2250738585072014e-308) {
    return 0;
  }
  char *text = zxv_utf8(zxv_to_string(zxv_number(number)));
  if (!text) {
    return 0;
  }
  unsigned total = 0, at = 0;
  long whole = 0;
  int fraction = 0;
  for (; text[at] == '.' || (text[at] >= '0' && text[at] <= '9'); at++) {
    if (text[at] == '.') {
      fraction = 1;
    } else if (total || text[at] != '0') {
      digits[total++] = text[at];
      whole += !fraction;
    } else {
      whole -= fraction;
    }
  }
  if (text[at] == 'e') {
    long exponent = 0;
    int negative = text[++at] == '-';
    for (at++; text[at]; at++) {
      exponent = exponent * 10 + (text[at] - '0');
    }
    whole += negative ? -exponent : exponent;
  }
  free(text);
  *point = whole;
  while (total && digits[total - 1] == '0') {
    total--;
  }
  return total == 15 && digits[14] == '5' ? 0 : total;
}

/* Formats like C's "%.14g": fourteen significant digits, %e style when the
 * decimal exponent falls outside [-4, 14), trailing zeros removed, with
 * "nan", "inf" and signed zero. Guests cannot call snprintf. */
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
  char digits[800];
  long point = 0;
  unsigned total = shortest_digits(integral, digits, &point);
  if (!total) {
    total = exact_digits(integral, digits, &point);
  }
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

#endif
