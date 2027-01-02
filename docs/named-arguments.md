# Named arguments (`%name = value`) and `eprint` (D211)

## The form

`%name = value` names a parameter. It is the one form of a named argument, in every call:

```
box(%h = 2, %w = 3)                       ~ your function
Pt(%y = 5, %x = 1)                        ~ a constructor
p.shift(%dy = 2)                          ~ a method of your class
super().__construct__(%x = 1)             ~ a super call
spawn work(%n = 1)                        ~ a task
round(2.567, %digits = 1)                 ~ a built-in function
"a,b".replace(%old = ",", %new = ";")     ~ a built-in method
s.strip(%mutate = false)                  ~ the flag that was `modify_original`
Json.stringify(data, %indent = 2)         ~ a module function
Http.get(url, %timeout = 5)               ~ a library function
```

Rules: a named argument may follow positional ones and the named ones may come in any order; an optional parameter in the middle can be skipped when it has a
default (the table says which). A positional argument after a named one is a syntax error. `%` is the modulo operator everywhere else: `f(a %b)` is a modulo
(`%` only means "a name" where an argument starts).

Errors (the same for user and built-in functions): unknown name (with a "did you mean"), a name given twice, a required parameter missing, a skipped parameter
without a default.

### `%sep` of the print functions

`print`, `println`, `eprint` and `eprintln` are `(*values: any, sep: str = " ") -> None`:

```
println(1, 2, 3, %sep = ", ")             ~ 1, 2, 3
print("a", "b", %sep = "")                ~ ab
```

`sep` stands after `*values`, so it can only be given by name: a text without the name is one more value. Only a `str` is taken.

### Library functions

Every parameter a library declares has a name (`docs/libraries.md`). An optional one that is left out between two given ones needs no default
in the table: the library sees it as not given. None given for an optional parameter means the same.

Settings that a library function takes as a dict can be given one by one: `Tui.Input("", "name", %password = true)` and
`Tui.Input("", "name", {"password": true})` are the same call when the library declares the setting. Such a setting is by name only, and its type is checked.

### The bare form `a = 1`

* a call of your own function, constructor or method: still a named argument, with the warning W0051 `bare-named-argument` (an error with `--release`); `ymm fix` rewrites it.
* a call of a built-in function or method: a pair, as before. If the built-in cannot take a pair the error suggests the `%` form.

## Cost

A call without names costs what it did. In a strict file the checker turns the names into positions (a skipped parameter gets its default as a literal), so the
bytecode and the native code are those of the positional call. In a dynamic file a call of a built-in function or module function is rewritten the same way at
compile time (when no function or class of the program has that name). A method of a built-in value with names is bound at run time against the same table.
Evaluation order stays the order written: if the names reorder arguments and one of them runs code, the call is refused (write them in parameter order).

## Where the names live

`src/strict_sigs.cpp`, the rows `kRows`: `str.center(width: int, fill: str? = " ", mutate: bool? = true) -> str`. The VM, the strict checker, the linter and `ymm explain`
read these rows; there is no second list. Library rows (`ymmlib.hpp`) carry the names the library declares.

## Naming rules

One idea, one name. `value` an element, `index` a position, `key`, `other` a second collection or number of the same kind, `items` an iterable, `fn` a callback,
`n` a count of elements, `size` a length of something made, `width` a text width, `fill`, `chars`, `sep`, `old`/`new`, `prefix`/`suffix`, `sub` a substring,
`mutate` (was `modify_original`: `true` changes the receiver, `false` returns a copy), `reverse` the order flag of a sort, `x` the one number of a math function,
`a`/`b` two of a kind, `path`, `text`, `seconds`, `timeout`.

## Parameter names of every built-in

### function

```
current_task() -> task[any]
yield() -> None
sleep(seconds: num) -> None
Channel(*args: any) -> channel[any]
Mutex(*args: any) -> mutex[any]
RwLock(*args: any) -> rwlock[any]
Atomic(*args: any) -> atomic[any]
println(*values: any, sep: str = " ") -> None
print(*values: any, sep: str = " ") -> None
eprintln(*values: any, sep: str = " ") -> None
eprint(*values: any, sep: str = " ") -> None
length(value: sized) -> int
input() -> str
input(prompt: any) -> str
input(prompt: any, kind: bool) -> bool
input(prompt: any, kind: int) -> int
input(prompt: any, kind: float) -> float
input(prompt: any, kind: any) -> str
int() -> int
int(value: any) -> int
float() -> float
float(value: any) -> float
bool(value: any) -> bool
bigint(value: any) -> bigint
int8(value: any) -> int8
c_char(value: any) -> int8
int16(value: any) -> int16
int32(value: any) -> int32
int64(value: any) -> int64
uint8(value: any) -> uint8
uint16(value: any) -> uint16
uint32(value: any) -> uint32
uint64(value: any) -> uint64
byte(value: any) -> uint8
float32(value: any) -> float32
float64(value: any) -> float64
string() -> str
string(value: any) -> str
list(items: iter[T]) -> list[T]
list(items: dict[K, V]) -> list[K]
list(items: int) -> list[int]
list(items: float) -> list[float]
list(items: bool) -> list[bool]
list(a: T, b: T, *rest: T) -> list[T]
bytes() -> bytes
bytes(source: int) -> bytes
bytes(source: str) -> bytes
bytes(source: bytes) -> bytes
bytes(source: iter[uint8]) -> bytes
bytes(source: iter[int]) -> bytes
set(items: iter[T]) -> set[T]
set(items: dict[K, V]) -> set[K]
set(a: T, b: T, *rest: T) -> set[T]
pair(key: cont[K], value: cont[V]) -> pair[K, V]
dict(pair: pair[K, V], *pairs: pair[K, V]) -> dict[K, V]
typeof(value: any) -> str
isConst(value: any) -> bool
isLocked(value: any) -> bool
repr(value: any) -> str
exit() -> None
exit(code: int) -> None
range(stop: num) -> range
range(start: num, stop: num) -> range
range(start: num, stop: num, step: num) -> range
range(stop: xnum) -> range
range(start: xnum, stop: xnum) -> range
range(start: xnum, stop: xnum, step: xnum) -> range
max(a: int, b: int, c: int?) -> int
max(a: int | float, b: int | float) -> int | float
max(a: int | float, b: int | float, c: int | float) -> int | float
max(a: float, b: float, c: float?) -> float
max(a: str, b: str) -> str
max(items: iter[int]) -> int
max(items: iter[int | float]) -> int | float
max(items: iter[float]) -> float
max(items: iter[str]) -> str
max(items: dict[K, V]) -> K
min(a: int, b: int, c: int?) -> int
min(a: int | float, b: int | float) -> int | float
min(a: int | float, b: int | float, c: int | float) -> int | float
min(a: float, b: float, c: float?) -> float
min(a: str, b: str) -> str
min(items: iter[int]) -> int
min(items: iter[int | float]) -> int | float
min(items: iter[float]) -> float
min(items: iter[str]) -> str
min(items: dict[K, V]) -> K
sum(items: iter[int]) -> int
sum(items: iter[int], *more: iter[int]) -> int
sum(items: iter[list[T]]) -> list[T]
sum(items: bytes) -> int
min(items: bytes) -> uint8
max(items: bytes) -> uint8
sum(items: iter[int | float]) -> int | float
sum(items: iter[float]) -> float
sum(items: iter[float], *more: iter[float]) -> float
abs(x: int) -> int
abs(x: int | float) -> int | float
abs(x: float) -> float
abs(x: bigint) -> bigint
abs(x: fx) -> fx
max(a: fx, b: fx, c: fx?) -> fx
min(a: fx, b: fx, c: fx?) -> fx
max(items: iter[fx]) -> fx
min(items: iter[fx]) -> fx
sum(items: iter[fx]) -> fx
round(x: num) -> int
round(x: float, digits: int) -> int | float
round(x: int, digits: int) -> int | float
chr(code: int) -> str
ord(char: str) -> int
divmod(a: int, b: int) -> tuple[int, int]
divmod(a: bigint, b: bigint) -> tuple[bigint, bigint]
divmod(a: num, b: num) -> tuple[float, float]
clamp(x: int, lo: int, hi: int) -> int
clamp(x: float, lo: float, hi: float) -> float
tuple(items: iter[T]) -> tuple[T, ...]
tuple(items: dict[K, V]) -> tuple[K, ...]
tuple(a: T, b: T, *rest: T) -> tuple[T, ...]
sorted(items: iter[T]) -> list[T]
sorted(items: iter[T], reverse: bool = false) -> list[T]
reversed(items: iter[T]) -> list[T]
enumerate(items: iter[T]) -> list[tuple[int, T]]
enumerate(items: iter[T], start: int) -> list[tuple[int, T]]
any(items: iter[T]) -> bool
all(items: iter[T]) -> bool
zip(a: iter[A], b: iter[B]) -> list[tuple[A, B]]
zip(a: iter[A], b: iter[B], c: iter[C]) -> list[tuple[A, B, C]]
swap(a: T, b: T) -> None
```

