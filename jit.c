/* LuaJIT-compatible control surface for the portable ZX trace compiler. */
#include <zx.h>
#include "library.h"
#include "abi.h"

static int opened, enabled = 1, recording;
static unsigned hotloop = 56, maxtrace = 1000, trace_count;
static zx_value traces, sites, callbacks, helpers, exit_stub, disabled, hook_state;
static uint32_t random_state[8] = {0x104ae231, 0x9ba8101b, 0x5ecad879, 0x9c8ad3bd,
                                   0x71860dd9, 0xae6c9d02, 0x7d16a938, 0x33184755};

static zx_value j_table(void) {
  return zxv_table_new(zxv_number(0), zxv_number(8));
}

static void j_put(zx_value table, const char *name, zx_value v) {
  zxv_table_set(table, library_text(name), v);
}

static zx_value j_get(zx_value table, const char *name) {
  return zxv_table_get(table, library_text(name));
}

#define J_ARG(i) library_argument(args, list, i)

static zx_value j_caller(void) {
  LuaLevel level;
  return lua_level(0, &level) ? level.function : undefined();
}

static zx_value j_proto(zx_value fn) {
  return zxv_call1(zxv_native("lua.address"), fn);
}

static void j_reset(void) {
  traces = zxv_array();
  sites = j_table();
  trace_count = 0;
}

static zx_value j_notify(zx_value state, zx_value args) {
  (void)args;
  return zxv_call3(lua_slot(state, 0), lua_slot(state, 1), lua_slot(state, 2),
                   lua_slot(state, 3));
}

static void j_event(const char *event, unsigned id, zx_value owner) {
  zx_value fn = j_get(callbacks, "trace");
  if (is_kind(fn, T_FUNCTION)) {
    zx_value state = zxv_list(fn, library_text(event), zxv_number(id), owner);
    zx_value result = zxv_protect(zxv_bind(j_notify, state));
    if (!zxv_truth(lua_slot(result, 0))) {
      recording = 0;
      j_put(callbacks, "trace", undefined());
      zxv_throw(lua_slot(result, 1));
    }
  }
}

static zx_value j_mode(zx_value context, zx_value args) {
  List list = list_of(args);
  zx_value target = J_ARG(0);
  int mode = (int)zxv_as_number(context);
  if (library_is_nil(target)) {
    if (mode == 2) {
      j_reset();
      j_event("flush", 0, undefined());
    } else {
      enabled = mode;
    }
  } else if (mode == 2 && is_kind(target, T_NUMBER)) {
    double id = zxv_as_number(target);
    if (id >= 1 && id <= trace_count) {
      zx_value t = lua_slot(traces, id);
      if (!is_nothing(t)) {
        zxv_table_set(sites, lua_slot(t, 5), undefined());
        lua_store(traces, id, undefined());
      }
    }
  } else {
    if (zxv_value_type(target) == ZXV_BOOLEAN && zxv_truth(target)) {
      LuaLevel level;
      target = lua_level(1, &level) ? level.function : undefined();
    }
    if (!is_kind(target, T_FUNCTION)) {
      return library_error("function expected");
    }
    if (mode != 2) {
      zxv_table_set(disabled, j_proto(target), zxv_boolean(mode == 0));
    }
    if (mode != 1) {
      for (unsigned i = 1; i <= trace_count; i++) {
        zx_value t = lua_slot(traces, i);
        if (!is_nothing(t) && zxv_same(lua_slot(t, 6), j_proto(target))) {
          zxv_table_set(sites, lua_slot(t, 5), undefined());
          lua_store(traces, i, undefined());
        }
      }
    }
  }
  return library_none();
}

static zx_value j_status(zx_value context, zx_value args) {
  (void)context;
  (void)args;
  return zxv_boolean(enabled);
}

static zx_value j_attach(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value fn = J_ARG(0), event = J_ARG(1);
  if (!is_kind(fn, T_FUNCTION)) {
    return library_error("callback expected");
  }
  if (library_is_nil(event)) {
    if (zxv_same(j_get(callbacks, "trace"), fn)) {
      j_put(callbacks, "trace", undefined());
    }
  } else if (zxv_same(event, library_text("trace"))) {
    j_put(callbacks, "trace", fn);
  } else {
    return library_error("unsupported JIT event");
  }
  return library_none();
}

