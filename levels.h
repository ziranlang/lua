/* Lua stack levels and positions over shared frame metadata. */
#ifndef ZIRAN_LUA_LEVELS_H
#define ZIRAN_LUA_LEVELS_H
#include "frames.h"

/* Error positions share one formatter; helper frames are not Lua levels. */
static zx_value lua_where(double level) {
  return zxv_call1(zx_import("./location.c", "where"), zxv_number(level));
}

#endif
