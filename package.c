/* The Lua package library as a ziran/lua standard library family, as LuaJIT
 * 2.1 defines it: require and its four searchers, package.loaded, preload,
 * path, cpath, config, searchpath, loadlib and seeall. Files are found
 * through the ziran/host C library natives. A runtime without them, such as
 * a guest, keeps the preload searcher, empty paths and seeall. module finds
 * the Lua function that called it through the engine's frame reflection
 * (levels.h) and replaces that function's environment. */
#include <stdint.h>
#include <zx.h>
#include "library.h"

/* Lua 5.1's defaults for an installation under /usr/local. */
#define PACKAGE_PATH                                                                   \
  "./?.lua;/usr/local/share/lua/5.1/?.lua;/usr/local/share/lua/5.1/?/init.lua;"        \
  "/usr/local/lib/lua/5.1/?.lua;/usr/local/lib/lua/5.1/?/init.lua"
#define PACKAGE_CPATH                                                                  \
  "./?.so;/usr/local/lib/lua/5.1/?.so;/usr/local/lib/lua/5.1/loadall.so"

/* A ZX provider registers through (ZxRuntime *, void *). Stock Lua C
 * libraries need a lua_State, so no searcher loads one and loadlib reports
 * the facility absent. */
static const char package_c_error[] =
    "ZX does not implement the Lua 5.1 C module ABI (lua_State)";

/* The package table, which the searchers read their paths and preload table
 * from, as LuaJIT's do through their environment; the table of loaded
 * modules (the registry's _LOADED); the marker of a module being loaded;
 * and the functions captured when the family opened. */
static zx_value package_table, package_loaded, package_loading;
static zx_value package_error_function, package_loadfile;
static zx_value package_index, package_set_index, package_call;
static zx_value package_getenv, package_fopen, package_fclose;
/* The built-in searchers by index from 1, in a raw table: guest C keeps
 * engine values in scalar statics, not static arrays. */
static zx_value package_searchers;
static int package_bound;

/* Text ---------------------------------------------------------------------*/

/* A growing NUL-terminated byte buffer for paths and messages. */
typedef struct {
  char *data;
  size_t length, capacity;
} PackageText;

static void package_add(PackageText *text, const char *data, size_t length) {
  if (length > SIZE_MAX - 1 - text->length) {
    free(text->data);
    fail("not enough memory", "", "", "");
  }
  size_t needed = text->length + length + 1;
  if (needed > text->capacity) {
    size_t capacity = text->capacity ? text->capacity : 64;
    while (capacity < needed) {
      capacity = capacity > SIZE_MAX / 2 ? needed : capacity * 2;
    }
    char *grown = realloc(text->data, capacity);
    if (!grown) {
      free(text->data);
      fail("not enough memory", "", "", "");
    }
    text->data = grown;
    text->capacity = capacity;
  }
  memcpy(text->data + text->length, data, length);
  text->length += length;
  text->data[text->length] = 0;
}

static void package_append(PackageText *text, const char *data) {
  package_add(text, data, strlen(data));
}

/* The Lua string holding the buffer's bytes. The buffer is released. */
static zx_value package_string(PackageText *text) {
  zx_value value = library_bytes(text->data ? text->data : "", text->length);
  free(text->data);
  text->data = NULL;
  text->length = text->capacity = 0;
  return value;
}

/* The first occurrence of a nonempty MARK in TEXT, or NULL. */
static const char *package_find(const char *text, const char *mark) {
  for (; *text; text++) {
    size_t i = 0;
    while (mark[i] && text[i] == mark[i]) {
      i++;
    }
    if (!mark[i]) {
      return text;
    }
  }
  return NULL;
}

/* luaL_gsub: TEXT with each nonoverlapping MARK, left to right, replaced. */
static void package_replace(PackageText *out, const char *text, const char *mark,
                            const char *replacement) {
  size_t length = strlen(mark);
  const char *match;
  while ((match = package_find(text, mark)) != NULL) {
    package_add(out, text, (size_t)(match - text));
    package_append(out, replacement);
    text = match + length;
  }
  package_append(out, text);
}

