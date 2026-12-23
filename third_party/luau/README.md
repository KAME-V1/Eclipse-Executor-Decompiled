# Vendored Luau compiler

Official luau-lang/luau, tag `0.747`
(commit c87565b8b0db5d5d5bfd2b8b00ad6573e5d06d9f), MIT, see LICENSE.txt.
0.747 is the version the original Eclipse shipped (`vendor/luau747` in
client-profile.json); the opcode enum and bytecode format are identical
across 0.744-0.751, so this also matches the 2.750 client.

Pruned to what `luau_compile` needs: `Common`, `Ast`, `Compiler` (whole
include/src) and `Bytecode` (only BytecodeBuilder.h/.cpp; the graph/dump
tools are not needed). No VM, CodeGen, Analysis, CLI or tests.

## Bytecode v100

There is no version-byte hack. Upstream `BytecodeBuilder::getVersion()`
returns `LBC_VERSION_CLASSES` (100) instead of `LBC_VERSION_TARGET` (14)
when the `DebugLuauUserDefinedClasses` fast flag is on; type encoding
version stays 3. That is exactly what the original did (string in
libruntime744: "enabled DebugLuauUserDefinedClassesRuntime for bytecode
v100", no BytecodeEncoder symbol). The flag is set once at runtime in
`app/src/main/cpp/luau_compiler.cpp`, so the vendored sources are
unmodified apart from the opcode-encoding patch below. To update,
replace the four module trees from
a newer tag and re-run `tests/run-luau-compile-test.sh`.

Opcode bytes in the serialized packet are Roblox's permuted native
opcodes, not canonical Luau opcodes. The Roblox VM dispatch tables
only have handlers at the 95 encoded values; canonical GETIMPORT (12)
has a null handler, so unencoded bytecode crashes at PC 0 on the
first instruction (device dump 2026-12-21, execute `print`). The one
vendored patch is in `BytecodeBuilder::writeFunction`: opcode bytes
are mapped canonical -> native at serialization (inverse of
`executor_proto.h` kOpcodeDecode), aux words unchanged. The loader
does not apply the permutation.

## Use

From `app/src/main/cpp/CMakeLists.txt`:

    add_subdirectory(../../../../third_party/luau .../third_party_luau)
    target_link_libraries(runtime744 PRIVATE eclipse_luau_static)

Linking defines `ECLIPSE_STATIC_LUAU`, which makes `engine.cpp` install
`eclipse_luau_compile` (luau_compiler.cpp) as the `Compiler` compile fn.
