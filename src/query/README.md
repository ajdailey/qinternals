# query

Pattern matching for searches: `Regex`, a regular expression engine whose match time is linear in
the subject. A core library over `common`; the `query_model` library (`model/include`) holds the
limits, `RegexProblem` and `RegexError`, which controllers read through `services`.

## Regex

`Regex::Compile` translates a pattern straight into a program of instructions (literal, any, class,
split, jump, anchors, match), each construct a contiguous block whose relative targets let a
quantifier copy or wrap it. `Search` runs the program as a Thompson NFA simulation: one list of
states per subject position, each instruction entered at most once per position, so a search costs
at most (subject length + 1) times the program size. Nothing recurses, in compiling or matching.
`Search` with a `Regex::Workspace` keeps the lists in it, so a filter matching many names on one
thread allocates them once; a `Workspace` is not shared between threads.

| Supported | Not supported |
|---|---|
| Literals, `.`, bracket expressions with ranges, `^` negation and a literal `]` first | Back-references |
| `\d \w \s` and `\D \W \S` (ASCII), `\t \n \r \f \v`, an escaped punctuation character | Look-ahead and look-behind, `\b` |
| `^`, `$`, groups `( )` and `(?: )`, alternation | Captures (a group only groups) |
| `* + ? {m} {m,} {m,n}`, each optionally lazy | Possessive quantifiers |

A pattern past a limit is refused:

| Limit | Value | Refusal |
|---|---|---|
| Pattern length | 1,024 code units (`kMaxPatternLength`) | `kTooLarge` |
| Nested groups | 32 (`kMaxGroupDepth`) | `kTooDeep` |
| A bound of `{m,n}` | 100 (`kMaxRepeat`) | `kBadRepeat` |
| Program size | 4,096 instructions (`kMaxInstructions`) | `kTooLarge` |
| Bracket expressions and class escapes | 256 (`kMaxClasses`) | `kTooLarge` |

A refusal carries the code unit where it was found. With a case table (65,536 entries, the folded
form of each UTF-16 code unit), literals and classes match every code unit of the same folded form:
`services` passes the invariant upper-case table (`native::UpperCaseTable`). `\w` then also matches
a non-ASCII unit whose upper case is an ASCII letter, and `\W` does not. Compiling costs at most the
pattern length plus one pass over the code space per class. `Search` reads its stop token every
1,024 code units.

## Testing

| Test | Covers |
|---|---|
| `RegexTest` | Each construct matched and refused with its offset, the limits, and patterns exponential for a backtracking engine |
| `RegexTest.ReplaysTheFuzzCorpus` | Each seed of the `regex` fuzz target through its harness |

The `regex` fuzz target (`fuzz/regex`) compiles any pattern with and without a case table and checks
the instruction count and the per-search bound on entered instructions.
