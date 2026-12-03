---- MODULE BudgetBookSafety ----
EXTENDS Naturals, Sequences, FiniteSets
CONSTANT Max
Pins == 1..3
Symbols == {"a","b"}
Tools == 1..2
Partitions == 1..2
PinSequences == UNION {[1..n -> Pins] : n \in 0..Max}
RightSequences == UNION {[1..n -> Symbols] : n \in 0..1}
Fact(pin) == IF pin=2 THEN "b" ELSE "a"
Facts(pins) == [i \in 1..Len(pins) |-> Fact(pins[i])]
Changed(old,new) == Cardinality({i \in 1..Len(new) : i>Len(old) \/ new[i]#old[i]})
Prefix(current,boundary) == Len(current)>=Len(boundary) /\ SubSeq(current,1,Len(boundary))=boundary
VARIABLES recipe,facts,old,prepared,current,tools,partition,boundary,boundaryTools,boundaryPartition,boundaryTokens,matched,baseline,last
vars == <<recipe,facts,old,prepared,current,tools,partition,boundary,boundaryTools,boundaryPartition,boundaryTokens,matched,baseline,last>>
Init ==
  /\ recipe= <<>> /\ facts= <<>> /\ old= <<>> /\ prepared=0 /\ current= <<>>
  /\ tools=1 /\ partition=1 /\ boundary= <<>> /\ boundaryTools=1 /\ boundaryPartition=1 /\ boundaryTokens=0
  /\ matched=FALSE /\ baseline=0 /\ last="init"
Measure ==
  /\ \E pins \in PinSequences, right \in RightSequences, tool \in Tools, key \in Partitions:
    /\ recipe'=pins /\ old'=recipe
    \* Same exact immutable recipe may reuse its aggregate without
    \* revisiting individual stable facts.
    /\ facts'=IF pins=recipe THEN facts ELSE Facts(pins)
    /\ prepared'=Changed(recipe,pins)
    /\ current'=facts' \o right /\ tools'=tool /\ partition'=key
    /\ matched'=(boundary# <<>> /\ Prefix(current',boundary) /\ tool=boundaryTools /\ key=boundaryPartition)
    /\ baseline'=IF matched' THEN boundaryTokens ELSE 0
    /\ last'="measure"
  /\ UNCHANGED <<boundary,boundaryTools,boundaryPartition,boundaryTokens>>
Remember ==
  /\ \E response \in Symbols:
    /\ boundary'=Append(current,response)
    /\ boundaryTools'=tools /\ boundaryPartition'=partition /\ boundaryTokens'=5 /\ last'="remember"
  /\ UNCHANGED <<recipe,facts,old,prepared,current,tools,partition,matched,baseline>>
Refuse ==
  /\ old'=recipe /\ last'="refuse"
  /\ UNCHANGED <<recipe,facts,prepared,current,tools,partition,boundary,boundaryTools,boundaryPartition,boundaryTokens,matched,baseline>>
Next == Measure \/ Remember \/ Refuse
Spec == Init /\ [][Next]_vars
ExactFacts == facts=Facts(recipe)
StablePrepared == last="measure" => prepared=Changed(old,recipe)
MatchExact == last="measure" => matched=(boundary# <<>> /\ Prefix(current,boundary) /\ tools=boundaryTools /\ partition=boundaryPartition)
BaselineExact == last="measure" => baseline=IF matched THEN boundaryTokens ELSE 0
RefusalRetains == last="refuse" => recipe=old
====