### atomic[T]

```
atomic[T].load() -> T
atomic[T].store(value: T) -> None
atomic[T].exchange(value: T) -> T
atomic[T].compare_exchange(expected: T, desired: T) -> bool
atomic[T].add(value: T) -> T
atomic[T].sub(value: T) -> T
atomic[T].wrapping_add(other: T) -> T
atomic[T].wrapping_sub(other: T) -> T
atomic[T].fetch_add(value: T) -> T
atomic[T].fetch_sub(value: T) -> T
```

### bigint

```
bigint.round() -> bigint
bigint.digit_sum() -> int
bigint.digits() -> list[int]
bigint.is_even() -> bool
bigint.is_odd() -> bool
```

### bytes

```
bytes.append(value: uint8) -> self
bytes.extend(items: bytes) -> self
bytes.extend(items: iter[uint8]) -> self
bytes.insert(index: int, value: uint8) -> self
bytes.remove(value: uint8) -> self
bytes.pop() -> uint8
bytes.pop(index: int) -> uint8
bytes.clear() -> self
bytes.reverse() -> self
bytes.reverse(mutate: bool = true) -> self
bytes.sort() -> self
bytes.sort(reverse: bool = false) -> self
bytes.sort(reverse: bool = false, mutate: bool = true) -> self
bytes.find(value: uint8) -> int
bytes.find(value: bytes) -> int
bytes.index(value: uint8) -> int
bytes.index(value: bytes) -> int
bytes.count(value: uint8) -> int
bytes.count(value: bytes) -> int
bytes.hex() -> str
bytes.to_str() -> str
bytes.decode() -> str
```

### channel

```
channel.close() -> None
channel.is_closed() -> bool
channel.len() -> int
channel.capacity() -> int
```

### channel[T]

```
channel[T].send(value: T, timeout: num?) -> None
channel[T].recv(timeout: num?) -> T
channel[T].try_send(value: T) -> bool
channel[T].try_recv() -> T
```

### dict[K, V]

```
dict[K, V].select(fn: function[(K) -> bool]) -> dict[K, V]
dict[K, V].reject(fn: function[(K) -> bool]) -> dict[K, V]
dict[K, V].partition(fn: function[(K) -> bool]) -> list[dict[K, V]]
dict[K, V].map(fn: function[(K) -> U]) -> list[U]
dict[K, V].find(fn: function[(K) -> bool]) -> K | None
dict[K, V].All_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].Any_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].None_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].One_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].get(key: K) -> V | None
dict[K, V].get(key: K, default: V) -> V
dict[K, V].get_default(key: K, default: V) -> V
dict[K, V].clear() -> self
dict[K, V].update(other: dict[K, V]) -> self
dict[K, V].pop(key: K) -> V
dict[K, V].pop() -> V
dict[K, V].merge(other: dict[K, V]) -> self
dict[K, V].get_or_insert(key: K, default: V) -> V
dict[K, V].keys() -> list[K]
dict[K, V].values() -> list[V]
dict[K, V].items() -> list[tuple[K, V]]
dict[K, V].copy() -> self
dict[K, V].count(fn: function[(K, V) -> bool]) -> int
dict[K, V].all(fn: function[(K, V) -> bool]) -> bool
dict[K, V].any(fn: function[(K, V) -> bool]) -> bool
dict[K, V].filter_keys(fn: function[(K) -> bool]) -> dict[K, V]
dict[K, V].filter_values(fn: function[(V) -> bool]) -> dict[K, V]
dict[K, V].find_key(value: V) -> K | None
dict[K, V].has_key(key: K) -> bool
dict[K, V].has_value(value: V) -> bool
dict[K, V].invert() -> dict[V, K]
dict[K, V].is_empty() -> bool
dict[K, V].key_of_max() -> K
dict[K, V].key_of_min() -> K
dict[K, V].map_keys(fn: function[(K) -> U]) -> dict[U, V]
dict[K, V].map_values(fn: function[(V) -> U]) -> dict[K, U]
dict[K, V].merge_with(other: dict[K, V], fn: function[(V, V) -> V]) -> self
dict[K, V].sorted_by_value() -> list[tuple[K, V]]
dict[K, V].sorted_by_value(reverse: bool = false) -> list[tuple[K, V]]
dict[K, V].sorted_keys() -> list[K]
dict[K, V].sorted_keys(reverse: bool = false) -> list[K]
dict[K, V].to_list() -> list[tuple[K, V]]
```

