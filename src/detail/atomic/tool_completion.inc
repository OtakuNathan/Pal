// An inline reply can precede return from the worker operation. Only
// the second distinct arrival may wake libuv. The owner retains its
// handle until the producer is back from uv_async_send.
BEGIN_ATOMIC_MACHINE(ToolCompletion, std::uint32_t)
  STATE(Pending)
  STATE(Submitted)
  STATE(Replied)
  STATE(Sending)
  STATE(Returned)
  INIT(Pending)
  TERMINAL(Returned)
  OP_CAS(Submit, Pending, Submitted, KEEP)
  OP_CAS(Reply, Pending, Replied, KEEP)
  OP_CAS(SubmitAfterReply, Replied, Sending, KEEP)
  OP_CAS(ReplyAfterSubmit, Submitted, Sending, KEEP)
  OP_CAS(SendReturned, Sending, Returned, KEEP)
END_ATOMIC_MACHINE
