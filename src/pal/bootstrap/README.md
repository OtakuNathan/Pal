# Bootstrap

The installed CLI transfers resident ownership to `pal-native run` through
`pal.native_launch`. The native graph and its admission rules live in
`experiments/native_core/bootstrap`. The tools evaluator uses the separate
cold `pal-native eval-tools` command. Neither entry opens a Python host.

This Python package exposes the bootstrap inspection contract only.
Provisioning and initial database creation belong to the wizard. Plug-ins
supply their own facades through the installed language boundary.

Historical mixed-host composition is confined to `tests/legacy_host/` and
`tests/legacy_runtime_app.py`. The independent legacy oracle still runs
from its own pinned checkout.
