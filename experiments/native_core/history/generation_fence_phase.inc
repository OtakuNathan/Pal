// The writer lease may be released normally only after a complete durable
// fence; an abandoned token never authorizes implicit guard restoration.
BEGIN_MACHINE(GenerationFencePhase)
  STATE(Idle)
  STATE(Held)
  STATE(Released)
  STATE(Abandoned)
  EVENT(Acquire)
  EVENT(Release)
  EVENT(Abandon)
  INIT(Idle)
  TERMINAL(Released)
  TERMINAL(Abandoned)
  ON(Idle, Acquire, Held)
  ON(Idle, Abandon, Abandoned)
  ON(Held, Release, Released)
  ON(Held, Abandon, Abandoned)
END_MACHINE
