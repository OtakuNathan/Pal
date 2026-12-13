\* GENERATED from module_name_relation.inc -- DO NOT EDIT
\* Extend ModuleNameRelation in a separate module for business properties.
---- MODULE ModuleNameRelation ----

VARIABLES state, event

States == {"Vacant", "Self", "Other"}
Events == {"Claim", "Release"}
AllowedTerminals == {}

Init == state = "Vacant" /\ event = "NONE"

Next ==
  \/ /\ state = "Vacant" /\ state' = "Self" /\ event' = "Claim"
  \/ /\ state = "Vacant" /\ state' = "Vacant" /\ event' = "Release"
  \/ /\ state = "Self" /\ state' = "Vacant" /\ event' = "Release"
  \/ /\ state = "Other" /\ state' = "Other" /\ event' = "Release"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
