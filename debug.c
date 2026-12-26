/* The Lua debug library as a ziran/lua standard library family, over the
 * engine's neutral reflection of running code: traceback, getinfo, getlocal,
 * setlocal, getupvalue, setupvalue, getfenv, setfenv, getmetatable,
 * setmetatable and getregistry, as LuaJIT 2.1 defines them. Levels count Lua
 * functions and library functions as levels.h decides. Function names come
 * from the calling instruction in Lua, which ZX frames do not record, so
 * getinfo leaves name and namewhat empty and tracebacks describe functions
 * by where they were defined, as Lua does for an unnamed function. debug.debug
 * requires runtime chunk compilation. */
#include <zx.h>
#include "library.h"

/* The globals, the registry and the environments set on functions that are
 * not Lua functions, keyed by object. */
static zx_value debug_globals, debug_registry, debug_environments;
static int debug_bound;

/* Arguments -----------------------------------------------------------------*/

/* luaL_checkint/optint: a number, or a string that converts to one,
 * truncated toward zero. */
static double debug_integer(zx_value arguments, List list, unsigned index,
                            const char *function) {
  double number = library_check_number(arguments, list, index, function);
  return number >= -2147483648.0 && number < 2147483648.0 ? trunc(number)
                                                          : -2147483648.0;
}

/* luaL_checkstring's bytes up to the first NUL. Free the result. */
static char *debug_bytes(zx_value arguments, List list, unsigned index,
                         const char *fallback, const char *function) {
  zx_value value = library_argument(arguments, list, index);
  if (fallback && library_is_nil(value)) {
    size_t length = strlen(fallback);
    char *copy = malloc(length + 1);
    if (!copy) {
      fail("not enough memory", "", "", "");
    }
    memcpy(copy, fallback, length + 1);
    return copy;
  }
  if (is_kind(value, T_NUMBER)) {
    char digits[40];
    format_number(zxv_as_number(value), digits);
    char *copy = malloc(strlen(digits) + 1);
    if (!copy) {
      fail("not enough memory", "", "", "");
    }
    memcpy(copy, digits, strlen(digits) + 1);
    return copy;
  }
  if (!is_kind(value, T_STRING)) {
    library_type_error(arguments, list, index, function, zxv_string("string"));
  }
  char *bytes = zxv_utf8(value);
  if (!bytes) {
    fail("not enough memory", "", "", "");
  }
  return bytes;
}

static int debug_has(const char *options, char option) {
  for (; *options; options++) {
    if (*options == option) {
      return 1;
    }
  }
  return 0;
}

/* Function facts --------------------------------------------------------------*/

static zx_value debug_info_item(zx_value function, unsigned index) {
  return zxv_get(zxv_function_info(function), zxv_number((double)index));
}

/* "@source", as Lua names a chunk loaded from a file. */
static zx_value debug_source(zx_value function) {
  return zxv_concat(library_text("@"), zxv_as_bytes(debug_info_item(function, 0)));
}

static zx_value debug_short_source(zx_value function) {
  char text[64];
  level_short_source(debug_info_item(function, 0), text);
  return library_text(text);
}

/* Upvalues of a Lua function: its captures but the environment. */
static double debug_upvalues(zx_value function) {
  if (!level_lua_function(function)) {
    return 0.0;
  }
  return zxv_as_number(debug_info_item(function, 5)) - 1.0;
}

/* The capture of upvalue INDEX (from 1), skipping the environment's. */
static double debug_upvalue_capture(zx_value function, double index) {
  return index - 1.0 < lua_environment_capture(function) ? index - 1.0 : index;
}

/* No results, as a C function that returns 0. */
static zx_value debug_nothing(void) {
  return zxv_pack(zxv_array());
}

static void debug_set(zx_value table, const char *key, zx_value value) {
  zxv_table_set(table, key_of(zxv_string(key)), value);
}

/* getinfo ---------------------------------------------------------------------*/