static char *package_copy(const char *text) {
  size_t length = strlen(text);
  char *copy = malloc(length + 1);
  if (!copy) {
    fail("not enough memory", "", "", "");
  }
  memcpy(copy, text, length + 1);
  return copy;
}

/* A string's bytes as C sees them, up to the first NUL. Free the result. */
static char *package_bytes(zx_value value) {
  if (is_kind(value, T_NUMBER)) {
    char digits[40];
    format_number(zxv_as_number(value), digits);
    return package_copy(digits);
  }
  char *bytes = zxv_utf8(value);
  if (!bytes) {
    fail("not enough memory", "", "", "");
  }
  return bytes;
}

/* Values -------------------------------------------------------------------*/

/* luaL_checkstring: a string, or a number in its %.14g text. */
static char *package_check(zx_value arguments, List list, unsigned index,
                           const char *function) {
  zx_value value = library_argument(arguments, list, index);
  if (!is_kind(value, T_STRING) && !is_kind(value, T_NUMBER)) {
    library_type_error(arguments, list, index, function, zxv_string("string"));
  }
  return package_bytes(value);
}

/* luaL_optstring: a missing or nil argument takes the default. */
static char *package_optional(zx_value arguments, List list, unsigned index,
                              const char *fallback, const char *function) {
  if (library_is_nil(library_argument(arguments, list, index))) {
    return package_copy(fallback);
  }
  return package_check(arguments, list, index, function);
}

static int package_truth(zx_value value) {
  return !library_is_nil(value) && !(is_kind(value, T_BOOLEAN) && !zxv_truth(value));
}

static zx_value package_text(const char *text) {
  return library_bytes(text, strlen(text));
}

/* lua_getfield and lua_setfield: indexing with metamethods. */
static zx_value package_get(zx_value table, const char *key) {
  return zxv_call3(package_index, table, library_text(key), undefined());
}

static void package_set(zx_value table, zx_value key, zx_value value) {
  zxv_call3(package_set_index, table, key, value);
}

/* lua_call(L, 1, 1): one argument, one result, through Lua's call rules. */
static zx_value package_invoke(zx_value function, zx_value argument) {
  zx_value items[3] = {function, undefined(), argument};
  return zxv_call(package_call, zxv_array_from(items, 3));
}

/* No results, as a C function that returns 0. */
static zx_value package_nothing(void) {
  return zxv_pack(zxv_array());
}

/* luaL_error through base's error, which positions a message by Lua levels.
 * Level 1 is the library function raising it, so level 2 is its caller: a
 * Lua function adds its position. A searcher that require called runs under
 * a C function (INNER), so its message carries none, at level 0. */
static zx_value package_raise(PackageText *text, int inner) {
  zx_value message = package_string(text);
  zxv_call2(package_error_function, message, zxv_number(inner ? 0.0 : 2.0));
  zxv_throw(message);
  return undefined();
}

static zx_value package_raise_text(const char *text, int inner) {
  PackageText message = {0};
  package_append(&message, text);
  return package_raise(&message, inner);
}

/* Searching paths ----------------------------------------------------------*/

/* fopen(filename, "r") succeeds. */
static int package_readable(const char *filename) {
  zx_value stream = zxv_call2(package_fopen, package_text(filename), library_text("r"));
  if (is_kind(stream, T_ARRAY)) {
    return 0;
  }
  zxv_call1(package_fclose, stream);
  return 1;
}

/* searchpath: the first readable file among PATH's templates with NAME,
 * its SEP replaced by REP, in place of each '?'. Returns the file name, or
 * NULL after adding "\n\tno file 'name'" to MISSING for each file tried. */