### file

```
file.is_open() -> bool
file.write(data: any) -> None
file.write(data: any, replace: bool) -> None
file.clear() -> None
file.read() -> str
file.read_lines() -> list[str]
file.read_lines(keep_ends: bool = false) -> list[str]
file.close() -> None
file.size() -> int
file.seek(offset: int) -> int
file.seek(offset: int, whence: int) -> int
file.tell() -> int
file.rewind() -> None
file.eof() -> bool
file.flush() -> None
file.read_line() -> str | None
file.read_line(keep_end: bool = false) -> str | None
file.read_bytes() -> bytes
file.read_bytes(n: int) -> bytes
file.read_raw() -> str
file.read_raw(n: int) -> str
file.write_bytes(data: str) -> int
file.write_bytes(data: list[int]) -> int
file.write_bytes(data: bytes) -> int
file.truncate() -> None
file.truncate(size: int) -> None
file.is_binary() -> bool
file.flags() -> int
file.path() -> path
file.permissions() -> permission
file.set_permissions(*flags: int | permission) -> None
file.add_permissions(*flags: int | permission) -> None
file.remove_permissions(*flags: int | permission) -> None
file.owner_id() -> int
file.group_id() -> int
file.set_owner(user: int) -> None
file.set_owner(user: int, group: int) -> None
file.modified_time() -> float
file.set_modified_time(time: num) -> None
file.copy_to(dest: str | path) -> path
file.copy_to(dest: str | path, overwrite: bool = false) -> path
file.move_to(dest: str | path) -> path
file.remove() -> None
```

### fixed

```
fixed.wrapping_add(other: self) -> self
fixed.checked_add(other: self) -> self | None
fixed.saturating_add(other: self) -> self
fixed.overflowing_add(other: self) -> tuple[self, bool]
fixed.wrapping_sub(other: self) -> self
fixed.checked_sub(other: self) -> self | None
fixed.saturating_sub(other: self) -> self
fixed.overflowing_sub(other: self) -> tuple[self, bool]
fixed.wrapping_mul(other: self) -> self
fixed.checked_mul(other: self) -> self | None
fixed.saturating_mul(other: self) -> self
fixed.overflowing_mul(other: self) -> tuple[self, bool]
fixed.wrapping_neg() -> self
fixed.checked_neg() -> self | None
fixed.saturating_neg() -> self
fixed.overflowing_neg() -> tuple[self, bool]
fixed.wrapping_shl(bits: any) -> self
fixed.checked_shl(bits: any) -> self | None
fixed.overflowing_shl(bits: any) -> tuple[self, bool]
fixed.abs() -> self
fixed.to_string() -> str
```

### float

```
float.round() -> int
float.round(digits: int) -> float
float.base(base: int) -> str
float.pow(exp: num) -> float
```

### instream

```
instream.read_line() -> str
instream.read() -> str
instream.lines() -> list[str]
```

### int

```
int.bit_count() -> int
int.bit_length() -> int
int.round() -> int
int.round(digits: int) -> int
int.digit_sum() -> int
int.digits() -> list[int]
int.base(base: int) -> str
int.divmod(other: int) -> tuple[int, int]
int.factorial() -> int
int.gcd(other: int) -> int
int.lcm(other: int) -> int
int.is_even() -> bool
int.is_odd() -> bool
int.is_prime() -> bool
int.pow(exp: int) -> int
int.times(fn: function[(int) -> None]) -> int
int.to_base(base: int) -> str
int.to_binary() -> str
int.to_hex() -> str
int.to_octal() -> str
```

### list[T]

```
list[T].get(index: int) -> T | None
list[T].get(index: int, default: T) -> T
list[T].scan(fn: function[(U, T) -> U], init: U) -> list[U]
list[T].chunk(size: int) -> list[list[T]]
list[T].partition(fn: function[(T) -> bool]) -> list[list[T]]
list[T].enumerate() -> list[tuple[int, T]]
list[T].enumerate(start: int) -> list[tuple[int, T]]
list[T].pairs() -> list[tuple[T, T]]
list[T].windows(size: int) -> list[list[T]]
list[T].sample(n: int) -> list[T]
list[T].cumsum() -> list[T]
list[T].diff() -> list[T]
list[T].zip(other: iter[U]) -> list[tuple[T, U]]
list[T].flatten() -> list[T]
list[T].sorted_by(fn: function[(T) -> U]) -> list[T]
list[T].reversed() -> list[T]
list[T].map(fn: function[(T) -> U]) -> list[U]
list[T].flat_map(fn: function[(T) -> list[U]]) -> list[U]
list[T].select(fn: function[(T) -> bool]) -> list[T]
list[T].reject(fn: function[(T) -> bool]) -> list[T]
list[T].filter(fn: function[(T) -> bool]) -> list[T]
list[T].take(n: int) -> list[T]
list[T].drop(n: int) -> list[T]
list[T].take_while(fn: function[(T) -> bool]) -> list[T]
list[T].drop_while(fn: function[(T) -> bool]) -> list[T]
list[T].compact() -> self
list[T].insert(index: int, value: T) -> self
list[T].remove(value: T) -> self
list[T].clear() -> self
list[T].extend(items: cont[T]) -> self
list[T].extend(items: vector[T]) -> self
list[T].shuffle() -> self
list[T].rotate(n: int) -> self
list[T].unique() -> self
list[T].fill(value: T) -> self
list[T].reverse() -> self
list[T].reverse(mutate: bool = true) -> self
list[T].reverse(mutate: bool = true, fn: function[(T) -> U]) -> list[U]
list[T].append(value: T) -> self
list[T].sort() -> self
list[T].sort(reverse: bool = false) -> self
list[T].sort(reverse: bool = false, mutate: bool = true) -> self
list[T].sort(reverse: bool = false, mutate: bool = true, fn: function[(T, T) -> bool]) -> self
list[T].sort_by(fn: function[(T) -> U]) -> self
list[T].dedup() -> self
list[T].insert_sorted(value: T) -> self
list[T].interleave(items: iter[T]) -> self
list[T].intersperse(value: T) -> self
list[T].remove_all(value: T) -> self
list[T].remove_if(fn: function[(T) -> bool]) -> self
list[T].repeat(times: int) -> self
list[T].retain(fn: function[(T) -> bool]) -> self
list[T].swap(i: int, j: int) -> self
list[T].resize(size: int) -> self
list[T].reserve(size: int) -> self
list[T].pop() -> T
list[T].pop(index: int) -> T
list[T].MaxHeapify() -> self
list[T].MinHeapify() -> self
list[T].MaxHeapPop() -> T
list[T].MinHeapPop() -> T
list[T].MaxHeapPush(value: T) -> self
list[T].MinHeapPush(value: T) -> self
```

