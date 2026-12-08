// Projection is synchronous and may refuse. Only the exact candidate can
// be committed or discarded; no caller can set an arbitrary prior state.
BEGIN_MACHINE(ChannelHubPublicationPhase)
  STATE(Idle)
  STATE(Pending)
  EVENT(Prepare)
  EVENT(Commit)
  EVENT(Abort)
  INIT(Idle)
  ON(Idle, Prepare, Pending)
  ON(Pending, Commit, Idle)
  ON(Pending, Abort, Idle)
END_MACHINE
