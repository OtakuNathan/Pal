---- MODULE AnthropicTurnRetirementSafety ----
EXTENDS Naturals, FiniteSets
VARIABLES a,ae,b,be,current,closed,targets,done,last
vars == <<a,ae,b,be,current,closed,targets,done,last>>
A == INSTANCE AnthropicCachePhase WITH state <- a, event <- ae
B == INSTANCE AnthropicCachePhase WITH state <- b, event <- be

Init == /\ A!Init /\ B!Init /\ current=1 /\ closed=FALSE
        /\ targets={} /\ done=FALSE /\ last="init"

Replace == /\ current=1 /\ current'=2 /\ last'="replace"
           /\ UNCHANGED <<a,ae,b,be,closed,targets,done>>
Prepare == /\ ~closed
           /\ IF current=1
                 THEN /\ A!Next /\ ae'="Prepare" /\ UNCHANGED <<b,be>>
                 ELSE /\ B!Next /\ be'="Prepare" /\ UNCHANGED <<a,ae>>
           /\ last'="prepare" /\ UNCHANGED <<current,closed,targets,done>>
Physical == /\ \/ /\ A!Next /\ ae' \in {"Admit","Join","Fail"} /\ UNCHANGED <<b,be>>
                 \/ /\ current=2 /\ B!Next /\ be' \in {"Admit","Join","Fail"} /\ UNCHANGED <<a,ae>>
            /\ last'="physical" /\ UNCHANGED <<current,closed,targets,done>>
Accept == /\ ~closed
          /\ \/ /\ A!Next /\ ae'="Succeed" /\ UNCHANGED <<b,be>>
             \/ /\ current=2 /\ B!Next /\ be'="Succeed" /\ UNCHANGED <<a,ae>>
          /\ last'="accept" /\ UNCHANGED <<current,closed,targets,done>>
CloseTurn == /\ ~closed /\ closed'=TRUE /\ targets'=1..current
             /\ last'="close" /\ UNCHANGED <<a,ae,b,be,current,done>>
RetireImage == /\ closed
               /\ \/ /\ 1 \in targets /\ A!Next /\ ae'="Retire" /\ UNCHANGED <<b,be>>
                  \/ /\ 2 \in targets /\ B!Next /\ be'="Retire" /\ UNCHANGED <<a,ae>>
               /\ last'="retire" /\ UNCHANGED <<current,closed,targets,done>>
Finish == /\ closed /\ ~done /\ a="Retired" /\ (2 \notin targets \/ b="Retired")
          /\ done'=TRUE /\ last'="finish" /\ UNCHANGED <<a,ae,b,be,current,closed,targets>>
Next == Replace \/ Prepare \/ Physical \/ Accept \/ CloseTurn \/ RetireImage \/ Finish
Spec == Init /\ [][Next]_vars

TypeOK == /\ A!TypeOK /\ B!TypeOK /\ current \in 1..2
          /\ closed \in BOOLEAN /\ targets \subseteq (1..current) /\ done \in BOOLEAN
ClosedAdmission == last="prepare" => ~closed
ClosedAcceptance == last="accept" => ~closed
RetirementComplete == done => (closed /\ a="Retired" /\ (2 \notin targets \/ b="Retired"))
====