### list[list[U]]

```
list[list[U]].flatten() -> list[U]
```

### mutex[T]

```
mutex[T].lock() -> T
mutex[T].try_lock() -> T | None
```

### num

```
num.abs() -> self
num.ceil() -> int
num.floor() -> int
num.trunc() -> int
num.clamp(lo: self, hi: self) -> self
num.degrees() -> float
num.radians() -> float
num.is_between(lo: num, hi: num) -> bool
num.is_integer() -> bool
num.is_inf() -> bool
num.is_nan() -> bool
num.lerp(a: num, b: num) -> float
num.percent_of(total: num) -> float
num.sign() -> int
num.sqrt() -> float
num.to_string() -> str
num.to_string(base: int) -> str
```

### outstream

```
outstream.write(text: str) -> None
outstream.write_line(text: str) -> None
outstream.write_line() -> None
outstream.flush() -> None
```

### path

```
path.text() -> str
path.parent() -> path
path.name() -> str
path.stem() -> str
path.extension() -> str
path.is_absolute() -> bool
path.parts() -> list[str]
path.join(*parts: str | path) -> path
path.absolute() -> path
path.normalize() -> path
path.canonical() -> path
path.relative(base: str | path) -> path
path.with_name(name: str | path) -> path
path.with_extension(ext: str | path) -> path
path.exists() -> bool
path.is_file() -> bool
path.is_dir() -> bool
path.is_symlink() -> bool
path.list() -> list[path]
path.make_dir() -> None
path.open(*flags: int) -> file
path.safe_open() -> file | None
path.safe_open(default: T, *flags: int) -> file | T
path.size() -> int
path.permissions() -> permission
path.set_permissions(*flags: int | permission) -> None
path.add_permissions(*flags: int | permission) -> None
path.remove_permissions(*flags: int | permission) -> None
path.owner_id() -> int
path.group_id() -> int
path.set_owner(user: int) -> None
path.set_owner(user: int, group: int) -> None
path.modified_time() -> float
path.set_modified_time(time: num) -> None
path.copy_to(dest: str | path) -> path
path.copy_to(dest: str | path, overwrite: bool = false) -> path
path.move_to(dest: str | path) -> path
path.remove() -> None
```

### permission

```
permission.owner_can_read() -> bool
permission.owner_can_write() -> bool
permission.owner_can_exec() -> bool
permission.group_can_read() -> bool
permission.group_can_write() -> bool
permission.group_can_exec() -> bool
permission.others_can_read() -> bool
permission.others_can_write() -> bool
permission.others_can_exec() -> bool
permission.has(*flags: int | permission) -> bool
permission.add(*flags: int | permission) -> permission
permission.remove(*flags: int | permission) -> permission
permission.to_int() -> int
permission.to_octal() -> str
permission.to_string() -> str
```

### range

```
range.min() -> int | float
range.max() -> int | float
range.step() -> int | float
range.reverse() -> range
range.reverse(mutate: bool = true) -> range
```

### rwlock[T]

```
rwlock[T].read() -> T
rwlock[T].write() -> T
rwlock[T].try_read() -> T | None
rwlock[T].try_write() -> T | None
```

### selecth

```
selecth.recv(channel: any) -> None
selecth.send(channel: any, value: any) -> None
selecth.wait() -> int
selecth.value(*indices: int) -> any
```

### seq[T]

```
seq[T].count(value: T) -> int
seq[T].index(value: T) -> int
seq[T].sum() -> T
seq[T].min() -> T
seq[T].max() -> T
seq[T].average() -> float
seq[T].median() -> T | float
seq[T].mode() -> T
seq[T].stddev() -> float
seq[T].variance() -> float
seq[T].product() -> T
seq[T].minmax() -> tuple[T, T]
seq[T].sorted() -> self
seq[T].sorted(reverse: bool = false) -> self
seq[T].join() -> str
seq[T].join(sep: str) -> str
seq[T].first() -> T
seq[T].last() -> T
seq[T].is_empty() -> bool
seq[T].is_sorted() -> bool
seq[T].contains(value: T) -> bool
seq[T].contains_all(items: iter[T]) -> bool
seq[T].contains_any(items: iter[T]) -> bool
seq[T].starts_with(prefix: iter[T]) -> bool
seq[T].ends_with(suffix: iter[T]) -> bool
seq[T].all() -> bool
seq[T].any() -> bool
seq[T].none() -> bool
seq[T].all(fn: function[(T) -> bool]) -> bool
seq[T].any(fn: function[(T) -> bool]) -> bool
seq[T].none(fn: function[(T) -> bool]) -> bool
seq[T].All_Of(fn: function[(T) -> bool]) -> bool
seq[T].Any_Of(fn: function[(T) -> bool]) -> bool
seq[T].None_Of(fn: function[(T) -> bool]) -> bool
seq[T].One_Of(fn: function[(T) -> bool]) -> bool
seq[T].binary_search(value: T) -> int
seq[T].find(fn: function[(T) -> bool]) -> T | None
seq[T].find_index(fn: function[(T) -> bool]) -> int
seq[T].find_last(fn: function[(T) -> bool]) -> T | None
seq[T].index_of_all(value: T) -> list[int]
seq[T].max_by(fn: function[(T) -> U]) -> T
seq[T].min_by(fn: function[(T) -> U]) -> T
seq[T].sum_by(fn: function[(T) -> U]) -> U
seq[T].count_by(fn: function[(T) -> U]) -> dict[U, int]
seq[T].group_by(fn: function[(T) -> U]) -> dict[U, list[T]]
seq[T].fold(init: U, fn: function[(U, T) -> U]) -> U
seq[T].reduce(fn: function[(T, T) -> T]) -> T
seq[T].reduce(fn: function[(U, T) -> U], init: U) -> U
seq[T].each(fn: function[(T) -> None]) -> self
seq[T].to_list() -> list[T]
seq[T].to_set() -> set[T]
seq[T].copy() -> self
```

