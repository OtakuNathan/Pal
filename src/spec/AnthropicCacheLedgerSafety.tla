---- MODULE AnthropicCacheLedgerSafety ----
EXTENDS Naturals, FiniteSets
CONSTANT Max
VARIABLES phase,event,inc,seq,pending,candidate,delta,submitted,accum,accepted,commits,audit
vars == <<phase,event,inc,seq,pending,candidate,delta,submitted,accum,accepted,commits,audit>>
P == INSTANCE AnthropicCachePhase WITH state <- phase, event <- event
Tickets == (1..2) \X (1..Max)
None == <<0,0>>
Current == <<inc,seq>>
Track == <<submitted,accum>>
Audit(kind,ticket,applied) == [kind |-> kind, ticket |-> ticket, prior |-> pending, oldPhase |-> phase,
                              oldTrack |-> Track, candidate |-> candidate, delta |-> delta, applied |-> applied]
Init == /\ P!Init /\ inc=1 /\ seq=0 /\ pending=None /\ candidate=0 /\ delta=0
        /\ submitted=0 /\ accum=0 /\ accepted={} /\ commits=0
        /\ audit=[kind |-> "init",ticket |-> None,prior |-> None,oldPhase |-> "Idle",oldTrack |-> <<0,0>>,
                   candidate |-> 0,delta |-> 0,applied |-> FALSE]
Prepare == /\ seq<Max /\ phase#"Retired" /\ P!Next /\ event'="Prepare"
           /\ seq'=seq+1 /\ pending' = <<inc,seq'>>
           /\ candidate' \in 0..2 /\ delta' \in 0..1
           \* The real span/fingerprint and epoch guard can invalidate a
           \* track on preparation. Abstract that guard without authorizing
           \* a settlement or asserting numeric economics from this model.
           /\ \E nextTrack \in {Track, <<0,0>>}: /\ submitted'=nextTrack[1] /\ accum'=nextTrack[2]
           /\ audit'=Audit("prepare",None,FALSE)
           /\ UNCHANGED <<inc,accepted,commits>>
Admit == /\ \E ticket \in Tickets:
           /\ phase="Prepared" /\ ticket=pending /\ P!Next /\ event'="Admit"
           /\ audit'=Audit("admit",ticket,FALSE)
         /\ UNCHANGED <<inc,seq,pending,candidate,delta,submitted,accum,accepted,commits>>
Join == /\ \E ticket \in Tickets:
           /\ phase="Submitted" /\ ticket=pending /\ P!Next /\ event'="Join"
           /\ audit'=Audit("join",ticket,FALSE)
        /\ UNCHANGED <<inc,seq,pending,candidate,delta,submitted,accum,accepted,commits>>
Succeed == /\ \E ticket \in Tickets, applied \in BOOLEAN:
             /\ phase="Joined" /\ ticket=pending /\ P!Next /\ event'="Succeed"
             /\ submitted'=IF applied /\ candidate#0 THEN candidate ELSE submitted
             /\ accum'=IF applied /\ candidate#0 THEN 0 ELSE accum+delta
             /\ accepted'=accepted \cup {ticket} /\ commits'=commits+1
             /\ audit'=Audit("success",ticket,applied)
           /\ pending'=None /\ UNCHANGED <<inc,seq,candidate,delta>>
Fail == /\ \E ticket \in Tickets:
          /\ phase \in {"Prepared","Submitted","Joined"} /\ ticket=pending /\ P!Next /\ event'="Fail"
          /\ audit'=Audit("fail",ticket,FALSE)
        /\ pending'=None /\ UNCHANGED <<inc,seq,candidate,delta,submitted,accum,accepted,commits>>
Ignore == /\ \E ticket \in Tickets:
            /\ (ticket#pending \/ phase#"Joined")
            /\ audit'=Audit("ignored",ticket,FALSE)
          /\ UNCHANGED <<phase,event,inc,seq,pending,candidate,delta,submitted,accum,accepted,commits>>
Retire == /\ phase#"Retired" /\ P!Next /\ event'="Retire" /\ pending'=None
          /\ audit'=Audit("retire",None,FALSE)
          /\ UNCHANGED <<inc,seq,candidate,delta,submitted,accum,accepted,commits>>
Reopen == /\ phase="Retired" /\ inc<2
          \* A fresh owner is a new generated machine instance, not a
          \* transition out of the terminal state of the old instance.
          /\ phase'="Idle" /\ event'="NONE" /\ inc'=inc+1 /\ seq'=0 /\ pending'=None
          /\ candidate'=0 /\ delta'=0 /\ submitted'=0 /\ accum'=0
          /\ audit'=Audit("reopen",None,FALSE) /\ UNCHANGED <<accepted,commits>>
Next == Prepare \/ Admit \/ Join \/ Succeed \/ Fail \/ Ignore \/ Retire \/ Reopen
Spec == Init /\ [][Next]_vars
TypeOK == /\ phase \in P!States /\ event \in (P!Events \cup {"NONE"})
          /\ inc \in 1..2 /\ seq \in 0..Max /\ pending \in Tickets \cup {None}
          /\ candidate \in 0..2 /\ delta \in 0..1 /\ submitted \in 0..2 /\ accum \in 0..Max
          /\ accepted \subseteq Tickets /\ commits \in 0..(2*Max)
PendingExact == (phase \in {"Prepared","Submitted","Joined"}) => pending=Current
NoPendingAfterTerminal == (phase \in {"Idle","Settled","Retired"}) => pending=None
CommitExact == audit.kind="success" => (audit.ticket=audit.prior /\ audit.ticket=Current /\ audit.oldPhase="Joined")
AppliedOnly == audit.kind="success" =>
  Track=(IF audit.applied /\ audit.candidate#0 THEN <<audit.candidate,0>> ELSE <<audit.oldTrack[1],audit.oldTrack[2]+audit.delta>>)
FailedOrStaleRetains == audit.kind \in {"fail","ignored","join"} => Track=audit.oldTrack
NoDuplicate == commits=Cardinality(accepted)
====
