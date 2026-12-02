---- MODULE RecordClosureRollback ----
EXTENDS TurnPublication, Naturals
VARIABLES rollbackState, rollbackEvent, recordState, token, revision,
          pending, priorPending, proofToken, proofOwner, proofTurn,
          closeCurrent, rollbackCurrent

Rollback == INSTANCE TurnPublication WITH state <- rollbackState, event <- rollbackEvent
Terminals == {"settled", "interrupted", "aborted"}

(* An immutable record is replaced by a detached closure candidate. The
   generated publication relation also owns the later rollback candidate.
   Payload/shape repair itself is a runtime semantic obligation. *)
ClosureInit ==
  /\ Init /\ Rollback!Init
  /\ recordState = "active" /\ token = 1 /\ revision = 0
  /\ pending \in BOOLEAN /\ priorPending = pending
  /\ proofToken = 0
  /\ proofOwner \in {"owner", "foreign"}
  /\ proofTurn \in {"turn", "foreign"}
  /\ closeCurrent = TRUE /\ rollbackCurrent = TRUE

ClosePublish ==
  /\ Next /\ event' = "Publish"
  /\ recordState = "active"
  /\ token = 1
  /\ recordState' \in Terminals
  /\ (recordState' # "settled" \/ ~pending)
  /\ pending' = IF recordState' = "settled" THEN pending ELSE FALSE
  /\ token' = token + 1 /\ revision' = revision + 1
  /\ proofToken' = token'
  /\ closeCurrent' = (token = 1)
  /\ UNCHANGED <<rollbackState, rollbackEvent, priorPending, proofOwner, proofTurn, rollbackCurrent>>

CloseDiscard ==
  /\ Next /\ event' = "Discard"
  /\ UNCHANGED <<rollbackState, rollbackEvent, recordState, token, revision, pending,
                 priorPending, proofToken, proofOwner, proofTurn, closeCurrent, rollbackCurrent>>

(* Another legitimate publication changes the owner token, before or after
   terminal closure. A captured proof must not revoke that newer value. *)
Intervene ==
  /\ token < 4
  /\ token' = token + 1 /\ revision' = revision + 1
  /\ UNCHANGED <<state, event, rollbackState, rollbackEvent, recordState, pending,
                 priorPending, proofToken, proofOwner, proofTurn, closeCurrent, rollbackCurrent>>

RollbackPublish ==
  /\ Rollback!Next /\ rollbackEvent' = "Publish"
  /\ state = "Published" /\ recordState \in Terminals
  /\ proofToken = token
  /\ proofOwner = "owner" /\ proofTurn = "turn"
  /\ recordState' = "active" /\ token' = token + 1
  /\ revision' = 0 /\ pending' = priorPending
  /\ rollbackCurrent' = (proofToken = token /\ proofOwner = "owner" /\ proofTurn = "turn")
  /\ UNCHANGED <<state, event, priorPending, proofToken, proofOwner, proofTurn, closeCurrent>>

RollbackDiscard ==
  /\ Rollback!Next /\ rollbackEvent' = "Discard"
  /\ UNCHANGED <<state, event, recordState, token, revision, pending, priorPending,
                 proofToken, proofOwner, proofTurn, closeCurrent, rollbackCurrent>>

ClosureNext == ClosePublish \/ CloseDiscard \/ Intervene \/ RollbackPublish \/ RollbackDiscard
ClosureSpec ==
  ClosureInit /\ [][ClosureNext]_<<state,event,rollbackState,rollbackEvent,recordState,token,revision,
                                  pending,priorPending,proofToken,proofOwner,proofTurn,closeCurrent,rollbackCurrent>>

NoStaleClose == closeCurrent
ExactRollbackAuthority == rollbackCurrent
ClosedProtocol == recordState \in Terminals => ~pending
NoUnprovedResurrection == (state = "Published" /\ rollbackState # "Published") => recordState \in Terminals
====
