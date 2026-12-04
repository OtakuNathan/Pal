---- MODULE ModelDelaySafety ----
EXTENDS ModelDelayPhase
VARIABLES active, physical, notified, outcome, ticket, consumedTicket
vars == <<state,event,active,physical,notified,outcome,ticket,consumedTicket>>
SafetyInit == Init /\ active=TRUE /\ physical=FALSE /\ notified=FALSE
              /\ outcome="none" /\ ticket=1 /\ consumedTicket=0
Expire == /\ active /\ Next /\ event'="Expire"
           /\ outcome'="elapsed"
           /\ UNCHANGED <<active,physical,notified,ticket,consumedTicket>>
Cancel == /\ active /\ Next /\ event'="Cancel"
           /\ outcome'="cancelled"
           /\ UNCHANGED <<active,physical,notified,ticket,consumedTicket>>
Fail == /\ active /\ Next /\ event'="Fail"
        /\ outcome'="failed"
        /\ active' \in BOOLEAN /\ physical'=~active'
        /\ UNCHANGED <<notified,ticket,consumedTicket>>
PhysicalClose == /\ state="Closing" /\ active /\ ~physical
                 /\ active'=FALSE /\ physical'=TRUE
                 /\ UNCHANGED <<state,event,notified,outcome,ticket,consumedTicket>>
Join == /\ physical /\ ~active /\ Next /\ event'="Join"
        /\ notified'=TRUE
        /\ UNCHANGED <<active,physical,outcome,ticket,consumedTicket>>
Consume == /\ notified /\ Next /\ event'="Consume"
           /\ \E requested \in {1,2}:
                /\ requested=ticket /\ consumedTicket'=requested
           /\ UNCHANGED <<active,physical,notified,outcome,ticket>>
SafetyNext == Expire \/ Cancel \/ Fail \/ PhysicalClose \/ Join \/ Consume
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
JoinedPhysical == state \in {"Ready","Consumed"} => physical /\ ~active
NotifyAfterJoin == notified => state \in {"Ready","Consumed"}
ExactConsume == state="Consumed" => consumedTicket=ticket /\ notified /\ physical
OutcomeExact == state="Scheduled" <=> outcome="none"
====