static char *package_search(const char *name, const char *path, const char *sep,
                            const char *rep, PackageText *missing) {
  PackageText module = {0};
  if (*sep) {
    package_replace(&module, name, sep, rep);
  } else {
    package_append(&module, name);
  }
  for (;;) {
    while (*path == ';') {
      path++;
    }
    if (!*path) {
      break;
    }
    size_t length = 0;
    while (path[length] && path[length] != ';') {
      length++;
    }
    PackageText template = {0}, filename = {0};
    package_add(&template, path, length);
    path += length;
    package_replace(&filename, template.data, "?", module.data);
    free(template.data);
    if (package_readable(filename.data)) {
      free(module.data);
      return filename.data;
    }
    package_append(missing, "\n\tno file '");
    package_append(missing, filename.data);
    package_append(missing, "'");
    free(filename.data);
  }
  free(module.data);
  return NULL;
}

static void package_append_value(PackageText *text, zx_value value) {
  char *bytes = package_bytes(value);
  package_append(text, bytes);
  free(bytes);
}

/* findfile: the file for NAME along package.path or package.cpath, or
 * nothing with the files tried in *MISSING. */
static zx_value package_find_file(zx_value name, const char *field, int inner,
                                  zx_value *missing) {
  zx_value path = package_get(package_table, field);
  if (!is_kind(path, T_STRING) && !is_kind(path, T_NUMBER)) {
    PackageText message = {0};
    package_append(&message, "'package.");
    package_append(&message, field);
    package_append(&message, "' must be a string");
    package_raise(&message, inner);
  }
  char *module = package_bytes(name);
  char *templates = package_bytes(path);
  PackageText tried = {0};
  char *found = package_search(module, templates, ".", "/", &tried);
  free(module);
  free(templates);
  if (!found) {
    *missing = package_string(&tried);
    return undefined();
  }
  free(tried.data);
  zx_value filename = package_text(found);
  free(found);
  return filename;
}

/* "error loading module 'name' from file 'filename':\n\treason" */
static zx_value package_load_error(zx_value name, zx_value filename, zx_value reason,
                                   int inner) {
  PackageText message = {0};
  package_append(&message, "error loading module '");
  package_append_value(&message, name);
  package_append(&message, "' from file '");
  package_append_value(&message, filename);
  package_append(&message, "':\n\t");
  if (is_kind(reason, T_STRING) || is_kind(reason, T_NUMBER)) {
    package_append_value(&message, reason);
  }
  return package_raise(&message, inner);
}

/* Searchers ----------------------------------------------------------------*/

/* Each searcher takes the module name and returns a loader function, a
 * message saying where it looked, or nothing. */
static zx_value package_preload_search(zx_value name, int inner) {
  zx_value preload = package_get(package_table, "preload");
  if (!is_kind(preload, T_TABLE)) {
    return package_raise_text("'package.preload' must be a table", inner);
  }
  zx_value loader = zxv_call3(package_index, preload, name, undefined());
  if (!library_is_nil(loader)) {
    return loader;
  }
  PackageText message = {0};
  package_append(&message, "\n\tno field package.preload['");
  package_append_value(&message, name);
  package_append(&message, "']");
  return package_string(&message);
}

static zx_value package_lua_search(zx_value name, int inner) {
  zx_value missing = undefined();
  zx_value filename = package_find_file(name, "path", inner, &missing);
  if (is_nothing(filename)) {
    return missing;
  }
  if (!is_kind(package_loadfile, T_FUNCTION)) {
    return package_load_error(
        name, filename, library_text("Lua file compilation is unavailable"), inner);
  }
  zx_value loaded = zxv_call1(package_loadfile, filename);
  zx_value chunk = first(loaded);
  if (library_is_nil(chunk)) {
    zx_value reason = is_kind(loaded, T_ARRAY) && zxv_is_pack(loaded)
                          ? zxv_get(loaded, zxv_number(1.0))
                          : undefined();
    return package_load_error(name, filename, reason, inner);
  }
  return chunk;
}

static zx_value package_c_search(zx_value name, int inner) {
  zx_value missing = undefined();
  zx_value filename = package_find_file(name, "cpath", inner, &missing);
  if (is_nothing(filename)) {
    return missing;
  }
  return package_load_error(name, filename, library_text(package_c_error), inner);
}

