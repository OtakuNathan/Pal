// Idempotent signal delivered from one owner to another. The reset is
// exclusive to a joined consumer at the corresponding operation boundary.
BEGIN_ATOMIC_MACHINE(LaneNotification, std::uint32_t)
  STATE(Clear)
  STATE(Sent)
  INIT(Clear)
  OP_CAS(Notify, Clear, Sent, KEEP)
  OP_CAS(Reset, Sent, Clear, KEEP)
END_ATOMIC_MACHINE
