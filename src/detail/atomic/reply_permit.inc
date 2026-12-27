// A slot published to one synchronous caller, one winning producer (or
// refusal), and one return to the free list. Check the full incarnation
// after winning Consume. Never truncate it to a packed generation field.
BEGIN_ATOMIC_MACHINE(ReplyPermit, std::uint32_t)
  STATE(Free)
  STATE(Reserved)
  STATE(Consumed)
  INIT(Free)
  OP_CAS(Reserve, Free, Reserved, KEEP)
  OP_CAS(Consume, Reserved, Consumed, KEEP)
  OP_CAS(Return, Consumed, Free, KEEP)
END_ATOMIC_MACHINE
