// The single writer seals the old slot before publishing a replacement.
// Readers admitted before retirement may still be projecting a value.
BEGIN_ATOMIC_MACHINE(PublicationSlot, std::size_t)
  STATE(Writing)
  STATE(Published)
  STATE(Retired)
  INIT(Writing)
  COUNTER(readers)
  OP_CAS_WHEN_ZERO(Open, Writing, Published, KEEP)
  OP_CAS(Read, Published, Published, INC)
  OP_CAS(Retire, Published, Retired, KEEP)
  OP_CAS_WHEN_NONZERO(ReturnLive, Published, Published, DEC)
  OP_CAS_WHEN_NONZERO(ReturnOld, Retired, Retired, DEC)
  OP_CAS_WHEN_ZERO(Reuse, Retired, Writing, KEEP)
END_ATOMIC_MACHINE
