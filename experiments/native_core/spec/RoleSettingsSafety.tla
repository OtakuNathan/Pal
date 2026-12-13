---- MODULE RoleSettingsSafety ----
EXTENDS RoleSettingsPhase, Naturals
\* One outer local transaction with one bounded nested savepoint.
\* A terminal attempt never confers a host-database write.
VARIABLES depth, live, outer, inner, receipt, last
vars == <<state,event,depth,live,outer,inner,receipt,last>>
SafetyInit ==
  /\ Init /\ depth=0 /\ live=0 /\ outer=0 /\ inner=0
  /\ receipt=0 /\ last="init"
BeginOuter ==
  /\ state="Start" /\ Next /\ event'="Begin"
  /\ depth'=1 /\ outer'=live /\ last'="begin"
  /\ UNCHANGED <<live,inner,receipt>>
EditOuter ==
  /\ state="Open" /\ depth=1 /\ outer' \in 0..2
  /\ last'="edit" /\ UNCHANGED <<state,event,depth,live,inner,receipt>>
BeginInner ==
  /\ state="Open" /\ depth=1 /\ depth'=2 /\ inner'=outer
  /\ last'="nested" /\ UNCHANGED <<state,event,live,outer,receipt>>
EditInner ==
  /\ state="Open" /\ depth=2 /\ inner' \in 0..2
  /\ last'="edit" /\ UNCHANGED <<state,event,depth,live,outer,receipt>>
FinishInner ==
  /\ state="Open" /\ depth=2 /\ receipt' \in {1,2} /\ receipt'=2
  /\ depth'=1 /\ outer' \in {outer,inner} /\ last'="inner"
  /\ UNCHANGED <<state,event,live,inner>>
FinishOuter ==
  /\ state="Open" /\ depth=1 /\ receipt' \in {1,2} /\ receipt'=1
  /\ Next /\ depth'=0 /\ last'="outer"
  /\ live' = IF event'="Commit" THEN outer ELSE live
  /\ UNCHANGED <<outer,inner>>
Refuse == /\ state="Open" /\ UNCHANGED vars
SafetyNext == BeginOuter \/ EditOuter \/ BeginInner \/ EditInner \/ FinishInner \/ FinishOuter \/ Refuse
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoPrematurePublication == state#"Committed" => live=0
ExactReceipt == (last="inner" => receipt=2) /\ (last="outer" => receipt=1)
DepthOwnership == (state="Open" => depth \in {1,2}) /\ (state#"Open" => depth=0)
====
