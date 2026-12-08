# Native endpoint hub lifecycle

hub_phase.inc is the sole native logical topology and
hub_publication_phase.inc describes exact candidate publication. The
value reducer uses only the Jacquard-generated edges, with explicit
resource and backlog guards, and the owner retains committed/candidate
snapshots on the channel owner lane. A candidate is observable for
synchronous channel visibility projection; committing consumes its
exact ticket and aborting discards it without changing the committed
snapshot. Neither operation admits a channel action or sends data.

The Python channel facade retains provider adapters, delivery buffers and
transport cleanup; the native composition selects this owner for every
physical endpoint hub. The legacy Python reducer is an independent oracle
for the complete finite snapshot/action/backlog domain.

Validation:

- native_channel_hub_test: native exception-disabled owner and guards.
- tests/test_native_channel_hub.py: actual Portal bridge exhaustive parity
  (every valid/invalid snapshot and action) and real ChannelRuntime drain,
  publication refusal, rollback and detach.
- spec/check_channel_hub.py: generate/check both Jacquard relations,
  actual TLC and exact publication safety with rejection mutants.
- The original spec/channel/EndpointHubLifecycle.tla remains the
  resource/lifecycle oracle with its generated legacy implementation
  relation.

This is the lifecycle component, not the complete independent native
Channel Runtime. Ingress/outbox and provider composition remain separate.
