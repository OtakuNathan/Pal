\* GENERATED from interaction_step_phase.inc -- DO NOT EDIT
\* Extend InteractionStepPhase in a separate module for business properties.
---- MODULE InteractionStepPhase ----

VARIABLES state, event

States == {"Waiting", "BetweenSteps", "StepOpen", "Settled"}
Events == {"Start", "Progress", "Open", "Delta", "Close", "Settle"}
AllowedTerminals == {"Settled"}

Init == state = "Waiting" /\ event = "NONE"

Next ==
  \/ /\ state = "Waiting" /\ state' = "BetweenSteps" /\ event' = "Start"
  \/ /\ state = "Waiting" /\ state' = "BetweenSteps" /\ event' = "Progress"
  \/ /\ state = "BetweenSteps" /\ state' = "BetweenSteps" /\ event' = "Progress"
  \/ /\ state = "StepOpen" /\ state' = "StepOpen" /\ event' = "Progress"
  \/ /\ state = "BetweenSteps" /\ state' = "StepOpen" /\ event' = "Open"
  \/ /\ state = "StepOpen" /\ state' = "StepOpen" /\ event' = "Delta"
  \/ /\ state = "StepOpen" /\ state' = "BetweenSteps" /\ event' = "Close"
  \/ /\ state = "Waiting" /\ state' = "Settled" /\ event' = "Settle"
  \/ /\ state = "BetweenSteps" /\ state' = "Settled" /\ event' = "Settle"

TypeOK == state \in States /\ event \in (Events \cup {"NONE"})

\* Only declared terminals may lack a state-changing successor.
\* Guards are abstracted away; this is not a liveness property.
NoStuck == state \in AllowedTerminals \/ ENABLED (Next /\ state' # state)

Spec == Init /\ [][Next]_<<state, event>>
====
