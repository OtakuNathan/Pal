---- MODULE PluginInventoryObservationSafety ----
EXTENDS ModuleBackgroundPhase
\* One admitted observation: the startup declaration and mounted lineage
\* remain independent of the worker's fresh, read-only declaration.
VARIABLES held, root, before, observation, receipt, joinedRoot, startup, mounted
vars == <<state,event,held,root,before,observation,receipt,joinedRoot,startup,mounted>>
SafetyInit ==
  /\ Init /\ held=FALSE /\ root \in BOOLEAN /\ before=FALSE
  /\ observation="none" /\ receipt="none" /\ joinedRoot=FALSE
  /\ startup=0 /\ mounted=0
Admit ==
  /\ receipt="none" /\ ~held /\ Next /\ event'="Acquire"
  /\ held'=TRUE /\ before'=root
  /\ UNCHANGED <<root,observation,receipt,joinedRoot,startup,mounted>>
Observe ==
  /\ held /\ before /\ observation="none"
  /\ observation' \in {"good","failed"}
  /\ UNCHANGED <<state,event,held,root,before,receipt,joinedRoot,startup,mounted>>
ChangeRoot ==
  /\ root'=~root
  /\ UNCHANGED <<state,event,held,before,observation,receipt,joinedRoot,startup,mounted>>
Join ==
  /\ held /\ (~before \/ observation# "none") /\ Next /\ event'="Close"
  /\ held'=FALSE /\ joinedRoot'=root
  /\ receipt'=IF before /\ root /\ observation="good" THEN "success" ELSE "refused"
  /\ UNCHANGED <<root,before,observation,startup,mounted>>
Retire ==
  /\ ~held /\ Next /\ event'="Retire"
  /\ UNCHANGED <<held,root,before,observation,receipt,joinedRoot,startup,mounted>>
SafetyNext == Admit \/ Observe \/ ChangeRoot \/ Join \/ Retire
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NoRetiredWork == state="Retired" => ~held
ReceiptRequiresObservation == receipt="success" => observation="good"
ReceiptRequiresAdmission == receipt="success" => before /\ joinedRoot
ReceiptSettlesLease == receipt# "none" => ~held
StableFacts == startup=0 /\ mounted=0
====
