---- MODULE DialogueReferenceRetirementSafety ----
EXTENDS DialoguePhase
\* Existing Compact lifecycle. Reference ownership is a real local
\* admission obligation, checked before request and again at install.
\* clear covers execution results/snapshots, not ArtifactManager liveness.
\* Compact does not retire Artifact handlers or require a tombstone.
VARIABLES clear, preflight, submitted, installed
vars == <<state,event,clear,preflight,submitted,installed>>
SafetyInit ==
  /\ Init /\ clear \in BOOLEAN
  /\ preflight=FALSE /\ submitted=FALSE /\ installed=FALSE
Boot ==
  /\ Next /\ event' \in {"Restore","Restored"}
  /\ UNCHANGED <<clear,preflight,submitted,installed>>
Bind ==
  /\ clear /\ Next /\ event'="BindCompact"
  /\ preflight'=clear /\ submitted'=FALSE /\ installed'=FALSE
  /\ UNCHANGED clear
BeforeSubmit ==
  /\ Next /\ event' \in {"MeasureCompact","OpenCompact"}
  /\ UNCHANGED <<clear,preflight,submitted,installed>>
Submit ==
  /\ Next /\ event'="ObserveCompact" /\ submitted'=TRUE
  /\ UNCHANGED <<clear,preflight,installed>>
JoinAndStage ==
  /\ Next /\ event' \in {"JoinCompact","ArchiveCompact"}
  /\ UNCHANGED <<clear,preflight,submitted,installed>>
\* Even an earlier admitted request does not confer retirement authority.
NewObligation ==
  /\ state="CompactArchiving" /\ clear /\ ~installed
  /\ clear'=FALSE
  /\ UNCHANGED <<state,event,preflight,submitted,installed>>
Install ==
  /\ clear /\ Next /\ event'="SaveCompact" /\ installed'=TRUE
  /\ UNCHANGED <<clear,preflight,submitted>>
Finish ==
  /\ Next /\ event' \in {"ReconcileCompact","Finish","Fault"}
  /\ UNCHANGED <<clear,preflight,submitted,installed>>
SafetyNext == Boot \/ Bind \/ BeforeSubmit \/ Submit \/ JoinAndStage \/ NewObligation \/ Install \/ Finish
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SubmissionRequiresPreflight == submitted => preflight
RetirementRequiresRecheck == installed => clear
====