/* A dotted name's root, such as "a" for "a.b.c", along cpath. */
static zx_value package_root_search(zx_value name, int inner) {
  char *text = package_bytes(name);
  size_t dot = 0;
  while (text[dot] && text[dot] != '.') {
    dot++;
  }
  if (!text[dot]) {
    free(text);
    return package_nothing();
  }
  zx_value root = library_bytes(text, dot);
  free(text);
  zx_value missing = undefined();
  zx_value filename = package_find_file(root, "cpath", inner, &missing);
  if (is_nothing(filename)) {
    return missing;
  }
  return package_load_error(name, filename, library_text(package_c_error), inner);
}

typedef zx_value (*PackageSearch)(zx_value name, int inner);

static const PackageSearch package_search_functions[4] = {
    package_preload_search, package_lua_search, package_c_search, package_root_search};

/* luaL_checkstring's string as C passes it on: up to its first NUL. */
static zx_value package_name(zx_value arguments, List list, const char *function) {
  char *bytes = package_check(arguments, list, 0, function);
  zx_value name = package_text(bytes);
  free(bytes);
  return name;
}

/* The searchers as Lua calls them, from package.loaders. */
static zx_value package_searcher(int index, zx_value arguments) {
  List list = list_of(arguments);
  return package_search_functions[index](package_name(arguments, list, "searcher"), 0);
}

static zx_value package_preload_searcher(zx_value context, zx_value arguments) {
  (void)context;
  return package_searcher(0, arguments);
}

static zx_value package_lua_searcher(zx_value context, zx_value arguments) {
  (void)context;
  return package_searcher(1, arguments);
}

static zx_value package_c_searcher(zx_value context, zx_value arguments) {
  (void)context;
  return package_searcher(2, arguments);
}

static zx_value package_root_searcher(zx_value context, zx_value arguments) {
  (void)context;
  return package_searcher(3, arguments);
}

static zx_value (*const package_searcher_functions[4])(zx_value, zx_value) = {
    package_preload_searcher, package_lua_searcher, package_c_searcher,
    package_root_searcher};

/* Library functions --------------------------------------------------------*/

static zx_value package_require(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value name = package_name(arguments, list, "require");
  zx_value module = zxv_call3(package_index, package_loaded, name, undefined());
  if (package_truth(module)) {
    if (zxv_same(module, package_loading)) {
      PackageText message = {0};
      package_append(&message, "loop or previous error loading module '");
      package_append_value(&message, name);
      package_append(&message, "'");
      return package_raise(&message, 0);
    }
    return module;
  }
  zx_value loaders = package_get(package_table, "loaders");
  if (!is_kind(loaders, T_TABLE)) {
    return package_raise_text("'package.loaders' must be a table", 0);
  }
  zx_value missing = library_text("");
  zx_value loader;
  for (double i = 1.0;; i++) {
    loader = zxv_table_get(loaders, zxv_number(i));
    if (library_is_nil(loader)) {
      PackageText message = {0};
      package_append(&message, "module '");
      package_append_value(&message, name);
      package_append(&message, "' not found:");
      package_append_value(&message, missing);
      return package_raise(&message, 0);
    }
    /* A built-in searcher runs as a C function that require called. */
    zx_value found = undefined();
    int builtin = -1;
    for (int k = 0; k < 4; k++) {
      if (zxv_same(loader, zxv_table_get(package_searchers, zxv_number(k + 1.0)))) {
        builtin = k;
      }
    }
    found = first(builtin >= 0 ? package_search_functions[builtin](name, 1)
                               : package_invoke(loader, name));
    if (is_kind(found, T_FUNCTION)) {
      loader = found;
      break;
    }
    if (is_kind(found, T_STRING)) {
      missing = zxv_concat(missing, zxv_as_bytes(found));
    } else if (is_kind(found, T_NUMBER)) {
      char digits[40];
      format_number(zxv_as_number(found), digits);
      missing = zxv_concat(missing, library_text(digits));
    }
  }
  package_set(package_loaded, name, package_loading);
  zx_value result = first(package_invoke(loader, name));
  if (!library_is_nil(result)) {
    package_set(package_loaded, name, result);
  }
  module = zxv_call3(package_index, package_loaded, name, undefined());
  if (zxv_same(module, package_loading)) {
    module = zxv_boolean(1);
    package_set(package_loaded, name, module);
  }
  return module;
}

