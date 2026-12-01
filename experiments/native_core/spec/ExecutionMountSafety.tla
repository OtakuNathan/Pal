---- MODULE ExecutionMountSafety ----
EXTENDS ExecutionMountPhase
VARIABLE previous
SafetyInit == Init /\ previous=state
SafetyNext == Next /\ previous'=state
SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,previous>>
NoRevival == previous="Revoked" => state="Revoked"
PublishNeedsPrepare == event="Publish" => previous="Prepared" /\ state="Published"
PrivateNeedsPrepare == event="ActivatePrivate" => previous="Prepared" /\ state="Private"
RevokeTerminates == event="Revoke" => state="Revoked"
====
