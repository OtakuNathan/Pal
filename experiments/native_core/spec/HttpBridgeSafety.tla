---- MODULE HttpBridgeSafety ----
EXTENDS Naturals
VARIABLES life, le, pull, pe, cancel, ce, pool, qe,
          request, native, waiter, lower, result, terminal, terminals,
          stopping, erased, retired, removed, badSubmit, badBorrow
L == INSTANCE HttpBridgeExchange WITH state <- life, event <- le
P == INSTANCE HttpBridgePull WITH state <- pull, event <- pe
C == INSTANCE HttpBridgeCancel WITH state <- cancel, event <- ce
Q == INSTANCE HttpBridgePool WITH state <- pool, event <- qe
lv == <<life,le>>
pv == <<pull,pe>>
cv == <<cancel,ce>>
qv == <<pool,qe>>
flags == <<request,native,waiter,lower,result,terminal,terminals,
           stopping,erased,retired,removed,badSubmit,badBorrow>>
vars == <<lv,pv,cv,qv,flags>>
SafetyInit ==
  /\ L!Init /\ P!Init /\ C!Init /\ Q!Init
  /\ request = TRUE /\ native = FALSE /\ waiter = FALSE /\ lower = FALSE /\ result = FALSE
  /\ terminal = FALSE /\ terminals = 0 /\ stopping = FALSE /\ erased = FALSE
  /\ retired = FALSE /\ removed = FALSE /\ badSubmit = FALSE /\ badBorrow = FALSE
Wait ==
  /\ ~erased /\ ~waiter
  /\ P!Next /\ pe' = "Wait" /\ waiter' = TRUE
  /\ UNCHANGED <<lv,cv,qv,request,native,lower,result,terminal,terminals,
                  stopping,erased,retired,removed,badSubmit,badBorrow>>
Submit ==
  /\ request /\ waiter /\ cancel = "None" /\ ~stopping /\ ~removed
  /\ L!Next /\ le' = "Submit"
  /\ request' = FALSE /\ native' = TRUE /\ badSubmit' = (cancel # "None")
  /\ UNCHANGED <<pv,cv,qv,waiter,lower,result,terminal,terminals,
                  stopping,erased,retired,removed,badBorrow>>
Borrow ==
  /\ native /\ ~lower /\ ~result /\ ~stopping
  /\ (waiter \/ cancel = "Sent") /\ cancel # "Requested"
  /\ P!Next /\ pe' = "Borrow" /\ lower' = TRUE
  /\ badBorrow' = (~waiter /\ cancel # "Sent")
  /\ UNCHANGED <<lv,cv,qv,request,native,waiter,result,terminal,terminals,
                  stopping,erased,retired,removed,badSubmit>>
RequestCancel ==
  /\ ~erased
  /\ C!Next /\ ce' = "Request"
  /\ IF result /\ ~terminal
       THEN /\ P!Next /\ pe' = "Discard" /\ result' = FALSE
       ELSE UNCHANGED <<pv,result>>
  /\ stopping' \in (IF stopping THEN {TRUE} ELSE {FALSE,TRUE})
  /\ UNCHANGED <<lv,qv,request,native,waiter,lower,terminal,terminals,
                  erased,retired,removed,badSubmit,badBorrow>>
SendCancel ==
  /\ native /\ ~stopping /\ C!Next /\ ce' = "Send"
  /\ UNCHANGED <<lv,pv,qv,flags>>
Nonterminal ==
  /\ native /\ lower /\ ~result /\ ~stopping
  /\ IF cancel = "None"
       THEN /\ P!Next /\ pe' = "Publish" /\ result' = TRUE
       ELSE /\ P!Next /\ pe' = "Suppress" /\ result' = FALSE
  /\ lower' = FALSE
  /\ UNCHANGED <<lv,cv,qv,request,native,waiter,terminal,terminals,
                  stopping,erased,retired,removed,badSubmit,badBorrow>>
Settle ==
  /\ ~result /\ ~terminal
  /\ (lower \/ (request /\ (waiter \/ cancel # "None")) \/
       (native /\ stopping /\ ~lower))
  /\ L!Next /\ le' = "Settle"
  /\ P!Next /\ pe' = "Publish"
  /\ terminal' = TRUE /\ terminals' = terminals + 1 /\ lower' = FALSE
  /\ request' = FALSE /\ native' = FALSE /\ result' = TRUE
  /\ UNCHANGED <<cv,qv,waiter,stopping,erased,retired,removed,badSubmit,badBorrow>>
Take ==
  /\ ~erased /\ result /\ waiter
  /\ P!Next /\ pe' = "Take"
  /\ result' = FALSE /\ waiter' = FALSE /\ erased' = terminal
  /\ UNCHANGED <<lv,cv,qv,request,native,lower,terminal,terminals,
                  stopping,retired,removed,badSubmit,badBorrow>>
Close ==
  /\ ~erased /\ terminal /\ ~waiter /\ ~lower /\ cancel # "None"
  /\ erased' = TRUE
  /\ UNCHANGED <<lv,pv,cv,qv,request,native,waiter,lower,result,terminal,
                  terminals,stopping,retired,removed,badSubmit,badBorrow>>
Retire ==
  /\ Q!Next /\ qe' = "Retire" /\ retired' = TRUE
  /\ UNCHANGED <<lv,pv,cv,request,native,waiter,lower,result,terminal,
                  terminals,stopping,erased,removed,badSubmit,badBorrow>>
RemovePool ==
  /\ ~removed /\ retired /\ terminal /\ removed' = TRUE
  /\ UNCHANGED <<lv,pv,cv,qv,request,native,waiter,lower,result,terminal,
                  terminals,stopping,erased,retired,badSubmit,badBorrow>>
SafetySpec ==
  SafetyInit /\ [][Wait \/ Submit \/ Borrow \/ RequestCancel \/ SendCancel \/
                   Nonterminal \/ Settle \/ Take \/ Close \/ Retire \/ RemovePool]_vars
TypeOK == L!TypeOK /\ P!TypeOK /\ C!TypeOK /\ Q!TypeOK
ExchangeCoherence ==
  /\ request = (life = "Staged") /\ native = (life = "Active")
  /\ terminal = (life = "Settled")
CreditCoherence ==
  /\ waiter = (pull \in {"Waiting","Pulling","Ready"})
  /\ lower = (pull \in {"Pulling","Draining"})
  /\ result = (pull \in {"Ready","Stored"})
TerminalCoherence ==
  /\ terminals \in 0..1
  /\ terminal => (~lower /\ (result \/ erased))
  /\ erased => (terminal /\ ~waiter /\ ~lower)
CancelCoherence ==
  /\ cancel # "None" => (~result \/ terminal)
  /\ stopping => cancel # "None"
PoolCoherence ==
  /\ retired = (pool = "Retired")
  /\ removed => (terminal /\ retired)
NoSubmitAfterCancel == ~badSubmit
NoBorrowWithoutCredit == ~badBorrow
====