static zx_value package_searchpath(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  /* LuaJIT's call evaluates its argument checks from the last to the first. */
  char *rep = package_optional(arguments, list, 3, "/", "searchpath");
  char *sep = package_optional(arguments, list, 2, ".", "searchpath");
  char *path = package_check(arguments, list, 1, "searchpath");
  char *name = package_check(arguments, list, 0, "searchpath");
  PackageText missing = {0};
  char *found = package_search(name, path, sep, rep, &missing);
  free(name);
  free(path);
  free(sep);
  free(rep);
  if (found) {
    free(missing.data);
    zx_value result = package_text(found);
    free(found);
    return result;
  }
  zx_value items[2] = {undefined(), package_string(&missing)};
  return library_values(items, 2);
}

static zx_value package_loadlib(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  free(package_check(arguments, list, 0, "loadlib"));
  free(package_check(arguments, list, 1, "loadlib"));
  zx_value items[3] = {undefined(), library_text(package_c_error),
                       library_text("absent")};
  return library_values(items, 3);
}

/* The globals, which a module's metatable reads missing fields from. */
static zx_value package_globals;

static zx_value package_seeall(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value module = library_argument(arguments, list, 0);
  if (!is_kind(module, T_TABLE)) {
    return library_type_error(arguments, list, 0, "seeall", zxv_string("table"));
  }
  zx_value metatable = zxv_table_meta(module);
  if (!is_kind(metatable, T_TABLE)) {
    metatable = zxv_table_new(zxv_number(0.0), zxv_number(1.0));
    zxv_table_set_meta(module, metatable);
  }
  package_set(metatable, library_text("__index"), package_globals);
  return package_nothing();
}

/* luaL_findtable over the globals: each part of a dotted name is read raw
 * and a missing part becomes a new table, stored with metamethods. Returns
 * the table, or nothing when a part holds something that is not a table. */
static zx_value package_find_table(zx_value table, zx_value name) {
  char *text = package_bytes(name);
  const char *part = text;
  for (;;) {
    const char *end = part;
    while (*end && *end != '.') {
      end++;
    }
    zx_value key = library_bytes(part, (size_t)(end - part));
    zx_value child = zxv_table_get(table, key);
    if (library_is_nil(child)) {
      child = zxv_table_new(zxv_number(0.0), zxv_number(1.0));
      package_set(table, key, child);
    } else if (!is_kind(child, T_TABLE)) {
      free(text);
      return undefined();
    }
    table = child;
    if (!*end) {
      break;
    }
    part = end + 1;
  }
  free(text);
  return table;
}

/* module(name, ...): LuaJIT's lj_cf_package_module. The loaded table keeps
 * the module, which becomes the environment of the Lua function calling
 * module, and each further argument is called with it. */
static zx_value package_module(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value name = package_name(arguments, list, "module");
  zx_value module = zxv_call3(package_index, package_loaded, name, undefined());
  if (!is_kind(module, T_TABLE)) {
    module = package_find_table(package_globals, name);
    if (is_nothing(module)) {
      PackageText message = {0};
      package_append(&message, "name conflict for module '");
      package_append_value(&message, name);
      package_append(&message, "'");
      return package_raise(&message, 0);
    }
    package_set(package_loaded, name, module);
  }
  if (library_is_nil(package_get(module, "_NAME"))) {
    char *text = package_bytes(name);
    size_t prefix = strlen(text);
    while (prefix && text[prefix - 1] != '.') {
      prefix--;
    }
    package_set(module, library_text("_M"), module);
    package_set(module, library_text("_NAME"), name);
    package_set(module, library_text("_PACKAGE"), library_bytes(text, prefix));
    free(text);
  }
  LuaLevel caller;
  if (!lua_level(1.0, &caller) || !caller.lua) {
    return package_raise_text("'module' not called from a Lua function", 1);
  }
  lua_set_environment(caller.function, module);
  for (unsigned i = 1; i < list_total(list); i++) {
    package_invoke(library_argument(arguments, list, i), module);
  }
  return package_nothing();
}

