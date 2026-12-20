# ST7789 face renderer

This versioned migration baseline was imported from the installed
`st7789_face` snapshot on 2026-10-15 because its original repository was not
located. `migration-origin.json` records the original file hashes for review.
If the original repository is identified, carry these changes back there.

The plugin now contributes a renderer to the independent `emotion` plugin.
Only `st7789_face_status` remains on this plugin's model tool surface.
The coordinator owns `show_emotion(emotion)`. The panel keeps its existing
sidecar animation timing, activity state and failure priority.

Use `"st7789_face": {"entry": "portal_host.py"}` under `providers` in the
[Portal host plan](../../docs/native_sidecar_migration.md). The `emotion`
consumer needs a link to `st7789_face` for `emotion.renderers.v1`.
`portal_host.py --describe` compiles the read-only inspection without
opening the hardware. The package also includes the `sidecar.py` driver.

Build a reviewable artifact.

```sh
pal package build plugins/st7789_face --output /tmp/pal-face-package
```

This is a host-Python package matching the existing installation: hardware
dependencies still belong to the target system. Building does not install,
start a device, or activate a generation. The new Pal `emotion` plugin must
be available before activating this renderer. Preserve target panel
configuration when preparing an installation; do not copy this baseline
over runtime-specific edits without comparing them first.
