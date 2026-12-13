---- MODULE HumanDeliveryCreditSafety ----
EXTENDS LocalResidentTextPhase, Naturals
\* One outstanding route with normalized byte credits. The physical adapter
\* may settle a preview alone or coalesce its exact extent into the terminal.
VARIABLES preview, terminal, priorPreview, priorTerminal, receiptKind, claimed, joinedPreview, exact, fault, success, last
vars == <<state,event,preview,terminal,priorPreview,priorTerminal,receiptKind,claimed,joinedPreview,exact,fault,success,last>>
CreditInit ==
  /\ Init /\ preview=0 /\ terminal=0 /\ priorPreview=0 /\ priorTerminal=0
  /\ receiptKind="none" /\ claimed=0 /\ joinedPreview=0 /\ exact=FALSE /\ fault=FALSE /\ success=FALSE /\ last="init"
KeepReceipt == UNCHANGED <<receiptKind,claimed,joinedPreview,exact>>
Start ==
  /\ Next /\ event'="Start" /\ last'="start"
  /\ UNCHANGED <<preview,terminal,fault,success>> /\ KeepReceipt
AdmitPreview ==
  /\ state="Serving" /\ ~fault /\ preview=0 /\ terminal=0
  /\ preview'=1 /\ last'="preview"
  /\ UNCHANGED <<state,event,terminal,fault,success>> /\ KeepReceipt
AdmitTerminal ==
  /\ state \in {"Serving","Draining"} /\ ~fault /\ terminal=0
  /\ terminal'=2 /\ last'="terminal"
  /\ UNCHANGED <<state,event,preview,fault,success>> /\ KeepReceipt
Settle ==
  /\ state \in {"Serving","Draining"} /\ ~fault
  /\ receiptKind' \in {"preview","terminal"} /\ claimed' \in 0..3 /\ joinedPreview' \in 0..1 /\ exact' \in BOOLEAN
  /\ exact'
  /\ IF receiptKind'="preview"
        THEN /\ preview>0 /\ claimed'=preview /\ joinedPreview'=0
             /\ preview'=0 /\ UNCHANGED terminal
        ELSE /\ terminal>0 /\ claimed'=terminal+preview /\ joinedPreview'=preview
             /\ preview'=0 /\ terminal'=0
  /\ last'="settle" /\ UNCHANGED <<state,event,fault,success>>
Refuse ==
  /\ state \in {"Serving","Draining"} /\ ~fault
  /\ fault'=TRUE /\ last'="refuse"
  /\ UNCHANGED <<state,event,preview,terminal,success>> /\ KeepReceipt
Stop ==
  /\ Next /\ event'="Stop" /\ last'="stop"
  /\ UNCHANGED <<preview,terminal,fault,success>> /\ KeepReceipt
Close ==
  /\ Next /\ event'="Close" /\ last'="close"
  /\ UNCHANGED <<preview,terminal,fault,success>> /\ KeepReceipt
Join ==
  /\ Next /\ event'="Joined" /\ last'="join"
  /\ success'=(preview=0 /\ terminal=0 /\ ~fault)
  /\ UNCHANGED <<preview,terminal,fault>> /\ KeepReceipt
CreditNext ==
  /\ (Start \/ AdmitPreview \/ AdmitTerminal \/ Settle \/ Refuse \/ Stop \/ Close \/ Join)
  /\ priorPreview'=preview /\ priorTerminal'=terminal
CreditSpec == CreditInit /\ [][CreditNext]_vars
ExactRoute == last="settle" => exact
ExactCredit == last="settle" =>
  IF receiptKind="preview" THEN priorPreview>0 /\ claimed=priorPreview /\ joinedPreview=0
  ELSE priorTerminal>0 /\ claimed=priorTerminal+priorPreview
ExactCoalescing == last="settle" /\ receiptKind="terminal" => joinedPreview=priorPreview
RefusalPreserves == last="refuse" => preview=priorPreview /\ terminal=priorTerminal
NoHiddenDebt == success => state="Closed" /\ preview=0 /\ terminal=0 /\ ~fault
====
