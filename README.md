# ziran/lua

Lua language semantics for ZX programs: numeric coercions and standard
library entries. The Lua frontend imports these entries implicitly, so
programs keep upstream Lua behavior while the engine stays language
neutral.

`for_number` coerces a numeric for loop's start, limit and step like Lua
`tonumber` and names the offending part when one is not a number.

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
`package.loaded`, and leaves provided environments unchanged.

`bit` is LuaJIT's bit library. Arguments convert like `tonumber` and then
to 32 bits as LuaJIT does: rounding to the nearest integer, ties to even,
modulo 2^32. Shift counts keep their low five bits. `tohex(x, n)` writes
`|n|` digits (8 by default, at most 254) in uppercase when `n` is
negative.

## Number parsing

Plain decimal integers of up to fifteen digits convert exactly. Hex
integers follow the C library conversion, including saturation at the
64-bit maximum. Decimal fractions and exponents keep nineteen
significant digits and round through exact power-of-ten doubles.

## License

BSD 3-Clause. See [LICENSE](LICENSE).