/* Opening ------------------------------------------------------------------*/

static const LuaLibraryEntry package_functions[] = {
    {"loadlib", package_loadlib},
    {"searchpath", package_searchpath},
    {"seeall", package_seeall},
};

static const LuaLibraryEntry package_guest_functions[] = {
    {"seeall", package_seeall},
};

/* The standard libraries already open, which package.loaded records. */
static const char *const package_libraries[] = {
    "bit", "coroutine", "debug", "io", "math", "os", "string", "table",
};

static zx_value package_probe(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return zxv_native("host.fopen");
}

/* LUA_PATH or LUA_CPATH, where ";;" stands for the default, or the default. */
static zx_value package_path(const char *variable, const char *fallback) {
  zx_value setting = zxv_call1(package_getenv, library_text(variable));
  if (!is_kind(setting, T_STRING)) {
    return library_text(fallback);
  }
  char *path = package_bytes(setting);
  PackageText expansion = {0}, result = {0};
  package_append(&expansion, ";");
  package_append(&expansion, fallback);
  package_append(&expansion, ";");
  package_replace(&result, path, ";;", expansion.data);
  free(expansion.data);
  free(path);
  return package_string(&result);
}

static zx_value package_base(zx_value environment, const char *name) {
  return zxv_table_get(environment, key_of(zxv_string(name)));
}

/* LuaJIT exposes these two table functions only after their preload
 * loaders run. They use the same storage and capacity hints as literals. */
static zx_value package_table_new(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double n = library_check_number(arguments, list, 0, "new");
  double h = library_check_number(arguments, list, 1, "new");
  return zxv_table_new(zxv_number(n > 0 ? floor(n) : 0),
                       zxv_number(h > 0 ? floor(h) : 0));
}

static zx_value package_table_clear(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  if (!lua_is_table(table)) {
    return library_type_error(arguments, list, 0, "clear", zxv_string("table"));
  }
  /* Preserve aliases, metatable and allocated capacity. */
  for (unsigned i = 1; i <= 3; i++) {
    zx_value span = lua_slot(table, i);
    unsigned length = (unsigned)zxv_length(span);
    for (unsigned j = 0; j < length; j++) {
      lua_store(span, j, undefined());
    }
  }
  return library_none();
}

static zx_value package_table_loader(zx_value context, zx_value arguments) {
  (void)arguments;
  int clear = zxv_truth(context);
  zx_value fn = clear ? library_function("clear", package_table_clear)
                      : library_function("new", package_table_new);
  zx_value table = package_base(package_globals, "table");
  if (lua_is_table(table)) {
    zxv_table_set(table, library_text(clear ? "clear" : "new"), fn);
  }
  return fn;
}

static zx_value package_ffi(zx_value math, zx_value arguments) {
  (void)arguments;
  return zxv_call1(zx_import("./ffi.c", "open"), math);
}

