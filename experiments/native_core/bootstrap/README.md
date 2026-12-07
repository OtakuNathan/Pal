# Independent native entry

`pal-native` is the independent entry target for the resident cutover,
separate from the Python-linked differential driver and Portal extension.
It currently implements only the read-only startup configuration check.
It is not installed as a replacement for `pal run` and explicitly refuses
unimplemented commands.

Build the implemented entry without the Python, transport, plugin, or
provider graph:

```sh
cmake -S experiments/native_core -B build/native-bootstrap -G Ninja \
  -DPAL_NATIVE_BUILD_APP=OFF \
  -DPAL_NATIVE_BUILD_BOOTSTRAP=ON \
  -DPAL_NATIVE_TOMLPLUSPLUS_INCLUDE_DIR=<verified local toml++ include>
cmake --build build/native-bootstrap --target pal-native native_runtime_config_driver
ctest --test-dir build/native-bootstrap -R 'native_(bootstrap_config|runtime_config)_test'
build/native-bootstrap/pal-native check-config --runtime-root <directory>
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

Both the entry and configuration library compile with exceptions disabled.
The CTest launches the real executable with deliberately invalid Python
paths, using private temporary TOML fixtures. The remainder of the
resident owner graph and complete startup/turn/shutdown gate are still
open; a successful configuration check does not certify them.
