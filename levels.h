/* Lua stack levels over the engine's frame reflection. Level 0 is the
 * library function asking, level 1 the function that called it, and so on.
 * As in Lua, a level is a Lua function, which the frontend marks with the
 * capture holding its environment (lua.c's closure export, storage.h), or a
 * library function,
 * which Lua sees as a C function. The adapter's entry frames and the C
 * helpers a library function calls are not levels: the engine reports every
 * frame and this header decides. Library functions are the values every
 * family registers in library_names (library.h), which must be shared by the
 * families of a state for a C level to be recognized across families. */
#ifndef ZIRAN_LUA_LEVELS_H
#define ZIRAN_LUA_LEVELS_H
#include "library.h"

typedef struct {
  zx_value function;
  double line;  /* the current line of a Lua level, or -1 */
  double depth; /* the engine frame, for its locals */
  int lua;      /* 1 for Lua source, 0 for a library (C) function */
} LuaLevel;

static int level_lua_function(zx_value function) {
  return lua_is_function(function);
}

static int level_library_function(zx_value function) {
  return is_kind(library_names, T_TABLE) &&
         is_kind(zxv_table_get(library_names, function), T_STRING);
}

/* The function at Lua level LEVEL from the library function calling this,
 * or 0 past the outermost level. */
static int lua_level(double level, LuaLevel *out) {
  double counted = -1.0;
  for (double depth = 0.0;; depth++) {
    zx_value frame = zxv_frame_at(depth, undefined());
    if (!is_kind(frame, T_ARRAY)) {
      return 0;
    }
    zx_value function = zxv_get(frame, zxv_number(0.0));
    int lua = level_lua_function(function);
    if (!lua && !level_library_function(function)) {
      continue;
    }
    counted++;
    if (counted == level) {
      out->function = function;
      out->line = lua ? zxv_as_number(zxv_get(frame, zxv_number(1.0))) : -1.0;
      out->depth = depth;
      out->lua = lua;
      return 1;
    }
  }
}

/* LuaJIT's short_src of a file source into OUT (at least 64 bytes): the
 * name, or "..." and its last 56 bytes when it has 60 or more. */
static void level_short_source(zx_value source, char *out) {
  char *name = zxv_utf8(source);
  if (!name) {
    fail("not enough memory", "", "", "");
  }
  size_t length = strlen(name);
  const char *from = name;
  unsigned at = 0;
  if (length >= 60) {
    from += length - 56;
    at = library_write(out, 0, 64, "...");
  }
  library_write(out, at, 64, from);
  free(name);
}

/* "short_src:line: " of a Lua level for an error message, or "" for a C
 * level or past the outermost, as luaL_where writes it. */
static zx_value lua_where(double level) {
  LuaLevel found;
  if (!lua_level(level, &found) || !found.lua || !(found.line > 0)) {
    return library_text("");
  }
  char source[64], digits[40], text[112];
  level_short_source(zxv_get(zxv_function_info(found.function), zxv_number(0.0)),
                     source);
  format_number(found.line, digits);
  unsigned at = library_write(text, 0, sizeof text, source);
  at = library_write(text, at, sizeof text, ":");
  at = library_write(text, at, sizeof text, digits);
  library_write(text, at, sizeof text, ": ");
  return library_text(text);
}

/* The capture holding a Lua function's environment, as the frontend marks
 * it, or -1 for any other function. */
static double lua_environment_capture(zx_value function) {
  if (!lua_is_function(function)) {
    return -1.0;
  }
  return zxv_as_number(zxv_get(function, zxv_string("[[ziran/lua:environment]]")));
}

/* A Lua function's environment, or nothing for any other function. */
static zx_value lua_environment(zx_value function) {
  double index = lua_environment_capture(function);
  zx_value capture = index >= 0 ? zxv_capture(function, index) : undefined();
  return is_kind(capture, T_ARRAY) ? zxv_get(capture, zxv_number(1.0)) : undefined();
}

/* Replaces a Lua function's environment; 0 for any other function. */
static int lua_set_environment(zx_value function, zx_value environment) {
  double index = lua_environment_capture(function);
  return index >= 0 && zxv_set_capture(function, index, environment);
}

#endif