### seq[list[U]]

```
seq[list[U]].transpose() -> list[list[U]]
```

### seq[tuple[K, V]]

```
seq[tuple[K, V]].to_dict() -> dict[K, V]
```

### serial

```
serial.read(n: int) -> str
serial.write(text: str) -> int
serial.close() -> None
```

### set[T]

```
set[T].select(fn: function[(T) -> bool]) -> set[T]
set[T].reject(fn: function[(T) -> bool]) -> set[T]
set[T].map(fn: function[(T) -> U]) -> set[U]
set[T].partition(fn: function[(T) -> bool]) -> list[set[T]]
set[T].find(fn: function[(T) -> bool]) -> T | None
set[T].All_Of(fn: function[(T) -> bool]) -> bool
set[T].Any_Of(fn: function[(T) -> bool]) -> bool
set[T].None_Of(fn: function[(T) -> bool]) -> bool
set[T].One_Of(fn: function[(T) -> bool]) -> bool
set[T].add(value: T) -> self
set[T].remove(value: T) -> self
set[T].discard(value: T) -> self
set[T].pop() -> T
set[T].clear() -> self
set[T].add_all(items: iter[T]) -> self
set[T].remove_all(items: iter[T]) -> self
set[T].union(other: set[T]) -> set[T]
set[T].intersection(other: set[T]) -> set[T]
set[T].difference(other: set[T]) -> set[T]
set[T].symmetric_difference(other: set[T]) -> set[T]
set[T].issubset(other: set[T]) -> bool
set[T].issuperset(other: set[T]) -> bool
set[T].isdisjoint(other: set[T]) -> bool
set[T].is_subset(other: set[T]) -> bool
set[T].is_superset(other: set[T]) -> bool
set[T].is_disjoint(other: set[T]) -> bool
set[T].join(sep: str) -> str
set[T].all() -> bool
set[T].any() -> bool
set[T].copy() -> self
set[T].filter(fn: function[(T) -> bool]) -> set[T]
set[T].is_empty() -> bool
set[T].max() -> T
set[T].min() -> T
set[T].sum() -> T
set[T].to_list() -> list[T]
```

### str

```
str.capitalize(mutate: bool? = true) -> str
str.casefold(mutate: bool? = true) -> str
str.lower(mutate: bool? = true) -> str
str.upper(mutate: bool? = true) -> str
str.swapcase() -> str
str.title() -> str
str.reverse(mutate: bool? = true) -> str
str.sort(reverse: bool? = false, mutate: bool? = true) -> str
str.camel_case() -> str
str.snake_case() -> str
str.kebab_case() -> str
str.slug() -> str
str.squeeze() -> str
str.dedent() -> str
str.escape() -> str
str.unescape() -> str
str.trim(chars: str? = " \t\n\r\v\f") -> str
str.trim_left(chars: str? = " \t\n\r\v\f") -> str
str.trim_right(chars: str? = " \t\n\r\v\f") -> str
str.strip(chars: str? = " \t\n\r\v\f", mutate: bool? = true) -> str
str.lstrip(chars: str? = " \t\n\r\v\f", mutate: bool? = true) -> str
str.rstrip(chars: str? = " \t\n\r\v\f", mutate: bool? = true) -> str
str.center(width: int, fill: str? = " ", mutate: bool? = true) -> str
str.ljust(width: int, fill: str? = " ", mutate: bool? = true) -> str
str.rjust(width: int, fill: str? = " ", mutate: bool? = true) -> str
str.pad_left(width: int, fill: str? = " ") -> str
str.pad_right(width: int, fill: str? = " ") -> str
str.zfill(width: int) -> str
str.replace(old: str, new: str) -> str
str.replace_first(old: str, new: str) -> str
str.replace_last(old: str, new: str) -> str
str.remove(sub: str) -> str
str.remove_prefix(prefix: str) -> str
str.remove_suffix(suffix: str) -> str
str.insert(index: int, text: str) -> str
str.append(text: str) -> str
str.indent(width: int) -> str
str.indent(width: int, fill: str = " ") -> str
str.wrap(width: int) -> str
str.truncate(width: int) -> str
str.truncate(width: int, ellipsis: str) -> str
str.ascii() -> int
str.repeat(times: int) -> str
str.reserve(size: int) -> str
str.resize(size: int) -> str
str.uppered() -> str
str.lowered() -> str
str.capitalized() -> str
str.casefolded() -> str
str.swapcased() -> str
str.titled() -> str
str.reversed() -> str
str.sorted() -> str
str.sorted(reverse: bool = false) -> str
str.stripped(chars: str? = " \t\n\r\v\f") -> str
str.lstripped(chars: str? = " \t\n\r\v\f") -> str
str.rstripped(chars: str? = " \t\n\r\v\f") -> str
str.trimmed(chars: str? = " \t\n\r\v\f") -> str
str.trimmed_left(chars: str? = " \t\n\r\v\f") -> str
str.trimmed_right(chars: str? = " \t\n\r\v\f") -> str
str.centered(width: int, fill: str? = " ") -> str
str.ljusted(width: int, fill: str? = " ") -> str
str.rjusted(width: int, fill: str? = " ") -> str
str.padded_left(width: int, fill: str? = " ") -> str
str.padded_right(width: int, fill: str? = " ") -> str
str.zfilled(width: int) -> str
str.replaced(old: str, new: str) -> str
str.replaced_first(old: str, new: str) -> str
str.replaced_last(old: str, new: str) -> str
str.removed(sub: str) -> str
str.removed_prefix(prefix: str) -> str
str.removed_suffix(suffix: str) -> str
str.inserted(index: int, text: str) -> str
str.appended(text: str) -> str
str.indented(width: int) -> str
str.indented(width: int, fill: str = " ") -> str
str.dedented() -> str
str.wrapped(width: int) -> str
str.truncated(width: int) -> str
str.truncated(width: int, ellipsis: str) -> str
str.repeated(times: int) -> str
str.squeezed() -> str
str.snake_cased() -> str
str.kebab_cased() -> str
str.camel_cased() -> str
str.slugged() -> str
str.escaped() -> str
str.unescaped() -> str
str.resized(size: int) -> str
str.count(sub: str) -> int
str.count(sub: str, start: int, end: int) -> int
str.index(sub: str) -> int
str.find(sub: str) -> int
str.find(sub: str, start: int) -> int
str.rfind(sub: str) -> int
str.endswith(suffix: str) -> bool
str.startswith(prefix: str) -> bool
str.starts_with(prefix: str) -> bool
str.ends_with(suffix: str) -> bool
str.contains(sub: str) -> bool
str.isalnum() -> bool
str.isalpha() -> bool
str.isdecimal() -> bool
str.islower() -> bool
str.isupper() -> bool
str.isdigit() -> bool
str.isnumeric() -> bool
str.isspace() -> bool
str.is_alnum() -> bool
str.is_alpha() -> bool
str.is_digit() -> bool
str.is_lower() -> bool
str.is_numeric() -> bool
str.is_palindrome() -> bool
str.is_space() -> bool
str.is_upper() -> bool
str.chars() -> list[str]
str.chars(start: int) -> list[str]
str.chars(start: int, end: int) -> list[str]
str.split() -> list[str]
str.split(sep: str) -> list[str]
str.words() -> list[str]
str.lines() -> list[str]
str.bytes() -> list[int]
str.char_codes() -> list[int]
str.partition(sep: str) -> tuple[str, str, str]
str.rpartition(sep: str) -> tuple[str, str, str]
str.split_at(index: int) -> tuple[str, str]
str.after(sub: str) -> str | None
str.before(sub: str) -> str | None
str.between(start: str, end: str) -> str | None
str.common_prefix(other: str) -> str
str.levenshtein(other: str) -> int
str.to_int() -> int
str.to_int(base: int) -> int
str.to_float() -> float
str.All_Of(fn: function[(str) -> bool]) -> bool
str.Any_Of(fn: function[(str) -> bool]) -> bool
str.None_Of(fn: function[(str) -> bool]) -> bool
str.One_Of(fn: function[(str) -> bool]) -> bool
str.select(fn: function[(str) -> bool]) -> str
str.reject(fn: function[(str) -> bool]) -> str
str.map(fn: function[(str) -> str]) -> str
str.map(fn: function[(str) -> U]) -> list[U]
str.find(sub: function[(str) -> bool]) -> str | None
str.partition(sep: function[(str) -> bool]) -> list[str]
```

