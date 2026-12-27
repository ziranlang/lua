/* LuaJIT's bit library as a ziran/lua standard library family: operations
 * on 32-bit integers with LuaJIT's argument conversion, results and errors.
 * Linked only into programs that can reach the bit global. */
#include <stdint.h>
#include <zx.h>
#include "library.h"

/* LuaJIT's lj_num2bit: add 2^52 + 2^51 and keep the low 32 bits of the
 * double, which rounds to the nearest integer, ties to even, modulo 2^32.
 * Numeric strings convert first; anything else is an argument error. */
static uint32_t bit_argument(zx_value arguments, List list, unsigned index,
                             const char *function) {
  union {
    double d;
    uint64_t u;
  } bits;

  bits.d = library_check_number(arguments, list, index, function) + 6755399441055744.0;
  return (uint32_t)bits.u;
}

static zx_value bit_result(uint32_t value) {
  return zxv_number((double)(int32_t)value);
}

static uint32_t bit_of(double number) {
  union {
    double d;
    uint64_t u;
  } bits;

  bits.d = number + 6755399441055744.0;
  return (uint32_t)bits.u;
}

/* The common calls pass plain numbers: read them directly. Anything else,
 * including strings and result packs, takes the general argument path. */
static int bit_numbers(zx_value arguments, unsigned count, uint32_t *out) {
  if (zxv_length(arguments) != (double)count) {
    return 0;
  }
  for (unsigned i = 0; i < count; i++) {
    zx_value item = zxv_get(arguments, zxv_number((double)i));
    if (!is_kind(item, T_NUMBER)) {
      return 0;
    }
    out[i] = bit_of(zxv_as_number(item));
  }
  return 1;
}

static zx_value bit_tobit(zx_value context, zx_value arguments) {
  (void)context;
  uint32_t fast[1];
  if (bit_numbers(arguments, 1, fast)) {
    return bit_result(fast[0]);
  }
  List list = list_of(arguments);
  return bit_result(bit_argument(arguments, list, 0, "tobit"));
}

static zx_value bit_bnot(zx_value context, zx_value arguments) {
  (void)context;
  uint32_t fast[1];
  if (bit_numbers(arguments, 1, fast)) {
    return bit_result(~fast[0]);
  }
  List list = list_of(arguments);
  return bit_result(~bit_argument(arguments, list, 0, "bnot"));
}

static zx_value bit_bswap(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  uint32_t v = bit_argument(arguments, list, 0, "bswap");
  return bit_result((v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) |
                    (v << 24));
}

/* band, bor and bxor take one or more arguments and check every one before
 * combining them. */
static zx_value bit_fold(zx_value arguments, int operation, const char *function) {
  /* Mask checks typically have two numeric operands. Keep them in local
   * values instead of allocating an addressable scratch array per call. */
  if (zxv_length(arguments) == 2.0) {
    zx_value a = lua_slot(arguments, 0), b = lua_slot(arguments, 1);
    if (zxv_is_number(a) && zxv_is_number(b)) {
      uint32_t left = bit_of(zxv_as_number(a)), right = bit_of(zxv_as_number(b));
      return bit_result(operation == 0   ? left & right
                        : operation == 1 ? left | right
                                         : left ^ right);
    }
  }
  List list = list_of(arguments);
  unsigned count = list_total(list) ? list_total(list) : 1;
  uint32_t value = bit_argument(arguments, list, 0, function);
  for (unsigned i = 1; i < count; i++) {
    uint32_t next = bit_argument(arguments, list, i, function);
    value = operation == 0   ? value & next
            : operation == 1 ? value | next
                             : value ^ next;
  }
  return bit_result(value);
}

static zx_value bit_band(zx_value context, zx_value arguments) {
  (void)context;
  return bit_fold(arguments, 0, "band");
}

static zx_value bit_bor(zx_value context, zx_value arguments) {
  (void)context;
  return bit_fold(arguments, 1, "bor");
}

static zx_value bit_bxor(zx_value context, zx_value arguments) {
  (void)context;
  return bit_fold(arguments, 2, "bxor");
}

/* Shift counts use their low five bits. */
static zx_value bit_shift(zx_value arguments, int kind, const char *function) {
  uint32_t fast[2], value, amount;
  if (bit_numbers(arguments, 2, fast)) {
    value = fast[0];
    amount = fast[1] & 31u;
  } else {
    List list = list_of(arguments);
    value = bit_argument(arguments, list, 0, function);
    amount = bit_argument(arguments, list, 1, function) & 31u;
  }
  switch (kind) {
  case 0:
    return bit_result(value << amount);
  case 1:
    return bit_result(value >> amount);
  case 2:
    return bit_result((uint32_t)((int32_t)value >> amount));
  case 3:
    return bit_result(amount ? (value << amount) | (value >> (32u - amount)) : value);
  default:
    return bit_result(amount ? (value >> amount) | (value << (32u - amount)) : value);
  }
}

static zx_value bit_lshift(zx_value context, zx_value arguments) {
  (void)context;
  return bit_shift(arguments, 0, "lshift");
}

static zx_value bit_rshift(zx_value context, zx_value arguments) {
  (void)context;
  return bit_shift(arguments, 1, "rshift");
}

static zx_value bit_arshift(zx_value context, zx_value arguments) {
  (void)context;
  return bit_shift(arguments, 2, "arshift");
}

static zx_value bit_rol(zx_value context, zx_value arguments) {
  (void)context;
  return bit_shift(arguments, 3, "rol");
}

static zx_value bit_ror(zx_value context, zx_value arguments) {
  (void)context;
  return bit_shift(arguments, 4, "ror");
}

/* tohex(x [, n]): n hex digits, 8 by default and at most 254, uppercase
 * when n is negative. The value keeps its low 4n bits and pads with zeros
 * to n digits; a zero value with n = 0 has no digits. A missing n differs
 * from an explicit nil, which is an argument error. */
static zx_value bit_tohex(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  uint64_t value = bit_argument(arguments, list, 0, "tohex");
  int32_t digits =
      list_total(list) > 1 ? (int32_t)bit_argument(arguments, list, 1, "tohex") : 8;
  int upper = digits < 0;
  if (upper) {
    digits = (int32_t)(~(uint32_t)digits + 1u);
  }
  if ((uint32_t)digits > 254u) {
    digits = 254;
  }
  if (digits < 16) {
    value &= ((uint64_t)1 << (4 * digits)) - 1u;
  }
  const char *alphabet = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  char reversed[24];
  unsigned length = 0;
  while (value) {
    reversed[length++] = alphabet[value & 15u];
    value >>= 4;
  }
  char text[256];
  unsigned at = 0;
  for (int32_t pad = digits - (int32_t)length; pad > 0; pad--) {
    text[at++] = '0';
  }
  while (length) {
    text[at++] = reversed[--length];
  }
  text[at] = 0;
  return library_text(text);
}

static const LuaLibraryEntry bit_functions[] = {
    {"arshift", bit_arshift}, {"band", bit_band},   {"bnot", bit_bnot},
    {"bor", bit_bor},         {"bswap", bit_bswap}, {"bxor", bit_bxor},
    {"lshift", bit_lshift},   {"rol", bit_rol},     {"ror", bit_ror},
    {"rshift", bit_rshift},   {"tobit", bit_tobit}, {"tohex", bit_tohex},
};

static int bit_bound;

static zx_value bit_open(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, bit_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  zx_value table =
      library_table(bit_functions, sizeof bit_functions / sizeof bit_functions[0]);
  library_register(environment, "bit", table);
  bit_bound = 1;
  return table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(bit_open, undefined()));
}