static zx_value debug_getinfo(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value target = library_argument(arguments, list, 0);
  zx_value function = target;
  double line = -1.0;
  int lua = 0;
  if (!is_kind(target, T_FUNCTION)) {
    if (!is_kind(target, T_NUMBER) && !is_kind(target, T_STRING)) {
      return library_argument_error(0, "getinfo", "function or level expected");
    }
    double level = debug_integer(arguments, list, 0, "getinfo");
    LuaLevel found;
    if (level < 0 || !lua_level(level, &found)) {
      return undefined();
    }
    function = found.function;
    line = found.line;
    lua = found.lua;
  } else {
    lua = level_lua_function(function);
  }
  char *options = debug_bytes(arguments, list, 1, "flnSu", "getinfo");
  for (const char *option = options; *option; option++) {
    if (!debug_has("SlnufL", *option)) {
      free(options);
      return library_argument_error(1, "getinfo", "invalid option");
    }
  }
  zx_value info = zxv_table_new(zxv_number(0.0), zxv_number(12.0));
  if (debug_has(options, 'S')) {
    if (lua) {
      int main = zxv_as_number(debug_info_item(function, 1)) == 0.0;
      debug_set(info, "source", debug_source(function));
      debug_set(info, "short_src", debug_short_source(function));
      debug_set(info, "what", library_text(main ? "main" : "Lua"));
      debug_set(info, "linedefined", debug_info_item(function, 1));
      debug_set(info, "lastlinedefined", debug_info_item(function, 2));
    } else {
      debug_set(info, "source", library_text("=[C]"));
      debug_set(info, "short_src", library_text("[C]"));
      debug_set(info, "what", library_text("C"));
      debug_set(info, "linedefined", zxv_number(-1.0));
      debug_set(info, "lastlinedefined", zxv_number(-1.0));
    }
  }
  if (debug_has(options, 'l')) {
    debug_set(info, "currentline", zxv_number(line > 0 ? line : -1.0));
  }
  if (debug_has(options, 'u')) {
    debug_set(info, "nups", zxv_number(debug_upvalues(function)));
  }
  if (debug_has(options, 'n')) {
    debug_set(info, "namewhat", library_text(""));
  }
  if (debug_has(options, 'f')) {
    debug_set(info, "func", function);
  }
  if (debug_has(options, 'L') && lua) {
    zx_value lines = zxv_function_lines(function);
    zx_value active = zxv_table_new(zxv_number(0.0), zxv_number(8.0));
    double count = zxv_length(lines);
    for (double i = 0; i < count; i++) {
      zxv_table_set(active, zxv_get(lines, zxv_number(i)), zxv_boolean(1));
    }
    debug_set(info, "activelines", active);
  }
  free(options);
  return info;
}

/* traceback -------------------------------------------------------------------*/

enum { DEBUG_LEVELS_FIRST = 12, DEBUG_LEVELS_LAST = 10 };

/* "\n\tshort_src:line: in ..." for one level, as Lua 5.1's db_errorfb. */
static zx_value debug_traceback_line(LuaLevel *found) {
  if (!found->lua) {
    return library_text("\n\t[C]: ?");
  }
  char text[160], digits[40];
  unsigned at = library_write(text, 0, sizeof text, "\n\t");
  char source[64];
  level_short_source(debug_info_item(found->function, 0), source);
  at = library_write(text, at, sizeof text, source);
  at = library_write(text, at, sizeof text, ":");
  if (found->line > 0) {
    format_number(found->line, digits);
    at = library_write(text, at, sizeof text, digits);
    at = library_write(text, at, sizeof text, ":");
  }
  if (zxv_as_number(debug_info_item(found->function, 1)) == 0.0) {
    library_write(text, at, sizeof text, " in main chunk");
  } else {
    format_number(zxv_as_number(debug_info_item(found->function, 1)), digits);
    at = library_write(text, at, sizeof text, " in function <");
    at = library_write(text, at, sizeof text, source);
    at = library_write(text, at, sizeof text, ":");
    at = library_write(text, at, sizeof text, digits);
    library_write(text, at, sizeof text, ">");
  }
  return library_text(text);
}

static zx_value debug_traceback(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value message = library_argument(arguments, list, 0);
  if (!library_is_nil(message) && !is_kind(message, T_STRING) &&
      !is_kind(message, T_NUMBER)) {
    return message;
  }
  double level = library_is_nil(library_argument(arguments, list, 1))
                     ? 1.0
                     : debug_integer(arguments, list, 1, "traceback");
  zx_value text = library_text("");
  if (!library_is_nil(message)) {
    zx_value bytes =
        is_kind(message, T_NUMBER) ? library_text("") : zxv_as_bytes(message);
    if (is_kind(message, T_NUMBER)) {
      char digits[40];
      format_number(zxv_as_number(message), digits);
      bytes = library_text(digits);
    }
    text = zxv_concat(bytes, library_text("\n"));
  }
  text = zxv_concat(text, library_text("stack traceback:"));
  LuaLevel found;
  int first_part = 1;
  while (lua_level(level++, &found)) {
    if (level > DEBUG_LEVELS_FIRST && first_part) {
      LuaLevel later;
      if (!lua_level(level + DEBUG_LEVELS_LAST, &later)) {
        level--;
      } else {
        text = zxv_concat(text, library_text("\n\t..."));
        while (lua_level(level + DEBUG_LEVELS_LAST, &later)) {
          level++;
        }
      }
      first_part = 0;
      continue;
    }
    text = zxv_concat(text, debug_traceback_line(&found));
  }
  return text;
}

