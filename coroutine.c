/* The Lua coroutine library as a ziran/lua standard library family over the
 * engine's neutral fibers: create, resume, yield, status, running, wrap and
 * LuaJIT's isyieldable, as LuaJIT 2.1 defines them. A coroutine is a fiber
 * whose body calls the Lua function with Lua's call rules; the values of a
 * resume, a yield or a return cross as one result pack. */
#include <zx.h>
#include "library.h"

enum { FIBER_SUSPENDED, FIBER_RUNNING, FIBER_NORMAL, FIBER_DEAD };

enum { FIBER_YIELDED, FIBER_RETURNED, FIBER_RAISED };

static zx_value coroutine_call_keep;
static int coroutine_bound;

/* A pack of the arguments from FIRST on. */
static zx_value coroutine_rest(zx_value arguments, List list, unsigned first) {
  unsigned count = list_total(list) > first ? list_total(list) - first : 0;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list, first + i);
  }
  zx_value pack = zxv_pack(zxv_array_from(items, count));
  free(items);
  return pack;
}

/* The results TRUE and then the values of a crossing pack. */
static zx_value coroutine_success(zx_value values) {
  zx_value holder = zxv_array_from(&values, 1);
  List list = list_of(holder);
  zx_value *items = malloc((list_total(list) + 1) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  items[0] = zxv_boolean(1);
  for (unsigned i = 0; i < list_total(list); i++) {
    items[i + 1] = list_item(holder, list, i);
  }
  zx_value result = library_values(items, list_total(list) + 1);
  free(items);
  return result;
}

static int coroutine_is(zx_value value) {
  if (!is_kind(value, T_USERDATA)) {
    return 0;
  }
  char name[16];
  copy_chars(zxv_userdata_class(value), name, sizeof name);
  return !strcmp(name, "fiber");
}

static zx_value coroutine_check(zx_value arguments, List list, const char *function) {
  zx_value co = library_argument(arguments, list, 0);
  if (!coroutine_is(co)) {
    library_argument_error(0, function, "coroutine expected");
  }
  return co;
}

/* The body every coroutine's fiber runs: its Lua function, called with the
 * values of the first resume. */
static zx_value coroutine_body(zx_value function, zx_value arguments) {
  List list = list_of(arguments);
  zx_value *items = malloc((list_total(list) + 2) * sizeof *items);
  if (!items) {
    return fail("not enough memory", "", "", "");
  }
  items[0] = function;
  items[1] = undefined();
  for (unsigned i = 0; i < list_total(list); i++) {
    items[i + 2] = list_item(arguments, list, i);
  }
  zx_value call = zxv_array_from(items, list_total(list) + 2);
  free(items);
  return zxv_call(coroutine_call_keep, call);
}

static zx_value coroutine_create(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value function = library_argument(arguments, list, 0);
  if (!is_kind(function, T_FUNCTION)) {
    return library_type_error(arguments, list, 0, "create", zxv_string("function"));
  }
  return zxv_fiber_new(zxv_bind(coroutine_body, function));
}

/* lua_resume's outcome as resume returns it: true and the values, or false
 * and the error. A coroutine that is not suspended does not run. */
static zx_value coroutine_run(zx_value co, zx_value values) {
  double state = zxv_fiber_state(co);
  if (state != FIBER_SUSPENDED) {
    zx_value items[2] = {zxv_boolean(0),
                         library_text(state == FIBER_DEAD
                                          ? "cannot resume dead coroutine"
                                          : "cannot resume running coroutine")};
    return library_values(items, 2);
  }
  zx_value outcome = zxv_fiber_resume(co, values);
  zx_value crossed = zxv_get(outcome, zxv_number(1.0));
  if (zxv_as_number(zxv_get(outcome, zxv_number(0.0))) == FIBER_RAISED) {
    zx_value items[2] = {zxv_boolean(0), library_caught(crossed)};
    return library_values(items, 2);
  }
  return coroutine_success(crossed);
}

static zx_value coroutine_resume(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value co = coroutine_check(arguments, list, "resume");
  return coroutine_run(co, coroutine_rest(arguments, list, 1));
}

static zx_value coroutine_yield(zx_value context, zx_value arguments) {
  (void)context;
  if (is_nothing(zxv_fiber_current())) {
    zxv_throw(zxv_concat(lua_where(1.0),
                         library_text("attempt to yield across C-call boundary")));
  }
  List list = list_of(arguments);
  return zxv_fiber_yield(coroutine_rest(arguments, list, 0));
}

static zx_value coroutine_status(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value co = coroutine_check(arguments, list, "status");
  static const char *const names[] = {"suspended", "running", "normal", "dead"};
  double state = zxv_fiber_state(co);
  return library_text(names[state >= 0 && state <= 3 ? (int)state : 3]);
}

static zx_value coroutine_running(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return zxv_fiber_current();
}

static zx_value coroutine_isyieldable(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return zxv_boolean(!is_nothing(zxv_fiber_current()));
}

/* A wrapped coroutine's function: its values, or its error raised again with
 * the caller's position when it is a string, as LuaJIT's wrap does. */
static zx_value coroutine_wrapped(zx_value co, zx_value arguments) {
  List list = list_of(arguments);
  zx_value outcome = coroutine_run(co, coroutine_rest(arguments, list, 0));
  zx_value holder = zxv_array_from(&outcome, 1);
  List results = list_of(holder);
  zx_value ok = list_item(holder, results, 0);
  if (zxv_truth(ok)) {
    zx_value *items =
        malloc((list_total(results) ? list_total(results) : 1) * sizeof *items);
    if (!items) {
      return fail("not enough memory", "", "", "");
    }
    for (unsigned i = 1; i < list_total(results); i++) {
      items[i - 1] = list_item(holder, results, i);
    }
    zx_value values = library_values(items, list_total(results) - 1);
    free(items);
    return values;
  }
  zx_value error = list_item(holder, results, 1);
  if (is_kind(error, T_STRING) || is_kind(error, T_NUMBER)) {
    zx_value text = is_kind(error, T_STRING) ? zxv_as_bytes(error) : error;
    if (is_kind(error, T_NUMBER)) {
      char digits[40];
      format_number(zxv_as_number(error), digits);
      text = library_text(digits);
    }
    zxv_throw(zxv_concat(lua_where(1.0), text));
  }
  zxv_throw(error);
  return undefined();
}

static zx_value coroutine_wrap(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value function = library_argument(arguments, list, 0);
  if (!is_kind(function, T_FUNCTION)) {
    return library_type_error(arguments, list, 0, "wrap", zxv_string("function"));
  }
  zx_value co = zxv_fiber_new(zxv_bind(coroutine_body, function));
  /* A library function, so it counts as a C level as in LuaJIT. */
  zx_value wrapped = zxv_bind(coroutine_wrapped, co);
  zxv_table_set(library_shared_names(), wrapped, zxv_string("wrap"));
  return wrapped;
}

static const LuaLibraryEntry coroutine_functions[] = {
    {"create", coroutine_create}, {"isyieldable", coroutine_isyieldable},
    {"resume", coroutine_resume}, {"running", coroutine_running},
    {"status", coroutine_status}, {"wrap", coroutine_wrap},
    {"yield", coroutine_yield},
};

static zx_value coroutine_open(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, coroutine_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  coroutine_call_keep = zx_import("./lua.c", "call_keep");
  zx_value table = library_table(
      coroutine_functions, sizeof coroutine_functions / sizeof coroutine_functions[0]);
  library_register(environment, "coroutine", table);
  coroutine_bound = 1;
  return table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(coroutine_open, undefined()));
}
