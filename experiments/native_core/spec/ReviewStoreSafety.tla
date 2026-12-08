---- MODULE ReviewStoreSafety ----
EXTENDS ReviewStorePhase, Naturals
VARIABLES serial, ticket, durable, draft, available, attempt, outcome, last,
          previousTicket, previousDurable, previousDraft, previousAvailable
vars == <<state,event,serial,ticket,durable,draft,available,attempt,outcome,last,
          previousTicket,previousDurable,previousDraft,previousAvailable>>
Outcomes == {"none","commit","abort","rolled_back","unknown"}
SafetyInit ==
  /\ Init /\ serial=0 /\ ticket=0
  /\ durable=0 /\ draft=0 /\ available=TRUE /\ attempt=0
  /\ outcome="none" /\ last="init"
  /\ previousTicket=0 /\ previousDurable=0 /\ previousDraft=0 /\ previousAvailable=TRUE

BeginTxn ==
  /\ available /\ serial<2 /\ Next /\ event'="Begin"
  /\ serial'=serial+1 /\ ticket'=serial' /\ draft'=durable
  /\ last'="begin"
  /\ UNCHANGED <<durable,available,attempt,outcome>>

WriteTxn ==
  /\ state="Active" /\ attempt' \in 1..3 /\ attempt'=ticket
  /\ draft' \in 0..2 /\ last'="write"
  /\ UNCHANGED <<state,event,serial,ticket,durable,available,outcome>>

StaleTxn ==
  /\ state="Active" /\ attempt' \in 1..3 /\ attempt'#ticket
  /\ last'="stale"
  /\ UNCHANGED <<state,event,serial,ticket,durable,draft,available,outcome>>

FinishTxn ==
  /\ state="Active" /\ attempt' \in 1..3 /\ attempt'=ticket
  /\ Next /\ event' \in {"Commit","Abort"}
  /\ outcome' \in IF event'="Commit" THEN {"commit","rolled_back","unknown"} ELSE {"abort","unknown"}
  /\ durable' \in IF outcome'="commit" THEN {draft}
                   ELSE IF outcome'="unknown" THEN {durable,draft} ELSE {durable}
  /\ available'=IF outcome'="unknown" THEN FALSE ELSE available
  /\ ticket'=0 /\ last'="finish"
  /\ UNCHANGED <<serial,draft>>

SafetyNext ==
  /\ (BeginTxn \/ WriteTxn \/ StaleTxn \/ FinishTxn)
  /\ previousTicket'=ticket /\ previousDurable'=durable
  /\ previousDraft'=draft /\ previousAvailable'=available
SafetySpec == SafetyInit /\ [][SafetyNext]_vars

TxnType == TypeOK /\ serial \in 0..2 /\ ticket \in 0..2 /\ durable \in 0..2 /\ draft \in 0..2 /\ outcome \in Outcomes
TicketExact == /\ (state="Active") = (ticket#0)
               /\ state="Active" => available
ReceiptExact == last \in {"write","finish"} => attempt=previousTicket
DurableExact ==
  /\ last="finish" /\ outcome="commit" => durable=previousDraft
  /\ (last#"finish" \/ outcome \in {"abort","rolled_back"}) => durable=previousDurable
StalePreserved == last="stale" => ticket=previousTicket /\ draft=previousDraft
NoPoisonReuse ==
  /\ last="finish" /\ outcome="unknown" => ~available
  /\ ~previousAvailable => ~available /\ state="Idle"
====
