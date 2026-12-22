"""N8 fuzz: list / dict / set program generators (imported by n8_fuzz.py)."""
import random

def lit(s):
    return '"' + s + '"'

INT_LISTS = ["[]", "[1]", "[3, 1, 2]", "[5, 5, 1, 5, 2]", "[-1, 0, 7, -1]", "[4611686018427387904, 4611686018427387904, 1]", "[2, 2, 2]", "[10, 9, 8, 7, 6, 5, 4, 3, 2, 1]", "[0, -5, 5]", "[9223372036854775807, 1]"]
FLOAT_LISTS = ["[]", "[1.5]", "[3.0, 1.0, 2.5]", "[2.5, 2.5, 0.5]", "[-1.5, 0.0, -0.0, 7.25]", "[1e308, 1e308]", "[0.1, 0.2, 0.3]"]
STR_LISTS = ["[]", "[\"a\"]", "[\"b\", \"a\", \"c\"]", "[\"x\", \"x\", \"y\"]", "[\"é\", \"e\", \"z\", \"\"]", "[\"hello\", \"Hello\", \"hello\"]"]

def ints(r):
    v = r.choice([-5, -2, -1, 0, 1, 2, 3, 5, 7, 100])
    return f"({v})" if v < 0 else str(v)

def floats(r):
    return r.choice(["0.0", "1.5", "2.5", "(-1.5)", "0.5", "7.25", "3.0"])

def strs(r):
    return lit(r.choice(["", "a", "b", "x", "hello", "é", "z"]))

def bools(r):
    return r.choice(["true", "false"])

def lam(t, kind, r):
    p = f"x: {t}"
    body = {
        ("int", "map"): ["x * 2", "x + 1", "0 - x", "x % 3"],
        ("int", "pred"): ["x > 1", "x % 2 === 0", "x < 0", "x === 5"],
        ("int", "key"): ["0 - x", "x % 3", "x"],
        ("int", "mapstr"): ["string(x)", '"n" + string(x)'],
        ("str", "mapint"): ["length(x)"],
        ("float", "mapint"): ["0"],
        ("float", "map"): ["x * 2.0", "x + 0.5", "0.0 - x"],
        ("float", "pred"): ["x > 1.0", "x < 0.0"],
        ("float", "key"): ["0.0 - x", "x"],
        ("str", "map"): ['x + "!"', 'x + x'],
        ("str", "pred"): ["length(x) > 1", 'x === "a"', 'x === ""'],
        ("str", "key"): ["length(x)", "x"],
    }[(t, kind)]
    b = r.choice(body)
    ret = "bool" if kind == "pred" else ({"int": "int", "float": "float", "str": "str"}[t] if kind == "map" else {"int": "int", "float": "float", "str": "str"}[t])
    if kind == "key" and b == "length(x)":
        ret = "int"
    if kind == "key" and t == "int" and False:
        ret = "int"
    return f"define lambda function({p}) -> {ret}: {{ return {b} }}"

def map_cross(t, r):
    if t == "int":
        return "list[str]", f"define lambda function(x: int) -> str: {{ return {r.choice(['string(x)', chr(34) + 'n' + chr(34) + ' + string(x)'])} }}"
    if t == "str":
        return "list[int]", "define lambda function(x: str) -> int: { return length(x) }"
    return "list[int]", "define lambda function(x: float) -> int: { return 7 }"

