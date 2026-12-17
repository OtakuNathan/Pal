// Owner-visible lifecycle of the queued tool-round checkpoint receipt.
// Lane task admission and exact ordering stay outside this topology; an
// admitted queued receipt is never durable until a barrier or flush joins.
BEGIN_MACHINE(RoundQueuePhase)
  STATE(Empty)
  STATE(Queued)
  STATE(Faulted)
  EVENT(Queue)
  EVENT(FlushJoined)
  EVENT(BarrierJoined)
  EVENT(StorageFailed)
  EVENT(Clear)
  INIT(Empty)
  ON(Empty, Queue, Queued)
  ON(Queued, Queue, Queued)
  ON(Queued, FlushJoined, Empty)
  ON(Queued, BarrierJoined, Empty)
  ON(Queued, StorageFailed, Faulted)
  ON(Faulted, Clear, Empty)
END_MACHINE
