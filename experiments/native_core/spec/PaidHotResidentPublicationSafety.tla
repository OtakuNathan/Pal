---- MODULE PaidHotResidentPublicationSafety ----
EXTENDS CachePaidDeadlinePhase
\* Existing generated timer/action lifecycle and separate fixed result
\* receipt. Late demand cannot erase a durable result or re-route it.
VARIABLES action, retired, committed, cancelled, joined, savedRoute, route, publication, attempted, released
vars == <<state,event,action,retired,committed,cancelled,joined,savedRoute,route,publication,attempted,released>>
SafetyInit ==
  /\ Init /\ action=FALSE /\ retired=FALSE /\ committed=FALSE /\ cancelled=FALSE
  /\ joined=FALSE /\ savedRoute=1 /\ route=1 /\ publication=0 /\ attempted=FALSE /\ released=FALSE
Due ==
  /\ Next /\ event'="Due"
  /\ UNCHANGED <<action,retired,committed,cancelled,joined,savedRoute,route,publication,attempted,released>>
Retry ==
  /\ Next /\ event'="Retry"
  /\ UNCHANGED <<action,retired,committed,cancelled,joined,savedRoute,route,publication,attempted,released>>
Start ==
  /\ ~retired /\ Next /\ event'="Start" /\ action'=TRUE
  /\ UNCHANGED <<retired,committed,cancelled,joined,savedRoute,route,publication,attempted,released>>
Demand ==
  /\ ~retired /\ ~released
  /\ IF state="Closed" THEN UNCHANGED <<state,event>> ELSE (Next /\ event'="Retire")
  /\ retired'=TRUE /\ route'=2
  /\ UNCHANGED <<action,committed,cancelled,joined,savedRoute,publication,attempted,released>>
Cancel ==
  /\ state="Retiring" /\ action /\ ~committed /\ ~cancelled
  /\ cancelled'=TRUE
  /\ UNCHANGED <<state,event,action,retired,committed,joined,savedRoute,route,publication,attempted,released>>
Commit ==
  /\ action /\ ~cancelled /\ ~committed
  /\ committed'=TRUE
  /\ UNCHANGED <<state,event,action,retired,cancelled,joined,savedRoute,route,publication,attempted,released>>
Finish ==
  /\ action /\ Next /\ event'="Finish" /\ action'=FALSE
  /\ UNCHANGED <<retired,committed,cancelled,joined,savedRoute,route,publication,attempted,released>>
JoinAction ==
  /\ state="Closed" /\ ~joined /\ ~action /\ joined'=TRUE
  /\ UNCHANGED <<state,event,action,retired,committed,cancelled,savedRoute,route,publication,attempted,released>>
NeedsPublication == committed \/ (~retired /\ ~cancelled)
Publish ==
  /\ joined /\ ~released /\ ~attempted /\ NeedsPublication
  /\ publication'=savedRoute /\ attempted'=TRUE
  /\ UNCHANGED <<state,event,action,retired,committed,cancelled,joined,savedRoute,route,released>>
JoinPublication ==
  /\ publication#0 /\ publication'=0
  /\ UNCHANGED <<state,event,action,retired,committed,cancelled,joined,savedRoute,route,attempted,released>>
Release ==
  /\ joined /\ publication=0 /\ (~NeedsPublication \/ attempted)
  /\ ~released /\ released'=TRUE
  /\ UNCHANGED <<state,event,action,retired,committed,cancelled,joined,savedRoute,route,publication,attempted>>
SafetyNext == Due \/ Retry \/ Start \/ Demand \/ Cancel \/ Commit \/ Finish \/ JoinAction \/ Publish \/ JoinPublication \/ Release
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactPublicationRoute == publication#0 => publication=savedRoute
NoPublicationBeforeJoin == attempted => joined
NoCancelledCommit == cancelled => ~committed
NoLostCommit == released /\ committed => attempted
JoinPublicationBeforeRelease == released => publication=0
====
