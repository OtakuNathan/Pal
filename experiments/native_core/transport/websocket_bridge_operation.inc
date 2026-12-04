// The compatibility caller's exact receipt reservation. The FF owner alone
// changes this relation; lower ownership persists through the joined callback.
BEGIN_MACHINE(WebSocketBridgeOperation)
  STATE(Idle)
  STATE(Queued)
  STATE(Lower)
  STATE(Ready)
  EVENT(Queue)
  EVENT(Borrow)
  EVENT(CompleteQueued)
  EVENT(CompleteLower)
  EVENT(Take)
  INIT(Idle)
  ON(Idle, Queue, Queued)
  ON(Queued, Borrow, Lower)
  ON(Queued, CompleteQueued, Ready)
  ON(Lower, CompleteLower, Ready)
  ON(Ready, Take, Idle)
END_MACHINE
