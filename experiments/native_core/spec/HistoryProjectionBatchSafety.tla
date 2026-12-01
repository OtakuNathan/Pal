---- MODULE HistoryProjectionBatchSafety ----
EXTENDS Naturals
CONSTANT MaxToken
VARIABLES current, cached, batch, pinned, requested, last, priorCurrent
vars == <<current,cached,batch,pinned,requested,last,priorCurrent>>
Init ==
  /\ current=1 /\ cached=0 /\ batch=0 /\ pinned=0
  /\ requested=0 /\ last="init" /\ priorCurrent=1
Replace ==
  /\ current<MaxToken /\ current'=current+1 /\ last'="replace"
  /\ UNCHANGED <<cached,batch,pinned,requested>>
Project ==
  /\ \E token \in 1..MaxToken:
       /\ token=current /\ requested'=token
       /\ cached'=current /\ batch'=current /\ pinned'=current
  /\ last'="project" /\ UNCHANGED current
Reuse ==
  /\ cached=current
  /\ \E token \in 1..MaxToken:
       /\ token=current /\ requested'=token /\ pinned'=batch
  /\ last'="reuse" /\ UNCHANGED <<current,cached,batch>>
Next ==
  /\ (Replace \/ Project \/ Reuse)
  /\ priorCurrent'=current
Spec == Init /\ [][Next]_vars
CacheExact == cached=batch
ExactSource == last \in {"project","reuse"} => requested=priorCurrent /\ pinned=priorCurrent
PinImmutable == pinned<=current
====
