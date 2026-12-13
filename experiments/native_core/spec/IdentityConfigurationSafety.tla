---- MODULE IdentityConfigurationSafety ----
EXTENDS HumanSessionPhase, Naturals
\* A bounded abstraction of the independent resident's identity projection.
\* A trusted local configuration operation can read or refresh the owner
\* while a joined human call is in flight. It cannot install a prompt epoch,
\* change a captured Compact successor, or run an ordinary generation.
Revisions == 0..2
Sources == {"configuration", "human", "model"}
VARIABLES persisted, valid, projection, epoch, committed, candidate, captured, publisher, publishedValid, reply, observed
vars == <<state,event,persisted,valid,projection,epoch,committed,candidate,captured,publisher,publishedValid,reply,observed>>
SafetyInit ==
  /\ Init /\ persisted=0 /\ valid=TRUE /\ projection=0 /\ epoch=0 /\ committed=0
  /\ candidate=3 /\ captured=3 /\ publisher="startup" /\ publishedValid=TRUE /\ reply=0 /\ observed=0
Lifecycle ==
  /\ Next /\ event' \in {"Configure","Initialize","Activate","Consume","Finish","Close"}
  /\ candidate'=(IF event'="Finish" THEN 3 ELSE candidate)
  /\ captured'=(IF event'="Finish" THEN 3 ELSE captured)
  /\ UNCHANGED <<persisted,valid,projection,epoch,committed,publisher,publishedValid,reply,observed>>
ExternalEdit ==
  /\ state \in {"Ready","Consuming"} /\ persisted<2
  /\ persisted'=persisted+1 /\ valid' \in BOOLEAN
  /\ UNCHANGED <<state,event,projection,epoch,committed,candidate,captured,publisher,publishedValid,reply,observed>>
Refresh ==
  /\ state \in {"Ready","Consuming"}
  /\ \E source \in Sources:
      /\ source="configuration" /\ valid
      /\ projection'=persisted /\ publisher'=source /\ publishedValid'=valid
  /\ UNCHANGED <<state,event,persisted,valid,epoch,committed,candidate,captured,reply,observed>>
Inspect ==
  /\ state \in {"Ready","Consuming"}
  /\ reply'=projection /\ observed'=projection
  /\ UNCHANGED <<state,event,persisted,valid,projection,epoch,committed,candidate,captured,publisher,publishedValid>>
Refusal ==
  /\ state \in {"Ready","Consuming"} /\ ~valid
  /\ UNCHANGED vars
CaptureCompact ==
  /\ state="Consuming" /\ candidate=3 /\ valid
  /\ candidate'=persisted /\ captured'=persisted
  /\ projection'=persisted /\ publisher'="compact" /\ publishedValid'=valid
  /\ UNCHANGED <<state,event,persisted,valid,epoch,committed,reply,observed>>
CommitCompact ==
  /\ state="Consuming" /\ candidate \in Revisions
  /\ epoch'=candidate /\ committed'=candidate /\ candidate'=3 /\ captured'=3
  /\ UNCHANGED <<state,event,persisted,valid,projection,publisher,publishedValid,reply,observed>>
SafetyNext == Lifecycle \/ ExternalEdit \/ Refresh \/ Inspect \/ Refusal \/ CaptureCompact \/ CommitCompact
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
EpochCommitted == epoch=committed
CandidatePinned == candidate=captured
OnlyTrustedPublication == publisher \in {"startup","configuration","compact"}
ValidPublication == publishedValid
InspectExact == reply=observed
====
