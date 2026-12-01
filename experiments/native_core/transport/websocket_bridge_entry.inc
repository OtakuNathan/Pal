// Staged connection identity. Cancellation is not a lower receipt.
BEGIN_MACHINE(WebSocketBridgeEntry)
  STATE(Open)
  STATE(CancelRequested)
  STATE(Detached)
  EVENT(Cancel)
  EVENT(Detach)
  INIT(Open)
  TERMINAL(Detached)
  ON(Open, Cancel, CancelRequested)
  ON(CancelRequested, Cancel, CancelRequested)
  ON(Detached, Cancel, Detached)
  ON(CancelRequested, Detach, Detached)
END_MACHINE
