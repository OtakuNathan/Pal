# Pal Skill Contract

> Installed resident contract for skill learning, sanitization, storage, and injection.

## Concept Boundary

Skill is reusable future procedure.

It is not memory, not an affordance route, not executable permission, and not runtime policy.

```text
Memory / experience = what happened before, what Pal learned from a case
Skill = what Pal should do next time
Affordance = when Pal should think of a skill or capability
Capability = what can actually execute
```

## Skill Descriptor

Normalized skills are stored as `SkillDescriptor`.

Core fields:

- `skill_id`
- `title`
- `summary`
- `manual_text`
- `status`
- `applicability_star`
- `use_when`
- `avoid_when`
- `activation_terms`
- `capability_refs`
- `sanitization_notes`
- `version`

`status` values are `draft`, `active`, `disabled`, `deprecated`, and `needs_review`.

Only `active` skills can be returned as usable `skill_refs` or injected through `inject_skill`.

## STAR Applicability

Each skill has a compact applicability frame:

```text
Situation: when this skill is relevant
Task: what problem it helps solve
Action: what kind of workflow it guides
Result: what successful use should produce
```

Skill search uses `summary`, STAR, `use_when`, and `avoid_when`.

They must not rely on full `manual_text` for routing.

## Assimilation

The installed resident accepts exactly one of `source_text` or an absolute
`file_path` to a local regular UTF-8 file. The default file format is `skill_md`.
Skill freezes the source before returning a short job receipt and persists the
job only when delivery commits. The manual limit is 32,000 Unicode characters.
Over-limit input is rejected without truncation.

The private Bunshin reviewer receives the task ledger and its own SKILL.md.
It checks for identity overrides, policy and approval bypasses, secret disclosure
and forced authorization. `learn` keeps the manual intact. `sanitize` allows
targeted edits. Only `summarize` requests compression. Community `allowed-tools`
never grants capabilities. Execution still enforces policy and approval.

The source channel receives the review and final decision. Full and Diff renew
the action tokens. Telegram delivers the content as SKILL.md or skill.diff.
Use `/skill_review [candidate_id]` in the same channel and actor scope to reopen
a pending review. The default selects the latest pending review. A missing
Bunshin attachment produces a prominent warning and an uncleaned candidate.
An attached worker failure keeps the job diagnostic and offers no approval.
Only a human selection can install a new or replacement candidate.

## Storage

Skill storage is two-layer:

- SQLite stores normalized searchable skill metadata and manual text.
- `runtime_root/sidecars/skill/SKILL/<skill_id>/skill.json` mirrors the normalized skill for owner inspection and backup.

Raw external source is not injected. `inject_skill` only reads normalized skill data.

## Tools

- `prepare_skill_candidate` queues an isolated review and returns its ID.
- `update_skill`: updates a normalized skill's content, metadata or availability.
  Disable with `patch={"status":"disabled","enabled":false}`; reactivate with
  `patch={"status":"active","enabled":true}`. Set both fields; omitted patch
  fields retain their values. Availability updates use the same file mirror,
  database and version path as content updates. Repeating an already applied
  patch does not advance its version.
- `inspect_skill_state`: reads module statistics and bounded pending-candidate
  summaries. It remains separate from `read_skill`.
- `search_skills`: searches active skills for the current scenario or explicit skill name, without returning manuals.
- `read_skill`: reads normalized skill metadata and optionally manual text.
- `inject_skill`: injects an active normalized skill manual and never executes capabilities.

`disable_skill` is no longer a discoverable or callable tool. Its internal
service compatibility method delegates to the common update path. File and
database writes are not a cross-store transaction; after an uncertain update,
inspect the record and stored file before retrying.

`inject_skill` returns structured failure for missing, disabled, deprecated, or over-budget skills.

## Discovery

Skills are searchable manuals. Skill search uses each manual's own metadata;
commit and update do not create a second behavior routing record. The advisor
plugin is retired.

## Duplicate And Conflict Detection

An existing user skill with the same ID is presented as a replacement.
Diff includes the original source and installed manual comparisons. Acceptance
checks the previous descriptor again inside the write transaction. An intervening
update requires a new review. Declared names cannot be replaced this way.

## Prompt Rules

### Built-in self-maintenance entry

`pal.self.maintenance` is a source-declared built-in manual for both configuration
explanations and authorized changes to Pal itself. Core's system prompt names the
entry and preserves authorization, capability, verification, and self-host lifecycle
boundaries. The full procedure is loaded through normal skill search/injection;
it is not an always-present system block or a new source of permission.

The manual explains the current CLI, identifies the owner of each configuration
surface, and distinguishes saved configuration from loaded runtime state. It routes
development to the existing plugin, channel provider, model-hook/endpoint, and LSP
manuals. Pal reads the relevant references itself and gives users concrete commands,
parameter explanations, activation steps, and verification instructions.

Configuration questions do not authorize writes. Existing explicit authorization
continues to cover its agreed actions without another confirmation. Full host
restart remains an external handoff; a configuration refresh or plugin attach is
not a general-purpose replacement for that restart.

Keep this map synchronized with the CLI parser and lifecycle implementations when
those interfaces change. Use the [self-maintenance scenarios](pal_self_maintenance_regression.md)
to review explanation, execution, and handoff behavior.

### General skill use

Use `search_skills` before `inject_skill` when the user explicitly asks Pal to use a named skill. Do not guess `skill_id` from raw text.

Use skill assimilation when the user explicitly asks Pal to learn a skill, summarize a reusable workflow, sanitize an external skill, import SKILL.md content, or remember how to do a class of future tasks.

Use memory instead when the user teaches a stable fact, preference, past experience, one-off task result, or bug/repair case without asking to turn it into procedure.

If a past experience could become a workflow, create a skill candidate first. Do not auto-commit.

## Non-Goals

- no automatic learned skill extraction
- no direct artifact ID input for assimilation
- no `allowed-tools` support
- no direct execution from skill


### Scenario search

Search uses deduplicated Chinese/English terms, ignores English function words,
and matches Latin terms rather than arbitrary substrings. Compound identifiers
retain both their complete spelling and searchable components. Exact skill IDs
rank first; nonpositive matches are omitted. Searching returns metadata only;
load a matched manual only when its procedure is needed. An injectable result is
not a command to inject an unrelated manual.
