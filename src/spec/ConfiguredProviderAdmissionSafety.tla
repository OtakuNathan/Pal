---- MODULE ConfiguredProviderAdmissionSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* Observe one active configured endpoint's plugin declarations and the
\* explicitly registered physical adapter in one cold snapshot. A skipped
\* provider is not a load target; an unrelated local socket may still serve.
VARIABLES claims, enabled, removing, registered, exactVersion, dependencies, projection, loaded
vars == <<state,event,claims,enabled,removing,registered,exactVersion,dependencies,projection,loaded>>
Facts == <<claims,enabled,removing,registered,exactVersion,dependencies>>
ColdInit ==
  /\ Init /\ claims \in 0..2
  /\ enabled \in BOOLEAN /\ removing \in BOOLEAN
  /\ registered \in BOOLEAN /\ exactVersion \in BOOLEAN /\ dependencies \in BOOLEAN
  /\ projection="unobserved" /\ loaded=FALSE
Project ==
  /\ state="Fresh" /\ projection="unobserved"
  /\ projection' =
       IF claims=1
       THEN IF ~enabled \/ removing
            THEN "skipped"
            ELSE IF registered /\ exactVersion /\ dependencies
                 THEN "selected"
                 ELSE "refused"
       ELSE "refused"
  /\ UNCHANGED <<state,event,Facts,loaded>>
Load ==
  /\ state="Fresh" /\ projection="selected" /\ ~loaded
  /\ loaded'=TRUE /\ UNCHANGED <<state,event,Facts,projection>>
Start ==
  /\ (projection="skipped" \/ (projection="selected" /\ loaded))
  /\ Next /\ event'="Start" /\ UNCHANGED <<Facts,projection,loaded>>
Retire ==
  /\ Next /\ event' \in {"Stop","Close","Joined"}
  /\ UNCHANGED <<Facts,projection,loaded>>
ColdNext == Project \/ Load \/ Start \/ Retire
ColdSpec == ColdInit /\ [][ColdNext]_vars
ExactClaim == projection="selected" => claims=1
ActiveProviderOnly == projection="selected" => enabled /\ ~removing
ExactRegistration == projection="selected" => registered /\ exactVersion
DependencyFence == projection="selected" => dependencies
NoLoadBeforeSelection == loaded => projection="selected"
NoServeRefused == state="Serving" => projection \in {"selected","skipped"}
====
