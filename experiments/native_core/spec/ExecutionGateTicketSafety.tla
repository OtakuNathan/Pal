---- MODULE ExecutionGateTicketSafety ----
EXTENDS ExecutionGateTicket
VARIABLE previous
SafetyInit == Init /\ previous=state
SafetyNext == Next /\ previous'=state
SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,previous>>
OneUse == previous \in AllowedTerminals => state=previous
ReleaseNeedsGrant == event="Release" => previous="Granted" /\ state="Released"
GrantNeedsQueue == event="Grant" => previous="Queued" /\ state="Granted"
RefuseNeedsQueue == event="Refuse" => previous="Queued" /\ state="Refused"
====
