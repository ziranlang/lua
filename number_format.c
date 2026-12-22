/* One portable copy of Lua's %.14g conversion, shared by its libraries. */
#include <zx.h>
#include "number_format.h"

static zx_value number_text(zx_value value) {
  char text[40];
  format_number(zxv_as_number(value), text);
  return zxv_string(text);
}

static void zx_module_init(void) {
  zxv_export("format", zxv_callback(number_text));
}
