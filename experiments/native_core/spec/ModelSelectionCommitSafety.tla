---- MODULE ModelSelectionCommitSafety ----
EXTENDS ModelSelectionCommitPhase, Naturals
VARIABLES access, rearmed, retired, authorized, committed, published, matches,
          priorAccess, priorRearmed, priorRetired, priorCommitted, last

(* Cold effects return receipts. The configuration guard represents the
   exact active endpoint, settings generation and endpoint digest checked
   inside the storage transaction. Failure cannot undo a settled effect. *)
SafetyInit ==
  /\ Init
  /\ access=FALSE /\ rearmed=FALSE /\ retired=FALSE /\ authorized=FALSE
  /\ committed=FALSE /\ published=FALSE /\ matches=TRUE
  /\ priorAccess=FALSE /\ priorRearmed=FALSE /\ priorRetired=FALSE /\ priorCommitted=FALSE
  /\ last="init"

Effect ==
  /\ \E action \in Events:
       /\ Next /\ event'=action
       /\ (action="AuthorizeSettings" => matches)
       /\ access'=IF action="Access" THEN TRUE ELSE access
       /\ (IF action="Access" THEN rearmed' \in BOOLEAN ELSE rearmed'=rearmed)
       /\ retired'=IF action="Retire" THEN TRUE ELSE retired
       /\ authorized'=IF action="AuthorizeSettings" THEN matches ELSE authorized
       /\ committed'=IF action="CommitSettings" THEN TRUE ELSE committed
       /\ published'=IF action="Publish" THEN TRUE ELSE published
       /\ last'=action
  /\ UNCHANGED matches

ExternalChange ==
  /\ state \in {"Prepared","AccessSettled","TransportRetired"}
  /\ matches'=~matches /\ last'="external"
  /\ UNCHANGED <<state,event,access,rearmed,retired,authorized,committed,published>>

SafetyNext ==
  /\ (Effect \/ ExternalChange)
  /\ priorAccess'=access /\ priorRearmed'=rearmed
  /\ priorRetired'=retired /\ priorCommitted'=committed

SafetySpec ==
  SafetyInit /\ [][SafetyNext]_<<state,event,access,rearmed,retired,authorized,
    committed,published,matches,priorAccess,priorRearmed,priorRetired,priorCommitted,last>>

PublishRequiresCommit == published => committed
SettingsRequireCAS == committed => authorized
RetirementRequiresAccess == retired => access
AuthorizationRequiresRetirement == authorized => retired
NoCASConflict == last="AuthorizeSettings" => matches
SettledEffectsRemain ==
  /\ (priorAccess => access) /\ (priorRearmed => rearmed)
  /\ (priorRetired => retired) /\ (priorCommitted => committed)
====
