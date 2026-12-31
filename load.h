/* The compiler gets only the ordinary exports used by Lua lowering. Keep
 * this vector in LUA_LIBRARY_ENTRIES order, including indirect call paths. */
static zx_value chunk_library(void) {
  zx_value entries[35] = {
      zx_import("./lua.c", "index"),        zx_import("./lua.c", "set_index"),
      zx_import("./lua.c", "arith"),        zx_import("./lua.c", "unary"),
      zx_import("./lua.c", "compare"),      zx_import("./lua.c", "test"),
      zx_import("./lua.c", "literal"),      zx_import("./lua.c", "select"),
      zx_import("./lua.c", "call"),         zx_import("./lua.c", "call_keep"),
      zx_import("./lua.c", "tail"),         zx_import("./lua.c", "method"),
      zx_import("./lua.c", "method_keep"),  zx_import("./lua.c", "method_tail"),
      zx_import("./lua.c", "table"),        zx_import("./lua.c", "values"),
      zx_import("./lua.c", "concat"),       zx_import("./lua.c", "for_number"),
      zx_import("./lua.c", "call_fixed"),   zx_import("./lua.c", "method_fixed"),
      zx_import("./lua.c", "values_fixed"), zx_import("./lua.c", "pack"),
      zx_import("./lua.c", "ascii_field"),  zx_import("./lua.c", "result"),
      zx_import("./lua.c", "tail_fixed"),   zx_import("./lua.c", "ascii_store"),
      zx_import("./lua.c", "length"),       zx_import("./lua.c", "record"),
      zx_import("./lua.c", "method_found"), zx_import("./lua.c", "tail_library"),
      zx_import("./lua.c", "loop_next"),    zx_import("./lua.c", "loop_value"),
      zx_import("./lua.c", "call_many"),    zx_import("./lua.c", "chunk_add"),
      zx_import("./lua.c", "chunk_require")};
  return zxv_array_from(entries, 35);
}

static zx_value base_compile(zx_value source, zx_value name, zx_value mode,
                             zx_value env) {
  if (!library_is_nil(mode)) {
    int kind = zxv_length(source) && zxv_char_code(source, 0) == 27 ? 'b' : 't';
    unsigned i = 0;
    while (i < zxv_length(mode) && zxv_char_code(mode, i) != kind) {
      i++;
    }
    if (i == zxv_length(mode)) {
      return base_values(undefined(),
                         library_text("attempt to load chunk with wrong mode"));
    }
  }
  if (library_is_nil(env)) {
    env = base_globals_entry(undefined(), undefined());
  }
  zx_value compiler = zxv_native("lua.load");
  zx_value result = zxv_call(compiler, zxv_list(source, name, env, chunk_library()));
  zx_value fn = lua_slot(result, 0);
  return library_is_nil(fn) ? base_values(undefined(), lua_slot(result, 1)) : fn;
}

static zx_value load_option(zx_value args, List list, unsigned i, const char *caller) {
  return library_is_nil(library_argument(args, list, i))
             ? undefined()
             : library_check_string(args, list, i, caller);
}

static zx_value base_load(zx_value context, zx_value args) {
  List list = list_of(args);
  int reader = zxv_as_number(context) != 0;
  const char *caller = reader ? "load" : "loadstring";
  zx_value input = library_argument(args, list, 0);
  zx_value name = load_option(args, list, 1, caller);
  zx_value mode = load_option(args, list, 2, caller);
  zx_value source = library_text("");
  if (reader && is_kind(input, T_FUNCTION)) {
    if (library_is_nil(name)) {
      name = library_text("=(load)");
    }
    for (;;) {
      zx_value outcome = zxv_protect(input);
      if (!zxv_truth(lua_slot(outcome, 0))) {
        return base_values(undefined(), library_caught(lua_slot(outcome, 1)));
      }
      zx_value part = first(lua_slot(outcome, 1));
      if (library_is_nil(part)) {
        break;
      }
      if (is_kind(part, T_NUMBER)) {
        part = library_number_bytes(part);
      } else if (!is_kind(part, T_STRING)) {
        return base_values(undefined(),
                           library_text("reader function must return a string"));
      }
      if (!zxv_length(part)) {
        break;
      }
      source = zxv_concat(source, zxv_as_bytes(part));
    }
  } else {
    source = library_check_string(args, list, 0, caller);
  }
  return base_compile(source, name, mode, library_argument(args, list, 3));
}

static zx_value base_loadfile(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value path = load_option(args, list, 0, "loadfile");
  zx_value mode = load_option(args, list, 1, "loadfile");
  int standard = library_is_nil(path);
  zx_value name =
      standard ? library_text("=stdin") : zxv_concat(library_text("@"), path);
  zx_value file = standard
                      ? zxv_call1(zxv_native("host.stream"), zxv_number(0))
                      : zxv_call2(zxv_native("host.fopen"), path, library_text("rb"));
  zx_value bytes = file;
  if (!is_kind(file, T_ARRAY)) {
    bytes = zxv_call2(zxv_native("host.fread"), file, zxv_number(INFINITY));
    if (!standard) {
      zxv_call1(zxv_native("host.fclose"), file);
    }
  }
  if (is_kind(bytes, T_ARRAY)) {
    zx_value prefix = standard ? library_text("stdin") : path;
    return base_values(
        undefined(),
        zxv_concat(zxv_concat(library_text("cannot open "), prefix),
                   zxv_concat(library_text(": "), zxv_as_bytes(lua_slot(bytes, 1)))));
  }
  return base_compile(library_is_nil(bytes) ? library_text("") : bytes, name, mode,
                      library_argument(args, list, 2));
}

static zx_value base_dofile(zx_value context, zx_value args) {
  List list = list_of(args);
  zx_value loaded =
      base_loadfile(context, zxv_list(load_option(args, list, 0, "dofile")));
  if (library_is_nil(first(loaded))) {
    zxv_throw(lua_slot(loaded, 1));
    return undefined();
  }
  return zxv_call0(loaded);
}
