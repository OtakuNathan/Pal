// Each detached candidate is single-use; an owner-version guard decides
// whether publication remains eligible after external validation.
BEGIN_MACHINE(TurnPublication)
  STATE(Prepared)
  STATE(Published)
  STATE(Discarded)
  EVENT(Publish)
  EVENT(Discard)
  INIT(Prepared)
  TERMINAL(Published)
  TERMINAL(Discarded)
  ON(Prepared, Publish, Published)
  ON(Prepared, Discard, Discarded)
END_MACHINE
