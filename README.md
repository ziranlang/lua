# ziran/lua

Lua language semantics for ZX programs: numeric coercions and standard
library entries. The Lua frontend imports these entries implicitly, so
programs keep upstream Lua behavior while the engine stays language
neutral.

Library families read the shared empty result pack directly from `lua.c`.
Typed-array and Promise class checks compare class values without C string copies.
Short text conversions use one bounded cache in `state.c`, shared by library
families. Reading that shared state lets the ordinary linker share the C99
conversion helpers rather than retaining a cache and helper chain per family.
Error type names share one classifier in `state.c`, so using several library
families keeps one copy of the type names and userdata classification.
Argument type errors share their formatter in `text.c`, including missing
arguments, explicit nil and foreign collections; families pass their original
argument list so trailing result packs retain their meaning.
Expected types travel as text values, so numeric argument checks share one
body across library families rather than embedding separate C string pointers.
The string, OS and I/O families also share their string argument check,
preserving byte strings and formatting numbers with Lua's precision.
Diagnostic line and argument counts use an unsigned decimal writer. Programs
that only need these integer labels do not retain Lua's floating-point formatter.

`for_number` coerces a numeric for loop's start, limit and step like Lua
`tonumber` and names the offending part when one is not a number.

The frontend uses `ascii_field(object, key, name, literal)` for ASCII
field names and globals. `literal` is a string pool index used to remember
a possible slot. Different chunks can reuse the same index. Each read
checks the current table key and reads the current value. Missing and
deleted fields still honor `__index`. Dynamic and non-ASCII keys use `index`.

`call_fixed` and `method_fixed` take a call with at most three arguments,
none of which can expand to several values, as positional parameters, so
the call builds no argument list. They behave like `call`, `call_keep`,
`method` and `method_keep`. `values_fixed` does the same for a return of
up to three single values.

The call entries record the latest call site: its callee, the name the
site gives it and whether it is a method call. A library function's
argument error uses that record when the site called it, so messages name
and number arguments as `luaL_argerror` does: `bad argument #1 to 'round'`
for a local alias of `math.floor`, `bad argument #1 to 'seek'` for
`f:seek("middle")` and `calling 'abs' on bad self` for `t:abs()`.

## JSON

`require("ziran/lua/json").decode(text, null)` reads a JSON document into Lua
tables. JSON null becomes the value passed as `null`, so it keeps its key or
position. It follows RFC 8259, allows 64 nested levels and reports the failing
byte. Lua has no built-in JSON, so LÖVE programs need their own decoder.

## Math

The `math` family runs over libm and the shared `ziran/math` random core.
Arguments convert numeric strings like `tonumber`. `math.mod` is the same
function as `math.fmod`. `random` rejects an empty interval, and `max` and
`min` keep the earlier operand on ties and NaN, as Lua 5.1 does. The
LuaJIT extensions follow LuaJIT: `log(x, base)` is `log2(x)` times the
reciprocal of `log2(base)`, and `ldexp` truncates its exponent and
saturates it to the C `int` range.

## Library families

The other standard library families are separate entries, so a program
links only the families it can reach. The frontend links a family into a
module that names its global, such as `bit`. A module that can reach any
global at run time links every family: through `_G`, `getfenv`,
`setfenv`, `load`, `loadstring`, `loadfile`, `dofile`, `package`,
`debug`, or a `require` that does not resolve at build time. Each family
exports `open`, which the chunk prologue calls after the math family. It
binds the family once per state with raw stores into the globals and
`package.loaded`, and leaves provided environments unchanged. `load` and
`loadstring` use the SDK Lua compiler package. It reuses the parser and
lowering used for files, then links successful chunks against the same Lua
operations and supplies the caller's environment. Failed parses leave the
running program unchanged. `loadfile` and `dofile` read through host streams.

`string.dump` returns a versioned Ziran binary token stream. Reloading uses
the Lua parser and compiler and initializes captured variables to nil. The
format omits comments, source positions and captured values. It is specific
to Ziran and cannot exchange bytecode with PUC Lua or LuaJIT.

