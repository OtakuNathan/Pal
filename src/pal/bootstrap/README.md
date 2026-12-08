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

Native-profile cold composition binds the required passive owner bundle
(`NativePassiveOwners`) before memory storage reconciliation. Configuration,
identity, channel directory and route, registries (including a separate
native roster for configuration operations), and passive memory state
are transferred as the same object identities into their consuming facades.
Checklist and hub buffer factories retain the admitted constructor rather
than probing the module again on future creation. This is a passive ABI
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
memory storage recovery/migration. It requires the native model service and
the persisted data ABI declarations rather than selecting portable settings,
endpoint catalogue or usage owners. The constructed ModelHost subsequently
validates the actual required data methods before opening model settings
transactions. Explicit experimental pilots retain their declared selection;
this is not yet independent Native LLM or resident composition.
