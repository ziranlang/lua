# Changelog

## Unreleased

- Avoid allocating sequence and error storage on ordinary Lua table reads.
  When an `__index` chain reaches an invalid value, report its type without
  attributing it to the original variable.