`base` holds the base library functions the adapter owns, so far
`tonumber`. `bit` is LuaJIT's bit library. Arguments convert like `tonumber` and then
to 32 bits as LuaJIT does: rounding to the nearest integer, ties to even,
modulo 2^32. Shift counts keep their low five bits. Calls with plain
number arguments read them directly. `tohex(x, n)` writes
`|n|` digits (8 by default, at most 254) in uppercase when `n` is
negative.

`os` formats dates in the C locale one conversion at a time, as Lua 5.1
does, so `%-d` and `%Ec` stay literal. Calendar arithmetic, `os.time` field
normalization and daylight-saving resolution live here over the
`ziran/time` calendar core. As in the C library, a repeated wall time
resolves with the offset of the previous result, and a requested `isdst`
reads the wall time with that flag's offset. The zone's facts at an instant
come from `host.localtime`. The environment, commands, exit, file names
and the locale use the other `ziran/host` C library natives. Without them,
as in a guest, `os` keeps `clock`, `date`, `difftime` and `time` over the
engine's local-time builtin, whose daylight flag and zone are unknown, so
`os.date("*t")` has no `isdst` field there.

`io` wraps the host's C streams: files are the host's stream userdata with
the family's metatable, whose methods live in the metatable itself. Formats
may omit the leading `*`, and `L` keeps the newline, as LuaJIT allows. A read
count converts as in Lua 5.1, to `ptrdiff_t` and then `size_t`: zero tests
for end of file, and a negative, NaN, infinite or out-of-range count reads
to the end, where LuaJIT fails with "not enough memory". `setvbuf` sizes
and `seek` offsets take the same C conversion. A guest has no `io` library.

`base` holds the base library: assert, error, getmetatable, ipairs, next,
pairs, pcall, print, rawequal, rawget, rawset, select, setmetatable,
tonumber, tostring, type and unpack. `globals()` returns the state's global
table, made on first use with `_G` naming itself and these functions bound;
the chunk prologue starts from it. The functions are made once, so the
globals and the module's `rawset`, `tonumber` and `tostring` exports are the
same values, and `print` calls the global `tostring` only when a program
replaced it. `ipairs`, `pairs`, `next`, `unpack`, `rawget` and `rawset` also
take lists, records and number views of other languages: a list counts from 1,
and a record keeps its own order, names that are indexes first. `setmetatable`
takes Lua tables only, and a `Map`, which a Python dict also is, has no fields
for Lua; both name what they got. Raw reads and writes never run metamethods. `error` prefixes a
string or number message with the position of the function at its level (1,
the caller, by default), as `luaL_where` does, and raises any other value as
given. `getfenv` and `setfenv` take a function or a stack level counted by
`levels.h`: a library function and level 0 report the state's global table,
`setfenv(0, t)` replaces it, and a library function's environment cannot
change. Library errors, argument errors included, carry the position of the
Lua function that called the library function, as `luaL_error` gives them;
`assert` positions a string or number message the same way.
`newproxy` makes opaque userdata with private or shared metatables. Explicit
collection checks ZX weak handles and runs unreachable proxies’ `__gc` handlers
in reverse creation order. The handler receives the retained state in a new
wrapper. Automatic collection and shutdown do not dispatch these handlers.
Tables given a metatable with `__mode` use ZX weak handles for keys (`k`),
values (`v`) or both during explicit collection. Automatic collection alone
does not prune entries. Each explicit collection reads the current
mode, including changes made after attaching the metatable.
`collectgarbage` takes LuaJIT 2.1's options and result types over the
engine's collector controls: `count` is its heap estimate in KiB, `step`
runs a full collection and reports true, and `stop` and `restart` turn
collection at allocation safepoints off and on. The engine's collector has
no pacing parameters, so `setpause` and `setstepmul` keep and report
theirs with LuaJIT's defaults. `gcinfo` is the estimate in whole KiB.
`xpcall` runs its message handler before the failing frames unwind, keeps
only the handler's first result, and reports `"error in error handling"` if
the handler raises. Successful calls preserve every result, including nil
slots. Extra arguments are forwarded to the body, as LuaJIT allows.
The adapter uses the neutral `HANDLE_CALL` operation in the shared C engine.
The web TypeScript executor raises `SharedEngineRequired` before running the
body; full web support awaits migration to the shared C engine. Web packages
already using the C Wasm executor use the same operation as native hosts.

