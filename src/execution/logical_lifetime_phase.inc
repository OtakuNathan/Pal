BEGIN_MACHINE(LogicalLifetimePhase)
  STATE(Live)
  STATE(Retired)
  EVENT(Retire)
  INIT(Live)
  TERMINAL(Retired)
  ON(Live, Retire, Retired)
END_MACHINE