static zx_value package_open(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, package_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  package_error_function = package_base(environment, "error");
  if (!is_kind(package_error_function, T_FUNCTION)) {
    return fail("the package library needs the base library's error function", "", "",
                "");
  }
  package_loadfile = package_base(environment, "loadfile");
  package_index = zx_import("./lua.c", "index");
  package_set_index = zx_import("./lua.c", "set_index");
  package_call = zx_import("./lua.c", "call");
  package_globals = environment;
  /* LuaJIT 2.1 marks a module being loaded with the number whose bits are
   * KEY_SENTINEL, the sign bit and 's': -5.6817549271743e-322. */
  uint64_t bits = 0x8000000000000073ULL;
  double marker;
  memcpy(&marker, &bits, sizeof marker);
  package_loading = zxv_number(marker);
  int host = zxv_truth(
      zxv_get(zxv_protect(zxv_bind(package_probe, undefined())), zxv_number(0.0)));
  package_table =
      host ? library_table(package_functions,
                           sizeof package_functions / sizeof package_functions[0])
           : library_table(package_guest_functions,
                           sizeof package_guest_functions /
                               sizeof package_guest_functions[0]);
  zx_value loaders = zxv_table_new(zxv_number(host ? 4.0 : 1.0), zxv_number(0.0));
  package_searchers = zxv_table_new(zxv_number(4.0), zxv_number(0.0));
  for (int k = 0; k < (host ? 4 : 1); k++) {
    zx_value searcher = library_function("searcher", package_searcher_functions[k]);
    zxv_table_set(package_searchers, zxv_number(k + 1.0), searcher);
    zxv_table_set(loaders, zxv_number(k + 1.0), searcher);
  }
  zx_value path = library_text(""), cpath = path;
  if (host) {
    package_getenv = zxv_native("host.getenv");
    package_fopen = zxv_native("host.fopen");
    package_fclose = zxv_native("host.fclose");
    path = package_path("LUA_PATH", PACKAGE_PATH);
    cpath = package_path("LUA_CPATH", PACKAGE_CPATH);
  }
  package_loaded = zxv_table_new(zxv_number(0.0), zxv_number(16.0));
  zxv_table_set(package_table, key_of(zxv_string("loaders")), loaders);
  zxv_table_set(package_table, key_of(zxv_string("path")), path);
  zxv_table_set(package_table, key_of(zxv_string("cpath")), cpath);
  zxv_table_set(package_table, key_of(zxv_string("config")),
                library_text("/\n;\n?\n!\n-\n"));
  zxv_table_set(package_table, key_of(zxv_string("loaded")), package_loaded);
  zx_value preload = zxv_table_new(zxv_number(0.0), zxv_number(4.0));
  /* Keep the portable symbols independent of later writes to Lua's math table. */
  static const char *const symbols[] = {
      "abs",  "acos",  "asin", "atan",  "atan2", "ceil", "cos",  "cosh", "exp", "floor",
      "fmod", "ldexp", "log",  "log10", "pow",   "sin",  "sinh", "sqrt", "tan", "tanh"};
  zx_value math = package_base(environment, "math"),
           bindings = zxv_table_new(zxv_number(0), zxv_number(20));
  if (lua_is_table(math)) {
    for (unsigned i = 0; i < sizeof symbols / sizeof symbols[0]; i++) {
      zx_value key = library_text(symbols[i]);
      zxv_table_set(bindings, key, zxv_table_get(math, key));
    }
  }
  zxv_table_set(preload, library_text("ffi"), zxv_bind(package_ffi, bindings));
  zxv_table_set(preload, library_text("table.new"),
                zxv_bind(package_table_loader, zxv_boolean(0)));
  zxv_table_set(preload, library_text("table.clear"),
                zxv_bind(package_table_loader, zxv_boolean(1)));
  zxv_table_set(package_table, key_of(zxv_string("preload")), preload);
  for (unsigned i = 0; i < sizeof package_libraries / sizeof package_libraries[0];
       i++) {
    zx_value key = key_of(zxv_string(package_libraries[i]));
    zx_value library = zxv_table_get(environment, key);
    if (is_kind(library, T_TABLE)) {
      zxv_table_set(package_loaded, key, library);
    }
  }
  zxv_table_set(package_loaded, key_of(zxv_string("_G")), environment);
  library_register(environment, "package", package_table);
  zxv_table_set(environment, key_of(zxv_string("require")),
                library_function("require", package_require));
  zxv_table_set(environment, key_of(zxv_string("module")),
                library_function("module", package_module));
  package_bound = 1;
  return package_table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(package_open, undefined()));
}