LuaJIT `table.move` copies raw slots across tables or overlapping ranges.
`require("table.new")` uses the same capacity hints as table literals.
`require("table.clear")` clears existing storage and keeps the metatable.

`table` is Lua 5.1's table library with raw reads and writes: concat,
insert, remove, sort, maxn and the compatibility entries foreach,
foreachi, getn and setn, plus Ziran's `array` and `torecord`, which hand Lua
values to typed ZX parameters. A record gets the table's string keys in a
fixed order, the shorter ones first and keys of one length in alphabetical
order, so `margin` comes before `marginTop`; a table keeps no order of its
own. In a React DOM style, where the last property wins, `top` therefore
comes before `inset` and loses to it. Lists of other languages work here too, and
`insert`, `remove` and `sort` change the list itself, which its owner then sees.
The length of a number view is fixed, so it only sorts. `sort` is Lua 5.1's own quicksort, so equal
elements end in the same order and an inconsistent order function raises
"invalid order function for sorting" exactly where Lua does; numbers sorted
without an order function take the same algorithm over a plain array.

`string` works on byte strings and gives every string the metatable whose
`__index` is the `string` table, so a program links it whenever it can call
a string method. Patterns run on the shared `ziran/text` matcher. A search
copies its subject to linear memory once and reuses that copy while the next
search names the same string, so a parser stepping through one long text
copies it once. `sub` and short `byte` ranges read code units directly. The
byte functions produce strings in one bulk operation (`zxv_bytes_from`).

`format` follows C's `printf` as Lua 5.1 calls it: ties round to even
(`%.0f` of 2.5 is `2`), digits are exact for every double, `%q` writes `\r`
and `\000`, width and precision take at most two digits, and a conversion
past the last argument has "no value". LuaJIT's extensions stay: `%a` with
normalized subnormals, `rep`'s separator, and `%s` converting any value as
`tostring` does, including a number from `__tostring`. `find` clips its
start to the string, so `("abc"):find("", 10)` matches at 4, and a trailing
`%` in a `gsub` replacement adds a NUL byte, as both Lua 5.1 and LuaJIT do.

`package` holds `require` and its four searchers, `package.loaded`,
`preload`, `path`, `cpath`, `config`, `searchpath`, `loadlib` and `seeall`,
as LuaJIT 2.1 defines them. The searchers read the package table they
opened with, so replacing the `package` global does not redirect them, and
`require` keeps its loaded table when `package.loaded` is reassigned. A
module being loaded is marked with LuaJIT's sentinel, the number whose bits
are `0x8000000000000073`. Errors go through `error` at level 2, positioned
at a Lua caller, while a searcher that `require` called raises at level 0
with no position, as in LuaJIT. Paths come from `LUA_PATH` and `LUA_CPATH`,
where `;;` stands for LuaJIT's defaults under `/usr/local`, and files are
tested with `host.fopen`. Lua files found on `path` load through the
base library's `loadfile`. No loader
implements the Lua 5.1 C module ABI: a C library found on `cpath` is a load
error and `loadlib` returns nil, a message and `"absent"`. A guest keeps the
preload searcher, empty paths and `seeall`. `module` registers its table
in the loaded table and the globals by its dotted name, reporting a name
conflict at the caller, and replaces the calling Lua function's environment;
called from a C function it is an error, as in LuaJIT.

`levels.h` counts Lua stack levels over the engine's frame reflection
(`zxv_frame_at`): level 0 is the library function asking, and a level is a
Lua function, which the frontend marks with its environment capture, or a
library function registered in the shared names table. The adapter's own
entry frames and the C helpers a library function calls never count, so
`pcall(getfenv, 1)` sees pcall as level 1, as LuaJIT does. Positions,
environments and locals are read through the same walk.

