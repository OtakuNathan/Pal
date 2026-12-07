# Independent native entry

`pal-native` is the independent entry target for the resident cutover,
separate from the Python-linked differential driver and Portal extension.
It currently implements read-only startup configuration and checkpoint
checks. It is not installed as a replacement for `pal run` and explicitly
refuses unimplemented commands.

Build the implemented entry without the Python, transport, plugin, or
provider graph:

```sh
cmake -S experiments/native_core -B build/native-bootstrap -G Ninja \
  -DPAL_NATIVE_BUILD_APP=OFF \
  -DPAL_NATIVE_BUILD_BOOTSTRAP=ON \
  -DPAL_NATIVE_JACQUARD_INCLUDE_DIR=<pinned Jacquard include> \
  -DPAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR=<verified local toml++ include>
cmake --build build/native-bootstrap --target pal-native native_runtime_config_driver native_bootstrap_checkpoint_fixture
ctest --test-dir build/native-bootstrap -R 'native_(bootstrap_config|bootstrap_checkpoint|runtime_config)_test'
build/native-bootstrap/pal-native check-config --runtime-root <directory>
build/native-bootstrap/pal-native check-checkpoint --runtime-root <directory>
```

The entry reuses the actual `config::Owner` linked into the resident and
Portal extension. It reports the load code, syntax location, and known
field identifiers, never field values, raw TOML, or endpoint details.
No files are created or changed, no services or plugins are started, and
the runtime root is explicit. Exit status 0 means a clean loaded
configuration or an absent configuration with explicitly reported
defaults; 1 means a malformed/unreadable configuration or field diagnostics;
2 means invalid or unsupported command arguments. This diagnostic status is
not a change to the existing startup default policy.

The checkpoint command uses the same master-key implementation, generated
Jacquard journal and authenticated replay/restore codec as the resident.
It reports only absence, authenticated sequence, or typed refusal; it
does not print payloads, identity text, or secrets. The observation of
an empty journal uses no synthetic key and creates nothing. Existing
journal evidence without its key is refused; no migration or repair is
attempted. Authentication and structural decoding do not certify semantic
module compatibility with a future composition. The cold diagnostic is
synchronous in its own process; the existing resident FF storage lane
continues to own asynchronous runtime operations.

The entry, configuration and key libraries compile with exceptions
disabled. CTests launch the real executable with deliberately invalid
Python paths, using private temporary TOML and encrypted base/delta
fixtures. The standalone build also requires OpenSSL Crypto and
nlohmann_json. The remainder of the
resident owner graph and complete startup/turn/shutdown gate are still
open; a successful configuration check does not certify them.
