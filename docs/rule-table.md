# The rule table

Made by `scripts/rule_table.py --md docs/rule-table.md`: every rule in every place, with the expected result written down from the rule.
A field reads `passed/run`; `-` = the place does not exist in that mode, `n refused` = `ymm -t` refuses the program and says why.

Totals: dyn vm 3521/3521, dyn native 3470/3470, strict vm 3336/3336, strict native 3320/3320.


## declared type

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| variable | 18/18 | 18/18 | 18/18 | 18/18 |
| global | 18/18 | 18/18 | 18/18 | 18/18 |
| if branch | 18/18 | 18/18 | 18/18 | 18/18 |
| loop | 18/18 | 18/18 | 18/18 | 18/18 |
| second name of a let | 18/18 | 18/18 | 18/18 | 18/18 |
| multi assignment | 18/18 | 18/18 | 18/18 | 18/18 |
| @ parameter | 18/18 | 18/18 | - | - |
| typed @ parameter | 18/18 | 18/18 | 17/17 | 17/17 |
| @ passed on | 18/18 | 18/18 | - | - |
| typed @ passed on | 18/18 | 18/18 | 17/17 | 17/17 |
| @ of a global | 18/18 | 18/18 | - | - |
| @ in a method | 18/18 | 18/18 | - | - |
| @ of a field | 18/18 | 18/18 | - | - |
| @ of an element | 18/18 | 18/18 | - | - |
| @ of a dict value | 18/18 | 18/18 | - | - |
| reference variable | 18/18 | 18/18 | - | - |
| for @ over a list | 18/18 | 18/18 | - | - |
| closure <<@x>> | 18/18 | 18/18 | 17/17 | 17/17 |
| field | 18/18 | 18/18 | 18/18 | 18/18 |
| field in a method | 18/18 | 18/18 | 18/18 | 18/18 |
| inherited field | 18/18 | 18/18 | 18/18 | 18/18 |
| constructor argument | 18/18 | 18/18 | 18/18 | 18/18 |
| element | 18/18 | 18/18 | 18/18 | 18/18 |
| append | 18/18 | 18/18 | 18/18 | 18/18 |
| insert | 18/18 | 18/18 | 18/18 | 18/18 |
| list literal | 18/18 | 18/18 | 18/18 | 18/18 |
| comprehension | 18/18 | 18/18 | 18/18 | 18/18 |
| inner list | 18/18 | 18/18 | 18/18 | 18/18 |
| dict value | 18/18 | 18/18 | 18/18 | 18/18 |
| new dict key | 18/18 | 18/18 | 18/18 | 18/18 |
| argument | 18/18 | 18/18 | 18/18 | 18/18 |
| keyword argument | 18/18 | 18/18 | 18/18 | 18/18 |
| default value | 18/18 | 18/18 | 18/18 | 18/18 |
| parameter in the body | 18/18 | 18/18 | 18/18 | 18/18 |
| parameter, untyped result | 18/18 | 18/18 | - | - |
| method parameter | 18/18 | 18/18 | - | - |
| lambda parameter | 18/18 | 18/18 | - | - |
| return value | 18/18 | 18/18 | 18/18 | 18/18 |
| ternary | 18/18 | 18/18 | 18/18 | 18/18 |
| lambda result | 18/18 | 18/18 | 18/18 | 18/18 |

