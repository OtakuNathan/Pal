// The low bit is also the state. The high 63 bits count completed pairs.
// A saturated counter refuses the carry instead of wrapping to zero.
BEGIN_ATOMIC_MACHINE(SerialNumber, std::uint64_t)
  STATE(Even)
  STATE(Odd)
  COUNTER(pairs)
  INIT(Even)
  INIT_PAYLOAD(0)
  OP_CAS(NextOdd, Even, Odd, KEEP)
  OP_CAS(NextEven, Odd, Even, INC)
END_ATOMIC_MACHINE
