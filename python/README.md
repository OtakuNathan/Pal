# Python integration package

Install from the repository root with `python -m pip install -e '.[test]'`.
The import name remains `pal`. From a source tree, `PYTHONPATH=python:.`
exposes this package and the repository test helpers.

[The CLI](pal/main.py) hands resident startup to
[the installed executable](pal/native_launch.py). Build the native bundle
from [the C++ source](../src/) for a runnable service. This package supplies
configuration, channel and plugin integrations, Bunshin services and shared
contracts. Keep test-only Python host code under [tests](../tests/legacy_host/).
The complete pre-cutover runtime is on the frozen `legacy` branch.
