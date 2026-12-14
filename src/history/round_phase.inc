// A draft is owner-local; only an explicit start/advance may re-anchor it.
BEGIN_MACHINE(HistoryRoundPhase)
  STATE(Idle)
  STATE(Open)
  EVENT(Start)
  EVENT(Update)
  EVENT(Advance)
  EVENT(Retire)
  INIT(Idle)
  ON(Idle, Start, Open)
  ON(Open, Update, Open)
  ON(Open, Advance, Open)
  ON(Open, Retire, Idle)
END_MACHINE
