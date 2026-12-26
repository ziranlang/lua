#ifndef LUA_ABI_H
#define LUA_ABI_H
/* The portable Lua image uses one little-endian LP64 guest layout on every
 * host. These describe the guest ABI, never the process that runs the image. */
#define LUA_ABI_ARCH "x64"
#define LUA_ABI_OS "Linux"
#define LUA_JIT_VERSION "LuaJIT 2.1.1737090214"
#define LUA_JIT_VERSION_NUM 20199

enum { DATA_META, DATA_TYPE, DATA_BYTES, DATA_VIEW, DATA_NUMBER, DATA_OFFSET };

static int lua_cdata(zx_value value) {
  return zxv_value_type(value) == ZXV_ARRAY && zxv_length(value) == 1 &&
         zxv_same(zxv_get(value, zxv_string("[[ziran/lua:proxy]]")), zxv_boolean(1)) &&
         zxv_same(
             zxv_get(zxv_get(value, zxv_number(0)), zxv_string("[[ziran/lua:cdata]]")),
             zxv_boolean(1));
}
#endif