### task

```
task.done() -> bool
task.cancel() -> None
task.cancelled() -> bool
task.cancel_after(seconds: num | None) -> None
task.timed_out() -> bool
```

### task[U]

```
task[U].join() -> U
```

### thread

```
thread.done() -> bool
thread.cancel() -> None
thread.cancelled() -> bool
thread.cancel_after(seconds: num | None) -> None
thread.timed_out() -> bool
```

### thread[U]

```
thread[U].join() -> U
```

### tuple[T, ...]

```
tuple[T, ...].take(n: int) -> tuple[T, ...]
tuple[T, ...].drop(n: int) -> tuple[T, ...]
tuple[T, ...].sample(n: int) -> tuple[T, ...]
tuple[T, ...].reversed() -> tuple[T, ...]
tuple[T, ...].reverse() -> tuple[T, ...]
tuple[T, ...].map(fn: function[(T) -> U]) -> tuple[U, ...]
tuple[T, ...].select(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].reject(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].filter(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].take_while(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].drop_while(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].sorted_by(fn: function[(T) -> U]) -> tuple[T, ...]
tuple[T, ...].cumsum() -> tuple[T, ...]
tuple[T, ...].diff() -> tuple[T, ...]
tuple[T, ...].scan(fn: function[(U, T) -> U], init: U) -> tuple[U, ...]
tuple[T, ...].flat_map(fn: function[(T) -> list[U]]) -> tuple[U, ...]
tuple[T, ...].windows(size: int) -> tuple[tuple[T, ...], ...]
tuple[T, ...].pairs() -> tuple[tuple[T, T], ...]
tuple[T, ...].enumerate() -> tuple[tuple[int, T], ...]
tuple[T, ...].enumerate(start: int) -> tuple[tuple[int, T], ...]
tuple[T, ...].zip(other: iter[U]) -> tuple[tuple[T, U], ...]
tuple[T, ...].partition(fn: function[(T) -> bool]) -> list[tuple[T, ...]]
```

### vector[T]

```
vector[T].dimension() -> int
vector[T].magnitude() -> float
vector[T].unitVec() -> vector[float]
vector[T].vector_reversal() -> self
vector[T].expand(n: int) -> self
vector[T].shrink(n: int) -> self
vector[T].dot(other: vector[U]) -> float
vector[T].cross(other: vector[U]) -> float | vector[float]
vector[T].projectOnto(other: vector[U]) -> vector[float]
vector[T].All_Of(fn: function[(T) -> bool]) -> bool
vector[T].Any_Of(fn: function[(T) -> bool]) -> bool
vector[T].None_Of(fn: function[(T) -> bool]) -> bool
vector[T].One_Of(fn: function[(T) -> bool]) -> bool
vector[T].find(fn: function[(T) -> bool]) -> T | None
vector[T].select(fn: function[(T) -> bool]) -> vector[T]
vector[T].reject(fn: function[(T) -> bool]) -> vector[T]
vector[T].partition(fn: function[(T) -> bool]) -> list[vector[T]]
vector[T].map(fn: function[(T) -> int]) -> vector[int]
vector[T].map(fn: function[(T) -> float]) -> vector[float]
vector[T].map(fn: function[(T) -> U]) -> list[U]
```

### vector[int]

```
vector[int].dot(other: vector[int]) -> int
vector[int].cross(other: vector[int]) -> float | vector[int]
```

### @Collections

```
@Collections.counter(items: list[T]) -> dict[T, int]
@Collections.most_common(counts: dict[T, int], n: int?) -> list[tuple[T, int]]
@Collections.bisect_left(items: list[T], value: T) -> int
@Collections.bisect_right(items: list[T], value: T) -> int
```

### @Csv

```
@Csv.parse(text: str, separator: str? = ",") -> list[list[str]]
@Csv.stringify(rows: list[list[str]], separator: str? = ",") -> str
```

### @Encoding

```
@Encoding.base64_encode(text: str, url_safe: bool? = false) -> str
@Encoding.base64_decode(text: str) -> str
@Encoding.hex_encode(text: str) -> str
@Encoding.hex_decode(text: str) -> str
@Encoding.url_encode(text: str) -> str
@Encoding.url_decode(text: str) -> str
```

### @Events

```
@Events.key_down(code: int) -> None
@Events.key_up(code: int) -> None
@Events.key_press(code: int) -> None
@Events.mouse_move(x: int, y: int) -> None
@Events.mouse_down(button: int) -> None
@Events.mouse_up(button: int) -> None
@Events.mouse_click(button: int) -> None
@Events.mouse_click_every(button: int, interval: int, escape_key: int) -> None
```

