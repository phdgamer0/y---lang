# STATE-bytes (branch native/bytes, build folder /tmp/b_bytes)

## Done
- Item 1, step 1: `ys::Bytes` keeps the VM's BytesObject (a ys::V) and a pointer `d` to the std::vector inside it.
  Inline and checked (slow paths call the VM's own code for the exact errors): `b[i]` read/store (+ compound), `length`, `for x in b`,
  `append pop clear extend find count hex to_str`, `bytes()/bytes(n)/bytes(str)/bytes(list[int])/bytes(list[uint8])/bytes(bytes)`, `list(b)`,
  `===` `!==` ordering `+`, `x is in b`, slices with any bounds/step (`ys::bytes_pslice`), `const b: bytes` parameter = `const ys::Bytes &`
  (call sites copy when the callee can write a bytes, like lists), bytes place arguments are no longer copied into temporaries.
- Tests: tests/strict/native/bytes_fast.ymm.

- Items 2-4 (uncommitted until the full suite passes): `for line in text.lines()` over a local/param text the body never changes is cut in place
  (one reused std::string, no list); a str param only read through contains/lines/starts_with/... is `const std::string &` (cloc count_text was by value
  because every builtin method counted as a write); `Regex.span` (+from), `Regex.count`, `length(Regex.span(..))` typed entries with a call-site compiled
  pattern (`ylt::RegexSpanAt`, `RegexSpanLenAt`, `RegexCountAt`, scanners `rxSpan`/`rxCount` for known patterns); Hash.sha256/sha1/md5/fast/crc32 take
  `str | bytes` (VM spec letter 'y', sigs). Tests: lines_regex_fast, hash_bytes, bytes_fast2.

## In work / next
- full checks, commit, then re-measure (item 5); rest: insert, read_bytes/write(bytes) natively, range-proof index elimination for bytes (not done).

## Open
- int expressions such as `pos + 9 + klen` stay ys::IOwn (bigint-capable) in the generated code: not bytes specific.
- A function returning a field (list or bytes) returns a copy natively, the VM shares it: `println(o.get(), o.pop())` differs (pre-existing for lists).
