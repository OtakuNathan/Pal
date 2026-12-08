---- MODULE SocketOutboxSafety ----
EXTENDS SocketOutboxPhase, Naturals
\* One peer's bounded accepted batch and exact physical receipt.
\* Logical byte count abstracts the actual nonblocking write callbacks.
Limit == 3
VARIABLES accepted, terminal, taken, total, written, handles, receipt
vars == <<state,event,accepted,terminal,taken,total,written,handles,receipt>>
SafetyInit ==
  /\ Init /\ accepted=0 /\ terminal=0 /\ taken=0
  /\ total=0 /\ written=0 /\ handles=0 /\ receipt=FALSE
Start ==
  /\ Next /\ event'="Start" /\ handles'=2
  /\ UNCHANGED <<accepted,terminal,taken,total,written,receipt>>
StartupFail ==
  /\ state="Fresh" /\ Next /\ event'="Fail" /\ handles' \in 0..1
  /\ UNCHANGED <<accepted,terminal,taken,total,written,receipt>>
Accept ==
  /\ accepted<Limit /\ Next /\ event'="Accept"
  /\ accepted'=accepted+1 /\ total' \in 1..Limit /\ written'=0
  /\ UNCHANGED <<terminal,taken,handles,receipt>>
Progress ==
  /\ state="Writing" /\ written<total /\ written'=written+1
  /\ UNCHANGED <<state,event,accepted,terminal,taken,total,handles,receipt>>
Deliver ==
  /\ written=total /\ Next /\ event'="Deliver"
  /\ terminal'=terminal+1 /\ receipt'=TRUE
  /\ UNCHANGED <<accepted,taken,total,written,handles>>
Fail ==
  /\ state="Writing" /\ Next /\ event'="Fail"
  /\ terminal'=terminal+1 /\ receipt'=TRUE
  /\ UNCHANGED <<accepted,taken,total,written,handles>>
TakeDelivered ==
  /\ receipt /\ Next /\ event'="Take"
  /\ taken'=taken+1 /\ receipt'=FALSE
  /\ UNCHANGED <<accepted,terminal,total,written,handles>>
TakeFailed ==
  /\ state="Failed" /\ receipt /\ taken'=taken+1 /\ receipt'=FALSE
  /\ UNCHANGED <<state,event,accepted,terminal,total,written,handles>>
Close ==
  /\ state#"Writing" /\ ~receipt /\ Next /\ event'="Close"
  /\ UNCHANGED <<accepted,terminal,taken,total,written,handles,receipt>>
HandleJoin ==
  /\ state="Closing" /\ handles>0 /\ handles'=handles-1
  /\ UNCHANGED <<state,event,accepted,terminal,taken,total,written,receipt>>
Joined ==
  /\ handles=0 /\ Next /\ event'="Joined"
  /\ UNCHANGED <<accepted,terminal,taken,total,written,handles,receipt>>
SafetyNext == Start \/ StartupFail \/ Accept \/ Progress \/ Deliver \/ Fail \/
              TakeDelivered \/ TakeFailed \/ Close \/ HandleJoin \/ Joined
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
Bounded == written<=total /\ total<=Limit
OneBatch == accepted-taken \in 0..1
ExactCompletion == terminal-taken = IF receipt THEN 1 ELSE 0
DeliveredAllBytes == state="Delivered" => written=total
ClosedReceipts == state="Closed" => accepted=taken /\ ~receipt
ClosedPhysically == state="Closed" => handles=0
====
