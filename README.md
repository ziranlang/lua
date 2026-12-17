# ziran/lua

Lua language semantics for ZX programs: numeric coercions and standard
library entries. The Lua frontend imports these entries implicitly, so
programs keep upstream Lua behavior while the engine stays language
neutral.

`for_number` coerces a numeric for loop's start, limit and step like Lua
`tonumber` and names the offending part when one is not a number.

## Number parsing

Plain decimal integers of up to fifteen digits convert exactly. Hex
integers follow the C library conversion, including saturation at the
64-bit maximum. Decimal fractions and exponents keep nineteen
significant digits and round through exact power-of-ten doubles.

## License

BSD 3-Clause. See [LICENSE](LICENSE).
