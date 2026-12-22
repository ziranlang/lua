/* Lua stack levels over the engine's frame reflection. Level 0 is the
 * library function asking, level 1 the function that called it, and so on.
 * As in Lua, a level is a Lua function, which the frontend marks with the
 * capture holding its environment (lua.c's closure export, storage.h), or a
 * library function,
 * which Lua sees as a C function. The adapter's entry frames and the C
 * helpers a library function calls are not levels: the engine reports every
 * frame and this header decides. Library functions are the values every
 * family registers in the state's shared names table (library.h), so a C
 * level is recognized whichever family bound it. */
#ifndef ZIRAN_LUA_LEVELS_H
#define ZIRAN_LUA_LEVELS_H
#include "context.h"

typedef struct {
  zx_value function;
  double line; /* the current line of a Lua level, or -1 */
  int lua;     /* 1 for Lua source, 0 for a library (C) function */
} LuaLevel;

static int level_library_function(zx_value function) {
  return is_kind(zxv_table_get(library_shared_names(), function), T_STRING);
}

/* A direct library function returns like a Lua function. */
static int level_lua_function(zx_value function) {
  return lua_is_function(function) && !level_library_function(function);
}

/* Whether a frame's function is a Lua level: a Lua function, or a library
 * function, which Lua sees as a C function. */
static int level_counts(zx_value frame, LuaLevel *out) {
  zx_value function = zxv_get(frame, zxv_number(0.0));
  int lua = level_lua_function(function);
  if (!lua && !level_library_function(function)) {
    return 0;
  }
  out->function = function;
  out->line = lua ? zxv_as_number(zxv_get(frame, zxv_number(1.0))) : -1.0;
  out->lua = lua;
  return 1;
}

/* The function at Lua level LEVEL from the library function calling this,
 * or 0 past the outermost level. Level 0 is that library function. Helper
 * frames between are neither Lua nor library functions, so they never
 * count. */
static int lua_level(double level, LuaLevel *out) {
  double counted = -1.0;
  for (double depth = 0.0;; depth++) {
    zx_value frame = zxv_frame_at(depth, undefined());
    if (!is_kind(frame, T_ARRAY)) {
      return 0;
    }
    if (level_counts(frame, out) && ++counted == level) {
      return 1;
    }
  }
}

/* Named local INDEX (from 1) of Lua level LEVEL as [name, value] in *LOCAL,
 * replacing its value with VALUE when SET; *LOCAL is nothing when the level
 * has no such local. Returns 0 past the outermost level. Frame depths count
 * from the function reading them, so the walk and the reads stay here. */
static int lua_level_local(double level, double index, int set, zx_value value,
                           zx_value *local) {
  double counted = -1.0;
  LuaLevel found;
  for (double depth = 0.0;; depth++) {
    zx_value frame = zxv_frame_at(depth, undefined());
    if (!is_kind(frame, T_ARRAY)) {
      return 0;
    }
    if (!level_counts(frame, &found) || ++counted != level) {
      continue;
    }
    *local = undefined();
    if (found.lua && index >= 1) {
      *local = zxv_frame_local(depth, index - 1, undefined());
      if (set && is_kind(*local, T_ARRAY)) {
        zxv_set_frame_local(depth, index - 1, value, undefined());
      }
    }
    return 1;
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
  if (!level_lua_function(function)) {
    return -1.0;
  }
  /* Every Lua function's last capture is its environment cell. */
  return zxv_as_number(zxv_get(zxv_function_info(function), zxv_number(5.0))) - 1.0;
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
