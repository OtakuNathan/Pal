---- MODULE SubscriptionResponseSafety ----
EXTENDS ResponsesItemPhase
VARIABLES candidate, terminalKind, exactNamespace
vars == <<state,event,candidate,terminalKind,exactNamespace>>
SafetyInit ==
  /\ Init /\ candidate = TRUE
  /\ terminalKind = "none" /\ exactNamespace = TRUE
Offer ==
  /\ state # "Settled"
  /\ candidate' \in BOOLEAN
  /\ terminalKind' \in {"none","completed","incomplete","bare","failed"}
  /\ UNCHANGED <<state,event,exactNamespace>>
OpenItem ==
  /\ Next /\ event' = "OpenItem" /\ candidate
  /\ exactNamespace' = (exactNamespace /\ candidate)
  /\ UNCHANGED <<candidate,terminalKind>>
CloseItem ==
  /\ Next /\ event' = "CloseItem" /\ candidate
  /\ exactNamespace' = (exactNamespace /\ candidate)
  /\ UNCHANGED <<candidate,terminalKind>>
Settle ==
  /\ Next /\ event' = "Settle" /\ candidate /\ terminalKind = "completed"
  /\ exactNamespace' = (exactNamespace /\ candidate)
  /\ UNCHANGED <<candidate,terminalKind>>
Other ==
  /\ Next /\ event' \notin {"OpenItem","CloseItem","Settle"}
  /\ UNCHANGED <<candidate,terminalKind,exactNamespace>>
SafetyNext == Offer \/ OpenItem \/ CloseItem \/ Settle \/ Other
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
NamespaceExact == exactNamespace
CompletedOnly == state = "Settled" => terminalKind = "completed"
====
