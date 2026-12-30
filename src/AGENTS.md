# Native core contributor contract

These rules extend the Pal repository's ownership and activation rules for
all C++ code in this subtree.

## Required Limited C++ gate

- Run [Limited C++](https://github.com/OtakuNathan/limited_cpp) on all
  affected translation units and fixtures before declaring a native change
  complete. Include users of changed headers. A normal Release build alone
  does not satisfy this gate.
- Use the [strict Clang 19 setup](README.md#limited-c-migration) with
  `PAL_NATIVE_LIMITED_CPP_ALL=ON`. For merge or release, audit the full
  bundle from the repository root with
  `python3 scripts/native/check_limited_cpp.py build/strict -j 4`.
  Add affected fixture targets with `--targets`.
- Report the scope checked and any blockers. Keep the gate open if checks
  fail or cannot run.

## Explicit outcomes; no exceptions

- Use typed result/status variants for fallible operations, including parsing,
  allocation/admission refusals, unsupported capabilities, cancellation and
  I/O. Preserve failure kind, submission extent and safe diagnostic evidence
  across Portal and FF. Never turn a failure into a successful empty/default
  result or an unreported fallback.
- Native business code must not throw or use exceptions for control flow.
  Design for an exception-disabled C++ build. Keep failure paths compact and
  cold; no per-operation exception machinery in the hot path. Use scoped
  RAII, prepare/validate/no-fail-commit, and explicit ownership.
- Existing throwing implementations and third-party exception boundaries are
  migration debt, not a permitted design for new business operations. Do not
  advertise exception-free compilation until the actual linked dependency
  configuration and native targets build with exceptions disabled and their
  failure tests pass. Never substitute abort-on-invalid-input for a recoverable
  typed error merely to compile with exceptions disabled.

## Explicit ownership and borrowing

- Business interfaces transfer owning values or explicit Lease access handles.
  Do not store or pass a naked pointer/reference across owner, module, thread,
  callback or suspension boundaries. Do not use shared ownership merely as
  a substitute for identifying the real owner.
- Lease expresses read/write authority, not object lifetime. The stable owner
  must outlive the lease; cross-thread sharing requires an explicit supported
  Lease mode and the owner's synchronization contract.
- Prefer scoped value/Lease interfaces for new code. A synchronous,
  non-escaping implementation reference, mandatory STL/OS/FF/Portal ABI
  signature, or proven hot-path view is an explicit local exception, not a
  general borrowing permission. Never return or retain that local borrow.
  Record existing escaping references as migration debt and remove them
  when changing the corresponding owner contract.

## Generated state machines

- All state machines must have one Jacquard specification and a generated C++
  transition relation. No parallel handwritten state transition authority.
  Keep payload/guard checks and I/O effects outside the generated topology;
  a guard not known at compile time is still an explicit runtime obligation.
- Every state machine needs its corresponding TLA+ model and a passing TLC
  verification of the declared safety/lifecycle properties and bounds.
  Check generated-relation conformance. An inventory-only check, compilation
  or a test of a few transitions is not a TLC proof. Do not claim that a
  structural model verifies arbitrary runtime C++ guards.
- Report existing unconverted state machines and incomplete TLC checks as
  migration gates before production admission.

## Formatting and evidence

- Two clang-format modes are supported. For files you intend to edit,
  run compact clang-format in place **before reading and patching**; the
  source seen during editing must be the actual editable source. A read-only
  view may use stdout. Do not maintain separate authoritative implementations
  in compact and human form. Restore human format on the derived review/release branch;
  the development branch may commit compact source. Keep formatting churn scoped.
  Compact: `clang-format --style=file:src/.clang-format.compact -i src/ir/prompt_ir.cpp`.
  Human: `clang-format -i src/ir/prompt_ir.cpp`.
- The compact migration branch (`experiment/native-tool-facet-cutover`) is the sole
  business-logic source. The human review/release branch
  (`review/native-<development-commit>`) is derived from one exact development
  commit with formatting-only changes. Do not independently modify business
  logic on the human branch or merge formatting changes back into development.
  Use `python scripts/native/format_sources.py --mode human --all`
  for the review snapshot and `--check` for validation. The equivalent compact
  mode applies on development. Preserve generated Jacquard DSL/TLA+ inputs;
  the script selects tracked C++ source/header files, not generated models.
- Measure performance on the real build. Exception-free control flow is
  intended to reduce instruction footprint and improve predictability;
  binary size and I-cache performance are evidence, not assumptions.

- End-to-end native acceptance includes Valgrind Memcheck (or report the
  concrete platform/tool blocker) on native standalone lifecycle tests and
  a real private resident startup, generation/tool round and shutdown.
  Record definite/indirect loss and memory-access errors unsuppressed first.
  Distinguish independently reproduced third-party import losses and
  still-reachable caches from actual Pal-owned resource loss; do not
  silently suppress an error or claim whole-process leak freedom.
