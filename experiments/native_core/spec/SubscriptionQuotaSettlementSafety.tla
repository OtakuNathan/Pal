---- MODULE SubscriptionQuotaSettlementSafety ----
EXTENDS Naturals
VARIABLES seen, pending, joined, persisted, published, claimed, closed, cancelled
vars == <<seen,pending,joined,persisted,published,claimed,closed,cancelled>>
Init == /\ seen=FALSE /\ pending=FALSE /\ joined=FALSE /\ persisted=FALSE
        /\ published=FALSE /\ claimed=FALSE /\ closed=FALSE /\ cancelled=FALSE
Observe == /\ ~seen /\ ~closed /\ seen'=TRUE /\ pending'=TRUE
           /\ UNCHANGED <<joined,persisted,published,claimed,closed,cancelled>>
PauseJoined == /\ pending /\ ~joined /\ joined'=TRUE /\ persisted' \in BOOLEAN
               /\ UNCHANGED <<seen,pending,published,claimed,closed,cancelled>>
Publish == /\ pending /\ joined /\ published'=TRUE /\ pending'=FALSE
           /\ claimed'=persisted
           /\ UNCHANGED <<seen,joined,persisted,closed,cancelled>>
Cancel == /\ ~closed /\ ~cancelled /\ cancelled'=TRUE
          /\ UNCHANGED <<seen,pending,joined,persisted,published,claimed,closed>>
Close == /\ ~closed /\ ~pending /\ closed'=TRUE
         /\ UNCHANGED <<seen,pending,joined,persisted,published,claimed,cancelled>>
Next == Observe \/ PauseJoined \/ Publish \/ Cancel \/ Close
Spec == Init /\ [][Next]_vars
PublishAfterJoin == published => joined
PauseExact == published => claimed=persisted
CloseAfterSettlement == closed /\ seen => published
PendingExact == pending = (seen /\ ~published)
====
