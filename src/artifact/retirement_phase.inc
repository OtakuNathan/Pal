// A retirement attempt publishes one pending tombstone before an effect;
// settlement is terminal for that attempt. Durable pending debt can retry.
BEGIN_MACHINE(ArtifactRetirementPhase)
  STATE(Start)
  STATE(Pending)
  STATE(Failed)
  STATE(Done)
  EVENT(Publish)
  EVENT(Retain)
  EVENT(Complete)
  INIT(Start)
  TERMINAL(Failed)
  TERMINAL(Done)
  ON(Start, Publish, Pending)
  ON(Pending, Retain, Failed)
  ON(Pending, Complete, Done)
END_MACHINE
