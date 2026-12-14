// One exact SQLite review transaction; data callbacks do not own its phase.
BEGIN_MACHINE(ReviewStorePhase)
  STATE(Idle)
  STATE(Active)
  EVENT(Begin)
  EVENT(Commit)
  EVENT(Abort)
  INIT(Idle)
  ON(Idle, Begin, Active)
  ON(Active, Commit, Idle)
  ON(Active, Abort, Idle)
END_MACHINE
