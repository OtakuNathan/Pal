---- MODULE AnthropicKeepaliveCarrierSafety ----
EXTENDS Naturals, FiniteSets
VARIABLES a,ae,b,be,epoch,carrier,accepted,h,he,heartbeat,last,submitCarrier
vars == <<a,ae,b,be,epoch,carrier,accepted,h,he,heartbeat,last,submitCarrier>>
A == INSTANCE AnthropicCachePhase WITH state <- a, event <- ae
B == INSTANCE AnthropicCachePhase WITH state <- b, event <- be
H == INSTANCE ShapeStreamPhase WITH state <- h, event <- he

Init == /\ A!Init /\ B!Init /\ H!Init
        /\ epoch=0 /\ carrier=0 /\ accepted={} /\ heartbeat=0
        /\ last="init" /\ submitCarrier=0

PrepareFirst == /\ epoch=0 /\ A!Next /\ ae'="Prepare"
                /\ epoch'=1 /\ carrier'=0 /\ last'="prepare"
                /\ UNCHANGED <<b,be,accepted,h,he,heartbeat,submitCarrier>>
PrepareSecond == /\ epoch=1 /\ B!Next /\ be'="Prepare"
                 /\ epoch'=2 /\ carrier'=0 /\ last'="prepare"
                 /\ UNCHANGED <<a,ae,accepted,h,he,heartbeat,submitCarrier>>
Physical == /\ \/ /\ A!Next /\ ae' \in {"Admit","Join","Fail","Retire"} /\ UNCHANGED <<b,be>>
                 \/ /\ B!Next /\ be' \in {"Admit","Join","Fail","Retire"} /\ UNCHANGED <<a,ae>>
            /\ last'="physical" /\ UNCHANGED <<epoch,carrier,accepted,h,he,heartbeat,submitCarrier>>
AcceptFirst == /\ A!Next /\ ae'="Succeed"
               /\ accepted'=accepted \cup {1}
               /\ carrier'=IF epoch=1 THEN 1 ELSE carrier
               /\ last'="accept" /\ UNCHANGED <<b,be,epoch,h,he,heartbeat,submitCarrier>>
AcceptSecond == /\ B!Next /\ be'="Succeed"
                /\ accepted'=accepted \cup {2}
                /\ carrier'=IF epoch=2 THEN 2 ELSE carrier
                /\ last'="accept" /\ UNCHANGED <<a,ae,epoch,h,he,heartbeat,submitCarrier>>
Drop == /\ carrier#0 /\ carrier'=0 /\ last'="drop"
        /\ UNCHANGED <<a,ae,b,be,epoch,accepted,h,he,heartbeat,submitCarrier>>
OpenHeartbeat == /\ carrier#0 /\ heartbeat=0
                 /\ heartbeat'=carrier /\ h'="Prepared" /\ he'="NONE"
                 /\ last'="heartbeat_prepare"
                 /\ UNCHANGED <<a,ae,b,be,epoch,carrier,accepted,submitCarrier>>
SubmitHeartbeat == /\ heartbeat#0 /\ heartbeat=carrier
                   /\ H!Next /\ he'="Submit"
                   /\ submitCarrier'=carrier /\ last'="heartbeat_submit"
                   /\ UNCHANGED <<a,ae,b,be,epoch,carrier,accepted,heartbeat>>
RefuseHeartbeat == /\ heartbeat#0 /\ heartbeat#carrier
                   /\ H!Next /\ he'="Refuse" /\ last'="heartbeat_refuse"
                   /\ UNCHANGED <<a,ae,b,be,epoch,carrier,accepted,heartbeat,submitCarrier>>
HeartbeatClose == /\ heartbeat#0 /\ H!Next /\ he' \in {"Cancel","Join"}
                  /\ last'="heartbeat_close"
                  /\ UNCHANGED <<a,ae,b,be,epoch,carrier,accepted,heartbeat,submitCarrier>>
ReleaseHeartbeat == /\ heartbeat#0 /\ h="Joined" /\ heartbeat'=0
                    /\ last'="heartbeat_release"
                    /\ UNCHANGED <<a,ae,b,be,epoch,carrier,accepted,h,he,submitCarrier>>

Next == PrepareFirst \/ PrepareSecond \/ Physical \/ AcceptFirst \/ AcceptSecond \/ Drop \/
        OpenHeartbeat \/ SubmitHeartbeat \/ RefuseHeartbeat \/ HeartbeatClose \/ ReleaseHeartbeat
Spec == Init /\ [][Next]_vars
TypeOK == /\ A!TypeOK /\ B!TypeOK /\ H!TypeOK
          /\ epoch \in 0..2 /\ carrier \in 0..2 /\ heartbeat \in 0..2 /\ accepted \subseteq {1,2}
          /\ submitCarrier \in 0..2
AcceptedCarrier == carrier#0 => carrier \in accepted
LatestCarrier == carrier#0 => carrier=epoch
ExactHeartbeatSubmit == last="heartbeat_submit" => (heartbeat=submitCarrier /\ heartbeat#0)
====