/* Locals and upvalues ---------------------------------------------------------*/

static zx_value debug_local(zx_value arguments, int set) {
  const char *name = set ? "setlocal" : "getlocal";
  List list = list_of(arguments);
  double level = debug_integer(arguments, list, 0, name);
  double index = debug_integer(arguments, list, 1, name);
  if (set && list_total(list) < 3) {
    return library_argument_error(2, name, "value expected");
  }
  zx_value local = undefined();
  if (level < 0 || !lua_level_local(level, index, set,
                                    library_argument(arguments, list, 2), &local)) {
    return library_argument_error(0, name, "level out of range");
  }
  if (!is_kind(local, T_ARRAY)) {
    return undefined();
  }
  zx_value label = zxv_as_bytes(zxv_get(local, zxv_number(0.0)));
  if (set) {
    return label;
  }
  zx_value items[2] = {label, zxv_get(local, zxv_number(1.0))};
  return library_values(items, 2);
}

static zx_value debug_getlocal(zx_value context, zx_value arguments) {
  (void)context;
  return debug_local(arguments, 0);
}

static zx_value debug_setlocal(zx_value context, zx_value arguments) {
  (void)context;
  return debug_local(arguments, 1);
}

/* Upvalue INDEX of a Lua function; nothing for a C function or an index
 * outside its upvalues. */
static zx_value debug_upvalue(zx_value arguments, int set) {
  const char *name = set ? "setupvalue" : "getupvalue";
  List list = list_of(arguments);
  zx_value function = library_argument(arguments, list, 0);
  if (!is_kind(function, T_FUNCTION)) {
    return library_type_error(arguments, list, 0, name, zxv_string("function"));
  }
  double index = debug_integer(arguments, list, 1, name);
  if (set && list_total(list) < 3) {
    return library_argument_error(2, name, "value expected");
  }
  if (index < 1 || index > debug_upvalues(function)) {
    return debug_nothing();
  }
  double capture = debug_upvalue_capture(function, index);
  zx_value upvalue = zxv_capture(function, capture);
  if (!is_kind(upvalue, T_ARRAY)) {
    return debug_nothing();
  }
  zx_value label = zxv_get(upvalue, zxv_number(0.0));
  label = is_kind(label, T_STRING) ? zxv_as_bytes(label) : library_text("");
  if (set) {
    zxv_set_capture(function, capture, library_argument(arguments, list, 2));
    return label;
  }
  zx_value items[2] = {label, zxv_get(upvalue, zxv_number(1.0))};
  return library_values(items, 2);
}

static zx_value debug_getupvalue(zx_value context, zx_value arguments) {
  (void)context;
  return debug_upvalue(arguments, 0);
}

static zx_value debug_setupvalue(zx_value context, zx_value arguments) {
  (void)context;
  return debug_upvalue(arguments, 1);
}

/* The environment is an implementation capture, never a Lua upvalue. */
static double checked_capture(zx_value arguments, List list, unsigned at,
                              const char *name, zx_value function) {
  if (!is_kind(function, T_FUNCTION)) {
    library_type_error(arguments, list, at, name, zxv_string("function"));
  }
  if (!level_lua_function(function) && !strcmp(name, "upvaluejoin")) {
    library_argument_error(at, name, "Lua function expected");
  }
  double index = debug_integer(arguments, list, at + 1, name);
  if (index < 1 || index > debug_upvalues(function)) {
    library_argument_error(at + 1, name, "index out of range");
  }
  return debug_upvalue_capture(function, index);
}

static zx_value debug_upvalueid(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value fn = library_argument(arguments, list, 0);
  double index = checked_capture(arguments, list, 0, "upvalueid", fn);
  return zxv_capture_cell(fn, index);
}

static zx_value debug_upvaluejoin(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value fn = library_argument(arguments, list, 0);
  double index = checked_capture(arguments, list, 0, "upvaluejoin", fn);
  zx_value source = library_argument(arguments, list, 2);
  double from = checked_capture(arguments, list, 2, "upvaluejoin", source);
  if (!zxv_join_capture(fn, index, source, from)) {
    return library_argument_error(3, "upvaluejoin", "index out of range");
  }
  return library_none();
}

