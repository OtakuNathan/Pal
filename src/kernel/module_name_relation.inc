// Relative ownership of one module name and one exact generation ticket.
BEGIN_MACHINE(ModuleNameRelation)
  STATE(Vacant)
  STATE(Self)
  STATE(Other)
  EVENT(Claim)
  EVENT(Release)
  INIT(Vacant)
  ON(Vacant, Claim, Self)
  ON(Vacant, Release, Vacant)
  ON(Self, Release, Vacant)
  ON(Other, Release, Other)
END_MACHINE
