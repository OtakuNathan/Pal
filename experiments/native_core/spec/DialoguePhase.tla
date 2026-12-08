\* GENERATED from dialogue_phase.inc -- DO NOT EDIT
\* Extend DialoguePhase in a separate module for business properties.
---- MODULE DialoguePhase ----

VARIABLES state, event

States == {"Boot", "Restoring", "RestoreReconciling", "Ready", "Controlling", "Resetting", "Preparing", "Opening", "Observing", "Joining", "Saving", "HandoffChecking", "CompactBinding", "CompactPreparing", "CompactOpening", "CompactObserving", "CompactJoining", "OpaqueDriving", "OpaqueObserving", "OpaqueJoining", "OpaqueFinishing", "CompactArchiving", "CompactSaving", "CompactReconciling", "HandoffAdvising", "HandoffSelecting", "Faulted", "Closed"}
Events == {"Restore", "Restored", "ReconcileRestored", "Control", "Reset", "Begin", "Measure", "Open", "Observe", "Join", "Save", "CheckHandoff", "BindCompact", "MeasureCompact", "OpenCompact", "ObserveCompact", "JoinCompact", "DriveOpaque", "ObserveOpaque", "JoinOpaque", "FinishOpaque", "ArchiveCompact", "SaveCompact", "ReconcileCompact", "AdviseHandoff", "SelectHandoff", "Finish", "Fault", "Close"}
AllowedTerminals == {"Closed"}

Init == state = "Boot" /\ event = "NONE"

Next ==
  \/ /\ state = "Boot" /\ state' = "Restoring" /\ event' = "Restore"
  \/ /\ state = "Restoring" /\ state' = "Ready" /\ event' = "Restored"
  \/ /\ state = "Restoring" /\ state' = "RestoreReconciling" /\ event' = "ReconcileRestored"
  \/ /\ state = "RestoreReconciling" /\ state' = "Ready" /\ event' = "Restored"
  \/ /\ state = "RestoreReconciling" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "Resetting" /\ event' = "Reset"
  \/ /\ state = "Resetting" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Resetting" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "Controlling" /\ event' = "Control"
  \/ /\ state = "Controlling" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Controlling" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "Preparing" /\ event' = "Begin"
  \/ /\ state = "Preparing" /\ state' = "Preparing" /\ event' = "Measure"
  \/ /\ state = "Preparing" /\ state' = "Opening" /\ event' = "Open"
  \/ /\ state = "Opening" /\ state' = "Observing" /\ event' = "Observe"
  \/ /\ state = "Opening" /\ state' = "Joining" /\ event' = "Join"
  \/ /\ state = "Observing" /\ state' = "Observing" /\ event' = "Observe"
  \/ /\ state = "Observing" /\ state' = "Joining" /\ event' = "Join"
  \/ /\ state = "Preparing" /\ state' = "Saving" /\ event' = "Save"
  \/ /\ state = "Opening" /\ state' = "Saving" /\ event' = "Save"
  \/ /\ state = "Joining" /\ state' = "Saving" /\ event' = "Save"
  \/ /\ state = "Preparing" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Opening" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Joining" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Saving" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "Boot" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Restoring" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Preparing" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Opening" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Observing" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Joining" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Saving" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "HandoffChecking" /\ event' = "CheckHandoff"
  \/ /\ state = "HandoffChecking" /\ state' = "CompactBinding" /\ event' = "BindCompact"
  \/ /\ state = "HandoffChecking" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "HandoffChecking" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Ready" /\ state' = "CompactBinding" /\ event' = "BindCompact"
  \/ /\ state = "CompactBinding" /\ state' = "CompactPreparing" /\ event' = "MeasureCompact"
  \/ /\ state = "CompactPreparing" /\ state' = "CompactOpening" /\ event' = "OpenCompact"
  \/ /\ state = "CompactOpening" /\ state' = "CompactObserving" /\ event' = "ObserveCompact"
  \/ /\ state = "CompactObserving" /\ state' = "CompactJoining" /\ event' = "JoinCompact"
  \/ /\ state = "CompactPreparing" /\ state' = "OpaqueDriving" /\ event' = "DriveOpaque"
  \/ /\ state = "OpaqueDriving" /\ state' = "OpaqueDriving" /\ event' = "DriveOpaque"
  \/ /\ state = "OpaqueDriving" /\ state' = "OpaqueObserving" /\ event' = "ObserveOpaque"
  \/ /\ state = "OpaqueObserving" /\ state' = "OpaqueObserving" /\ event' = "ObserveOpaque"
  \/ /\ state = "OpaqueDriving" /\ state' = "OpaqueJoining" /\ event' = "JoinOpaque"
  \/ /\ state = "OpaqueObserving" /\ state' = "OpaqueJoining" /\ event' = "JoinOpaque"
  \/ /\ state = "OpaqueJoining" /\ state' = "OpaqueDriving" /\ event' = "DriveOpaque"
  \/ /\ state = "OpaqueDriving" /\ state' = "CompactArchiving" /\ event' = "ArchiveCompact"
  \/ /\ state = "CompactPreparing" /\ state' = "OpaqueFinishing" /\ event' = "FinishOpaque"
  \/ /\ state = "OpaqueDriving" /\ state' = "OpaqueFinishing" /\ event' = "FinishOpaque"
  \/ /\ state = "OpaqueJoining" /\ state' = "OpaqueFinishing" /\ event' = "FinishOpaque"
  \/ /\ state = "OpaqueFinishing" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "OpaqueDriving" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "OpaqueDriving" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "OpaqueObserving" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "OpaqueJoining" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "OpaqueFinishing" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactJoining" /\ state' = "CompactArchiving" /\ event' = "ArchiveCompact"
  \/ /\ state = "CompactArchiving" /\ state' = "CompactSaving" /\ event' = "SaveCompact"
  \/ /\ state = "CompactSaving" /\ state' = "CompactReconciling" /\ event' = "ReconcileCompact"
  \/ /\ state = "CompactObserving" /\ state' = "CompactObserving" /\ event' = "ObserveCompact"
  \/ /\ state = "CompactOpening" /\ state' = "CompactJoining" /\ event' = "JoinCompact"
  \/ /\ state = "CompactBinding" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "CompactPreparing" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "CompactOpening" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "CompactJoining" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "CompactReconciling" /\ state' = "HandoffAdvising" /\ event' = "AdviseHandoff"
  \/ /\ state = "HandoffAdvising" /\ state' = "HandoffSelecting" /\ event' = "SelectHandoff"
  \/ /\ state = "HandoffAdvising" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "HandoffSelecting" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "HandoffAdvising" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "HandoffSelecting" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactReconciling" /\ state' = "Ready" /\ event' = "Finish"
  \/ /\ state = "CompactBinding" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactPreparing" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactOpening" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactObserving" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactJoining" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactArchiving" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactSaving" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "CompactReconciling" /\ state' = "Faulted" /\ event' = "Fault"
  \/ /\ state = "Boot" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Ready" /\ state' = "Closed" /\ event' = "Close"
  \/ /\ state = "Faulted" /\ state' = "Closed" /\ event' = "Close"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