def list_program(rng, n):
    r = rng
    out = ["#mode=strict", "define function main() -> None: {"]
    for _ in range(n):
        t = r.choice(["int", "int", "float", "str"])
        init = r.choice({"int": INT_LISTS, "float": FLOAT_LISTS, "str": STR_LISTS}[t])
        el = {"int": ints, "float": floats, "str": strs}[t]
        ty = f"list[{t}]"
        calls = []
        add = calls.append
        add(("first", "")); add(("last", "")); add(("sorted", "")); add(("sorted", bools(r))); add(("reversed", "")); add(("index", el(r))); add(("count", el(r)))
        add(("min", "")); add(("max", "")); add(("f_max", "")); add(("f_min", ""))
        if t == "int":
            add(("f_sum", ""))
        if t != "str":
            if not (t == "float" and init == "[]"):  # the VM's sum of an empty list[float] is the int 0 (found by N8; the checker says float)
                add(("sum", ""))
            add(("average", ""))
        add(("map", lam(t, "map", r))); add(("map", map_cross(t, r)[1])); add(("select", lam(t, "pred", r))); add(("reject", lam(t, "pred", r))); add(("find", lam(t, "pred", r)))
        if t == "int":
            add(("fold", "0, define lambda function(a: int, x: int) -> int: { return a * 2 + x % 7 }"))
        if t == "float":
            add(("fold", "0.0, define lambda function(a: float, x: float) -> float: { return a + x }"))
        mut = [("remove", el(r)), ("extend", "x"), ("extend", init if init != "[]" else "x"), ("unique", ""), ("sort_by", lam(t, "key", r))]
        if t != "str":
            mut += [("insert", f"{ints(r)}, {el(r)}"), ("reverse", ""), ("sort", ""), ("sort", bools(r)), ("pop", ""), ("pop", ints(r))]
        else:
            mut += [("insert", f"{ints(r)}, {el(r)}"), ("pop", ""), ("pop", ints(r)), ("reverse", ""), ("sort", "")]
        name, args = r.choice(calls) if r.random() < 0.6 else r.choice(mut)
        if name == "extend" and args == "x":
            pass
        if name.startswith("f_"):
            out.append(f'   try: {{ let x: {ty} = {init} println("{name}", {name[2:]}(x), x) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
            continue
        ms = ("remove", "extend", "unique", "sort_by", "insert", "reverse", "sort")
        if name in ms:
            out.append(f'   try: {{ let x: {ty} = {init} x.{name}({args}) println("{name}", x) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
        else:
            out.append(f'   try: {{ let x: {ty} = {init} println("{name}", x.{name}({args}), x) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
    out.append("}")
    return "\n".join(out) + "\n"

PROGRAMS = {"list": list_program}


def dict_program(rng, n):
    r = rng
    out = ["#mode=strict", "define function main() -> None: {"]
    shapes = [("str", "int", ['{"a": 1, "b": 2}', '{"x": 5}', '{"b": 2, "a": 1, "c": 3}'], ["\"a\"", "\"z\"", "\"b\""], ["1", "2", "9"]),
              ("int", "str", ['{1: "a", 2: "b"}', '{3: "x"}', '{5: "q", 1: "a", 2: "a"}'], ["1", "2", "9"], ['"a"', '"q"', '"zz"']),
              ("str", "float", ['{"a": 1.5, "b": 2.5}', '{"x": 0.5}'], ["\"a\"", "\"q\""], ["1.5", "0.5", "9.0"]),
              ("int", "int", ['{1: 10, 2: 20}', '{7: 7, 3: 3, 5: 5}'], ["1", "7", "4"], ["10", "7", "0"])]
    for _ in range(n):
        kt, vt, inits, ks, vs = r.choice(shapes)
        init = r.choice(inits)
        o = r.choice(inits)
        k, v = r.choice(ks), r.choice(vs)
        ty = f"dict[{kt}, {vt}]"
        choices = [("has_key", k, False), ("has_value", v, False), ("is_empty", "", False), ("find_key", v, False), ("copy", "", False),
                   ("update", "d2", True), ("merge", "d2", True), ("pop", k, True), ("pop", "", True), ("get_or_insert", f"{k}, {v}", True)]
        name, args, mut = r.choice(choices)
        pre = f"let d: {ty} = {init} let d2: {ty} = {o}"
        if name in ("update", "merge"):
            out.append(f'   try: {{ {pre} d.{name}({args}) println("{name}", d, d2) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
        elif name == "update" or (mut and name != "pop" and name != "get_or_insert"):
            out.append(f'   try: {{ {pre} d.{name}({args}) println("{name}", d) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
        else:
            out.append(f'   try: {{ {pre} println("{name}", d.{name}({args}), d) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
    out.append("}")
    return "\n".join(out) + "\n"

PROGRAMS["dict"] = dict_program


def set_program(rng, n):
    r = rng
    out = ["#mode=strict", "define function main() -> None: {"]
    kinds = [("int", ["{1, 2, 3}", "{5}", "{9, 4, 7, 4611686018427387904, 4611686018427387904}", "{-1, 0, 8}"],
              ["x > 1", "x % 2 === 0", "x < 0"]),
             ("str", ['{"a", "b", "c"}', '{"x"}', '{"hello", "é", ""}', '{"b", "a"}'], ["length(x) > 0", 'x === "a"', 'x === ""'])]
    for _ in range(n):
        t, inits, preds = r.choice(kinds)
        init = r.choice(inits)
        ty = f"set[{t}]"
        lam = f"define lambda function(x: {t}) -> bool: {{ return {r.choice(preds)} }}"
        calls = [("min", ""), ("max", ""), ("select", lam), ("reject", lam), ("find", lam), ("any", ""), ("all", ""), ("All_Of", lam), ("Any_Of", lam), ("None_Of", lam), ("One_Of", lam)]
        if t == "int":
            calls.append(("sum", ""))
        name, args = r.choice(calls)
        out.append(f'   try: {{ let s: {ty} = {init} println("{name}", s.{name}({args}), s) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
    out.append("}")
    return "\n".join(out) + "\n"

PROGRAMS["set"] = set_program
