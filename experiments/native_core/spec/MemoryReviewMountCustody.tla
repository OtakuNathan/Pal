---- MODULE MemoryReviewMountCustody ----
EXTENDS Naturals
\* Payload/receipt model over the generated ModuleRoster membership
\* relation. A is the active provider; B is a declared unbound factory.
\* A pending physical observation owns the exact unpublished claim.
VARIABLES catalogue,claimed,visible,next,pending,activeMounted,joined,last,seenProof,seenAnchor,seenToken
vars == <<catalogue,claimed,visible,next,pending,activeMounted,joined,last,seenProof,seenAnchor,seenToken>>
Init == /\ catalogue="A" /\ claimed=0 /\ visible=0 /\ next=1 /\ pending=FALSE
        /\ activeMounted=TRUE /\ joined=FALSE /\ last="init"
        /\ seenProof=FALSE /\ seenAnchor=FALSE /\ seenToken=0
ChangeCatalogue == /\ ~joined /\ catalogue' \in {"A","B"} /\ last'="catalogue"
                   /\ UNCHANGED <<claimed,visible,next,pending,activeMounted,joined,seenProof,seenAnchor,seenToken>>
Claim == /\ ~joined /\ ~pending /\ claimed=0 /\ next<=2
         /\ claimed'=next /\ next'=next+1 /\ pending'=TRUE /\ last'="claim"
         /\ UNCHANGED <<catalogue,visible,activeMounted,joined,seenProof,seenAnchor,seenToken>>
Settle == /\ ~joined /\ pending
          /\ \E receipt \in 1..2, proof \in BOOLEAN:
             /\ receipt=claimed
             /\ LET ok == proof /\ catalogue="A" IN
                /\ claimed'=IF ok THEN claimed ELSE 0
                /\ visible'=IF ok THEN claimed ELSE 0
                /\ last'=IF ok THEN "published" ELSE "abort"
             /\ seenProof'=proof /\ seenAnchor'=(catalogue="A") /\ seenToken'=receipt
          /\ pending'=FALSE /\ UNCHANGED <<catalogue,next,activeMounted,joined>>
Detach == /\ ~joined /\ ~pending
          /\ \E target \in {"A","B"}, receipt \in 1..2:
             /\ target="B" /\ catalogue="A" /\ visible#0 /\ receipt=visible
             /\ claimed'=0 /\ visible'=0 /\ activeMounted'=(activeMounted /\ target#"A")
             /\ seenAnchor'=(catalogue="A") /\ seenToken'=receipt /\ last'="detach"
          /\ UNCHANGED <<catalogue,next,pending,joined,seenProof>>
Shutdown == /\ ~joined /\ ~pending
            /\ joined'=TRUE /\ activeMounted'=FALSE /\ claimed'=0 /\ visible'=0 /\ last'="shutdown"
            /\ UNCHANGED <<catalogue,next,pending,seenProof,seenAnchor,seenToken>>
Next == ChangeCatalogue \/ Claim \/ Settle \/ Detach \/ Shutdown
CustodySpec == Init /\ [][Next]_vars
UnpublishedClaim == pending => visible=0 /\ claimed#0
ExactPublication == last="published" => seenProof /\ seenAnchor /\ seenToken=visible /\ visible=claimed
ExactRetirement == last="detach" => seenAnchor
ActiveProtected == ~joined => activeMounted
JoinedRetirement == joined => ~pending /\ claimed=0 /\ visible=0
====
