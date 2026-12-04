---- MODULE NativeKeepaliveHostSafety ----
EXTENDS Naturals, FiniteSets
VARIABLES a,ae,b,be,current,latest,owner,pending,accepted,slot,h,he,heartbeat,last,submitSlot
vars == <<a,ae,b,be,current,latest,owner,pending,accepted,slot,h,he,heartbeat,last,submitSlot>>
A == INSTANCE ModelGenerationPhase WITH state <- a, event <- ae
B == INSTANCE ModelGenerationPhase WITH state <- b, event <- be
H == INSTANCE ModelHostStreamPhase WITH state <- h, event <- he

Init == /\ A!Init /\ B!Init /\ H!Init
        /\ current=0 /\ latest=0 /\ owner=[i \in 1..2 |-> 0]
        /\ pending={} /\ accepted={} /\ slot=0 /\ heartbeat=0
        /\ last="init" /\ submitSlot=0

Publish == /\ current=0 /\ a="Candidate" /\ A!Next /\ ae'="Publish"
           /\ current'=1 /\ last'="publish"
           /\ UNCHANGED <<b,be,latest,owner,pending,accepted,slot,h,he,heartbeat,submitSlot>>
Replace == /\ current=1 /\ A!Next /\ ae'="Retire" /\ B!Next /\ be'="Publish"
           /\ current'=2 /\ slot'=0 /\ last'="replace"
           /\ UNCHANGED <<latest,owner,pending,accepted,h,he,heartbeat,submitSlot>>
Capture == /\ current#0 /\ latest<2 /\ latest'=latest+1
           /\ owner'=[owner EXCEPT ![latest']=current]
           /\ pending'=pending \cup {latest'} /\ slot'=0 /\ last'="capture"
           /\ UNCHANGED <<a,ae,b,be,current,accepted,h,he,heartbeat,submitSlot>>
Accept == /\ \E i \in pending:
               /\ pending'=pending \ {i} /\ accepted'=accepted \cup {i}
               /\ slot'=IF i=latest /\ owner[i]=current THEN i ELSE slot
          /\ last'="accept" /\ UNCHANGED <<a,ae,b,be,current,latest,owner,h,he,heartbeat,submitSlot>>
Reject == /\ \E i \in pending: pending'=pending \ {i}
          /\ last'="reject" /\ UNCHANGED <<a,ae,b,be,current,latest,owner,accepted,slot,h,he,heartbeat,submitSlot>>
Drop == /\ \E i \in 1..2: slot'=IF i=slot THEN 0 ELSE slot
        /\ last'="drop" /\ UNCHANGED <<a,ae,b,be,current,latest,owner,pending,accepted,h,he,heartbeat,submitSlot>>
OpenHeartbeat == /\ slot#0 /\ heartbeat=0
                 /\ H!Next /\ he'="Publish" /\ heartbeat'=slot
                 /\ last'="heartbeat_open"
                 /\ UNCHANGED <<a,ae,b,be,current,latest,owner,pending,accepted,slot,submitSlot>>
Submit == /\ heartbeat#0 /\ heartbeat=slot
          /\ H!Next /\ he'="BeginPull"
          /\ submitSlot'=slot /\ last'="submit"
          /\ UNCHANGED <<a,ae,b,be,current,latest,owner,pending,accepted,slot,heartbeat>>
Refuse == /\ heartbeat#0 /\ heartbeat#slot
          /\ H!Next /\ he'="BeginPull" /\ last'="refuse"
          /\ UNCHANGED <<a,ae,b,be,current,latest,owner,pending,accepted,slot,heartbeat,submitSlot>>
JoinPull == /\ heartbeat#0 /\ H!Next /\ he'="PullJoined" /\ last'="pull_join"
            /\ UNCHANGED <<a,ae,b,be,current,latest,owner,pending,accepted,slot,heartbeat,submitSlot>>
CloseHeartbeat == /\ heartbeat#0 /\ H!Next /\ he' \in {"BeginClose","Join"} /\ last'="close"
                  /\ UNCHANGED <<a,ae,b,be,current,latest,owner,pending,accepted,slot,heartbeat,submitSlot>>
ReleaseHeartbeat == /\ heartbeat#0 /\ h="Closed" /\ heartbeat'=0
                    /\ h'="Prepared" /\ he'="NONE" /\ last'="release"
                    /\ UNCHANGED <<a,ae,b,be,current,latest,owner,pending,accepted,slot,submitSlot>>
Next == Publish \/ Replace \/ Capture \/ Accept \/ Reject \/ Drop \/ OpenHeartbeat \/ Submit \/ Refuse \/
        JoinPull \/ CloseHeartbeat \/ ReleaseHeartbeat
Spec == Init /\ [][Next]_vars

TypeOK == /\ A!TypeOK /\ B!TypeOK /\ H!TypeOK /\ current \in 0..2 /\ latest \in 0..2
          /\ owner \in [1..2 -> 0..2] /\ pending \subseteq {1,2} /\ accepted \subseteq {1,2}
          /\ slot \in 0..2 /\ heartbeat \in 0..2 /\ submitSlot \in 0..2
SlotExact == slot#0 => (slot=latest /\ slot \in accepted /\ owner[slot]=current)
SubmitExact == last="submit" => (heartbeat=submitSlot /\ heartbeat#0)
====
