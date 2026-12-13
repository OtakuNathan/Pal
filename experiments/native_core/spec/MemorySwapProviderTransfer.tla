---- MODULE MemorySwapProviderTransfer ----
EXTENDS Naturals
\* Payload scope of the existing generated migration/background phases.
\* A is the source; B is a separately mounted target. Publication alone
\* cannot authorize target operations or retire the source authority.
VARIABLES provider,head,ticket,pin,phase,selected,bound,seenSource,seenTarget,seenProof,last
vars == <<provider,head,ticket,pin,phase,selected,bound,seenSource,seenTarget,seenProof,last>>
Init == /\ provider="A" /\ head=0 /\ ticket=1 /\ pin=0 /\ phase="idle"
        /\ selected="A" /\ bound=0 /\ seenSource=FALSE /\ seenTarget=FALSE /\ seenProof=FALSE /\ last="init"
Begin == /\ phase="idle" /\ provider="A" /\ head=0 /\ ticket>0
         /\ phase'="described" /\ pin'=ticket /\ last'="begin"
         /\ UNCHANGED <<provider,head,ticket,selected,bound,seenSource,seenTarget,seenProof>>
ChangeSource == /\ phase \in {"idle","described","claimed"}
                /\ provider' \in {"A","B"} /\ head' \in 0..1 /\ last'="source"
                /\ UNCHANGED <<ticket,pin,phase,selected,bound,seenSource,seenTarget,seenProof>>
ChangeTarget == /\ phase \in {"idle","described"} /\ ticket' \in 0..2 /\ last'="target"
                /\ UNCHANGED <<provider,head,pin,phase,selected,bound,seenSource,seenTarget,seenProof>>
Claim == /\ phase="described" /\ provider="A" /\ head=0 /\ ticket=pin /\ ticket>0
         /\ seenSource'=(provider="A" /\ head=0) /\ seenTarget'=(ticket=pin /\ ticket>0)
         /\ phase'="claimed" /\ last'="claim"
         /\ UNCHANGED <<provider,head,ticket,pin,selected,bound,seenProof>>
Publish == /\ phase="claimed" /\ provider="A" /\ head=0
           /\ seenSource'=(provider="A" /\ head=0) /\ provider'="B" /\ head'=1
           /\ phase'="published" /\ last'="publish"
           /\ UNCHANGED <<ticket,pin,selected,bound,seenTarget,seenProof>>
Bind == /\ phase="published" /\ provider="B" /\ head=1 /\ ticket=pin
        /\ \E physicalProvider \in {"A","B"}, physicalGeneration \in 0..1:
             /\ physicalProvider="B" /\ physicalGeneration=1
             /\ seenProof'=(physicalProvider="B" /\ physicalGeneration=1)
             /\ selected'="B" /\ bound'=physicalGeneration /\ phase'="bound" /\ last'="bind"
        /\ UNCHANGED <<provider,head,ticket,pin,seenSource,seenTarget>>
Release == /\ phase="bound" /\ phase'="released" /\ last'="release"
           /\ UNCHANGED <<provider,head,ticket,pin,selected,bound,seenSource,seenTarget,seenProof>>
Next == Begin \/ ChangeSource \/ ChangeTarget \/ Claim \/ Publish \/ Bind \/ Release
TransferSpec == Init /\ [][Next]_vars
ExactSource == last \in {"claim","publish"} => seenSource
ExactTarget == last="claim" => seenTarget
PhysicalTarget == last="bind" => seenProof /\ selected=provider /\ bound=head
ReleaseBound == phase="released" => selected=provider /\ bound=head /\ seenProof
====
