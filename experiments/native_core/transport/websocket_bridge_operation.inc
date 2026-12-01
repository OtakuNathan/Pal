// The blocking caller's receipt reservation. All accesses use the bridge
// mutex; lower ownership is not released before the joined callback.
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
