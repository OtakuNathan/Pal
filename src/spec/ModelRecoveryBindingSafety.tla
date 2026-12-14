---- MODULE ModelRecoveryBindingSafety ----
EXTENDS ModelRecoveryTransactionPhase, Naturals
VARIABLES rootJoined, published, pinned, actualPin, actualOwner, priorKnown,
          ticket, issued, spent, sends, outstanding, transforming
vars == <<state,event,rootJoined,published,pinned,actualPin,actualOwner,priorKnown,
          ticket,issued,spent,sends,outstanding,transforming>>
Limit == 3
Awaiting == {"AwaitingEscalation","AwaitingContinuation"}
SafetyInit == Init /\ rootJoined=FALSE /\ published=1 /\ pinned=1
              /\ actualPin=pinned /\ actualOwner=1 /\ priorKnown=TRUE
              /\ ticket=0 /\ issued=FALSE /\ spent=FALSE /\ sends=0
              /\ outstanding=0 /\ transforming=FALSE
RootJoin == /\ ~rootJoined /\ rootJoined'=TRUE
            /\ UNCHANGED <<state,event,published,pinned,actualPin,actualOwner,priorKnown,
                           ticket,issued,spent,sends,outstanding,transforming>>
Replace == /\ published=1 /\ published'=2
           /\ UNCHANGED <<state,event,rootJoined,pinned,actualPin,actualOwner,priorKnown,
                          ticket,issued,spent,sends,outstanding,transforming>>
Admission == /\ Next /\ event' \in {"AdmitEscalation","AdmitContinuation"} /\ ticket<Limit
             /\ ticket'=ticket+1 /\ issued'=FALSE /\ spent'=FALSE
             /\ UNCHANGED <<rootJoined,published,pinned,actualPin,actualOwner,priorKnown,sends,outstanding,transforming>>
Decision == /\ Next /\ event' \notin {"AdmitEscalation","AdmitContinuation"}
            /\ UNCHANGED <<rootJoined,published,pinned,actualPin,actualOwner,priorKnown,
                           ticket,issued,spent,sends,outstanding,transforming>>
Issue == /\ state \in Awaiting /\ ~issued /\ issued'=TRUE
         /\ UNCHANGED <<state,event,rootJoined,published,pinned,actualPin,actualOwner,priorKnown,
                        ticket,spent,sends,outstanding,transforming>>
Send == /\ state \in Awaiting /\ issued /\ ~spent
        /\ rootJoined /\ outstanding=0 /\ ~transforming
        /\ \E owner \in {1,2}, known \in BOOLEAN:
             /\ owner=1 /\ known
             /\ actualOwner'=owner /\ priorKnown'=known
        /\ actualPin'=pinned /\ spent'=TRUE /\ sends'=sends+1 /\ outstanding'=outstanding+1
        /\ UNCHANGED <<state,event,rootJoined,published,pinned,ticket,issued,transforming>>
PhysicalJoin == /\ outstanding>0 /\ outstanding'=outstanding-1
                /\ UNCHANGED <<state,event,rootJoined,published,pinned,actualPin,actualOwner,priorKnown,
                               ticket,issued,spent,sends,transforming>>
BeginTransform == /\ rootJoined /\ outstanding=0 /\ ~transforming /\ transforming'=TRUE
                  /\ \E known \in BOOLEAN:
                       /\ known /\ priorKnown'=known
                  /\ actualPin'=pinned
                  /\ UNCHANGED <<state,event,rootJoined,published,pinned,actualOwner,ticket,issued,spent,sends,outstanding>>
FinishTransform == /\ transforming /\ transforming'=FALSE
                   /\ UNCHANGED <<state,event,rootJoined,published,pinned,actualPin,actualOwner,priorKnown,
                                  ticket,issued,spent,sends,outstanding>>
SafetyNext == RootJoin \/ Replace \/ Admission \/ Decision \/ Issue \/ Send \/ PhysicalJoin \/ BeginTransform \/ FinishTransform
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
PhysicalBeforeEffect == (outstanding>0 \/ transforming \/ sends>0) => rootJoined
PinnedGeneration == pinned=1 /\ actualPin=pinned
ExactOwner == actualOwner=1
RecognizedPrior == priorKnown
OnePhysicalCarrier == outstanding<=1
NoOverlappingTransform == transforming => outstanding=0
OneUsePerTicket == sends<=ticket
====
