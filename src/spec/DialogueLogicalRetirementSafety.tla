---- MODULE DialogueLogicalRetirementSafety ----
EXTENDS DialoguePhase
\* The generated Dialogue lifecycle owns admission and publication.
\* Abstract exact detached module preparation and source/payload checks.
VARIABLES physicalClear, prepared, submitted, sourceExact, payloadExact,
          historyPublished, logicalPublished, durableHistory, durableLogical, kept, resetting
vars == <<state,event,physicalClear,prepared,submitted,sourceExact,payloadExact,
          historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
SafetyInit ==
  /\ Init /\ physicalClear \in BOOLEAN /\ prepared=FALSE /\ submitted=FALSE
  /\ sourceExact=TRUE /\ payloadExact=TRUE
  /\ historyPublished=FALSE /\ logicalPublished=FALSE /\ durableHistory=FALSE /\ durableLogical=FALSE
  /\ kept=TRUE /\ resetting=FALSE
Boot ==
  /\ Next /\ event' \in {"Restore","Restored"}
  /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
Bind ==
  /\ physicalClear /\ Next /\ event'="BindCompact" /\ ~historyPublished
  /\ prepared'=TRUE /\ submitted'=FALSE /\ resetting'=FALSE
  /\ UNCHANGED <<physicalClear,sourceExact,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept>>
BeforeSubmit ==
  /\ Next /\ event' \in {"MeasureCompact","OpenCompact"}
  /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
Submit ==
  /\ Next /\ event'="ObserveCompact" /\ submitted'=TRUE
  /\ UNCHANGED <<physicalClear,prepared,sourceExact,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
JoinAndStage ==
  /\ Next /\ event' \in {"JoinCompact","ArchiveCompact"}
  /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
SourceChanged ==
  /\ state="CompactArchiving" /\ sourceExact /\ sourceExact'=FALSE
  /\ UNCHANGED <<state,event,physicalClear,prepared,submitted,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
PayloadChanged ==
  /\ state="CompactArchiving" /\ payloadExact /\ payloadExact'=FALSE
  /\ UNCHANGED <<state,event,physicalClear,prepared,submitted,sourceExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
Install ==
  /\ prepared /\ physicalClear /\ sourceExact /\ payloadExact /\ Next /\ event'="SaveCompact"
  /\ historyPublished'=TRUE /\ logicalPublished'=TRUE
  /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,durableHistory,durableLogical,kept,resetting>>
Save ==
  /\ Next /\ event'="ReconcileCompact" /\ historyPublished /\ logicalPublished
  /\ durableHistory'=TRUE /\ durableLogical'=TRUE
  /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,historyPublished,logicalPublished,kept,resetting>>
Reset ==
  /\ physicalClear /\ sourceExact /\ payloadExact /\ Next /\ event'="Reset" /\ ~historyPublished
  /\ prepared'=TRUE /\ resetting'=TRUE
  /\ UNCHANGED <<physicalClear,submitted,sourceExact,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept>>
ResetJoin ==
  /\ state="Resetting" /\ Next /\ event'="Finish" /\ prepared /\ resetting
  /\ historyPublished'=TRUE /\ logicalPublished'=TRUE /\ durableHistory'=TRUE /\ durableLogical'=TRUE /\ kept'=FALSE
  /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,resetting>>
Finish ==
  /\ Next /\ event' \in {"Finish","Fault"} /\ state# "Resetting"
  /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,historyPublished,logicalPublished,durableHistory,durableLogical,kept,resetting>>
SafetyNext == Boot \/ Bind \/ BeforeSubmit \/ Submit \/ JoinAndStage \/ SourceChanged \/ PayloadChanged \/ Install \/ Save \/ Reset \/ ResetJoin \/ Finish
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SubmissionNeedsOwner == submitted => prepared /\ physicalClear
PublicationNeedsProof == historyPublished => prepared /\ physicalClear /\ sourceExact /\ payloadExact
VisibleOwnershipAligned == historyPublished=logicalPublished
DurableOwnershipAligned == durableHistory=durableLogical
PreserveUnremoved == ~resetting => kept
====
