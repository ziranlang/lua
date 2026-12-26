/* One portable copy of Lua's %.14g conversion, shared by its libraries. */
#include <zx.h>
#include "number_format.h"

static zx_value number_text(zx_value value) {
  double n = zxv_as_number(value);
  /* Nonzero integers of at most fourteen digits already have exactly the
   * same decimal representation in ZX and Lua. Leave signed zero to %.14g. */
  if (n != 0.0 && n > -1e14 && n < 1e14 && n == floor(n)) {
    return zxv_to_string(zxv_number(n));
  }
  char text[40];
  format_number(n, text);
  return zxv_string(text);
}

static void zx_module_init(void) {
  zxv_export("format", zxv_callback(number_text));
}