static zx_value j_options(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  if (!list_total(list)) {
    hotloop = 56;
    maxtrace = 1000;
  }
  for (unsigned i = 0; i < list_total(list); i++) {
    char text[96];
    copy_chars(library_check_string(args, list, i, "start"), text, sizeof text);
    if (text[0] >= '0' && text[0] <= '3' && !text[1]) {
      hotloop = text[0] == '0' ? 0 : 56;
      continue;
    }
    const char *p = text;
    unsigned *setting;
    if (!strncmp(p, "hotloop=", 8)) {
      setting = &hotloop;
    } else if (!strncmp(p, "maxtrace=", 9)) {
      setting = &maxtrace;
    } else {
      return library_error("unknown or malformed optimization flag");
    }
    p += setting == &hotloop ? 8 : 9;
    if (!*p) {
      return library_error("optimization value expected");
    }
    unsigned n = 0;
    while (*p) {
      if (*p < '0' || *p > '9' || n > 100000) {
        return library_error("invalid optimization value");
      }
      n = n * 10 + (*p++ - '0');
    }
    *setting = n;
  }
  return library_none();
}

static zx_value j_security(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value key = J_ARG(0);
  static const char *const modes[] = {"strhash", "strid", "prng", "mcode"};
  for (unsigned i = 0; i < 4; i++) {
    if (zxv_same(key, library_text(modes[i]))) {
      return zxv_number(1);
    }
  }
  return library_error("invalid security option");
}

/* The state controls randomized eviction when the trace budget fills. */
static unsigned j_random(void) {
  uint32_t x = random_state[0];
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  for (unsigned i = 0; i < 7; i++) {
    random_state[i] = random_state[i + 1];
  }
  random_state[7] = x;
  return x;
}

static zx_value j_prng(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value state = J_ARG(0), out = j_table();
  for (unsigned i = 0; i < 8; i++) {
    zx_value key = zxv_number(i + 1);
    zxv_table_set(out, key, zxv_number(random_state[i]));
    if (!library_is_nil(state)) {
      if (!lua_is_table(state)) {
        return library_error("PRNG state table expected");
      }
      zx_value value = zxv_table_get(state, key);
      if (!is_kind(value, T_NUMBER)) {
        return library_error("invalid PRNG state");
      }
      random_state[i] = (uint32_t)zxv_as_number(value);
    }
  }
  return out;
}

static zx_value j_exit(zx_value value) {
  return zxv_list(value);
}

static zx_value j_execute(zx_value fn, zx_value a, zx_value i, zx_value limit,
                          zx_value step) {
  return zxv_call(fn, zxv_list(a, i, limit, step));
}

static zx_value j_step(zx_value key, zx_value operation, zx_value a, zx_value i,
                       zx_value limit, zx_value step) {
  if (!enabled || !hotloop || !maxtrace || recording || !is_kind(a, T_NUMBER) ||
      !is_kind(i, T_NUMBER) || !is_kind(limit, T_NUMBER) || !is_kind(step, T_NUMBER) ||
      zxv_as_number(step) == 0 || zxv_truth(lua_slot(hook_state, 0))) {
    return zxv_boolean(0);
  }
  zx_value owner = j_caller(), proto = j_proto(owner);
  if (is_nothing(proto) || zxv_truth(zxv_table_get(disabled, proto))) {
    return zxv_boolean(0);
  }
  key = zxv_number(zxv_as_number(proto) * 4294967296.0 + zxv_as_number(key));
  zx_value site = zxv_table_get(sites, key);
  int up = zxv_as_number(step) > 0;
  if (is_nothing(site) || zxv_truth(lua_slot(site, 0)) != up) {
    site = zxv_list(zxv_boolean(up), zxv_number(0), undefined());
    zxv_table_set(sites, key, site);
  }
  zx_value trace = lua_slot(site, 2);
  if (is_nothing(trace)) {
    double hits = zxv_as_number(lua_slot(site, 1)) + 1;
    lua_store(site, 1, zxv_number(hits));
    if (hits < hotloop) {
      return zxv_boolean(0);
    }
    recording = 1;
    unsigned id;
    if (trace_count >= maxtrace) {
      id = 1 + j_random() % maxtrace;
      zx_value old = lua_slot(traces, id);
      if (!is_nothing(old)) {
        zxv_table_set(sites, lua_slot(old, 5), undefined());
      }
    } else {
      id = ++trace_count;
    }
    j_event("start", id, owner);
    int op = (int)zxv_as_number(operation);
    trace = zxv_call3(zxv_native("lua.trace"), zxv_number(op % 4), zxv_boolean(op >= 4),
                      zxv_boolean(up));
    lua_store(trace, 5, key);
    lua_store(trace, 6, proto);
    lua_store(trace, 7, zxv_list(a, i, limit, step));
    lua_store(traces, id, trace);
    lua_store(site, 2, trace);
    j_event("stop", id, owner);
    recording = 0;
  }
  zx_value result =
      zxv_call(lua_slot(helpers, 0), zxv_list(lua_slot(trace, 0), a, i, limit, step));
  return zxv_call1(exit_stub, result);
}