### @Ffi

```
@Ffi.alloc(size: int) -> ptr
@Ffi.free(ptr: ptr) -> None
@Ffi.offset(ptr: ptr, n: int) -> ptr
@Ffi.sizeof(type: str) -> uint64
@Ffi.read_bytes(ptr: ptr, n: int) -> bytes
@Ffi.write_bytes(ptr: ptr, offset: int, data: bytes) -> None
@Ffi.cstr(ptr: ptr) -> str
@Ffi.errno() -> int32
@Ffi.strerror(code: int) -> str
@Ffi.read_int8(ptr: ptr, offset: int) -> int8
@Ffi.write_int8(ptr: ptr, offset: int, value: int8) -> None
@Ffi.read_int16(ptr: ptr, offset: int) -> int16
@Ffi.write_int16(ptr: ptr, offset: int, value: int16) -> None
@Ffi.read_int32(ptr: ptr, offset: int) -> int32
@Ffi.write_int32(ptr: ptr, offset: int, value: int32) -> None
@Ffi.read_int64(ptr: ptr, offset: int) -> int64
@Ffi.write_int64(ptr: ptr, offset: int, value: int64) -> None
@Ffi.read_uint8(ptr: ptr, offset: int) -> uint8
@Ffi.write_uint8(ptr: ptr, offset: int, value: uint8) -> None
@Ffi.read_uint16(ptr: ptr, offset: int) -> uint16
@Ffi.write_uint16(ptr: ptr, offset: int, value: uint16) -> None
@Ffi.read_uint32(ptr: ptr, offset: int) -> uint32
@Ffi.write_uint32(ptr: ptr, offset: int, value: uint32) -> None
@Ffi.read_uint64(ptr: ptr, offset: int) -> uint64
@Ffi.write_uint64(ptr: ptr, offset: int, value: uint64) -> None
@Ffi.read_float32(ptr: ptr, offset: int) -> float32
@Ffi.write_float32(ptr: ptr, offset: int, value: float32) -> None
@Ffi.read_float64(ptr: ptr, offset: int) -> float64
@Ffi.write_float64(ptr: ptr, offset: int, value: float64) -> None
@Ffi.read_ptr(ptr: ptr, offset: int) -> ptr
@Ffi.write_ptr(ptr: ptr, offset: int, value: ptr) -> None
```

### @FileStream

```
@FileStream.open(path: str | path, *flags: int) -> file
@FileStream.safe_open(path: str | path) -> file | None
@FileStream.safe_open(path: str | path, default: T, *flags: int) -> file | T
@FileStream.Path(*parts: str | path) -> path
@FileStream.Permission() -> permission
@FileStream.Permission(bits: int) -> permission
```

### @FileStream.Direction

```
@FileStream.Direction.name(value: int) -> str
```

### @FileStream.Mode

```
@FileStream.Mode.name(value: int) -> str
```

### @FileStream.PathOption

```
@FileStream.PathOption.name(value: int) -> str
```

### @FileStream.Whence

```
@FileStream.Whence.name(value: int) -> str
```

### @Hash

```
@Hash.sha256(text: str | bytes) -> str
@Hash.sha1(text: str | bytes) -> str
@Hash.md5(text: str | bytes) -> str
@Hash.fast(text: str | bytes) -> int
@Hash.crc32(text: str | bytes) -> int
@Hash.sha256_file(path: str) -> str
@Hash.md5_file(path: str) -> str
```

### @Itertools

```
@Itertools.chain(lists: list[list[T]]) -> list[T]
@Itertools.product(a: list[T], b: list[U]) -> list[tuple[T, U]]
@Itertools.zip_longest(a: list[T], b: list[T], fill: T = " ") -> list[tuple[T, T]]
@Itertools.combinations(items: list[T], k: int) -> list[list[T]]
@Itertools.permutations(items: list[T], k: int?) -> list[list[T]]
@Itertools.windows(items: list[T], n: int) -> list[list[T]]
@Itertools.group_runs(items: list[T]) -> list[list[T]]
```

### @Json

```
@Json.parse(text: str) -> json
@Json.stringify(data: json, indent: int?) -> str
```

### @Math

```
@Math.Abs(x: int) -> int
@Math.Abs(x: float) -> float
@Math.Abs(x: bigint) -> bigint
@Math.Floor(x: num) -> int
@Math.Ceil(x: num) -> int
@Math.Trunc(x: num) -> int
@Math.Sqrt(x: num) -> float
@Math.Cbrt(x: num) -> float
@Math.Sgn(x: num) -> int
@Math.Sign(x: num) -> int
@Math.RadToDeg(x: num) -> float
@Math.DegToRad(x: num) -> float
@Math.MapRange(x: num, in_lo: num, in_hi: num, out_lo: num, out_hi: num) -> float
@Math.Sin(x: num) -> float
@Math.Cos(x: num) -> float
@Math.Tan(x: num) -> float
@Math.Sinh(x: num) -> float
@Math.Cosh(x: num) -> float
@Math.Tanh(x: num) -> float
@Math.Arcsin(x: num) -> float
@Math.Arccos(x: num) -> float
@Math.Arctan(x: num) -> float
@Math.Atan2(y: num, x: num) -> float
@Math.Log(x: num) -> float
@Math.Log2(x: num) -> float
@Math.Log10(x: num) -> float
@Math.Exp(x: num) -> float
@Math.Hypot(a: num, b: num) -> float
@Math.Lerp(a: num, b: num, t: num) -> float
@Math.Isqrt(n: int) -> int
@Math.Gcd(a: int, b: int) -> int
@Math.Gcd(a: bigint, b: bigint) -> bigint
@Math.Lcm(a: int, b: int) -> int
@Math.Lcm(a: bigint, b: bigint) -> bigint
@Math.Factorial(n: int) -> int
@Math.IsPrime(n: int) -> bool
@Math.Fib(n: int) -> int
@Math.Comb(n: int, k: int) -> int
@Math.Perm(n: int, k: int) -> int
@Math.Clamp(x: int, lo: int, hi: int) -> int
@Math.Clamp(x: float, lo: float, hi: float) -> float
@Math.Mean(items: iter[num]) -> float
@Math.Median(items: iter[num]) -> float
@Math.Variance(items: iter[num]) -> float
@Math.StdDev(items: iter[num]) -> float
@Math.Product(items: iter[int]) -> int
@Math.Product(items: iter[float]) -> float
@Math.ConvertToBase(text: str, from_base: int, to_base: int) -> str
@Math.Arcsinh(x: num) -> float
@Math.Arccosh(x: num) -> float
@Math.Arctanh(x: num) -> float
@Math.RoundToPower(x: int, power: num) -> int | float
@Math.RoundToPower(x: float, power: num) -> float
```

