/* One Lua error-position formatter shared by every library family. */
#include <zx.h>
#include "frames.h"

/* "short_src:line: " of a Lua level for an error message, or "" for a C
 * level or past the outermost, as luaL_where writes it. */
static zx_value lua_location(zx_value at_level) {
  double level = zxv_as_number(at_level);
  LuaLevel found;
  if (!lua_level(level, &found) || !found.lua || !(found.line > 0)) {
    return library_text("");
  }
  char source[64], digits[40], text[112];
  level_short_source(zxv_get(zxv_function_info(found.function), zxv_number(0.0)),
                     source);
  format_unsigned((uint32_t)found.line, digits);
  unsigned at = library_write(text, 0, sizeof text, source);
  at = library_write(text, at, sizeof text, ":");
  at = library_write(text, at, sizeof text, digits);
  library_write(text, at, sizeof text, ": ");
  return library_text(text);
}

static void zx_module_init(void) {
  zxv_export("where", zxv_callback(lua_location));
}