## const object

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| itself | 4/4 | 4/4 | 4/4 | 4/4 |
| let | 5/5 | 5/5 | 5/5 | 5/5 |
| := | 5/5 | 5/5 | 5/5 | 5/5 |
| assignment | 5/5 | 5/5 | 5/5 | 5/5 |
| second name of a let | 5/5 | 5/5 | 5/5 | 5/5 |
| multi assignment | 5/5 | 5/5 | 5/5 | 5/5 |
| let of a let | 5/5 | 5/5 | 5/5 | 5/5 |
| assignment in a loop | 5/5 | 5/5 | 5/5 | 5/5 |
| ternary | 5/5 | 5/5 | 5/5 | 5/5 |
| list literal | 5/5 | 5/5 | 5/5 | 5/5 |
| append | 5/5 | 5/5 | 5/5 | 5/5 |
| insert | 5/5 | 5/5 | 5/5 | 5/5 |
| element store | 5/5 | 5/5 | 5/5 | 5/5 |
| element read back | 5/5 | 5/5 | 5/5 | 5/5 |
| list repeated | 5/5 | 5/5 | 5/5 | 5/5 |
| lists joined | 5/5 | 5/5 | 5/5 | 5/5 |
| extend | 5/5 | 5/5 | 5/5 | 5/5 |
| slice | 5/5 | 5/5 | 5/5 | 5/5 |
| comprehension | 5/5 | 5/5 | 5/5 | 5/5 |
| pop | 5/5 | 5/5 | 5/5 | 5/5 |
| dict value | 5/5 | 5/5 | 5/5 | 5/5 |
| dict store | 5/5 | 5/5 | 5/5 | 5/5 |
| tuple | 5/5 | 5/5 | 5/5 | 5/5 |
| unpacked tuple | 5/5 | 5/5 | 5/5 | 5/5 |
| unpacked list | 5/5 | 5/5 | 5/5 | 5/5 |
| constructor argument | 5/5 | 5/5 | 5/5 | 5/5 |
| field store | 5/5 | 5/5 | 5/5 | 5/5 |
| field read back | 5/5 | 5/5 | 5/5 | 5/5 |
| function result | 5/5 | 5/5 | 5/5 | 5/5 |
| copy of a list | 5/5 | 5/5 | 5/5 | 5/5 |
| loop variable | 2/2 | 2/2 | 2/2 | 2/2 |
| enumerate | 2/2 | 2/2 | 2/2 | 2/2 |
| dict items | 2/2 | 2/2 | 2/2 | 2/2 |
| parameter | 2/2 | 2/2 | 2/2 | 2/2 |
| parameter, method | 2/2 | 2/2 | 2/2 | 2/2 |
| @ parameter | 2/2 | 2/2 | - | - |
| @ passed on | 2/2 | 2/2 | - | - |
| @ of an element | 2/2 | 2/2 | - | - |
| closure, by value | 2/2 | 2/2 | 2/2 | 2/2 |
| closure, by reference | 2/2 | 2/2 | 2/2 | 2/2 |
| map callback | 2/2 | 2/2 | 2/2 | 2/2 |
| switch branch | 2/2 | 2/2 | 2/2 | 2/2 |

## const object, deep

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| field | 2/2 | 2/2 | 2/2 | 2/2 |
| field read back | 2/2 | 2/2 | 2/2 | 2/2 |
| method of a field | 2/2 | 2/2 | 2/2 | 2/2 |
| element of a field | 2/2 | 2/2 | 2/2 | 2/2 |
| element read back | 2/2 | 2/2 | 2/2 | 2/2 |
| loop over a field | 2/2 | 2/2 | 2/2 | 2/2 |
| argument | 2/2 | 2/2 | 2/2 | 2/2 |
| list argument | 2/2 | 2/2 | 2/2 | 2/2 |
| copy of a field list | 2/2 | 2/2 | 2/2 | 2/2 |
| comprehension over a field | 2/2 | 2/2 | 2/2 | 2/2 |
| list of a field | 2/2 | 2/2 | 2/2 | 2/2 |
| ternary | 2/2 | 2/2 | 2/2 | 2/2 |
| unpacked let | 2/2 | 2/2 | 2/2 | 2/2 |
| unpacked let, the object | 2/2 | 2/2 | 2/2 | 2/2 |
| unpacked assignment | 2/2 | 2/2 | 2/2 | 2/2 |
| unpacked result | 2/2 | 2/2 | 2/2 | 1/1, 1 refused |
| method, local from a field | 2/2 | 2/2 | 2/2 | 2/2 |
| method, local from an element | 2/2 | 2/2 | 2/2 | 2/2 |
| method, method of a local | 2/2 | 2/2 | 2/2 | 2/2 |
| method, argument | 2/2 | 2/2 | 2/2 | 2/2 |
| method, list argument | 2/2 | 2/2 | 2/2 | 2/2 |
| method, stored in a list | 2/2 | 2/2 | 2/2 | 2/2 |
| method, loop | 2/2 | 2/2 | 2/2 | 2/2 |
| method, self given away | 2/2 | 2/2 | 2/2 | 2/2 |
| method, through another method | 2/2 | 2/2 | 2/2 | 2/2 |
| method, inherited | 2/2 | 2/2 | 2/2 | 2/2 |
| method result | 2/2 | 2/2 | 2/2 | 2/2 |
| method result, list | 2/2 | 2/2 | 2/2 | 2/2 |

