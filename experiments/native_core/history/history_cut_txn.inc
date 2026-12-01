// One reservation, one terminal disposition; immutable cut data is not a
// finite state. The owner prepares next metadata before physical publication.
BEGIN_MACHINE(HistoryCutTxn)
  STATE(Idle)
  STATE(Prepared)
  EVENT(Prepare)
  EVENT(Publish)
  EVENT(Abort)
  INIT(Idle)
  ON(Idle, Prepare, Prepared)
  ON(Prepared, Publish, Idle)
  ON(Prepared, Abort, Idle)
END_MACHINE
