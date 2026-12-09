// One plugin name has exactly one retained generation or pre-generation
// rollback debt. Physical cleanup receipts are external guards.
BEGIN_MACHINE(PluginMembershipPhase)
  STATE(Vacant)
  STATE(Generation)
  STATE(Rollback)
  EVENT(ClaimGeneration)
  EVENT(ClaimRollback)
  EVENT(ReleaseGeneration)
  EVENT(ReleaseRollback)
  INIT(Vacant)
  ON(Vacant, ClaimGeneration, Generation)
  ON(Vacant, ClaimRollback, Rollback)
  ON(Generation, ReleaseGeneration, Vacant)
  ON(Rollback, ReleaseRollback, Vacant)
END_MACHINE
