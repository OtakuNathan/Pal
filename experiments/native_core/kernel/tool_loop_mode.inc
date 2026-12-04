// Orthogonal per-turn policy: accepting one termination recommendation
// cannot revoke the already published batch, and cannot be reset by a
// later result, compaction or generation.
BEGIN_MACHINE(ToolLoopMode)
  STATE(Looping)
  STATE(Finalization)
  EVENT(Finalize)
  INIT(Looping)
  TERMINAL(Finalization)
  ON(Looping, Finalize, Finalization)
END_MACHINE
