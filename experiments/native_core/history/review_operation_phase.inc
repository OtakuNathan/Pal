// One review business operation can span multiple SQLite transactions
// and a bounded external provider receipt. Only its exact owner may settle.
BEGIN_MACHINE(ReviewOperationPhase)
  STATE(Idle)
  STATE(Held)
  STATE(Closed)
  EVENT(Enter)
  EVENT(Leave)
  EVENT(Close)
  INIT(Idle)
  TERMINAL(Closed)
  ON(Idle, Enter, Held)
  ON(Held, Leave, Idle)
  ON(Idle, Close, Closed)
END_MACHINE
