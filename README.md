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

## Number parsing

Plain decimal integers of up to fifteen digits convert exactly. Hex
integers follow the C library conversion, including saturation at the
64-bit maximum. Decimal fractions and exponents keep nineteen
significant digits and round through exact power-of-ten doubles.

## License

BSD 3-Clause. See [LICENSE](LICENSE).