/* Function inspection uses the portable compiler's decoded function records.
 * Keep the result on the closure, so repeated lookups need no recompilation. */
static zx_value j_facts(zx_value fn) {
  if (!is_kind(fn, T_FUNCTION)) {
    return library_error("function expected");
  }
  zx_value facts = zxv_get(fn, zxv_string("@lua.facts"));
  if (is_nothing(facts)) {
    zx_value dump = zxv_get(fn, zxv_string("@lua.dump"));
    if (!is_kind(dump, T_STRING)) {
      return undefined();
    }
    zx_value pair = zxv_call1(zxv_native("lua.inspect"), zxv_as_bytes(dump));
    facts = lua_slot(pair, 0);
    zxv_set(fn, zxv_string("@lua.facts"), facts);
  }
  return facts;
}

static zx_value j_funcinfo(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value fn = J_ARG(0), facts = j_facts(fn), meta = zxv_function_info(fn),
           info = j_table();
  if (is_nothing(facts)) {
    j_put(info, "addr", zxv_call1(zxv_native("lua.address"), fn));
    return info;
  }
  j_put(info, "params", lua_slot(facts, 0));
  j_put(info, "isvararg", lua_slot(facts, 1));
  j_put(info, "stackslots", lua_slot(facts, 2));
  j_put(info, "bytecodes", zxv_number(zxv_length(lua_slot(facts, 3))));
  j_put(info, "gcconsts", zxv_number(zxv_length(lua_slot(facts, 4))));
  j_put(info, "nconsts", zxv_number(zxv_length(lua_slot(facts, 5))));
  j_put(info, "source", zxv_concat(library_text("@"), lua_slot(meta, 0)));
  j_put(info, "linedefined", lua_slot(meta, 1));
  j_put(info, "lastlinedefined", lua_slot(meta, 2));
  j_put(info, "upvalues", zxv_number(zxv_as_number(lua_slot(meta, 5)) - 1));
  return info;
}

static zx_value j_funcbc(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value facts = j_facts(J_ARG(0));
  double pc = library_check_number(args, list, 1, "funcbc");
  if (is_nothing(facts) || !(pc >= 0 && pc < zxv_length(lua_slot(facts, 3)))) {
    return library_none();
  }
  zx_value row = lua_slot(lua_slot(facts, 3), pc);
  return zxv_pack(zxv_list(lua_slot(row, 0), zxv_number(zxv_length(row) - 1)));
}

static zx_value j_funck(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value facts = j_facts(J_ARG(0));
  double id = library_check_number(args, list, 1, "funck");
  if (is_nothing(facts)) {
    return library_none();
  }
  zx_value pool = lua_slot(facts, id < 0 ? 4 : 5);
  double index = id < 0 ? -id - 1 : id;
  if (!(index >= 0 && index < zxv_length(pool))) {
    return library_none();
  }
  zx_value value = lua_slot(pool, index);
  return id < 0 ? zxv_as_bytes(value) : value;
}

static zx_value j_funcuvname(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value fn = J_ARG(0);
  double id = library_check_number(args, list, 1, "funcuvname");
  if (!level_lua_function(fn) ||
      !(id >= 0 && id < zxv_as_number(lua_slot(zxv_function_info(fn), 5)) - 1)) {
    return library_none();
  }
  zx_value pair = zxv_capture(fn, id);
  return zxv_as_bytes(lua_slot(pair, 0));
}

static zx_value j_address(zx_value context, zx_value args) {
  List list = list_of(args);
  double id = library_check_number(args, list, 0, "address");
  if (id != 0) {
    return library_none();
  }
  return zxv_call1(zxv_native("lua.address"),
                   zxv_truth(context) ? exit_stub : lua_slot(helpers, id));
}

enum { J_INFO, J_IR, J_CONSTANT, J_CODE, J_SNAPSHOT };

