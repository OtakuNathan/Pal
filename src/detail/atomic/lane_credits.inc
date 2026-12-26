// Independent resource credits, initialized by the owner before publication.
// Checked arithmetic refuses underflow and overflow.
BEGIN_ATOMIC_MACHINE(LaneCredits, std::size_t)
  STATE(Open)
  STATE(Closed)
  TERMINAL(Closed)
  COUNTER(available)
  INIT(Open)
  INIT_PAYLOAD(0)
  OP_CAS_WHEN_NONZERO(Acquire, Open, Open, DEC)
  OP_CAS(Return, Open, Open, INC)
  OP_CAS(Close, Open, Closed, KEEP)
END_ATOMIC_MACHINE
