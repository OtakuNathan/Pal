# Installed plugin Memcheck differential

This record covers the earlier embedded plugin host. For the current Portal
host, use the [installed acceptance checks](native_sidecar_migration.md#cutover-gates).
Inspect the resident and each plugin process separately. This document's
historical CPython allocation traces do not apply to the resident test.

This experiment isolates a dependency allocation on Linux x86-64, Debian
CPython 3.13.5. It does not change the dependency resolver, grant a leak
allowance or authorize a replacement wheel for release.

## Origin

Importing only the installed extension via
`importlib.util.spec_from_file_location("_pydantic_core", path)` reproduces
three definite losses of 80 bytes without importing Pal or Pydantic's
Python package. GDB identified the live entries as `ArgsKwargs.args`,
`SchemaValidator.title` and `MissingDefinitionError.schema_reference`.
Each allocation contains one 40-byte entry and a zero terminator.

[PyO3 0.30.1](https://github.com/PyO3/pyo3/blob/v0.30.1/src/pyclass/create_type_object.rs#L169-L210)
passes ownership out of Rust via `Box::into_raw`. For this interpreter,
[CPython copies the member definitions](https://github.com/python/cpython/blob/v3.13.5/Objects/typeobject.c#L4423-L4434)
into the new heap type. The original member array becomes unreachable.
Do not generalize the result to methods, getsets or other interpreter ABIs.

## Reproduction

Use two fresh private installs from the same iso361 bundle. Keep the public
wheel install intact for the original baseline. Use Pydantic 2.14.4 in all
three. Verify the following SHA-256 values before building.

| Input | SHA-256 |
| --- | --- |
| pydantic_core 2.50.5 PyPI sdist | `1e740886083ff95530d694e6a3f09ed914bcf92a496d16acd307c6c3484fc36d` |
| pyo3 0.30.1 crate | `229ca13b8a15bb0d1487b81ab975bfcd97513416499a8312011b6036e42e0de4` |
| installed pal-native | `f8a4952cc61b8b11cd558278fd1d8ec3c4966ac5fe25804ef9c014db17393ddc` |

Use the sdist's Cargo.lock, rustc 1.100.1 and maturin 1.16.0. Vendor the
locked crates and point `[patch.crates-io]` at a private unpacked copy of
the verified pyo3 crate for **both** builds. Update the lock to the local
path without changing versions. Build the control first. For the second
build only, replace the three lines publishing `Py_tp_members` in
`PyTypeBuilder::finalize_methods_and_properties` with the following body
on full-API CPython 3.13 only. Keep the original path on other targets.

```rust
if !self.member_defs.is_empty() {
    // PyType_FromSpec copies the terminated array before the builder drops.
    unsafe {
        self.member_defs.push(core::mem::zeroed());
        let members = self.member_defs.as_mut_ptr();
        self.push_slot(ffi::Py_tp_members, members.cast());
    }
}
```

Run `maturin build --locked --offline --release --interpreter "$python"`
for each variant. Install each wheel into its own bundle environment with
`pip install --no-index --no-deps` and check dependencies with `pip check`.
Use a short temporary directory for the private Unix socket. From the
development checkout run the following for each fresh evidence directory.

```sh
export PAL_NATIVE_RELEASE_TEST_PREFIX="$prefix"
export PAL_NATIVE_PYTHON_EXECUTABLE="$prefix/bin/python"
export PAL_NATIVE_FAILURE_MEMCHECK_DIR="$evidence"
TMPDIR=/tmp "$prefix/bin/python" -m pytest -q \
    tests/test_native_failure_observation.py::test_installed_failure_window_and_snapshot_delivery
```

Inspect both `full/evidence.json` and `partial/evidence.json`. Require
the closed event, the expected loaded images, the independent extension
hash and the raw process verdict. Reject startup failures as evidence of
successful workload completion. A first run under a deep build directory
failed at `common_socket_start` and is excluded from the comparison.

## Observations

Both failure-window scenarios reached normal closure for all three
installations. The full case submits 34 simulated failures. The partial
case submits one and exercises unavailable snapshot storage and recovery.
The figures below apply independently to each case.

| Extension | SHA-256 of loaded extension | Definite bytes | Resident errors | Exit |
| --- | --- | ---: | ---: | ---: |
| Published | `50e8249638442ec59805a212dd71ac00f6d3b6dea9548c586723917aa50cf451` | 240 | 3 | 91 |
| Local control | `2c6dadd317df41967ddc356b6a68b51b5e6341e4f9ecea10ba51ed2e4187fb3f` | 240 | 3 | 91 |
| Local experiment | `df905736f54c2ad664a0c5f7f17d3c73b14d0946404b29da61712d66d211ff62` | 0 | 0 | 0 |

All six installed runs had zero indirect and possible loss and zero
suppressions. The experiment still had 1,050,302 reachable bytes at exit.
In the separate Python-only Pydantic probe, the same three definite losses
disappeared and two possible losses totaling 1,168 bytes persisted across
all variants. The standalone probe is therefore **not clean**.

Both local builds passed 1,000 iterations covering the three attributes,
invalid input, garbage collection and a Pydantic JSON round trip. Writes
to all three read-only attributes were rejected. The sdist's
`validators/test_arguments.py`, `validators/test_definitions.py` and
`test_misc.py` yielded 227 passes per build, with 47 JSON/ArgsKwargs
skips and one alias/name skip. Pytest ran without the upstream config
because the isolated environment lacked the timeout plugin.

The local evidence lives under `build/cutover-ci-a85286c2/` in
`installed-vg-final`, `pydantic-origin/control-short-vg` and
`pydantic-origin/fixed-short-vg`. The experiment uses an unpublished
local dependency build. Do not substitute its result for a release gate
against the actual resolved dependencies.

### Published version controls

A separate extension-only probe on the same Debian CPython 3.13.5 host
loaded each CPython 3.13 x86-64 Linux wheel's shared object directly by
path with Python in isolated mode. Neither Pal nor the Pydantic Python
package was imported. Valgrind used full leak checking and displayed
definite, indirect and possible losses. No suppressions were applied.

| Pydantic dependency pair | Core wheel | Definite bytes | Indirect bytes | Possible bytes |
| --- | --- | ---: | ---: | ---: |
| 2.10.6 | 2.27.2 | 160 | 0 | 56 |
| 2.11.10 | 2.33.2 | 160 | 0 | 48 |
| 2.12.5 | 2.41.5 | 160 | 0 | 48 |
| 2.13.4 | 2.46.4 | 160 | 0 | 48 |
| 2.14.4 | 2.50.5 | 240 | 0 | 64 |

The local logs and wheel hashes are under
`build/cutover-ci-f3a8d39c/dependency-control/`. All five controls lost
memory. The smallest count still includes two 80-byte allocations.
These are isolated imports, so the possible-loss counts cannot be
subtracted from installed resident runs. Release dependencies are unchanged.

## Retest on candidate 9db19e9b

The unchanged candidate bundle was installed in two fresh private
environments with the local control and experimental wheels above.
Both passed pip check. The eight other recorded images had identical
SHA-256 values across all six installed runs, including pal-native
`74a0072b601a99d1ce130fe6d0675168412083c91159ce509e01fbba18dff79e`.
Each extension hash matched its independent probe and the corresponding
row in the table above.

Both full and partial runs reproduced the table's errors, losses and
exit codes for each variant. The experimental resident retained 1,050,064
reachable bytes. The isolated Python probe still reported 1,168 possibly
lost bytes for every variant. Evidence is under
`build/cutover-ci-9db19e9b/{installed,member-control,member-fixed}-vg/`.
The public index check returned the installed 2.14.4 and 2.50.5 as the
latest stable versions for this environment. No dependency or release
artifact was replaced. The two public-wheel Memcheck failures remain open.

## Private offline wheel for CPython 3.13

The optional builder in `tests/isolated_demo/developer/build_private_core.py`
applies the member-table change above to a fresh verified source tree.
It targets Linux x86-64, release CPython 3.13 with the GIL. Use the sdist
and toolchain identified above, plus the 101 original Cargo archives
named `<name>-<version>.crate` from its Cargo.lock. The builder checks
the sdist and each archive before extraction, uses Cargo offline, includes
the PyO3 MIT notice, and writes an exact wheel requirement with SHA-256.
Use a fresh output directory and an isolated interpreter.

```sh
python3.13 -I tests/isolated_demo/developer/build_private_core.py \
    "$sdist" "$crates" "$out"
python3.13 -m venv "$out/venv"
python="$out/venv/bin/python"
"$python" -I -m pip install --no-index --no-deps --require-hashes \
    --find-links "$out/wheels" -r "$out/requirements.txt"
"$python" -I "$bundle/native_bundle.py" "$bundle" "$wheel"
"$python" -I -m pip install --no-index --find-links "$wheelhouse" \
    "$wheel" pydantic==2.14.4 pytest hypothesis-jsonschema
"$python" -I "$bundle/native_bundle.py" "$bundle" "$wheel" --install "$out/venv"
"$python" -I -m pip check
```

Here `wheel` is the Pal wheel inside the unpacked native bundle.
Use the failure-window command above with this venv as the prefix.
The distribution version is `2.50.5+pal.2`. The extension API reports
`2.50.5` as required by Pydantic's exact compatibility check. Inspect
`importlib.metadata.version("pydantic-core")` and the loaded extension
hash to distinguish the builds. Keep the private wheel out of shared
wheelhouses. An ordinary equality pin on a public version can select a
local build.

In `build/cutover-ci-9db19e9b/private2/` the tested wheel SHA-256 was
`7adc6fde401bfc969c938c94070aec0b4b3804a856da2462aef60e7a74a7af7b`.
The loaded extension SHA-256 in both resident runs and both dependency
probes was `a53ee09a0c8178d216b16ed70f8df4c2b13fbae7aeea9ac12a533cfbccf79bba`.
The eight other recorded images matched the public-wheel runs.
Both installed workloads exited 0 with zero definite, indirect, possible
or suppressed loss, zero errors and 1,050,081 bytes reachable. Both
standalone probes still reported 1,168 possibly lost bytes. The three
upstream test files passed 227 cases and skipped 48 as above.

A second output directory yielded different extension bytes and different
local source URIs in the CycloneDX inventory. Builds are not byte
reproducible. Retain the tested wheel together with its reviewed digest.
A freshly generated hash only identifies that build and does not confer
acceptance. The ordinary release bundle still resolves public dependencies.

## Bind the tested pair to a private native bundle

For the private build, use a dedicated directory with the two reviewed
wheels. The optional build input is a set of required pip arguments. Do
not point it at a general cache or a directory with alternative versions.
For the tested Linux x86-64 CPython 3.13 pair, validate the files before
building from the clean matching source.

```sh
(
    cd "$pins" || exit 1
    sha256sum --check <<'HASHES'
653a2ad9f6d8858529c77c72717d0ea991d6c6837fe683246b2f4b2bbfc3fadc  pydantic-2.14.4-py3-none-any.whl
7adc6fde401bfc969c938c94070aec0b4b3804a856da2462aef60e7a74a7af7b  pydantic_core-2.50.5+pal.2-cp313-cp313-manylinux_2_34_x86_64.whl
HASHES
) || exit 1
PAL_NATIVE_RELEASE_BUILD="$build" PAL_NATIVE_RELEASE_WHEELS="$pins" \
    bash scripts/build_package.sh
```

The installer checks the complete wheel inventory before touching the
venv or service. Pip receives each wheel by path alongside Pal. The
installer checks the resulting direct archive receipts in the destination
interpreter before copying the executable. Missing or unexpected files
invalidate the package. The inventory is an integrity check for a trusted
archive. The build does not certify new input wheels, check every system
dependency or make installation transactional. Keep an independent
runtime backup and install to a separate prefix for acceptance.
