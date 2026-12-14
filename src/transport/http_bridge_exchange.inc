// Admission stages an owning request; the first pull permits submission.
BEGIN_MACHINE(HttpBridgeExchange)
  STATE(Staged)
  STATE(Active)
  STATE(Settled)
  EVENT(Submit)
  EVENT(Settle)
  INIT(Staged)
  TERMINAL(Settled)
  ON(Staged, Submit, Active)
  ON(Staged, Settle, Settled)
  ON(Active, Settle, Settled)
END_MACHINE
