# Passive Checklist state owner

This exception-disabled, resident-affine owner implements the existing
checklist value and persistence schema independently of Python. It is a
passive progress record: it does not schedule, invoke, authorize, or
verify the completion of external work.

The owner uses typed item statuses, exact Unicode step identity after
legacy-compatible whitespace trimming, unique non-empty steps and the
existing 64-item / 1000-code-point limits. Replacement and marking
return detached snapshots. A fully completed plan is returned as the
terminal observation and is not retained. No separate lifecycle machine
duplicates the data invariant.

The schema-1 checkpoint contract captures exactly `{"plan":null}` or
the current ordered plan as a detached ModuleContribution. Restore
prepares a validated move-only value before any owner mutation; a
consumed value cannot be installed a second time. Bad module identity,
schema, packed object, shape or plan has an explicit refusal. The
actual multi-module checkpoint driver captures this same owner and
restores it from an authenticated native journal shell before further
state mutation.

The native resident composition now supplies a factory for the existing
Python plugin. The plugin retains its existing capability declarations,
presentation and checkpoint-state port, but its mutable plan lives in
the Portal owner. The typed adapter uses the same passive value
implementation, with an explicit shared Lease under one interpreter's
GIL for existing synchronous Python worker calls. It does not add a
thread, mutex, tool or execution interface. Independent C++ callers
retain the resident-affine variant. Restore tokens cross Portal as
one-use owning capsules; no Python business state is retained.
The portable legacy composition still uses its own Python owner.
No runtime activation is implied.
