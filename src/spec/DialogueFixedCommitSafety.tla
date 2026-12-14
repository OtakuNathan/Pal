---- MODULE DialogueFixedCommitSafety ----
EXTENDS DialoguePhase, Naturals
\* Abstract fixed epoch identities, not profile content or disk encryption.
\* The existing Compact/Archive safety models cover the physical receipt
\* joins. Restart below models a new process, not a new runtime transition.
VARIABLES db, live, durable, candidate, staged, used
vars == <<state,event,db,live,durable,candidate,staged,used>>
SafetyInit ==
  /\ Init /\ db \in 1..3 /\ durable=1 /\ live=0
  /\ candidate=0 /\ staged=0 /\ used=0
Edit ==
  /\ db' \in 1..3
  /\ UNCHANGED <<state,event,live,durable,candidate,staged,used>>
Restore ==
  /\ Next /\ event'="Restore"
  /\ UNCHANGED <<db,live,durable,candidate,staged,used>>
Restored ==
  /\ Next /\ event'="Restored"
  /\ live'=durable
  /\ UNCHANGED <<db,durable,candidate,staged,used>>
Bind ==
  /\ Next /\ event'="BindCompact" /\ state="Ready"
  /\ candidate'=db /\ staged'=0 /\ used'=0
  /\ UNCHANGED <<db,live,durable>>
Progress ==
  /\ Next /\ event' \in {"MeasureCompact","OpenCompact","ObserveCompact","JoinCompact"}
  /\ UNCHANGED <<db,live,durable,candidate,staged,used>>
Stage ==
  /\ candidate#0 /\ Next /\ event'="ArchiveCompact"
  /\ staged'=candidate
  /\ UNCHANGED <<db,live,durable,candidate,used>>
Install ==
  /\ staged#0 /\ Next /\ event'="SaveCompact"
  /\ live'=staged
  /\ UNCHANGED <<db,durable,candidate,staged,used>>
SaveJoin ==
  /\ state="CompactSaving" /\ staged#0
  /\ durable'=live
  /\ UNCHANGED <<state,event,db,live,candidate,staged,used>>
Reconcile ==
  /\ live=durable /\ Next /\ event'="ReconcileCompact"
  /\ UNCHANGED <<db,live,durable,candidate,staged,used>>
Finish ==
  /\ Next /\ event'="Finish"
  /\ candidate'=0 /\ staged'=0 /\ used'=0
  /\ UNCHANGED <<db,live,durable>>
HumanOpening ==
  /\ Next /\ event'\in {"Begin","RecordOpened","SaveOpening","OpeningSaveJoined","OpeningSaveRefused"} /\ live#0
  /\ UNCHANGED <<db,live,durable,candidate,staged,used>>
HumanTurn ==
  /\ Next /\ event'="PrepareRecord" /\ live#0
  /\ used'=live
  /\ UNCHANGED <<db,live,durable,candidate,staged>>
Crash ==
  /\ state#"Boot"
  /\ state'="Boot" /\ event'="NONE"
  /\ live'=0 /\ candidate'=0 /\ staged'=0 /\ used'=0
  /\ UNCHANGED <<db,durable>>
SafetyNext == Edit \/ Restore \/ Restored \/ Bind \/ Progress \/ Stage \/ Install \/
              SaveJoin \/ Reconcile \/ Finish \/ HumanOpening \/ HumanTurn \/ Crash
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
StagedExact == staged#0 => staged=candidate
InstalledExact == state \in {"CompactSaving","CompactReconciling"} => live=staged /\ staged#0
BeforeInstall == state \in {"Ready","OpeningRecord","OpenedRecord","SavingOpening","OpeningSettled","Preparing","Prepared","Draft","ClosingRecord","SealingRound","RoundSettled","CompactBinding","CompactPreparing","CompactOpening","CompactObserving","CompactJoining","CompactArchiving"} => live=durable
GenerationExact == used#0 => used=durable
====
