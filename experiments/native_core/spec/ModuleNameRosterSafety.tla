---- MODULE ModuleNameRosterSafety ----
EXTENDS ModuleNameRelation, Naturals

(* One name; tickets distinguish successive owners. The finite actor
   observation is a guard classification, not a stored second owner. *)
VARIABLES owner, serial, selected, phase, previousOwner, previousSerial, last
vars == <<state,event,owner,serial,selected,phase,previousOwner,previousSerial,last>>

SafetyInit ==
  /\ Init /\ owner=0 /\ serial=0 /\ selected=0 /\ phase="Ready"
  /\ previousOwner=0 /\ previousSerial=0 /\ last="init"

Observe ==
  /\ phase="Ready" /\ selected' \in 0..3
  /\ state'=IF owner=0 THEN "Vacant" ELSE IF selected'=owner THEN "Self" ELSE "Other"
  /\ phase'="Observed" /\ last'="observe"
  /\ UNCHANGED <<event,owner,serial>>

ClaimName ==
  /\ phase="Observed" /\ serial<3
  /\ Next /\ event'="Claim"
  /\ serial'=serial+1 /\ owner'=serial'
  /\ phase'="Ready" /\ last'="claim"
  /\ UNCHANGED selected

ReleaseName ==
  /\ phase="Observed" /\ Next /\ event'="Release"
  /\ owner'=IF state="Self" THEN 0 ELSE owner
  /\ phase'="Ready" /\ last'="release"
  /\ UNCHANGED <<serial,selected>>

RefuseClaim ==
  /\ phase="Observed" /\ (state#"Vacant" \/ serial=3)
  /\ phase'="Ready" /\ last'="refused"
  /\ UNCHANGED <<state,event,owner,serial,selected>>

SafetyNext ==
  /\ (Observe \/ ClaimName \/ ReleaseName \/ RefuseClaim)
  /\ previousOwner'=owner /\ previousSerial'=serial

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
RosterType == /\ TypeOK /\ owner \in 0..3 /\ serial \in 0..3 /\ owner<=serial
              /\ selected \in 0..3 /\ phase \in {"Ready","Observed"}
FreshClaim == last="claim" => previousOwner=0 /\ owner=serial /\ serial=previousSerial+1
ExactRelease == last="release" => IF previousOwner#0 /\ selected=previousOwner THEN owner=0 ELSE owner=previousOwner
RefusalPreserves == last="refused" => owner=previousOwner /\ serial=previousSerial
====
