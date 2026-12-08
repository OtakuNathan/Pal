// One selected-provider generation binding at a time. External repository
// effects run outside the owner and must return the exact admission receipt.
BEGIN_MACHINE(L3BindingPhase)
  STATE(Idle)
  STATE(Binding)
  EVENT(Begin)
  EVENT(Commit)
  EVENT(Abort)
  INIT(Idle)
  ON(Idle, Begin, Binding)
  ON(Binding, Commit, Idle)
  ON(Binding, Abort, Idle)
END_MACHINE
