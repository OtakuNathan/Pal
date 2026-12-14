---- MODULE HttpReceiverSafety ----
EXTENDS Naturals
(* Ownership guard model for one transfer's accepted ReceiverPin and the
   distinct pin moved to the active callback. Reentrant next() admission
   must not revoke the callback currently on the owner stack. *)
VARIABLES alive, pending, callback, next, terminal, last, priorPending, priorCallback
Limit == 3
vars == <<alive,pending,callback,next,terminal,last,priorPending,priorCallback>>
Init ==
  /\ alive=TRUE /\ pending=0 /\ callback=0 /\ next=1 /\ terminal=FALSE
  /\ last="init" /\ priorPending=0 /\ priorCallback=0
Admit ==
  /\ alive /\ pending=0 /\ next<=Limit
  /\ pending'=next /\ next'=next+1 /\ last'="admit"
  /\ UNCHANGED <<alive,callback,terminal>>
PhysicalTerminal ==
  /\ alive /\ ~terminal /\ terminal'=TRUE /\ last'="terminal"
  /\ UNCHANGED <<alive,pending,callback,next>>
Deliver ==
  /\ alive /\ pending>0 /\ callback=0
  /\ callback'=pending /\ pending'=0
  /\ alive'=IF terminal THEN FALSE ELSE alive
  /\ last'="deliver" /\ UNCHANGED <<next,terminal>>
Return ==
  /\ callback>0 /\ callback'=0 /\ last'="return"
  /\ UNCHANGED <<alive,pending,next,terminal>>
ShutdownDrop ==
  /\ alive /\ pending=0 /\ callback=0 /\ alive'=FALSE /\ last'="drop"
  /\ UNCHANGED <<pending,callback,next,terminal>>
Next ==
  /\ (Admit \/ PhysicalTerminal \/ Deliver \/ Return \/ ShutdownDrop)
  /\ priorPending'=pending /\ priorCallback'=callback
Spec == Init /\ [][Next]_vars
AdmitEmpty == last="admit" => priorPending=0
ExactDelivery == last="deliver" => callback=priorPending /\ priorPending>0
NoDropPending == last="drop" => priorPending=0
PendingBelongsToTransfer == pending>0 => alive
DistinctPins == pending=0 \/ callback=0 \/ pending#callback
CallbackRetained == priorCallback>0 /\ last#"return" => callback=priorCallback
====
