# STATE-bytes (branch native/bytes, build folder /tmp/b_bytes)

## Done
- Item 1, step 1: `ys::Bytes` keeps the VM's BytesObject (a ys::V) and a pointer `d` to the std::vector inside it.
  Inline and checked (slow paths call the VM's own code for the exact errors): `b[i]` read/store (+ compound), `length`, `for x in b`,
  `append pop clear extend find count hex to_str`, `bytes()/bytes(n)/bytes(str)/bytes(list[int])/bytes(list[uint8])/bytes(bytes)`, `list(b)`,
  `===` `!==` ordering `+`, `x is in b`, slices with any bounds/step (`ys::bytes_pslice`), `const b: bytes` parameter = `const ys::Bytes &`
  (call sites copy when the callee can write a bytes, like lists), bytes place arguments are no longer copied into temporaries.
- Tests: tests/strict/native/bytes_fast.ymm.

## In work / next
- measure walkv/yarc/synth/pgr/cloc; regex (item 3), texts (item 2), Crypto (item 4).

## Open
- int expressions such as `pos + 9 + klen` stay ys::IOwn (bigint-capable) in the generated code: not bytes specific.
