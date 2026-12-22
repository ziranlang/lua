/* Shared Lua state is ordinary module data, owned and traced by the image. */
#include <zx.h>

static void zx_module_init(void) {
  zx_value metadata[2] = {zxv_array(), zxv_array()};
  zxv_export("metadata", zxv_array_from(metadata, 2));
  /* A shared cell: library.h creates its names table lazily in slot zero. */
  zxv_export("names", zxv_array());
  /* Short text conversions share one lazily populated cache across families. */
  zxv_export("texts", zxv_array());
}
