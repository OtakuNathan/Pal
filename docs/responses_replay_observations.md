# Responses replay observations · 2026-12-29 UTC

Synthetic HTTP Responses probes on one installation, using API keys and low
reasoning effort. These observations do not grant replay permission. Other
credentials, routing, model revisions and histories require independent checks.
OpenRouter's upstream provider was unconfirmed. No ChatGPT WebSocket route
was tested.

| Symbol | Endpoint |
|---|---|
| A | `openai-gpt-6-luna` |
| B | `openrouter-openai/gpt-6-luna` |
| S | `openai-gpt-6.2-sol` |

| Direction | Tool history | Encrypted reasoning with tool history | Native compaction |
|---|---|---|---|
| A → B | Pass | Pass | Pass |
| B → A | Pass | Rejected 3/3 | Unknown, source HTTP 404 |
| A → S | Pass | Pass | Pass |
| S → A | Pass | Unknown, 1 mismatch and 1 pass | Pass |

Each replay used a successful source control and a fresh request without a
previous response ID. Tool tests checked an exact synthetic ticket. The
reasoning check demonstrates acceptance of an encrypted item alongside a
visible tool result. It cannot prove that a gateway preserved the item or that
a model used hidden reasoning. For B → A the target returned HTTP 400
`invalid_encrypted_content` three times. Removing only the reasoning item
succeeded in both diagnostic controls. Never remove items from real history
to force a switch. The compaction test recovered a ticket absent from the
visible compact output. B could not produce a block, leaving A's ability to
consume one untested.

## Cache samples

The 26 streaming requests used an explicit 30-minute breakpoint, independent
synthetic prefixes per direction and the same cache key within each sequence.
Read counts below are tokens. Each source began cold. Each first target wrote
the same number of tokens as its repeat read. The fixed-input controls also
omitted the optional gateway session ID.

| Input | Direction | Source repeat | Target first | Target repeat | Return to source |
|---|---|---:|---:|---:|---:|
| Changing suffix | A → B | 3983 | 0 | 3983 | — |
| Changing suffix | B → A | 3982 | 0 | 3982 | — |
| Changing suffix | A → S | 3982 | 0 | 3982 | — |
| Changing suffix | S → A | 3985 | 0 | 3985 | — |
| Fixed | A → B | 3982 | 0 | 3982 | 3982 |
| Fixed | B → A | 3986 | 0 | 3986 | 3986 |

Budget for a cold switch. The two short return trips do not establish cache
lifetime or cross-provider sharing. The operator CLI displays local evidence
with `pal llm probe-compatibility --from SOURCE --to TARGET --runtime-root ROOT`.
Preview is free. Live replay checks with `--accept-cost` incur charges and do
not repeat this cache experiment.
