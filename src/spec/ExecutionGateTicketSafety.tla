---- MODULE ExecutionGateTicketSafety ----
EXTENDS ExecutionGateTicket
VARIABLES previous, credit, notified
SafetyInit == Init /\ previous=state /\ credit=TRUE /\ notified=FALSE
TicketStep == Next /\ previous'=state /\ UNCHANGED <<credit,notified>>

(* The transport credit is held from admission through retirement. A socket
   receiver may attempt quiescent close in the instant it sees a refusal. *)
ReturnCredit ==
  /\ state \in AllowedTerminals /\ credit /\ credit'=FALSE
  /\ UNCHANGED <<state,event,previous,notified>>
PublishRefusal ==
  /\ state="Refused" /\ ~credit /\ ~notified
  /\ notified'=TRUE /\ UNCHANGED <<state,event,previous,credit>>
SafetyNext == TicketStep \/ ReturnCredit \/ PublishRefusal
SafetySpec == SafetyInit /\ [][SafetyNext]_<<state,event,previous,credit,notified>>
QuiescentOnRefusal == notified => (state="Refused" /\ ~credit)
OneUse == previous \in AllowedTerminals => state=previous
ReleaseNeedsGrant == event="Release" => previous="Granted" /\ state="Released"
GrantNeedsQueue == event="Grant" => previous="Queued" /\ state="Granted"
RefuseNeedsQueue == event="Refuse" => previous="Queued" /\ state="Refused"
====