static zx_value j_trace(zx_value context, zx_value args) {
  List list = list_of(args);
  double id = library_check_number(args, list, 0, "trace");
  if (!(id >= 1 && id <= trace_count)) {
    return library_none();
  }
  zx_value t = lua_slot(traces, id);
  if (is_nothing(t)) {
    return library_none();
  }
  zx_value rows = lua_slot(t, 1);
  int query = (int)zxv_as_number(context);
  if (query == J_INFO) {
    zx_value info = j_table();
    j_put(info, "nins", zxv_number(zxv_length(rows)));
    j_put(info, "nk", zxv_number(1));
    j_put(info, "nexit", zxv_number(1));
    j_put(info, "link", zxv_number(id));
    j_put(info, "linktype", library_text("loop"));
    return info;
  }
  if (query == J_CODE) {
    return zxv_pack(zxv_list(lua_slot(t, 2), lua_slot(t, 3), zxv_number(4)));
  }
  double index = library_check_number(args, list, 1, "trace");
  if (query == J_IR) {
    if (!(index >= 1 && index <= zxv_length(rows))) {
      return library_none();
    }
    zx_value row = lua_slot(rows, index - 1);
    return zxv_pack(zxv_list(lua_slot(row, 0), zxv_number(zxv_length(row) - 1),
                             lua_slot(row, 1), lua_slot(row, 2), lua_slot(row, 3)));
  }
  /* The nil sentinel is the only constant. All four numeric inputs are live. */
  if (query == J_CONSTANT) {
    if (index != -1) {
      return library_none();
    }
    return zxv_pack(zxv_list(undefined(), zxv_number(0)));
  }
  if (index != 0) {
    return library_none();
  }
  zx_value snap = j_table(), values = lua_slot(t, 7);
  zxv_table_set(snap, zxv_number(0), lua_slot(t, 4));
  for (unsigned i = 0; i < zxv_length(values); i++) {
    zxv_table_set(snap, zxv_number(i + 1), lua_slot(values, i));
  }
  return snap;
}

static const LuaLibraryEntry j_functions[] = {{"attach", j_attach},
                                              {"security", j_security},
                                              {"prngstate", j_prng},
                                              {"status", j_status}};
static const LuaLibraryEntry j_utilities[] = {{"funcinfo", j_funcinfo},
                                              {"funcbc", j_funcbc},
                                              {"funck", j_funck},
                                              {"funcuvname", j_funcuvname}};

static zx_value j_open(zx_value context, zx_value args) {
  (void)context;
  zx_value env = library_opening(args, opened);
  if (is_nothing(env)) {
    return undefined();
  }
  opened = 1;
  j_reset();
  disabled = j_table();
  callbacks = j_table();
  helpers = zxv_list(zxv_callback(j_execute));
  exit_stub = zxv_callback(j_exit);
  hook_state = zx_import("./state.c", "hook_active");
  zx_value jit = library_table(j_functions, sizeof j_functions / sizeof j_functions[0]);
  j_put(jit, "arch", library_text(LUA_ABI_ARCH));
  j_put(jit, "os", library_text(LUA_ABI_OS));
  j_put(jit, "version", library_text(LUA_JIT_VERSION));
  j_put(jit, "version_num", zxv_number(LUA_JIT_VERSION_NUM));
  library_add(jit, "on", zxv_bind(j_mode, zxv_number(1)));
  library_add(jit, "off", zxv_bind(j_mode, zxv_number(0)));
  library_add(jit, "flush", zxv_bind(j_mode, zxv_number(2)));
  zx_value opt = j_table();
  j_put(opt, "start", library_function("start", j_options));
  j_put(jit, "opt", opt);
  library_register(env, "jit", jit);
  zx_value package = j_get(env, "package");
  if (lua_is_table(package)) {
    zx_value loaded = j_get(package, "loaded");
    j_put(loaded, "jit.opt", opt);
    zx_value util =
        library_table(j_utilities, sizeof j_utilities / sizeof j_utilities[0]);
    library_add(util, "ircalladdr", zxv_bind(j_address, zxv_boolean(0)));
    library_add(util, "traceexitstub", zxv_bind(j_address, zxv_boolean(1)));
    static const char *const names[] = {"traceinfo", "traceir", "tracek", "tracemc",
                                        "tracesnap"};
    for (unsigned i = 0; i < 5; i++) {
      library_add(util, names[i], zxv_bind(j_trace, zxv_number(i)));
    }
    j_put(loaded, "jit.util", util);
  }
  return jit;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(j_open, undefined()));
  zxv_export("step", zxv_callback(j_step));
}