### @Os

```
@Os.Exists(path: str, name: str) -> bool
@Os.Exists(path: str) -> bool
@Os.IsDir(path: str) -> bool
@Os.IsFile(path: str) -> bool
@Os.FileSize(path: str) -> int
@Os.Cwd() -> str
@Os.ListNames(path: str) -> list[str]
@Os.Walk(path: str) -> list[str]
@Os.Glob(pattern: str) -> list[str]
@Os.MTime(path: str) -> float
@Os.Make(path: str, name: str) -> None
@Os.Remove(path: str, missing_ok: bool? = false) -> None
@Os.MkDir(path: str) -> None
@Os.RmDir(path: str, recursive: bool? = false) -> None
@Os.Cd(path: str) -> None
@Os.Rename(src: str, dst: str) -> None
@Os.Env(name: str) -> str | None
@Os.SetEnv(name: str, value: str) -> None
@Os.Copy(src: str, dst: str) -> None
@Os.Direct(command: str, file: str) -> int
@Os.Console(command: str) -> int
@Os.Exec(command: str) -> str
@Os.Run(command: str) -> tuple[str, str, int]
```

### @Process

```
@Process.run(args: list[str], input: str? = "", cwd: str? = "", timeout: num? = 0.0, env: list[str]?) -> tuple[str, str, int]
@Process.which(name: str) -> str | None
@Process.spawn(args: list[str], cwd: str? = "", env: list[str]?) -> int
@Process.pid(handle: int) -> int
@Process.poll(handle: int) -> int | None
@Process.wait(handle: int, timeout: num? = 0.0) -> int
@Process.kill(handle: int, signal: int? = 15) -> None
@Process.write(handle: int, text: str) -> None
@Process.close_stdin(handle: int) -> None
@Process.read(handle: int, stream: int, block: bool? = false) -> str
@Process.stream_open(handle: int, stream: int) -> bool
@Process.free(handle: int, grace: float? = 0.5) -> None
```

### @Random

```
@Random.RandFloat() -> float
@Random.RandChoice(items: cont[T]) -> T
@Random.RandChoice(items: str) -> str
@Random.Sample(items: set[T], k: int) -> set[T]
@Random.Sample(items: str, k: int) -> str
@Random.Sample(items: tuple[T, ...], k: int) -> tuple[T, ...]
@Random.Sample(items: list[T], k: int) -> list[T]
@Random.Sample(items: set[T], k: int) -> set[T]
@Random.Sample(items: tuple[T, ...], k: int) -> tuple[T, ...]
@Random.Sample(items: cont[T], k: int) -> list[T]
@Random.Sample(items: str, k: int) -> str
@Random.Seed(seed: int) -> None
@Random.Shuffle(items: list[T]) -> list[T]
@Random.Shuffle(items: str) -> str
@Random.Shuffle(items: tuple[T, ...]) -> tuple[T, ...]
```

### @Regex

```
@Regex.match(pattern: str, subject: str | file) -> bool
@Regex.search(pattern: str, subject: str | file) -> list[str]
@Regex.find_all(pattern: str, subject: str | file) -> list[str]
@Regex.replace(pattern: str, subject: str | file, repl: str) -> str
@Regex.span(pattern: str, subject: str | file, start: int? = 0) -> list[int]
@Regex.spans(pattern: str, subject: str | file) -> list[list[int]]
@Regex.find_iter(pattern: str, subject: str | file) -> list[list[str]]
@Regex.named(pattern: str, subject: str | file) -> dict[str, str]
@Regex.count(pattern: str, subject: str | file) -> int
@Regex.split(pattern: str, subject: str | file, max_splits: int?) -> list[str]
@Regex.escape(text: str) -> str
@Regex.replace_with(pattern: str, subject: str | file, fn: function[(list[str]) -> str]) -> str
```

### @Serial

```
@Serial.open(port: str, baud: int) -> serial
```

### @System

```
@System.Exit(code: int?) -> None
@System.Args() -> list[str]
@System.Argv() -> list[str]
@System.ProcessId() -> int
@System.Platform() -> str
@System.Color(text: str, color: str) -> str
@System.Beep(freq: num, ms: num) -> None
@System.ReadKey() -> str
```

### @Task

```
@Task.each(items: seq[T], fn: function[(T) -> None]) -> None
@Task.map(items: seq[T], fn: function[(T) -> U]) -> list[U]
@Task.fold(items: seq[T], init: U, fn: function[(U, T) -> U], combine: function[(U, U) -> U]) -> U
```

### @Time

```
@Time.Sleep(ms: num) -> None
@Time.Now() -> float
@Time.Clock() -> float
@Time.Format(time: num, pattern: str) -> str
@Time.Local(time: num) -> dict[str, int]
@Time.Parse(text: str, pattern: str) -> float
@Time.UtcOffset(time: num) -> int
```

## Decided, owner to review

* Names come from the rows `kRows` (`name: type`, `type?` optional, `= default` fills a skipped parameter). Where a doc already named a parameter (`Regex.*(pattern, subject)`, `Process.run(args, input, cwd, timeout, env)`, `Csv(separator)`, `Os.Remove(path, missing_ok)`) that name is used.
* A parameter can be skipped only if it has a default; the optional ones without one (a trailing `env`) need no default because nothing after them is given.
* Evaluation order: reordering names around an argument that runs code is refused (strict: S0019 `bad-call`; dynamic: the error is raised when the call runs). Plain reordering of simple values is free.
* In a dynamic file a method call with names on a built-in value is bound at run time: `str list tuple set dict num range bytes vector`. Names on the method of another value (a library object, a `file`) bind where that object declares them (the kit does).
* The compiler leaves a call alone (the names travel as a pack to a function written in y--) when a function or class of the program has the name of the callee; a built-in module name used as a variable is not rewritten.
* `spawn f(%n = 1)` works for functions written in y--; a native function cannot be spawned with names.
* The bare `a = 1` of a user function: W0051 `bare-named-argument` (W0051). The lint knows the functions, classes and methods of the same file only: a bare call of a function imported from another file keeps working and is not warned about.
* eprint / eprintln: `ys::eout` flushes stdout first, writes the text with one `fwrite` to stderr and flushes it; a line longer than 1024 bytes is written in pieces.
