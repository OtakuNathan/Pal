BEGIN_MACHINE(ArchiveAdmissionPhase)
  STATE(Prepared)
  STATE(Committed)
  EVENT(Authorize)
  INIT(Prepared)
  TERMINAL(Committed)
  ON(Prepared, Authorize, Committed)
END_MACHINE
