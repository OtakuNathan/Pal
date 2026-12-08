---- MODULE SocketOutboxSafety ----
EXTENDS SocketOutboxPhase, Naturals
\* One peer's bounded physical wave and exact receipt. A preview wave
\* may admit its same-route terminal once, without rewinding its cursor.
Limit == 3
VARIABLES accepted, terminal, taken, total, written, handles, receipt, kind, seals, sealAt
vars == <<state,event,accepted,terminal,taken,total,written,handles,receipt,kind,seals,sealAt>>
SafetyInit ==
  /\ Init /\ accepted=0 /\ terminal=0 /\ taken=0
  /\ total=0 /\ written=0 /\ handles=0 /\ receipt=FALSE
  /\ kind="none" /\ seals=0 /\ sealAt=0
Start ==
  /\ Next /\ event'="Start" /\ handles'=2
  /\ UNCHANGED <<accepted,terminal,taken,total,written,receipt,kind,seals,sealAt>>
StartupFail ==
  /\ state="Fresh" /\ Next /\ event'="Fail" /\ handles' \in 0..1
  /\ UNCHANGED <<accepted,terminal,taken,total,written,receipt,kind,seals,sealAt>>
Accept ==
  /\ accepted<Limit /\ Next /\ event'="Accept"
  /\ accepted'=accepted+1 /\ total' \in 1..Limit /\ written'=0
  /\ kind' \in {"preview","terminal"}
  /\ seals'=IF kind'="terminal" THEN 1 ELSE 0
  /\ sealAt'=0
  /\ UNCHANGED <<terminal,taken,handles,receipt>>
Progress ==
  /\ state="Writing" /\ written<total /\ written'=written+1
  /\ UNCHANGED <<state,event,accepted,terminal,taken,total,handles,receipt,kind,seals,sealAt>>
SealTerminal ==
  /\ state="Writing" /\ kind="preview" /\ total<Limit
  /\ total' \in (total+1)..Limit /\ kind'="terminal"
  /\ seals'=seals+1 /\ sealAt'=written
  /\ UNCHANGED <<state,event,accepted,terminal,taken,written,handles,receipt>>
Deliver ==
  /\ written=total /\ Next /\ event'="Deliver"
  /\ terminal'=terminal+1 /\ receipt'=TRUE
  /\ UNCHANGED <<accepted,taken,total,written,handles,kind,seals,sealAt>>
Fail ==
  /\ state="Writing" /\ Next /\ event'="Fail"
  /\ terminal'=terminal+1 /\ receipt'=TRUE
  /\ UNCHANGED <<accepted,taken,total,written,handles,kind,seals,sealAt>>
TakeDelivered ==
  /\ receipt /\ Next /\ event'="Take"
  /\ taken'=taken+1 /\ receipt'=FALSE
  /\ UNCHANGED <<accepted,terminal,total,written,handles,kind,seals,sealAt>>
TakeFailed ==
  /\ state="Failed" /\ receipt /\ taken'=taken+1 /\ receipt'=FALSE
  /\ UNCHANGED <<state,event,accepted,terminal,total,written,handles,kind,seals,sealAt>>
Close ==
  /\ state#"Writing" /\ ~receipt /\ Next /\ event'="Close"
  /\ UNCHANGED <<accepted,terminal,taken,total,written,handles,receipt,kind,seals,sealAt>>
HandleJoin ==
  /\ state="Closing" /\ handles>0 /\ handles'=handles-1
  /\ UNCHANGED <<state,event,accepted,terminal,taken,total,written,receipt,kind,seals,sealAt>>
Joined ==
  /\ handles=0 /\ Next /\ event'="Joined"
  /\ UNCHANGED <<accepted,terminal,taken,total,written,handles,receipt,kind,seals,sealAt>>
SafetyNext == Start \/ StartupFail \/ Accept \/ Progress \/ SealTerminal \/ Deliver \/ Fail \/
              TakeDelivered \/ TakeFailed \/ Close \/ HandleJoin \/ Joined
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
Bounded == written<=total /\ total<=Limit
OneBatch == accepted-taken \in 0..1
ExactCompletion == terminal-taken = IF receipt THEN 1 ELSE 0
DeliveredAllBytes == state="Delivered" => written=total
TerminalOnce == seals \in 0..1 /\ (kind="terminal" => seals=1)
SealPreservesProgress == written>=sealAt
ClosedReceipts == state="Closed" => accepted=taken /\ ~receipt
ClosedPhysically == state="Closed" => handles=0
====
