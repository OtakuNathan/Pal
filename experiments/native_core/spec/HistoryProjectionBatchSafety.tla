---- MODULE HistoryProjectionBatchSafety ----
EXTENDS Naturals
CONSTANT MaxToken
VARIABLES current, wire, cached, batch, pinned, requested, last
vars == <<current,wire,cached,batch,pinned,requested,last>>
Init ==
  /\ current=1 /\ wire=1 /\ cached=0 /\ batch=0 /\ pinned=0
  /\ requested=0 /\ last="init"

(* Only the history owner can prove that all model-visible dependencies
   survived a replacement. Model that comparison as the unchanged branch. *)
Replace ==
  /\ current<MaxToken /\ current'=current+1 /\ last'="replace"
  /\ \/ /\ wire'=current+1 /\ cached'=cached
     \/ /\ wire'=wire /\ cached'=(IF cached=current THEN current+1 ELSE cached)
  /\ UNCHANGED <<batch,pinned,requested>>
Project ==
  /\ \E token \in 1..MaxToken:
       /\ token=current /\ requested'=token
       /\ cached'=current /\ batch'=wire /\ pinned'=wire
  /\ last'="project" /\ UNCHANGED <<current,wire>>
Reuse ==
  /\ cached=current
  /\ \E token \in 1..MaxToken:
       /\ token=current /\ requested'=token /\ pinned'=batch
  /\ last'="reuse" /\ UNCHANGED <<current,wire,cached,batch>>
Next == Replace \/ Project \/ Reuse
Spec == Init /\ [][Next]_vars
CacheExact == cached=current => batch=wire
ExactSource == last \in {"project","reuse"} => requested=current /\ pinned=wire
PinImmutable == pinned<=current
====