## copy or share

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| let | 2/2 | 2/2 | 2/2 | 2/2 |
| := | 1/1 | 1/1 | 1/1 | 1/1 |
| assignment | 1/1 | 1/1 | 1/1 | 1/1 |
| multi let | 1/1 | 1/1 | 1/1 | 1/1 |
| parameter | 1/1 | 1/1 | 1/1 | 1/1 |
| function result | 1/1 | 1/1 | 1/1 | 1/1 |
| @ parameter | 1/1 | 1/1 | 1/1 | 1/1 |
| @ passed on | 1/1 | 1/1 | 1/1 | 1/1 |
| in a list | 1/1 | 1/1 | 1/1 | 1/1 |
| in a list, $ | 1/1 | 1/1 | 1/1 | 1/1 |
| appended | 1/1 | 1/1 | 1/1 | 1/1 |
| in a dict | 1/1 | 1/1 | 1/1 | 1/1 |
| closure, by value | 1/1 | 1/1 | 1/1 | 1/1 |
| closure, by reference | 1/1 | 1/1 | 1/1 | 1/1 |
| $ let | 1/1 | 1/1 | 1/1 | 1/1 |
| element of the copy | 1/1 | 1/1 | 1/1 | 1/1 |
| := $ | 1/1 | 1/1 | 1/1 | 1/1 |
| slice | 1/1 | 1/1 | 1/1 | 1/1 |

## __copy__ runs

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| let | 2/2 | 0/0, 2 refused | 2/2 | 2/2 |
| := | 1/1 | 0/0, 1 refused | 1/1 | 1/1 |
| assignment | 1/1 | 0/0, 1 refused | 1/1 | 1/1 |
| second name of a let | 1/1 | 0/0, 1 refused | 1/1 | 0/0, 1 refused |
| multi assignment | 1/1 | 0/0, 1 refused | 1/1 | 0/0, 1 refused |
| parameter | 2/2 | 0/0, 2 refused | 2/2 | 2/2 |
| append | 2/2 | 0/0, 2 refused | 2/2 | 0/0, 2 refused |
| element store | 1/1 | 0/0, 1 refused | 1/1 | 0/0, 1 refused |
| field store | 2/2 | 0/0, 2 refused | 2/2 | 0/0, 2 refused |
| dict store | 1/1 | 0/0, 1 refused | 1/1 | 0/0, 1 refused |
| loop variable | 1/1 | 0/0, 1 refused | 1/1 | 0/0, 1 refused |
| list literal | 1/1 | 0/0, 1 refused | 1/1 | 1/1 |

## __destruct__ once

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| variable | 1/1 | 1/1 | 1/1 | 1/1 |
| two names | 1/1 | 1/1 | 1/1 | 1/1 |
| list | 1/1 | 1/1 | 1/1 | 1/1 |
| append | 1/1 | 1/1 | 1/1 | 1/1 |
| dict | 1/1 | 1/1 | 1/1 | 1/1 |
| field | 1/1 | 1/1 | 1/1 | 1/1 |
| field of a variable | 1/1 | 1/1 | 1/1 | 1/1 |
| tuple | 1/1 | 1/1 | 1/1 | 1/1 |
| argument | 1/1 | 1/1 | 1/1 | 1/1 |
| returned | 1/1 | 1/1 | 1/1 | 1/1 |
| block | 1/1 | 1/1 | 1/1 | 1/1 |
| replaced | 1/1 | 1/1 | 1/1 | 1/1 |
| popped | 1/1 | 1/1 | 1/1 | 1/1 |
| cleared | 1/1 | 1/1 | 1/1 | 1/1 |
| closure | 1/1 | 1/1 | 1/1 | 1/1 |
| loop body | 1/1 | 1/1 | 1/1 | 1/1 |
| loop with skip | 1/1 | 1/1 | 1/1 | 1/1 |
| loop with break | 1/1 | 1/1 | 1/1 | 1/1 |
| early return | 1/1 | 1/1 | 1/1 | 1/1 |
| exception | 1/1 | 1/1 | 1/1 | 1/1 |
| exception in a call | 1/1 | 1/1 | 1/1 | 1/1 |