`debug` holds getinfo, traceback, getlocal, setlocal, getupvalue, upvalueid, upvaluejoin,
setupvalue, getfenv, setfenv, getmetatable, setmetatable and getregistry,
as LuaJIT 2.1 defines them. Function names come from the calling
instruction in Lua, which ZX frames do not record, so getinfo leaves name
and namewhat empty and tracebacks describe a function by where it was
defined and a C function as `[C]: ?`, as Lua does for an unnamed call. The
registry holds the package library's loaded and preload tables, so debug
opens after package. `debug.sethook` and `debug.gethook` observe Lua function
calls, returns and source lines. Counts use source line events, so they differ
from LuaJIT instruction counts. Calls inside a hook do not reenter it.
`debug.debug` executes commands from standard input until EOF or `cont`.

## Number parsing

`lua_string_number` in `number.h` is Lua's one string-to-number conversion:
`tonumber`, arithmetic and numeric `for` coercion and the library
families all use it. It accepts one C-locale `strtod` number with optional
surrounding whitespace: decimal or hexadecimal significands with optional
fractions and exponents (`0x1p4`, `0x.8`), `inf`, `infinity` and `nan` with
an optional `(n-char-sequence)`, in any case and with a sign. LuaJIT's `0b`
binary integers of at most 64 digits are accepted too. A NUL byte ends the
text, as Lua 5.1 reads its strings as C text. Decimal and hexadecimal digits
round once and exactly through the `ziran/math` decimal and radix cores,
including subnormals and overflow to infinity. The parser in `number_parse.c`
is shared by arithmetic and the library families. The string arrives in one
bulk copy (`zxv_utf8`). Plain decimal integers of up to fifteen digits, and
decimals with at most fifteen significant digits and a scale within 22,
convert in one pass with a single exact IEEE operation.

`tonumber(s, base)` with a base other than 10 follows Lua 5.1's `strtoul`:
whitespace, a sign, an optional `0x` in base 16 and at least one digit,
saturating at 2^64 - 1 and negating modulo 2^64. Bases outside 2 to 36 are
an error after the string check. `tonumber` lives in the `base` entry.

## License

BSD 3-Clause. See [LICENSE](LICENSE).

### Foreign data and library bindings

`require('ffi')` uses the LuaJIT 2.1.1737090214 [FFI API](https://luajit.org/ext_ffi_api.html)
as its reference. LuaJIT's MIT-licensed native call engine depends on its VM
and host ABI. This portable implementation reuses ZX byte arrays, DataView,
Lua proxy finalizers and Ziran math functions. It uses a little-endian Linux
x64 LP64 guest layout on every host. `ffi.arch` and `ffi.os` describe this
layout. Numeric conversions have Lua number precision.

The declaration reader accepts numeric types, arrays, structs, typedefs and
numeric function declarations. The `c` and `m` namespaces bind available
portable functions. `ffi.errno` is local to the guest. Arbitrary system
libraries, native pointers, callbacks, unions and bitfields are unsupported.

```lua
local ffi = require('ffi')
ffi.cdef 'typedef struct { int x, y; } Point;'
local point = ffi.new('Point', 3, 4)
print(point.x, point.y, ffi.sizeof('Point'))
```

### Portable loop traces

The [JIT library](https://luajit.org/ext_jit.html) follows the LuaJIT
2.1.1737090214 guest profile above. Its MIT-licensed machine-code generator
requires LuaJIT VM frames. Ziran instead uses the existing ZX runtime compiler
and frame metadata. Eligible numeric `for` loops update one uncaptured local
with the loop counter using `+`, `-`, `*` or `/`. Debug hooks and other loop
bodies use ordinary execution. `jit.opt.start` accepts `hotloop`, `maxtrace`
and levels 0–3. `jit.attach` supports trace events.

`jit.util` describes ZX instruction records and virtual function indices.
Trace code is serialized ZX, and snapshots contain entry operands. These
values are specific to Ziran. `jit.security` reports guest profile options,
not host protections. The PRNG state controls trace eviction.
