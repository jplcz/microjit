# Changelog

## Unreleased

- Project scaffold: header-only CMake package, optional shared library, OS backend contract, and the design of the IR.
- `ir/type.hpp`, `ir/profile.hpp`, `ir/eval.hpp`: IR types, profiles, and the integer operations on numbers.
- `ir/module.hpp`, `ir/builder.hpp`, `ir/verifier.hpp`: the IR in memory, building it from C++, and checking it.
- `ir/text.hpp`: the IR as text, a printer and a parser.
- `ir/interpreter.hpp`: the reference interpreter, which runs verified IR without generating code.
- `os/linux.hpp`: the OS backend for Linux programs.
- `arch/x86_64/encoder.hpp`: machine code for x86-64. There is no code generator that uses it yet.
