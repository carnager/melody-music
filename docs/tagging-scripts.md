# Tagging scripts as text

A tagging script starts with the current draft. A field you removed in the
grid is already absent when the first step runs. Each step sees the result
of the ones before it.

The **Steps** tab builds a script one step at a time. The **Raw script** tab
shows the same script as text and accepts it typed or pasted. Changes in
either tab appear in both.

Each line is one step, written as a `$`-call. Values, conditions and groups
are **tkfmt-1** expressions ([tkfmt-1 reference](title-formatting.md));
capture patterns are **tkcapture-1**. Nothing is executed: every
statement stands for one typed step, previewed before anything is written.

```text
$copy(DATE,ORIGINALYEAR)
$set(ALBUMARTISTSORT,$if2(%albumartistsort%,%albumartist%))
$rating(RATING,5)
$delete(RATING)
```

## Steps

| Statement | Step |
| --- | --- |
| `$set(FIELD,expression)` | Format with tkfmt-1: the field becomes the expression's result. |
| `$setvalues(FIELD,value,...)` | Set values: exactly these values, as written. |
| `$addvalues(FIELD,value,...)` | Add values after the existing ones. |
| `$copy(FIELD,FROM)` | Copy another field's values. |
| `$delete(FIELD)` | Remove the field, whatever its spelling in the file. |
| `$delete(FIELD,exact)` | Remove only the field spelled exactly so in the file. |
| `$if(condition,$delete(FIELD)...)` | Remove each field when the condition is not empty. |
| `$transform(FIELD,trim)` | Trim each value; also `lower`, `upper`, `capitalize` and `title` (below). |
| `$splitvalues(FIELD,separator)` | Split each value at an exact separator. |
| `$joinvalues(FIELD,separator)` | Join the values with an exact separator. |
| `$removevalue(FIELD,value)` | Remove values exactly equal to this one. |
| `$replacevalue(FIELD,value,replacement,...)` | Replace an exact value with these. |
| `$number(FIELD,start,padding)` | Number the selected files in order. |
| `$numberby(FIELD,group,start,padding)` | Number again from `start` for each value of the tkfmt-1 `group`, such as `%album%`. |
| `$keepfirst(FIELD,count)` | Keep the first `count` characters of each value. |
| `$rating(FROM,5)` | Convert a rating in `FROM`, kept on 0–5 stars (or `10`, `100`), into `FMPS_RATING`: 4 of 5 becomes `0.8`, 3.5 becomes `0.7`. A missing, unrated or out-of-scale rating changes nothing. |
| `$capture(filename,pattern)` | Capture fields from the filename; also `path` for the full path. |
| `$capture(formatted,expression,pattern)` | Capture fields from a tkfmt-1 result. |
| `$capture(field,FROM,pattern)` | Capture fields from another field. |
| `$deletefields(FIELD,...)` | Remove every listed field. |
| `$keepfields(FIELD,...)` | Remove every field except those listed. |

Statement names are case-insensitive. Spaces and line breaks between steps
are free; inside an argument they are part of it, as in tkfmt-1, except
around field names, which are trimmed.

`capitalize` uppercases only the first character of the value. `title`
(**Title-case each value**) uppercases the first letter of every word, except
that a, an, and, as, at, but, by, for, in, n, nor, of, on, or, the, to and vs
are lowercased: "song Of The year" becomes "Song of the Year". The first and
last word are always capitalized, also within and before brackets and around
a colon, slash or spaced dash. Other letters stay as they are, so names such
as McCoy and BBC survive; put `lower` before it for values written all in
capitals.

## Writing text

Arguments are read the way tkfmt-1 reads a call's arguments:

- A comma separates arguments and `)` ends the step, so a literal comma or
  closing parenthesis is written `\,` or `\)`.
- In an expression, a comma at its own top level is written `\,`; commas
  inside its calls, such as `$if(a,b,c)`, are written as usual.
- In plain values -- field names, exact values, separators -- `%`, `$`, `(`,
  `)`, `,` and `\` are all written with a backslash before them.
- A field's `%...%` is one unit; an unclosed `%` is an error.

Mistakes are shown under the text with their line and column. While the text
has one, Preview and Save wait; the Steps tab keeps the last valid script.

## Picard scripts

**Paste script…** imports a small Picard-style cleanup subset into
steps. It is a migration aid, not this language: after a paste the Raw tab
shows the steps it made, in the statements above.
