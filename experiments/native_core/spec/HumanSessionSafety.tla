---- MODULE HumanSessionSafety ----
EXTENDS HumanSessionPhase
\* The human adapter's lifecycle/route and scoped consume authority.
\* Model/Memory receipts and advice CAS are proved in their own owners.
VARIABLES prepared, initialized, routes, active
vars == <<state,event,prepared,initialized,routes,active>>
SafetyInit ==
  /\ Init /\ prepared=FALSE /\ initialized=FALSE /\ routes=FALSE /\ active=FALSE
Configure ==
  /\ Next /\ event'="Configure" /\ prepared'=TRUE
  /\ UNCHANGED <<initialized,routes,active>>
Initialize ==
  /\ prepared /\ Next /\ event'="Initialize" /\ initialized'=TRUE
  /\ UNCHANGED <<prepared,routes,active>>
Activate ==
  /\ initialized /\ Next /\ event'="Activate" /\ routes'=TRUE
  /\ UNCHANGED <<prepared,initialized,active>>
Consume ==
  /\ routes /\ Next /\ event'="Consume" /\ active'=TRUE
  /\ UNCHANGED <<prepared,initialized,routes>>
Finish ==
  /\ active /\ Next /\ event'="Finish" /\ active'=FALSE
  /\ UNCHANGED <<prepared,initialized,routes>>
Close ==
  /\ ~active /\ Next /\ event'="Close"
  /\ routes'=FALSE /\ prepared'=FALSE /\ initialized'=FALSE
  /\ UNCHANGED active
SafetyNext == Configure \/ Initialize \/ Activate \/ Consume \/ Finish \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PreparedBeforeUse == state \in {"Prepared","Initialized","Ready","Consuming"} => prepared
InitializedBeforeReady == state \in {"Initialized","Ready","Consuming"} => initialized
RoutePublished == routes=(state \in {"Ready","Consuming"})
CallExclusive == active=(state="Consuming")
ClosedWithdrawn == state="Closed" => ~routes /\ ~prepared /\ ~initialized /\ ~active
====