/* Environments and metatables -------------------------------------------------*/

/* Objects that have an environment besides Lua functions. */
static int debug_environment_owner(zx_value value) {
  return is_kind(value, T_FUNCTION) || is_kind(value, T_USERDATA);
}

static zx_value debug_getfenv(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  if (!list_total(list)) {
    return library_argument_error(0, "getfenv", "value expected");
  }
  zx_value target = library_argument(arguments, list, 0);
  if (level_lua_function(target)) {
    zx_value environment = lua_environment(target);
    return is_kind(environment, T_TABLE) ? environment : debug_globals;
  }
  if (!debug_environment_owner(target)) {
    return undefined();
  }
  zx_value environment = zxv_table_get(debug_environments, target);
  return is_kind(environment, T_TABLE) ? environment : debug_globals;
}

static zx_value debug_setfenv(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value environment = library_argument(arguments, list, 1);
  if (!is_kind(environment, T_TABLE)) {
    return library_type_error(arguments, list, 1, "setfenv", zxv_string("table"));
  }
  zx_value target = library_argument(arguments, list, 0);
  if (lua_set_environment(target, environment)) {
    return target;
  }
  if (!debug_environment_owner(target)) {
    zx_value message =
        library_text("'setfenv' cannot change environment of given object");
    zxv_throw(zxv_concat(lua_where(1), message));
  }
  zxv_table_set(debug_environments, target, environment);
  return target;
}

static zx_value debug_getmetatable(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  if (!list_total(list)) {
    return library_argument_error(0, "getmetatable", "value expected");
  }
  zx_value metatable = zxv_value_meta(library_argument(arguments, list, 0));
  return is_kind(metatable, T_TABLE) ? metatable : undefined();
}

static zx_value debug_setmetatable(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value metatable = library_argument(arguments, list, 1);
  if (!library_is_nil(metatable) && !is_kind(metatable, T_TABLE)) {
    /* lj_lib_checktabornil names no type. */
    return library_argument_error(1, "setmetatable", "nil or table expected");
  }
  zxv_value_set_meta(library_argument(arguments, list, 0),
                     library_is_nil(metatable) ? undefined() : metatable);
  return zxv_boolean(1);
}

static zx_value debug_getregistry(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return debug_registry;
}

/* LuaJIT shares its hook across coroutines in a state. Suppress nested
 * events even when a hook invokes another Lua function or raises. */
static zx_value hook_function;
static int hook_call, hook_return, hook_line, hook_busy, hook_count, hook_left;

static zx_value debug_sethook(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  unsigned index = 0;
  zx_value fn = library_argument(arguments, list, index);
  if (is_kind(fn, T_USERDATA) &&
      zxv_same(zxv_userdata_class(fn), zxv_string("fiber"))) {
    index++;
    fn = library_argument(arguments, list, index);
  }
  if (library_is_nil(fn)) {
    hook_function = undefined();
    hook_call = hook_return = hook_line = hook_count = hook_left = 0;
  } else {
    if (!is_kind(fn, T_FUNCTION)) {
      return library_type_error(arguments, list, index, "sethook",
                                zxv_string("function"));
    }
    int count = library_is_nil(library_argument(arguments, list, index + 2))
                    ? 0
                    : (int)debug_integer(arguments, list, index + 2, "sethook");
    char *mask = debug_bytes(arguments, list, index + 1, NULL, "sethook");
    hook_function = fn;
    hook_call = debug_has(mask, 'c');
    hook_return = debug_has(mask, 'r');
    hook_line = debug_has(mask, 'l');
    hook_count = hook_left = count;
    free(mask);
  }
  lua_store(zx_import("./state.c", "hook_active"), 0,
            zxv_boolean(!library_is_nil(hook_function)));
  return library_none();
}

static zx_value debug_gethook(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  char mask[4];
  unsigned n = 0;
  if (hook_call) {
    mask[n++] = 'c';
  }
  if (hook_return) {
    mask[n++] = 'r';
  }
  if (hook_line) {
    mask[n++] = 'l';
  }
  mask[n] = 0;
  zx_value items[] = {hook_function, library_text(mask), zxv_number(hook_count)};
  return library_values(items, 3);
}

static zx_value hook_body(zx_value event, zx_value arguments) {
  (void)arguments;
  double code = zxv_as_number(event);
  const char *name = code > 0     ? "line"
                     : code == 0  ? "call"
                     : code == -1 ? "return"
                                  : "count";
  return zxv_call2(hook_function, library_text(name), code > 0 ? event : undefined());
}

