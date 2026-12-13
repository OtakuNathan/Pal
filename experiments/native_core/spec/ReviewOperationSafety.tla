---- MODULE ReviewOperationSafety ----
EXTENDS ReviewOperationPhase, Naturals
VARIABLES serial, owner, request, txnSerial, txn, sequence, lastSequence,
          txnOwner, observed, expected, leaveClaim, leaveExpected
vars == <<state,event,serial,owner,request,txnSerial,txn,sequence,lastSequence,
          txnOwner,observed,expected,leaveClaim,leaveExpected>>

SafetyInit ==
  /\ Init /\ serial=0 /\ owner=0 /\ request=0
  /\ txnSerial=0 /\ txn=0 /\ sequence=0 /\ lastSequence=0 /\ txnOwner=0
  /\ observed=0 /\ expected=0 /\ leaveClaim=0 /\ leaveExpected=0

Enter ==
  /\ Next /\ event'="Enter" /\ serial<2
  /\ serial'=serial+1 /\ owner'=serial' /\ request' \in 1..2
  /\ lastSequence'=0
  /\ UNCHANGED <<txnSerial,txn,sequence,txnOwner,observed,expected,leaveClaim,leaveExpected>>

BeginTxn ==
  /\ state="Held" /\ txn=0 /\ txnSerial<2
  /\ \E claim \in 1..2, attempt \in 1..2:
      /\ claim=owner /\ attempt>lastSequence
      /\ txnSerial'=txnSerial+1 /\ txn'=txnSerial'
      /\ sequence'=attempt /\ lastSequence'=attempt /\ txnOwner'=claim
  /\ UNCHANGED <<state,event,serial,owner,request,observed,expected,leaveClaim,leaveExpected>>

FinishTxn ==
  /\ txn#0 /\ txn'=0 /\ sequence'=0 /\ txnOwner'=0
  /\ UNCHANGED <<state,event,serial,owner,request,txnSerial,lastSequence,observed,expected,leaveClaim,leaveExpected>>

InspectTxn ==
  /\ \E claim \in 1..2, attempt \in 1..2:
      /\ observed'=IF claim=owner /\ attempt=sequence THEN txn ELSE 0
      /\ expected'=IF claim=txnOwner /\ attempt=sequence THEN txn ELSE 0
  /\ UNCHANGED <<state,event,serial,owner,request,txnSerial,txn,sequence,lastSequence,txnOwner,leaveClaim,leaveExpected>>

InspectOperation ==
  /\ \E claim \in 1..2:
      /\ observed'=IF claim=request THEN owner ELSE 0
      /\ expected'=IF state="Held" /\ claim=request THEN serial ELSE 0
  /\ UNCHANGED <<state,event,serial,owner,request,txnSerial,txn,sequence,lastSequence,txnOwner,leaveClaim,leaveExpected>>

Leave ==
  /\ Next /\ event'="Leave" /\ txn=0
  /\ leaveClaim' \in 1..2 /\ leaveClaim'=owner /\ leaveExpected'=owner
  /\ owner'=0 /\ request'=0 /\ lastSequence'=0
  /\ UNCHANGED <<serial,txnSerial,txn,sequence,txnOwner,observed,expected>>

Close ==
  /\ Next /\ event'="Close"
  /\ UNCHANGED <<serial,owner,request,txnSerial,txn,sequence,lastSequence,txnOwner,observed,expected,leaveClaim,leaveExpected>>

SafetyNext == Enter \/ BeginTxn \/ FinishTxn \/ InspectTxn \/ InspectOperation \/ Leave \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OwnerExact == /\ (state="Held") = (owner#0)
              /\ (owner#0) => owner=serial /\ request#0
TxnScoped == txn#0 => state="Held" /\ txnOwner=owner /\ sequence=lastSequence /\ sequence#0
InspectionExact == observed=expected
LeaveExact == leaveClaim=leaveExpected
ClosedIdle == state="Closed" => owner=0 /\ txn=0
====
