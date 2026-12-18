# Native library ABI stamp

A native library (`liby-<name>.so`, `.dylib`, `y-<name>.dll`) is compiled against `include/ylang/*.hpp` and shares
objects with ymm (`Value`, `ClassObject`, `InstanceObject`, `FunctionObject`, ...). A library built before a layout
change (for example the `fieldOrder` added to `ClassObject`) crashes in ymm (`free(): invalid pointer`).

Every translation unit that includes `objects.hpp` (so every library) defines the exported symbol
`ylang_abi_stamp` (`include/ylang/abi.hpp`): `YLANG_ABI_VERSION` plus `sizeof` of `Value`, `ClassObject`,
`InstanceObject` and `FunctionObject`. `Interpreter::resolveImport` compares it with its own stamp after `dlopen` and
before `YlangLoadModule`. A library without the symbol, or with another stamp, gives an `ImportError` that names the
library and its path and says to rebuild it.

* The sizes catch the usual layout changes by themselves.
* Bump `YLANG_ABI_VERSION` by hand for what the sizes cannot see: a member moved or retyped without a size change, a
  virtual added or reordered, an opcode renumbered, a signature changed in a header libraries use.
* Rebuild every library after a bump: `libtest.sh <library folder> <y---lang folder>` (y-lib-kit), or `yenv install <Name>`.