## is

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| parameter | 96/96 | 96/96 | 96/96 | 96/96 |
| variable | 96/96 | 96/96 | 96/96 | 96/96 |
| field | 96/96 | 96/96 | 96/96 | 96/96 |
| element | 96/96 | 96/96 | 96/96 | 96/96 |
| loop variable | 96/96 | 96/96 | 96/96 | 96/96 |
| function result | 96/96 | 96/96 | 96/96 | 96/96 |

## overflow raises

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| variable | 6/6 | 6/6 | 12/12 | 12/12 |
| global | 6/6 | 6/6 | 12/12 | 12/12 |
| field | 6/6 | 6/6 | 12/12 | 12/12 |
| element | 6/6 | 6/6 | 12/12 | 12/12 |
| dict value | 6/6 | 6/6 | 12/12 | 6/6, 6 refused |
| typed @ parameter | 6/6 | 6/6 | 12/12 | 12/12 |
| @ parameter | 6/6 | 6/6 | - | - |
| closure <<@x>> | 6/6 | 6/6 | 12/12 | 12/12 |
| loop | 6/6 | 6/6 | 12/12 | 12/12 |

## left to right

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| + | 1/1 | 1/1 | 1/1 | 1/1 |
| mixed | 1/1 | 1/1 | 1/1 | 1/1 |
| parentheses | 1/1 | 1/1 | 1/1 | 1/1 |
| comparison | 1/1 | 1/1 | 1/1 | 1/1 |
| and | 1/1 | 1/1 | 1/1 | 1/1 |
| or | 1/1 | 1/1 | 1/1 | 1/1 |
| arguments | 1/1 | 1/1 | 1/1 | 1/1 |
| keyword arguments | 1/1 | 1/1 | 1/1 | 1/1 |
| constructor | 1/1 | 1/1 | 1/1 | 1/1 |
| method | 1/1 | 1/1 | 1/1 | 1/1 |
| list | 1/1 | 1/1 | 1/1 | 1/1 |
| tuple | 1/1 | 1/1 | 1/1 | 1/1 |
| dict | 1/1 | 1/1 | 1/1 | 1/1 |
| index | 1/1 | 1/1 | 1/1 | 1/1 |
| slice | 1/1 | 1/1 | 1/1 | 1/1 |
| multi let | 1/1 | 1/1 | 1/1 | 1/1 |
| f-string | 1/1 | 1/1 | 1/1 | 1/1 |
| ternary | 1/1 | 1/1 | 1/1 | 1/1 |
| nested call | 1/1 | 1/1 | 1/1 | 1/1 |
| builtin call | 1/1 | 1/1 | 1/1 | 1/1 |
| range | 1/1 | 1/1 | 1/1 | 1/1 |
| compound store | 1/1 | 1/1 | 1/1 | 1/1 |

## dead reference

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| cleared list | 3/3 | 3/3 | - | - |
| popped | 3/3 | 3/3 | - | - |
| deleted key | 3/3 | 3/3 | - | - |
| cleared dict | 3/3 | 3/3 | - | - |

## dict owns its keys

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| keys() | 6/6 | 6/6 | 6/6 | 6/6 |
| sorted_keys() | 6/6 | 6/6 | 6/6 | 6/6 |
| list(d) | 6/6 | 6/6 | 6/6 | 6/6 |
| comprehension | 6/6 | 6/6 | 6/6 | 6/6 |
| comprehension, k and v | 6/6 | 6/6 | 6/6 | 6/6 |
| comprehension, ternary | 6/6 | 6/6 | 6/6 | 6/6 |
| find_key | 6/6 | 6/6 | - | - |
| key_of_max | 6/6 | 6/6 | 6/6 | 6/6 |
| key_of_min | 6/6 | 6/6 | 6/6 | 6/6 |
| loop, append | 6/6 | 6/6 | 6/6 | 6/6 |
| loop, k and v | 6/6 | 6/6 | 6/6 | 6/6 |

