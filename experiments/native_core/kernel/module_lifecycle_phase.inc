// One explicit module maintenance request, with exact owner selection and
// settlement. Extension callbacks execute outside this owner.
BEGIN_MACHINE(ModuleLifecyclePhase)
  STATE(Resolving)
  STATE(Calling)
  STATE(Done)
  EVENT(Select)
  EVENT(NoOwner)
  EVENT(Settle)
  EVENT(Abandon)
  INIT(Resolving)
  TERMINAL(Done)
  ON(Resolving, Select, Calling)
  ON(Resolving, NoOwner, Done)
  ON(Resolving, Abandon, Done)
  ON(Calling, Settle, Done)
  ON(Calling, Abandon, Done)
END_MACHINE
