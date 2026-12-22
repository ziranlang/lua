/* One Lua numeric conversion shared by arithmetic and library families. */
#include "number_parse.h"

static zx_value parse_number(zx_value value) {
  double number;
  return lua_parse_number(value, &number) ? zxv_number(number) : zxv_undefined();
}

static void zx_module_init(void) {
  zxv_export("parse", zxv_callback(parse_number));
}
