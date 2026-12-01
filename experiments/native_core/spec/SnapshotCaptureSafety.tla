---- MODULE SnapshotCaptureSafety ----
EXTENDS SnapshotCapturePhase, Naturals
VARIABLES slotOwns, workOwns, credit, ticket, nextTicket, operation, published,
          last, attempted, priorTicket, priorOperation
Tickets == 1..4
Operations == {"open","append","finish","abort"}
(* One capture slot; the worker possesses the exclusive pending-file
   resource while a job is in flight. Opening reserves a lifetime credit
   before physical submission. The exact join returns the credit only
   on the terminal path; refusal returns the writer for retry. *)
SafetyInit ==
  /\ Init
  /\ slotOwns=FALSE /\ workOwns=TRUE /\ credit=TRUE
  /\ ticket=1 /\ nextTicket=2 /\ operation="open" /\ published=FALSE
  /\ last="init" /\ attempted=0 /\ priorTicket=0 /\ priorOperation="open"

Start ==
  /\ state="Ready" /\ nextTicket \in Tickets
  /\ Next /\ event'="StartWork"
  /\ \E op \in Operations \ {"open"}: operation'=op
  /\ slotOwns'=FALSE /\ workOwns'=TRUE
  /\ ticket'=nextTicket /\ nextTicket'=nextTicket+1
  /\ last'="start" /\ attempted'=0
  /\ UNCHANGED <<credit,published>>

Join ==
  /\ state \in {"Opening","Working"}
  /\ \E submitted \in Tickets, outcome \in {"success","failure","refusal"}:
       /\ attempted'=submitted
       /\ IF submitted=ticket THEN
            /\ IF outcome="success" /\ operation \in {"open","append"} THEN
                 /\ Next /\ event'=IF operation="open" THEN "OpenOk" ELSE "AppendOk"
                 /\ slotOwns'=TRUE /\ workOwns'=FALSE /\ credit'=TRUE
                 /\ published'=FALSE /\ ticket'=0 /\ last'="join"
               ELSE IF outcome="refusal" /\ operation#"open" THEN
                 /\ Next /\ event'="Refused"
                 /\ slotOwns'=TRUE /\ workOwns'=FALSE /\ credit'=TRUE
                 /\ published'=FALSE /\ ticket'=0 /\ last'="join"
               ELSE
                 /\ Next /\ event'="Complete"
                 /\ slotOwns'=FALSE /\ workOwns'=FALSE /\ credit'=FALSE
                 /\ published'=(operation="finish" /\ outcome="success")
                 /\ ticket'=0 /\ last'="join"
          ELSE
            /\ UNCHANGED <<state,event,slotOwns,workOwns,credit,published,ticket>>
            /\ last'="stale"
  /\ UNCHANGED <<nextTicket,operation>>

SafetyNext ==
  /\ Start \/ Join
  /\ priorTicket'=ticket /\ priorOperation'=operation

SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,slotOwns,workOwns,credit,ticket,nextTicket,operation,published,last,attempted,priorTicket,priorOperation>>
ExclusiveWriter == ~(slotOwns /\ workOwns)
WriterLocation == (state="Ready" <=> slotOwns) /\ (state \in {"Opening","Working"} <=> workOwns)
CreditWhileActive == credit <=> state#"Closed"
ExactJoin == last="join" => priorTicket#0 /\ attempted=priorTicket
TicketCoherent == (workOwns <=> ticket#0) /\ (ticket#0 => ticket<nextTicket)
PublishAfterFinish == published => state="Closed" /\ priorOperation="finish"
====
