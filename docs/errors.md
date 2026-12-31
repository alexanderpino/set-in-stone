# Checker error codes

`S0xxx` come from the parser. `H0xxx` are about host headers, `E0xxx` about scripts. A rule number is from Part A of the
spec, `B` from Part B.

| Code | Meaning | Rule |
|---|---|---|
| H0001 | a `fn`, `command` or `task` states neither effects nor `pure` | B7 |
| H0002 | a command or task takes a `List<T>` | 9 |
| H0003 | `enum E` on something other than a `fn` or `task` | B9 |
| H0004 | a header item is declared twice | |
| H0005 | an effect names no parameter, `self`, `any` or `host`, or no component | B7 |
| H0006 | a header item before the first `host` line | |
| E0101 | unknown name | |
| E0102 | declared twice | |
| E0103 | the name is in a section that `use` does not name | |
| E0104 | `use` of a section no header declares | |
| E0105 | a `fn` of another file that is not `pub` | 5 |
| E0106 | recursion | |
| E0201 | unknown type | |
| E0202 | the value has the wrong type | |
| E0203 | no such field, variant, method or component | |
| E0204 | wrong number of values or type arguments | |
| E0205 | a `match` misses a case | 2 |
| E0206 | a type contains itself | |
| E0207 | the operation is not defined for these types | 21 |
| E0208 | the type cannot be told | |
| E0209 | the pattern does not fit the value | 2 |
| E0210 | a literal does not fit its type | |
| E0211 | a type is wrapped in too many `Option`, `Result` or `List` | |
| E0301 | writing a binding that is not `mut` | 3 |
| E0302 | `mut` missing or extra at a call | 3 |
| E0303 | a `mut` argument overlaps another argument | 3 |
| E0304 | writing a top-level `let`, or a call where a constant is needed | 4 |
| E0305 | a `mut` parameter of a behavior or flow that is not a `state` | 9 |
| E0401 | `self` where there is none | 6 |
| E0402 | writing what the script does not own | 7 |
| E0403 | a call that this kind of routine may not make | 6 |
| E0501 | a `state` or component holds, or copies, data that cannot be kept | 8 |
| E0502 | a value that cannot be kept is used after a wait | 9 |
| E0503 | part of something passed as `mut` to a call that waits | 9 |
| E0601 | `wait` missing, extra or misplaced | 10 |
| E0602 | a way around a loop without a certain wait | 15 |
| E0603 | two arms write the same field or local | 12 |
| E0604 | `return`, `break` or `continue` leaves what it may not | 12 |
| E0605 | `hold` of something that is not a field of `self` | 13 |
| E0606 | a `checkpoint` out of place, spanned or repeated | 17 |
| E0609 | a wrong event wait | 11 |
| E0701 | an ignored `Result` or `push` | 16, 21 |
| E0702 | a system waits or loops | 18 |
| E0703 | a system writes or reads what it may not | 18 |
| E0704 | a written effect list misses an effect | 19 |
| E0705 | a contract calls something that is not a pure `fn` | 20 |
| E0706 | a wrong annotation | 22 |
| E0707 | a `flow` reaches `self` | 6 |
| E0708 | the value of a `@range` constant cannot be worked out | 22 |
| E0801 | `dt()` outside a system | 18 |
| E0802 | the frame of a behavior or flow is over 1,024 bytes | B4 |
| E0803 | a wrong system parameter | 18 |