## union parameter

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| read | 35/35 | 35/35 | 35/35 | 35/35 |
| const | 35/35 | 35/35 | 35/35 | 35/35 |
| $ | 35/35 | 35/35 | 35/35 | 35/35 |
| type name | 35/35 | 35/35 | 35/35 | 35/35 |
| named argument | 35/35 | 35/35 | 35/35 | 35/35 |
| after a default | 35/35 | 35/35 | 35/35 | 35/35 |
| default value | 35/35 | 35/35 | 35/35 | 35/35 |
| default taken | 35/35 | 35/35 | 35/35 | 35/35 |
| return p | 35/35 | 35/35 | 35/35 | 35/35 |
| is | 35/35 | 35/35 | 35/35 | 35/35 |
| is not | 35/35 | 35/35 | 35/35 | 35/35 |
| is as | 35/35 | 35/35 | 35/35 | 35/35 |
| assigned | 35/35 | 35/35 | 35/35 | 35/35 |
| assigned in a branch | 35/35 | 35/35 | 35/35 | 35/35 |
| multi assignment | 35/35 | 35/35 | 35/35 | 35/35 |
| written through @ | 35/35 | 35/35 | 35/35 | 35/35 |
| written by a closure | 35/35 | 35/35 | 35/35 | 35/35 |
| read by a closure | 35/35 | 35/35 | 35/35 | 35/35 |
| passed on | 35/35 | 35/35 | 35/35 | 35/35 |
| recursion | 35/35 | 35/35 | 35/35 | 35/35 |
| in a list | 35/35 | 35/35 | 35/35 | 35/35 |
| two parameters | 35/35 | 35/35 | 35/35 | 35/35 |
| three parameters | 35/35 | 35/35 | 35/35 | 35/35 |
| function value | 35/35 | 35/35 | 35/35 | 35/35 |
| method | 35/35 | 35/35 | 35/35 | 35/35 |
| overload | 35/35 | 35/35 | 35/35 | 35/35 |
| generic caller | 35/35 | 35/35 | 35/35 | 35/35 |
| spawn | 35/35 | 0/0, 35 refused | 35/35 | 35/35 |
| f-string and str() | 35/35 | 35/35 | 35/35 | 35/35 |
| error message | 35/35 | 35/35 | 35/35 | 35/35 |

## unpacking copies

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| let | 6/6 | 6/6 | 6/6 | 6/6 |
| assignment | 6/6 | 6/6 | 6/6 | 6/6 |

## list of ints

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| compound | - | - | 4/4 | 4/4 |
| plain | - | - | 4/4 | 4/4 |
| append | - | - | 4/4 | 4/4 |
| times | - | - | 4/4 | 4/4 |

## const list in callbacks

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| map | 4/4 | 4/4 | 4/4 | 4/4 |
| filter | 4/4 | 4/4 | 4/4 | 4/4 |
| each | 4/4 | 4/4 | 4/4 | 4/4 |

## const by reference

| place | dyn vm | dyn native | strict vm | strict native |
|---|---:|---:|---:|---:|
| let | 60/60 | 60/60 | 60/60 | 60/60 |
| global | 60/60 | 60/60 | 60/60 | 60/60 |
| parameter | 60/60 | 60/60 | 60/60 | 60/60 |
| loop variable | 60/60 | 60/60 | 60/60 | 60/60 |
| second loop variable | 60/60 | 60/60 | 60/60 | 60/60 |
| element | 60/60 | 60/60 | 60/60 | 60/60 |
| element of a parameter | 60/60 | 60/60 | 60/60 | 60/60 |
| dict value of a parameter | 60/60 | 60/60 | 60/60 | 60/60 |
| element of an element | 60/60 | 60/60 | 60/60 | 60/60 |
| field of a parameter | 56/56 | 56/56 | 56/56 | 56/56 |
| const field | 56/56 | 56/56 | 56/56 | 56/56 |
| element of a field | 60/60 | 60/60 | 60/60 | 60/60 |
