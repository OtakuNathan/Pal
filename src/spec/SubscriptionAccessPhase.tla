\* GENERATED from subscription_access_phase.inc -- DO NOT EDIT
\* Extend SubscriptionAccessPhase in a separate module for business properties.
---- MODULE SubscriptionAccessPhase ----

VARIABLES state, event

States == {"Acquiring", "Held", "Refreshing", "Committing", "Releasing", "Joined"}
Events == {"Acquired", "AcquireFailed", "Refresh", "RefreshJoined", "Commit", "Release", "Settled"}
AllowedTerminals == {"Joined"}

Init == state = "Acquiring" /\ event = "NONE"

Next ==
  \/ /\ state = "Acquiring" /\ state' = "Held" /\ event' = "Acquired"
  \/ /\ state = "Acquiring" /\ state' = "Joined" /\ event' = "AcquireFailed"
  \/ /\ state = "Held" /\ state' = "Refreshing" /\ event' = "Refresh"
  \/ /\ state = "Refreshing" /\ state' = "Held" /\ event' = "RefreshJoined"
  \/ /\ state = "Held" /\ state' = "Committing" /\ event' = "Commit"
  \/ /\ state = "Held" /\ state' = "Releasing" /\ event' = "Release"
  \/ /\ state = "Committing" /\ state' = "Joined" /\ event' = "Settled"
  \/ /\ state = "Releasing" /\ state' = "Joined" /\ event' = "Settled"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
