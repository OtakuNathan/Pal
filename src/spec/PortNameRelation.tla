\* GENERATED from port_name_relation.inc -- DO NOT EDIT
\* Extend PortNameRelation in a separate module for business properties.
---- MODULE PortNameRelation ----

VARIABLES state, event

States == {"Vacant", "Self", "Other"}
Events == {"Publish", "Withdraw"}
AllowedTerminals == {}

Init == state = "Vacant" /\ event = "NONE"

Next ==
  \/ /\ state = "Vacant" /\ state' = "Self" /\ event' = "Publish"
  \/ /\ state = "Self" /\ state' = "Self" /\ event' = "Publish"
  \/ /\ state = "Other" /\ state' = "Self" /\ event' = "Publish"
  \/ /\ state = "Vacant" /\ state' = "Vacant" /\ event' = "Withdraw"
  \/ /\ state = "Self" /\ state' = "Vacant" /\ event' = "Withdraw"
  \/ /\ state = "Other" /\ state' = "Other" /\ event' = "Withdraw"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
