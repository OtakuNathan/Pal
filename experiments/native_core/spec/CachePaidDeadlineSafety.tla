---- MODULE CachePaidDeadlineSafety ----
EXTENDS CachePaidDeadlinePhase, Naturals

VARIABLES timer, action, cancel, cancelIssued, retired, attempts, joined
vars == <<state,event,timer,action,cancel,cancelIssued,retired,attempts,joined>>

SafetyInit ==
  /\ Init /\ timer = TRUE /\ action = FALSE /\ cancel = FALSE
  /\ cancelIssued = FALSE /\ retired = FALSE /\ attempts = 0 /\ joined = FALSE

TimerDue ==
  /\ timer /\ ~retired /\ Next /\ event' = "Due"
  /\ timer' = FALSE
  /\ UNCHANGED <<action,cancel,cancelIssued,retired,attempts,joined>>

Retry ==
  /\ ~timer /\ ~retired /\ Next /\ event' = "Retry"
  /\ timer' = TRUE
  /\ UNCHANGED <<action,cancel,cancelIssued,retired,attempts,joined>>

Start ==
  /\ ~retired /\ ~action /\ Next /\ event' = "Start"
  /\ action' = TRUE /\ attempts' = attempts + 1
  /\ UNCHANGED <<timer,cancel,cancelIssued,retired,joined>>

Retire ==
  /\ ~retired /\ Next /\ event' = "Retire"
  /\ retired' = TRUE
  /\ UNCHANGED <<timer,action,cancel,cancelIssued,attempts,joined>>

RetiredTimer ==
  /\ timer /\ retired /\ timer' = FALSE
  /\ UNCHANGED <<state,event,action,cancel,cancelIssued,retired,attempts,joined>>

CancelIntent ==
  /\ state = "Retiring" /\ action /\ ~cancelIssued
  /\ cancel' = TRUE /\ cancelIssued' = TRUE
  /\ UNCHANGED <<state,event,timer,action,retired,attempts,joined>>

CancelReceipt ==
  /\ cancel /\ cancel' = FALSE
  /\ UNCHANGED <<state,event,timer,action,cancelIssued,retired,attempts,joined>>

ActionReceipt ==
  /\ action /\ Next /\ event' = "Finish"
  /\ action' = FALSE
  /\ UNCHANGED <<timer,cancel,cancelIssued,retired,attempts,joined>>

Join ==
  /\ ~joined /\ state = "Closed"
  /\ ~timer /\ ~action /\ ~cancel
  /\ joined' = TRUE
  /\ UNCHANGED <<state,event,timer,action,cancel,cancelIssued,retired,attempts>>

SafetyNext ==
  \/ TimerDue \/ Retry \/ Start \/ Retire \/ RetiredTimer
  \/ CancelIntent \/ CancelReceipt \/ ActionReceipt \/ Join

SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SafetyType == TypeOK /\ timer \in BOOLEAN /\ action \in BOOLEAN
  /\ cancel \in BOOLEAN /\ cancelIssued \in BOOLEAN /\ retired \in BOOLEAN
  /\ attempts \in Nat /\ joined \in BOOLEAN
RetirementCoherence == retired => state \in {"Retiring","Closed"}
ActionOwnership == action = (state \in {"Running","Retiring"})
TimerOwnership == ~retired => (timer = (state = "Armed"))
OneAction == attempts <= 1
CancelOwnership == cancel => (cancelIssued /\ retired /\ attempts = 1)
JoinAfterReceipts == joined => (state = "Closed" /\ ~timer /\ ~action /\ ~cancel)
====
