// A provider callback receives one immutable queue head at a time.
// New appends cannot rewrite it before its exact settlement.
BEGIN_MACHINE(ChannelDeliveryClaimPhase)
  STATE(Idle)
  STATE(InFlight)
  EVENT(Claim)
  EVENT(Accept)
  EVENT(Retain)
  EVENT(Retry)
  INIT(Idle)
  ON(Idle, Claim, InFlight)
  ON(InFlight, Accept, Idle)
  ON(InFlight, Retain, Idle)
  ON(InFlight, Retry, Idle)
END_MACHINE
