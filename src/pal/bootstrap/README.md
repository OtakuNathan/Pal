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
