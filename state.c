/* Shared Lua state is ordinary module data, owned and traced by the image. */
#include <zx.h>
#include "abi.h"

/* Every collection has the Lua error name "table", without a brand lookup. */
static zx_value lua_type_name(zx_value value) {
  switch ((int)zxv_value_type(value)) {
  case ZXV_UNDEFINED:
  case ZXV_NULL:
    return zxv_string("nil");
  case ZXV_NUMBER:
    return zxv_string("number");
  case ZXV_BOOLEAN:
    return zxv_string("boolean");
  case ZXV_STRING:
    return zxv_string("string");
  case ZXV_ARRAY:
    if (lua_cdata(value)) {
      return zxv_string("cdata");
    }
    return zxv_length(value) == 1 &&
                   zxv_same(zxv_get(value, zxv_string("[[ziran/lua:proxy]]")),
                            zxv_boolean(1))
               ? zxv_string("userdata")
               : zxv_string("table");
  case ZXV_OBJECT:
  case ZXV_TABLE:
    return zxv_string("table");
  case ZXV_FUNCTION:
    return zxv_string("function");
  case ZXV_CELL:
    return zxv_string("userdata");
  case ZXV_USERDATA: {
    zx_value name = zxv_userdata_class(value);
    return zxv_same(name, zxv_string("fiber")) ? zxv_string("thread") : name;
  }
  default:
    return zxv_string("value");
  }
}

static void zx_module_init(void) {
  zxv_export("type_name", zxv_callback(lua_type_name));
  zx_value metadata[2] = {zxv_array(), zxv_array()};
  zxv_export("metadata", zxv_array_from(metadata, 2));
  zxv_export("hook_active", zxv_list(zxv_boolean(0)));
  zxv_export("weak_tables", zxv_list(zxv_array()));
  /* A shared cell: library.h creates its names table lazily in slot zero. */
  zxv_export("names", zxv_array());
  /* Short text conversions share one lazily populated cache across families. */
  zxv_export("texts", zxv_array());
}