static void hook_dispatch(zx_value event) {
  hook_busy = 1;
  zx_value result = zxv_protect(zxv_bind(hook_body, event));
  hook_busy = 0;
  if (!zxv_truth(lua_slot(result, 0))) {
    zxv_throw(lua_slot(result, 1));
  }
}

/* Positive events are source lines. Count at Lua execution points, independent
 * of the number of backend instructions used to implement each statement. */
static zx_value debug_event(zx_value event) {
  if (!hook_busy && !is_nothing(hook_function)) {
    double code = zxv_as_number(event);
    if (code > 0 && hook_count > 0 && --hook_left == 0) {
      hook_left = hook_count;
      hook_dispatch(zxv_number(-2));
    }
    if (code > 0 ? hook_line : code == 0 ? hook_call : hook_return) {
      hook_dispatch(event);
    }
  }
  return undefined();
}

/* The interactive console reads a line at a time, sharing the Lua globals
 * but protecting each command independently. */
static zx_value debug_console(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  zx_value stream = zxv_native("host.stream");
  zx_value input = zxv_call1(stream, zxv_number(0));
  zx_value output = zxv_call1(stream, zxv_number(2));
  zx_value write = zxv_native("host.fwrite");
  zx_value read = zxv_native("host.fgets");
  zx_value load = zx_import("./base.c", "loadstring");
  for (;;) {
    zxv_call2(write, output, library_text("lua_debug> "));
    zx_value line = zxv_call2(read, input, zxv_boolean(0));
    if (!is_kind(line, T_STRING) || zxv_same(line, library_text("cont"))) {
      break;
    }
    zx_value loaded = zxv_call2(load, line, library_text("=(debug command)"));
    zx_value message = undefined();
    if (library_is_nil(first(loaded))) {
      message = lua_slot(loaded, 1);
    } else {
      zx_value outcome = zxv_protect(loaded);
      if (!zxv_truth(lua_slot(outcome, 0))) {
        message = library_caught(lua_slot(outcome, 1));
      }
    }
    if (!library_is_nil(message)) {
      if (!is_kind(message, T_STRING)) {
        message = library_text("(error object is not a string)");
      }
      zxv_call2(write, output, zxv_concat(message, library_text("\n")));
    }
  }
  return library_none();
}

/* Opening -----------------------------------------------------------------------*/

static const LuaLibraryEntry debug_functions[] = {
    {"gethook", debug_gethook},           {"sethook", debug_sethook},
    {"getfenv", debug_getfenv},           {"getinfo", debug_getinfo},
    {"getlocal", debug_getlocal},         {"getmetatable", debug_getmetatable},
    {"getregistry", debug_getregistry},   {"getupvalue", debug_getupvalue},
    {"setfenv", debug_setfenv},           {"setlocal", debug_setlocal},
    {"setmetatable", debug_setmetatable}, {"setupvalue", debug_setupvalue},
    {"upvalueid", debug_upvalueid},       {"upvaluejoin", debug_upvaluejoin},
    {"traceback", debug_traceback},       {"debug", debug_console},
};

/* The registry holds the package library's loaded and preload tables under
 * LuaJIT's names, so it opens after package. */
static zx_value debug_open(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, debug_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  debug_globals = environment;
  hook_function = undefined();
  debug_environments = zxv_table_new(zxv_number(0.0), zxv_number(4.0));
  debug_registry = zxv_table_new(zxv_number(0.0), zxv_number(4.0));
  zx_value package = zxv_table_get(environment, key_of(zxv_string("package")));
  if (is_kind(package, T_TABLE)) {
    static const char *const fields[][2] = {{"_LOADED", "loaded"},
                                            {"_PRELOAD", "preload"}};
    for (unsigned i = 0; i < 2; i++) {
      zx_value table = zxv_table_get(package, key_of(zxv_string(fields[i][1])));
      if (is_kind(table, T_TABLE)) {
        zxv_table_set(debug_registry, key_of(zxv_string(fields[i][0])), table);
      }
    }
  }
  zx_value table = library_table(debug_functions,
                                 sizeof debug_functions / sizeof debug_functions[0]);
  library_register(environment, "debug", table);
  debug_bound = 1;
  return table;
}

static void zx_module_init(void) {
  zxv_export("event", zxv_callback(debug_event));
  zxv_export("open", zxv_bind(debug_open, undefined()));
}
