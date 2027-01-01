# query

Searches and filters: `Regex`, a regular expression engine whose match time is linear in the subject,
and `RowFilter`, which tests rows against rules and the text of a filter box. A core library over
`common`. The `query_model` library (`model/include`) holds the rules, limits and refusals, which
controllers read through `services`.

## Regex

`Regex::Compile` translates a pattern into a program of instructions. `Search` runs the program as a
Thompson NFA simulation: one list of states per subject position, each instruction entered at most
once per position, so a search costs at most (subject length + 1) times the program size. Nothing
recurses, in compiling or matching. A filter that matches many names on one thread passes a
`Regex::Workspace`, which keeps the lists; a `Workspace` is not shared between threads.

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
`services` passes the invariant upper-case table (`native::UpperCaseTable`). `Search` reads its stop
token every 1,024 code units.

## Filter

The caller describes its columns once (`FilterColumns`): an ID, a name for the texts below, a kind
(text, number, time of day) and the relations a rule on it can have. It gives each row as a
`FilterRow`, which returns a column's text or number, or `nullopt` when the row has no value there.
`RowFilter::Make` compiles a `RuleSet`, a `FilterBox` and the shown columns;
`RowFilter::Shows` tests a row. Threads share a `RowFilter`, each with its own `Regex::Workspace`.

A row shows when all of these hold:

- No Exclude rule matches it.
- In each column that has Include rules, at least one of them matches.
- The filter box matches it: a rule, or plain text contained in a shown column.

Rules that are off do not count. Text is compared without case, over the same case table as `Regex`.

| Relation | Compares | A missing value |
|---|---|---|
| `kIs`, `kIsNot` | The number in a number or time column, else the text | Only `kIsNot` matches |
| `kContains`, `kDoesNotContain`, `kBeginsWith`, `kEndsWith` | The text, also of a number | Only `kDoesNotContain` matches |
| `kMatches` | The text, with a `Regex` pattern | Does not match |
| `kLessThan`, `kMoreThan` | The number | Does not match |

A number is unsigned: decimal digits with as many decimals as the column has, or `0x` and
hexadecimal digits in a column without decimals. A time of day is `h:mm`, `h:mm:ss` or
`h:mm:ss.fffffff`. `NumberText` writes a column's number as such a value.

`Shows` reads the text and the number of a column at most once and copies neither. A text rule takes
time linear in the text's length, a pattern what [Regex](#regex) states. `Make`, `CheckRules` and the
stored form's functions compile every pattern: run them on a worker.

### Filter box text

`ParseFilterBox` reads `column:value`, with a sign before the value for the relation. A minus sign
before the column excludes: `-path:$.log`.

| Sign | Relation |
|---|---|
| None | Contains in a text column, is in the others |
| `!` | The negative of that |
| `*`, `!*` | Contains, does not contain |
| `=`, `!=` | Is, is not |
| `^`, `$` | Begins with, ends with |
| `~` | Matches |
| `<`, `>` | Less than, more than |

Every other text is plain, such as `C:\Temp`, since `c` is no column. A space before a rule makes it
plain text and is dropped: ` path:x` searches for `path:x`. Spaces between the colon and a value
without a sign are skipped: `path:  temp` searches for `temp`. Every other space in plain text or in
a text value counts. `FormatFilterBox` writes the text that reads back as the box.

### Stored form

`FormatStoredRules` writes a rule set as one line for `qinternals.conf`, with column names instead of
IDs:

```
2;on include path contains \Temp\;off exclude pid is 4;
```

In a value, `%`, `;`, code units below U+0020, U+007F and unpaired surrogates are `%` and four
hexadecimal digits. `ParseStoredRules` returns every rule or a refusal: a cut text, a rule that does
not pass `CheckRules` and a column that `FilterColumns` lacks refuse the whole set.

### Limits

| Limit | Value | Refusal |
|---|---|---|
| Rules of a set, those that are off too | 128 (`kMaxRules`) | `kTooManyRules` |
| A value, or plain text in the box | 1,024 code units (`kMaxValueLength`) | `kValueTooLong` |
| The patterns of a set together | 4,096 instructions (`kMaxSetInstructions`) | `kPatternsTooLarge` |
| The bracket expressions and class escapes of a set together | 256 (`kMaxSetClasses`) | `kPatternsTooLarge` |
| The stored form | 16,384 code units (`kMaxStoredLength`) | `kSetTooLarge` |

A `RuleError` has the problem, the code unit where it was found in the text that was read, and the
rule's index in a set.

## Testing

`RegexTest` covers each construct, the limits, and patterns exponential for a backtracking engine.

The `regex` fuzz target (`fuzz/regex`) compiles any pattern with and without a case table and checks
the instruction count and the per-search bound on entered instructions.

The `filter_expr` fuzz target (`fuzz/filter_expr`) reads any box text and stored form over a row the
input gives. It checks that what is read writes back to the same, and that a set of at most 8 rules
combines the answers its rules give one at a time.
