---- MODULE SubscriptionAccessSafety ----
EXTENDS SubscriptionAccessPhase, Naturals
VARIABLES intent, held, pending, physical, refreshed, refreshCount, commitDue, grant, durable, authorized, exact
vars == <<state,event,intent,held,pending,physical,refreshed,refreshCount,commitDue,grant,durable,authorized,exact>>
SafetyInit == Init
              /\ intent \in {"authorize","pause","resume"}
              /\ held=FALSE /\ pending=TRUE /\ physical=FALSE
              /\ refreshed=FALSE /\ refreshCount=0 /\ commitDue=FALSE /\ grant=FALSE
              /\ durable=FALSE /\ authorized=FALSE /\ exact=TRUE
Physical == /\ pending /\ ~physical /\ physical'=TRUE
            /\ UNCHANGED <<state,event,intent,held,pending,refreshed,refreshCount,commitDue,grant,durable,authorized,exact>>
Acquired == /\ physical /\ Next /\ event'="Acquired"
            /\ held'=TRUE /\ pending'=FALSE /\ physical'=FALSE
            /\ grant' \in BOOLEAN
            /\ commitDue'=IF intent="authorize" THEN FALSE ELSE grant'
            /\ exact'=(exact /\ physical)
            /\ UNCHANGED <<intent,refreshed,refreshCount,durable,authorized>>
AcquireFailed == /\ physical /\ Next /\ event'="AcquireFailed"
                 /\ pending'=FALSE /\ physical'=FALSE
                 /\ exact'=(exact /\ physical)
                 /\ UNCHANGED <<intent,held,refreshed,refreshCount,commitDue,grant,durable,authorized>>
Refresh == /\ intent="authorize" /\ held /\ ~refreshed
           /\ Next /\ event'="Refresh"
           /\ refreshed'=TRUE /\ refreshCount'=refreshCount+1
           /\ pending'=TRUE /\ physical'=FALSE
           /\ UNCHANGED <<intent,held,commitDue,grant,durable,authorized,exact>>
RefreshJoined == /\ physical /\ Next /\ event'="RefreshJoined"
                 /\ pending'=FALSE /\ physical'=FALSE
                 /\ commitDue' \in BOOLEAN /\ grant' \in BOOLEAN
                 /\ (grant' => commitDue')
                 /\ exact'=(exact /\ physical)
                 /\ UNCHANGED <<intent,held,refreshed,refreshCount,durable,authorized>>
Commit == /\ held /\ commitDue /\ Next /\ event'="Commit"
          /\ pending'=TRUE /\ physical'=FALSE
          /\ UNCHANGED <<intent,held,refreshed,refreshCount,commitDue,grant,durable,authorized,exact>>
Release == /\ held /\ ~commitDue /\ Next /\ event'="Release"
           /\ pending'=TRUE /\ physical'=FALSE
           /\ UNCHANGED <<intent,held,refreshed,refreshCount,commitDue,grant,durable,authorized,exact>>
Settled == /\ physical /\ Next /\ event'="Settled"
           /\ held'=FALSE /\ pending'=FALSE /\ physical'=FALSE
           /\ \E success \in BOOLEAN:
                /\ durable'=(state="Committing" /\ success)
                /\ authorized'=(intent="authorize" /\ grant /\ success)
                /\ exact'=(exact /\ physical)
           /\ UNCHANGED <<intent,refreshed,refreshCount,commitDue,grant>>
SafetyNext == Physical \/ Acquired \/ AcquireFailed \/ Refresh \/ RefreshJoined \/ Commit \/ Release \/ Settled
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
HeldExact == held = (state \in {"Held","Refreshing","Committing","Releasing"})
PendingExact == pending = (state \in {"Acquiring","Refreshing","Committing","Releasing"})
NoEarlyGrant == authorized => state="Joined" /\ ~held /\ ~pending
CommitBeforeGrant == authorized /\ commitDue => durable
ReleaseExact == state="Releasing" => ~commitDue
RefreshOnce == refreshCount<=1
PhysicalJoined == exact
====
