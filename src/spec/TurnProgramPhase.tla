\* GENERATED from turn_program_phase.inc -- DO NOT EDIT
\* Extend TurnProgramPhase in a separate module for business properties.
---- MODULE TurnProgramPhase ----

VARIABLES state, event

States == {"Open", "Preflight", "Interject", "Generate", "Compact", "Accept", "PresentUpdate", "Invoke", "Seal", "Reply", "Close", "Released"}
Events == {"Opened", "ReplyReady", "NeedsCompact", "InterjectReady", "GenerateReady", "Interjected", "DraftReady", "CompactInstalled", "CompactUnchanged", "UpdateReady", "CallsReady", "SealReady", "NextRound", "Finish", "Release"}
AllowedTerminals == {"Released"}

Init == state = "Open" /\ event = "NONE"

Next ==
  \/ /\ state = "Open" /\ state' = "Preflight" /\ event' = "Opened"
  \/ /\ state = "Preflight" /\ state' = "Reply" /\ event' = "ReplyReady"
  \/ /\ state = "Preflight" /\ state' = "Compact" /\ event' = "NeedsCompact"
  \/ /\ state = "Preflight" /\ state' = "Interject" /\ event' = "InterjectReady"
  \/ /\ state = "Preflight" /\ state' = "Generate" /\ event' = "GenerateReady"
  \/ /\ state = "Interject" /\ state' = "Preflight" /\ event' = "Interjected"
  \/ /\ state = "Generate" /\ state' = "Reply" /\ event' = "ReplyReady"
  \/ /\ state = "Generate" /\ state' = "Compact" /\ event' = "NeedsCompact"
  \/ /\ state = "Generate" /\ state' = "Accept" /\ event' = "DraftReady"
  \/ /\ state = "Compact" /\ state' = "Reply" /\ event' = "ReplyReady"
  \/ /\ state = "Compact" /\ state' = "Interject" /\ event' = "InterjectReady"
  \/ /\ state = "Compact" /\ state' = "Preflight" /\ event' = "CompactInstalled"
  \/ /\ state = "Compact" /\ state' = "Preflight" /\ event' = "CompactUnchanged"
  \/ /\ state = "Accept" /\ state' = "PresentUpdate" /\ event' = "UpdateReady"
  \/ /\ state = "Accept" /\ state' = "Invoke" /\ event' = "CallsReady"
  \/ /\ state = "Accept" /\ state' = "Seal" /\ event' = "SealReady"
  \/ /\ state = "PresentUpdate" /\ state' = "Invoke" /\ event' = "CallsReady"
  \/ /\ state = "PresentUpdate" /\ state' = "Seal" /\ event' = "SealReady"
  \/ /\ state = "Invoke" /\ state' = "Invoke" /\ event' = "CallsReady"
  \/ /\ state = "Invoke" /\ state' = "Seal" /\ event' = "SealReady"
  \/ /\ state = "Seal" /\ state' = "Reply" /\ event' = "ReplyReady"
  \/ /\ state = "Seal" /\ state' = "Preflight" /\ event' = "NextRound"
  \/ /\ state = "Open" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Preflight" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Interject" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Generate" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Compact" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Accept" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "PresentUpdate" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Invoke" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Seal" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Reply" /\ state' = "Close" /\ event' = "Finish"
  \/ /\ state = "Close" /\ state' = "Released" /\ event' = "Release"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
