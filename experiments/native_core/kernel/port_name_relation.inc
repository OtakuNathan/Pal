// Relative ownership of a service binding. Publication may replace a value;
// withdrawal may remove only the exact observed binding token.
BEGIN_MACHINE(PortNameRelation)
  STATE(Vacant)
  STATE(Self)
  STATE(Other)
  EVENT(Publish)
  EVENT(Withdraw)
  INIT(Vacant)
  ON(Vacant, Publish, Self)
  ON(Self, Publish, Self)
  ON(Other, Publish, Self)
  ON(Vacant, Withdraw, Vacant)
  ON(Self, Withdraw, Vacant)
  ON(Other, Withdraw, Other)
END_MACHINE
