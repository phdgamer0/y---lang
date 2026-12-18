# Native gap: strict rows without a native program

Rows of `strict_examples/MANIFEST.tsv` with status `strict` and native `no` at the start of long tail 7: 175.

Buckets: **(a)** fixable in the native backend, **(b)** by nature impossible or pointless natively, **(c)** checker bug (the checker should have refused it). "100%" = every (a) and (c) row done. Counts: a=154, b=13, c=8.

Reason column: the manifest's reason (the shape the backend refuses), or the bucket reason for (b) and (c).

| row | bucket | reason / shape |
|---|---|---|
| ch01/lap4 | b | reads stdin (input() loop until EOFError); a test on /dev/null is pointless natively |
| ch01/lap5 | b | reads stdin (input() loop until EOFError); a test on /dev/null is pointless natively |
| ch01/p5/j6 | a | truth value of this type at 0:0 |
| ch01/p6/x8 | a | exit with a status of this type at 2:87 |
| ch01/p7/b43 | a | variable type tuple[int, list[int], dict[int, int]] at 3:2 |
| ch01/p7/b64 | a | __destruct__ outside the matched shapes: a derived class at 4:7 |
| ch01/p7/b71 | a | delete of this target at 11:2 |
| ch02/gc2 | a | variable type list[list[int \| list[int]]] at 3:4 |
| ch02/global_fnval | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: a function used as a value before its definition (the VM raises NameError) at 3:16 |
| ch02/nested_scope | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: call of a nested function outside its function or before its definition (the VM raises NameError) at 3:4 |
| ch03/log4 | a | `and`/`or` that yields an operand of this type at 10:18 |
| ch04/const_listcopy | a | a const list / dict of lists, strings or objects copied (the VM marks its inner values const) at 4:34 |
| ch04/conv_int_err | a | int() of this type at 4:19 |
| ch05/ex/const_copy_inner | a | a const list / dict of lists, strings or objects copied (the VM marks its inner values const) at 4:30 |
| ch05/ex/deep_tuple | a | a list variable put in a tuple that the function also changes (the VM shares the list) at 4:37 |
| ch05/ex/nested_alias | a | variable type list[int \| list[int]] at 4:4 |
| ch05/p11 | a | a list variable put in a tuple that the function also changes (the VM shares the list) at 14:38 |
| ch05/p12 | a | __copy__ outside the matched shapes: an object with the hook passed to a parameter that is variadic, `@` or `$` at 22:6 |
| ch05/p4/b13 | a | parameter type int \| list[int] at 1:14 |
| ch05/p4/c16 | a | reference loop over a list that the body changes in a way the generation counter cannot follow at 2:53 |
| ch05/p4/d08 | a | reference argument that is not a variable at 3:100 |
| ch05/p4/e02 | a | string method on a dict value (the VM changes the stored string in place; S15 n16) at 2:132 |
| ch05/p4/f03 | a | reference of this type at 2:66 |
| ch05/p4/g07 | a | swap of this variable at 2:75 |
| ch05/p5/a31 | a | function returning a reference at 2:1 |
| ch05/p5/b43 | a | reference loop over a list that is reassigned or passed by reference in the function at 2:53 |
| ch05/p5/b44 | a | reference expression at 2:64 |
| ch05/p6/a20 | a | reference to this variable at 5:1 |
| ch05/p6/a29 | a | reference expression at 4:1 |
| ch05/p6/a46 | a | reference variable that is assigned a reference again at 6:2 |
| ch05/p6/b11 | a | reference of this type at 4:1 |
| ch05/p6/b17 | a | a const list / dict of lists, strings or objects copied (the VM marks its inner values const) at 4:25 |
| ch05/p6/c02 | a | reference expression at 12:3 |
| ch05/p6/c12 | a | dict literal whose list or dict value is not a fresh list or dict (the VM shares it) at 4:30 |
| ch05/p6/c17 | a | reference into this list at 11:1 |
| ch05/p6/c18 | a | reference into this list at 11:1 |
| ch05/p6/c19 | a | reference to a field of this object at 11:1 |
| ch05/p6/c26 | a | reference of this type at 4:1 |
| ch05/p6/k07 | a | reference into a list that the function changes, passes on or reassigns at 3:1 |
| ch05/p7/b13 | a | reference to a dict entry of this type at 4:4 |
| ch05/p7/b26 | a | variable type list[int \| bigint] at 3:4 |
| ch05/p7/b31 | a | reference loop over a dict that the body mentions at 4:4 |
| ch05/p7/b58 | a | unpacking of this value at 4:4 |
| ch05/p7/c104 | a | reference to this variable at 6:4 |
| ch05/q07 | a | reference to a dict entry of this type at 4:4 |
| ch06/b19b_resize_catch | b | VM decides from std::vector::capacity() and raises a Warning; native capacity differs |
| ch06/b28_edit | a | list element of another type at 10:13 |
| ch06/c05_tuple_keys | a | variable type dict[tuple[int, int], str] at 3:4 |
| ch06/d02b_set_object_copy | a | variable type set[Box] at 12:4 |
| ch06/d07_set_uses | a | set literal of type set[int] at 10:26 |
| ch06/e10_key_types | a | variable type dict[tuple[int, int] \| int \| float \| bool \| str, str] at 3:4 |
| ch06/f08_vector_functional | a | vector method select at 3:13 |
| ch06/k01b_comp_dict_dup | a | dict loop variable that is put in a list at 4:12 |
| ch06/k03_comp_flatten | a | flatten() changes its receiver in place (and its type; S15 n18) at 6:9 |
| ch06/n01_bfs | a | parameter type set[tuple[int, int]] at 12:1 |
| ch07/b02 | a | parameter type int \| float \| bool \| str \| bigint \| list[int] \| None at 2:1 |
| ch07/f06 | a | skip outside a range/list loop at 6:9 |
| ch07/foreach_pairs | a | function result type list[int] \| None at 2:1 |
| ch07/p7/d06 | a | __to_bool__ that does not return a bool at 5:7 |
| ch07/p7/g09 | a | parameter type bigint \| None at 2:1 |
| ch07/p7/g10 | a | magic method __equal__ at 5:7 |
| ch07/p7/k04 | a | for with a reference variable at 10:2 |
| ch07/p7/m02 | a | for with a reference variable at 4:1 |
| ch07/p7/m12 | a | loop over a string the body changes at 4:1 |
| ch07/r02 | a | bigint into a union of scalars at 3:38 |
| ch07/switch_int_keys | a | parameter type int \| float \| bool \| str \| bigint \| list[int] \| None at 2:1 |
| ch07/switch_strings | a | bigint into a union of scalars at 3:38 |
| ch08/both | a | parameter type int \| str \| list[int] at 1:14 |
| ch08/cachelist | a | cached function with a parameter of type list[int] at 4:1 |
| ch08/cachetypes | a | cached function with a parameter of type int \| float \| bool \| str at 3:1 |
| ch08/counterdict | a | function returning a dict (the VM folds a call with constant arguments at compile time and the folded dict comes back with its keys re-inserted: another order) at 2:1 |
| ch08/fibcached | a | function result type int \| bigint at 2:1 |
| ch08/logging | a | variadic parameter of type int \| str at 1:14 |
| ch08/nested_scope | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: call of a nested function outside its function or before its definition (the VM raises NameError) at 3:4 |
| ch08/overload | a | parameter type list[int] \| None at 5:1 |
| ch08/refdict | a | reference into this list at 9:4 |
| ch08/spreaddict | a | function result type list[int \| dict[str, int]] at 3:1 |
| ch08/starkwargs | a | variadic parameter of type int \| bool \| str at 2:1 |
| ch08/starlist | a | parameter type int \| list[int] at 1:14 |
| ch09/ex07 | a | variable type class[Point] at 10:4 |
| ch09/ex109 | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: a private or protected constructor called from outside the class at 18:21 |
| ch09/ex11 | a | static field of this type or without a type at 4:7 |
| ch09/ex114 | a | variable type tuple[Box, int] at 15:4 |
| ch09/ex115 | a | parameter type class[Animal] at 4:1 |
| ch09/ex132 | a | list method index on a list of objects at 10:15 |
| ch09/ex33 | a | field of this type at 7:18 |
| ch09/ex39 | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: override of area with another result type at 13:7 |
| ch09/ex45 | a | field n redeclared in a derived class at 19:10 |
| ch09/ex47 | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: a class that inherits a class written later in the file (the VM refuses it) at 2:1 |
| ch09/ex55 | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: override of area with a result of another numeric kind than the ancestor's at 37:7 |
| ch09/ex76 | a | a method whose override has another default value for a parameter at 15:62 |
| ch09/ex78 | a | constructor of NoSuper that does not call super().__construct__ as a statement at 21:7 |
| ch09/ex81 | a | field of type None at 4:52 |
| ch09/ex86 | a | static field of this type or without a type at 4:7 |
| ch09/ex92 | c | checker accepts what the VM raises at run time (NameError, protected constructor) or an override with another result type / an <error> type; the checker should refuse. Manifest: method result type <error> at 5:7 |
| ch10/bit2 | a | compound assignment on an object at 16:6 |
| ch10/bitassign | a | magic method __and_equals__ at 5:7 |
| ch10/clone1 | a | `is` on this type at 39:27 |
| ch10/cmp2 | a | comparison derived from another method (__less__) at 13:14 |
| ch10/cmp3 | a | comparison of these types at 13:14 |
| ch10/cont2 | a | operator method outside the file at 39:16 |
| ch10/cont3 | a | magic method __missing__ at 4:7 |
| ch10/conv1 | a | magic method __to_list__ at 8:7 |
| ch10/copy1 | a | __copy__ outside the matched shapes: `@` of an object with a hook in a let at 22:18 |
| ch10/copy2 | a | __copy__ outside the matched shapes: `@` of an object with a hook in a let at 24:18 |
| ch10/copy5 | a | __copy__ outside the matched shapes: __copy__ that does not return its own class at 4:7 |
| ch10/del2 | a | delete of this target at 8:10 |
| ch10/disp4 | a | __display__ / __to_string__ that does not return a string at 4:7 |
| ch10/dtor7 | a | __destruct__ outside the matched shapes: self used as a value at 7:23 |
| ch10/dtor8 | a | __destruct__ outside the matched shapes: a class with a derived class at 5:7 |
| ch10/enum2 | a | enum member value at 17:7 |
| ch10/enum7 | a | enum with a private or protected member (the VM hides it from names() / count() and refuses access) at 2:1 |
| ch10/enum8 | a | enum member __mro__ at 20:17 |
| ch10/inc4 | a | __copy__ outside the matched shapes: an object of this form bound by a let at 15:19 |
| ch10/inh1 | a | comparison derived from another method (__less__) at 37:28 |
| ch10/insp1 | a | tuple literal of type tuple[Card, Card] at 17:12 |
| ch10/insp2 | a | __display__ / __to_string__ that does not return a string at 10:7 |
| ch10/isop2 | a | name 'Dog' at 23:12 |
| ch10/iter2 | a | loop over an object whose __traverse__ is not `return self.field` or a body that returns a fresh list at 10:4 |
| ch10/iter6 | a | for over several collections of this type at 10:4 |
| ch10/logic6 | a | truth value of an object of unknown class at 0:0 |
| ch10/ops1 | a | field of type int \| float at 4:10 |
| ch10/ovl2 | a | member .x of an `object()` read without narrowing (needs `if o is C as v:`) at 5:67 |
| ch10/refl1 | a | field of type dict[str, list[str]] at 21:36 |
| ch10/refl9 | a | method call kind at 9:71 |
| ch10/sup2 | a | field of type class[B] at 20:13 |
| ch10/text3 | a | printing a union of objects at 0:0 |
| ch11p3/ex018 | a | two methods named f with the same signature in one class (the VM keeps the last) at 4:7 |
| ch11x/reserve | b | VM decides from std::vector::capacity() and raises a Warning; native capacity differs |
| ch12/k17 | a | constructor of Dog that does not call super().__construct__ as a statement at 12:7 |
| ch12/t14 | a | a name declared twice in one scope: 'a' at 2:4 |
| ch12/y03c | a | name 'Box' declared by the file and a module (or two modules) at 8:1 |
| ch12/z05 | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch12/z06 | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/cycle_main | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/import_file | a | name 'geometry' at 5:12 |
| ch13/import_star_file | a | import of the variable counter (a copy taken at import time; only constants are native) at 1:14 |
| ch13/j1 | a | name 'geometry' at 4:12 |
| ch13/j3 | a | import of the variable counter (a copy taken at import time; only constants are native) at 1:14 |
| ch13/j6 | a | namespace member that is not a variable of the module at 3:20 |
| ch13/k4 | a | import of the variable count (a copy taken at import time; only constants are native) at 1:14 |
| ch13/l7 | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/lockedname | a | a name imported from a library and defined by the file at 4:1 |
| ch13/logbook | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/module_catch | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/module_trace | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/n6 | a | a name imported from a library and defined by the file at 2:1 |
| ch13/odd | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/scope_c | a | call in a top-level initialiser at 6:21 |
| ch13/scope_leaky | b | imports a module that is missing, not strict or named twice: the VM runs it untyped / raises ModuleNotFoundError |
| ch13/scope_snapshot | a | name 'counter' at 7:12 |
| ch13/star_collision | a | import of the variable count (a copy taken at import time; only constants are native) at 6:1 |
| ch13/vc | a | const vector at 4:4 |
| ch13/vd | a | in-place vector method whose result is used at 7:24 |
| ch14/prec4 | a | compound assignment operator at 14:8 |
| ch14/proj/stage1 | a | argument of this type for a library call at 68:33 |
| ch15/bugs/top_level_ref_index | a | reference expression at the top level at 5:1 |
| ch15/deflt | a | a default return value that is not a literal of the result type at 1:14 |
| ch15/p4/d/d01 | a | variable type dict[str, int \| list[int]] at 3:5 |
| ch15/p4/d/e16 | a | list method sort on a list of lists or strings (the VM keeps the element objects) at 4:7 |
| ch15/p5/rich2 | a | reference into a list that the function changes, passes on or reassigns at 6:3 |
| ch15/p7/d/c04 | a | variable type dict[str, tuple[int, int] \| list[int]] at 5:5 |
| ch15/p7/d/c06 | a | list method sort on a list of objects at 12:7 |
| ch15/p7/d/c42 | a | comprehension with an int expression that can overflow (the VM keeps the BigInt in an untyped list) at 4:27 |
| ch15/tour/t_args | a | spread argument at 11:5 |
| A/cached_functions_and_lambdas | a | variable type dict[str, function[(int) -> int]] at 49:4 |
| A/dictionaries | a | dict method merge on a dict of unions at 30:12 |
| A/files_and_os | a | library result of type file \| str at 47:22 |
| A/float_formatting | a | float.clamp with a bound that is not a float (the VM returns the bound as it is) at 23:14 |
| A/linked_list | a | argument of this type for a library call at 103:12 |
| A/magic_methods_containers | a | a variadic parameter used as a whole (only a loop, an index and length() are native) at 11:97 |
| A/ranges_and_vectors | a | range of unknown element type passed to list() at 16:22 |
| A/references_and_copies | a | a `$` parameter that holds objects or shared cells (the VM copies the argument, with its __clone__ hook) at 14:1 |
| A/state_machine | a | dict held in a global variable (a function could change it while a caller reads it) at 20:1 |
| A/tuples_and_sets | a | variable type dict[tuple[int, int], str] at 18:4 |
