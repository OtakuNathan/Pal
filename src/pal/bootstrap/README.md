# bootstrap

Owns:
- in-process runtime composition

Does not own:
- ongoing lifecycle management
- user-facing runtime behavior
- business object truth beyond setup wiring
- first-run provisioning
- database-file creation or association

Exposes:
- `RuntimeComposer`
- `compose_runtime`

Boundary:
- `supervisor` provisions Pal instances, database files, and first-run defaults
- `bootstrap` only composes the in-process runtime from the already-provisioned database

Optional service startup belongs to plugin declarations. Dreaming is composed by
PluginHost with its explicit L3 dependency, rather than by backend inspection in
Bootstrap. Configuration RPC receives the live operation registry; each resident
module contributes its own operations.

Native-profile cold startup binds the required passive owner bundle
(`NativePassiveOwners`) before public provisioning. Configuration, channel
directory and route, registries (including human-control grammar/routes
and a separate native roster for configuration operations), and passive
memory state are transferred as the same object identities into their
consuming facades. The identity SQLite owner is opened only after
provisioning using its already admitted constructor. The admitted native memory fence recovery operation is also transferred
to the built-in SQLite L3 plugin, so startup and attachment use one
recovery implementation. Checklist, identity
and hub buffer factories retain the admitted constructor; native command
lexing retains its exact admitted methods rather than probing the module
again on future creation or parsing. This is a passive ABI
boundary, not the complete independent resident bootstrap; remaining
business owner composition is tracked in the cutover plan.

`NativeHistoryBindings` binds the selected cut and payload factories,
constructs the initial L1 store and validates the checkpoint codec before
memory storage reconciliation. Default Native composition requires the
native history cut/payload and declared passive data contracts; only the
explicit experimental pilot retains its requested portable L1 selection.
The consuming Memory facade receives the exact admitted store and
factories, not a second table constructed later.

The default Native profile also binds `NativeModelDataContract` before
public provisioning or memory storage recovery/migration. It requires the native model service and
the persisted data ABI declarations rather than selecting portable settings,
endpoint catalogue or usage owners. The constructed ModelHost subsequently
validates the actual required data methods before opening model settings
transactions. Explicit experimental pilots retain their declared selection;
this is not yet independent Native LLM or resident composition.

`NativeStartupSelection` transfers the one selected ABI inventory and
already-bound persistence, Prompt, History, passive and Model data owners across
provisioning into transitional composition. The explicit private mixed-host
regression and direct experimental composition use this same entry, with no
second owner selection. The public native run no longer uses this selector. The selected History
table and model data contract are created without opening provider access
or touching the runtime database; their exact identities reach Memory and
ModelHost. Default Native startup refuses an unmigrated legacy
journal or incomplete required journal/archive/Prompt contracts, rather
than choosing a Python journal or layout. The root-format and these ABI
checks occur before public runtime provisioning; direct composition
checks before memory recovery/migration. Journal binding does not open
the key or storage. The actual RuntimeApp opens the admitted journal
factory and consumes the same manifest, reply stream and archive
owners; it does not load the extension or select persistence again.
Only explicit experimental pilot profiles retain their requested
portable journal selection.

Native-profile composition also binds one versioned Memory Recall owner
before provisioning and transfers it into the existing Memory facade.
The original `recall_memory` tool registration is unchanged: the facade
transfers typed arguments and invokes the exact selected provider facet;
native code owns defaults, task scope, view, hit projection and incomplete
recall presentation. The provider still owns retrieval/index/storage
effects. The same owner is carried into borrowed Memory contexts.
The independent resident's general tool-turn path is a separate cutover
gate; this does not replace that path with a Python orchestration fallback.

The default transitional Native composition also admits the complete
subsystem declaration set before binding persistence or constructing
passive owners. Missing native execution-plane, frozen-surface, HTTP or
WebSocket declarations refuse explicitly; they cannot implicitly select
Python implementations. The model direct/auto/projection/required flags
must agree even for a manually supplied default profile. The detached
profile observer still describes partial artifacts for diagnostics.
Default startup rejects ambient pilot variables (even a value of zero)
before loading the native image. Only an explicitly supplied, prebound
test profile can select the differential fixture; normal startup never
runs the matrix selector. This guard grants no new execution, provider or plugin authority;
it does not publish an independent production Native resident.

### Cutover scope

The public resident entry delegates directly to the installed `pal-native run`.
The historical signal loop, shutdown checkpoint coordinator and
`build_runtime_app` now live in `tests/legacy_runtime_app.py` for mixed-host
comparisons only. The separately pinned legacy checkout retains its own entry.
The current Python composer is still used by tools evaluation via
`pal.runtime_app.open_runtime` and by private comparisons. Importing the
manifest loader or scoring a report must not load this composer.
