---- MODULE ModuleLifecycleSafety ----
EXTENDS ModuleLifecyclePhase, Naturals, Sequences
VARIABLES direct, plan, matches, selected, registered, action, detached,
          previousDetached, attemptedTicket, attemptedOwner, success, last
vars == <<state,event,direct,plan,matches,selected,registered,action,detached,
          previousDetached,attemptedTicket,attemptedOwner,success,last>>
Expected == IF direct THEN Head(plan)
            ELSE IF matches[1] THEN plan[1]
            ELSE IF matches[2] THEN plan[2] ELSE 0
SafetyInit ==
  /\ Init /\ direct \in BOOLEAN
  /\ plan=IF direct THEN <<2>> ELSE <<1,2>>
  /\ matches \in [1..2 -> BOOLEAN]
  /\ selected=0 /\ registered=2 /\ action \in {"detach","reattach"}
  /\ detached \in BOOLEAN /\ previousDetached=detached
  /\ attemptedTicket=0 /\ attemptedOwner=0 /\ success=FALSE /\ last="init"

SelectOwner ==
  /\ Expected#0 /\ Next /\ event'="Select"
  /\ selected'=Expected /\ last'="select"
  /\ UNCHANGED <<direct,plan,matches,registered,action,detached,attemptedTicket,attemptedOwner,success>>

NoOwner ==
  /\ Expected=0 /\ Next /\ event'="NoOwner"
  /\ last'="none"
  /\ UNCHANGED <<direct,plan,matches,selected,registered,action,detached,attemptedTicket,attemptedOwner,success>>

SettleCall ==
  /\ Next /\ event'="Settle"
  /\ attemptedTicket' \in 1..2 /\ attemptedTicket'=1
  /\ attemptedOwner' \in 1..3 /\ attemptedOwner'=selected
  /\ success' \in BOOLEAN
  /\ detached'=IF success' THEN action="detach" ELSE detached
  /\ last'="settle"
  /\ UNCHANGED <<direct,plan,matches,selected,registered,action>>

AbandonCall ==
  /\ Next /\ event'="Abandon" /\ last'="abandon"
  /\ UNCHANGED <<direct,plan,matches,selected,registered,action,detached,attemptedTicket,attemptedOwner,success>>

ReplaceRegistration ==
  /\ registered=2 /\ registered'=3 /\ last'="replace"
  /\ UNCHANGED <<state,event,direct,plan,matches,selected,action,detached,attemptedTicket,attemptedOwner,success>>

StaleReceipt ==
  /\ state="Calling" /\ attemptedTicket' \in 1..2 /\ attemptedOwner' \in 1..3
  /\ (attemptedTicket'#1 \/ attemptedOwner'#selected) /\ last'="stale"
  /\ UNCHANGED <<state,event,direct,plan,matches,selected,registered,action,detached,success>>

SafetyNext ==
  /\ (SelectOwner \/ NoOwner \/ SettleCall \/ AbandonCall \/ ReplaceRegistration \/ StaleReceipt)
  /\ previousDetached'=detached

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
LifecycleType == /\ TypeOK /\ selected \in 0..2 /\ registered \in 2..3 /\ detached \in BOOLEAN
SelectedExact == state="Calling" => selected=Expected /\ selected#0
SettlementExact == last="settle" => attemptedTicket=1 /\ attemptedOwner=selected
StatusExact ==
  /\ last="settle" /\ success => detached=(action="detach")
  /\ (last#"settle" \/ ~success) => detached=previousDetached
====
