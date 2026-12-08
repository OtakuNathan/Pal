// A provider callback receives one immutable queue head at a time.
// New appends cannot rewrite it before its exact settlement.
BEGIN_MACHINE(ChannelDeliveryClaimPhase)
  STATE(Idle)
  STATE(InFlight)
  EVENT(Claim)
  EVENT(Accept)
  EVENT(Retain)
  INIT(Idle)
  ON(Idle, Claim, InFlight)
  ON(InFlight, Accept, Idle)
  ON(InFlight, Retain, Idle)
END_MACHINE
