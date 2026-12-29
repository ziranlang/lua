import foreign from "./foreign-text.lua";

const long = "Plain text of a reply. ".repeat(60);
foreign.check({
  plain: long,
  odd: long + "x",
  accent: long + "\u00e9",
  first: "\u00e9" + long,
  zero: long + "\0" + long,
  both: "\u00e9\0" + long,
  high: long + "\u00ff\u0100",
  emoji: long + "\u{1f600}",
  alone: long + "\ud800",
  short: "abc",
  empty: ""
});
