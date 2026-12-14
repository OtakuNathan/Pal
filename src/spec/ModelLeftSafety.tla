---- MODULE ModelLeftSafety ----
EXTENDS ModelLeftPhase, Naturals, FiniteSets
CONSTANT MaxToken
VARIABLES token,nextToken,generation,ids,parent,pinned,attempted,right,last,priorToken,priorIds,priorGeneration
vars == <<state,event,token,nextToken,generation,ids,parent,pinned,attempted,right,last,priorToken,priorIds,priorGeneration>>
SafetyInit ==
  /\ Init /\ token=0 /\ nextToken=1 /\ generation=0 /\ ids={}
  /\ parent=0 /\ pinned=0 /\ attempted=0 /\ right=0 /\ last="init"
  /\ priorToken=0 /\ priorIds={} /\ priorGeneration=0
Replace ==
  /\ nextToken<=MaxToken
  /\ \E base \in 0..MaxToken:
       /\ base=token /\ attempted'=base
       /\ Next /\ event'="Replace"
  /\ token'=nextToken /\ nextToken'=nextToken+1
  /\ generation'=generation+1 /\ parent'=0
  /\ ids' \in (SUBSET (1..3)) \ {{}}
  /\ last'="replace" /\ UNCHANGED <<pinned,right>>
Append ==
  /\ state="Sealed" /\ nextToken<=MaxToken
  /\ \E base \in 0..MaxToken:
       /\ base=token /\ attempted'=base
       /\ Next /\ event'="Append"
  /\ \E addition \in 1..3:
       /\ addition \notin ids /\ right'=addition /\ ids'=ids \cup {addition}
  /\ parent'=token /\ token'=nextToken /\ nextToken'=nextToken+1
  /\ last'="append" /\ UNCHANGED <<generation,pinned>>
Resolve ==
  /\ state="Sealed"
  /\ \E base \in 0..MaxToken: /\ base=token /\ attempted'=base /\ pinned'=token
  /\ \E item \in 1..3: /\ item \notin ids /\ right'=item
  /\ last'="resolve" /\ UNCHANGED <<state,event,token,nextToken,generation,ids,parent>>
Forget ==
  /\ state="Sealed"
  /\ \E base \in 0..MaxToken:
       /\ base=token /\ attempted'=base /\ Next /\ event'="Forget"
  /\ token'=0 /\ ids'={} /\ generation'=0 /\ parent'=0 /\ last'="forget"
  /\ UNCHANGED <<nextToken,pinned,right>>
SafetyNext ==
  /\ (Replace \/ Append \/ Resolve \/ Forget)
  /\ priorToken'=token /\ priorIds'=ids /\ priorGeneration'=generation
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
StateExact == (state="Sealed")=(token#0) /\ (token=0 => ids={})
BaseExact == last \in {"replace","append","forget"} => attempted=priorToken
PromotionExact == last="append" => parent=priorToken /\ generation=priorGeneration /\ priorIds \subseteq ids /\ right \notin priorIds
ResolveExact == last="resolve" => attempted=priorToken /\ pinned=priorToken
RightDisjoint == last="resolve" => right \notin priorIds
TokenUnique == token<nextToken /\ pinned<nextToken
====
