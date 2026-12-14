# skill

Skill owns declared-skill projection and its repository. It contributes one
`module_observer` with its ModuleHandle. Publication replays existing modules,
then notifies the observer of later capability publication and withdrawal.

Reload rebuilds declarations from the currently published module generations,
while retaining user-authored skills. Declared-skill discovery stays inside
Skill; Core, PluginHost and MCP do not call Skill's registration methods.
Failed publication unwinds the candidate projection and its resources through
the same lifecycle owner.

## Installed native services

An installed plugin publishes declarations with
`pal.skill.native_publication.publish_declarations`. The returned value
belongs in the `publication` field of its `FacetToolSession`. All values
use the versioned `pal.declared-skills.v1` topic and contain JSON data.
A service that refreshes its handlers must also return the current
publication on each refresh. An empty list withdraws its declarations.

Skill observes the complete candidate table. It validates the producer's
module identity and rejects duplicate IDs before publication. Each call
uses the declaration view associated with its native generation. A
candidate can be discarded without mutating the previous view or writing
to the database. A surviving producer keeps edits across changes to other
plugins. Reloading that producer or Skill rebuilds its declarations.

The installed plugin reads instructed and learned skills through its own
database connection. These user-authored rows take precedence on ID
collisions. Persisted declaration rows cannot reintroduce an absent
provider. Explicit edits still use the existing delivery and conflict
checks. A search, read or refresh never materializes the declaration
catalogue in SQLite.

`inject_skill` supplies a generic tool context to the resident. The kernel
has no Skill reader or Skill registration action.
