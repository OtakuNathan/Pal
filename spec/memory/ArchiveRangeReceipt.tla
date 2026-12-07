---- MODULE ArchiveRangeReceipt ----
EXTENDS Naturals, Sequences, FiniteSets
CONSTANTS EarlyRetire, BlindRetry
VARIABLES task, planned, offsets, visible, durable, joined

(* Two successive compact tasks, two date partitions, two distinguishable
   bytes per partition. The durable outbox plan survives process loss.
   Unacknowledged writes may survive any prefix of their visible extent.
   External noncooperating writes are outside this single-writer model. *)
Days == 1..2
Tasks == 1..2
Payload(t,d) == <<(t-1)*4+(d-1)*2+1, (t-1)*4+(d-1)*2+2>>
Past(t,d) == IF t=1 THEN <<>> ELSE IF t=2 THEN Payload(1,d) ELSE Payload(1,d) \o Payload(2,d)
Expected(t,d) == Past(t,d) \o Payload(t,d)
Prefix(a,b) == Len(a)<=Len(b) /\ a=SubSeq(b,1,Len(a))
Vars == <<task,planned,offsets,visible,durable,joined>>

Init == /\ task=1 /\ planned=FALSE /\ offsets=[d \in Days |-> 0]
        /\ visible=[d \in Days |-> <<>>] /\ durable=visible /\ joined={}
Prepare == /\ task \in Tasks /\ ~planned
           /\ planned'=TRUE /\ offsets'=[d \in Days |-> Len(visible[d])]
           /\ UNCHANGED <<task,visible,durable,joined>>
WriteSuffix == /\ planned /\ task \in Tasks
          /\ \E d \in Days:
                /\ Prefix(visible[d],Expected(task,d))
                /\ Len(visible[d])<Len(Expected(task,d))
                /\ \E n \in (Len(visible[d])+1)..Len(Expected(task,d)):
                      visible'=[visible EXCEPT ![d]=SubSeq(Expected(task,d),1,n)]
          /\ UNCHANGED <<task,planned,offsets,durable,joined>>
(* A broken retry appends the entire payload onto its already-written prefix. *)
RetryMutant == /\ BlindRetry /\ planned /\ task \in Tasks
               /\ \E d \in Days:
                     /\ Len(visible[d])>offsets[d]
                     /\ visible'=[visible EXCEPT ![d]=@ \o Payload(task,d)]
               /\ UNCHANGED <<task,planned,offsets,durable,joined>>
Sync == /\ planned /\ task \in Tasks
        /\ \E d \in Days:
              /\ visible[d]=Expected(task,d)
              /\ durable'=[durable EXCEPT ![d]=visible[d]]
              /\ joined'=joined \cup {d}
        /\ UNCHANGED <<task,planned,offsets,visible>>
Crash == /\ \E sizes \in [Days -> 0..4]:
               /\ \A d \in Days: Len(durable[d])<=sizes[d] /\ sizes[d]<=Len(visible[d])
               /\ visible'=[d \in Days |-> SubSeq(visible[d],1,sizes[d])]
         /\ joined'={} /\ UNCHANGED <<task,planned,offsets,durable>>
Retire == /\ planned /\ task \in Tasks /\ (joined=Days \/ EarlyRetire)
          /\ task'=task+1 /\ planned'=FALSE /\ joined'={}
          /\ UNCHANGED <<offsets,visible,durable>>
Next == Prepare \/ WriteSuffix \/ RetryMutant \/ Sync \/ Crash \/ Retire
Spec == Init /\ [][Next]_Vars

TypeOK == task \in 1..3 /\ planned \in BOOLEAN /\ offsets \in [Days -> 0..4] /\ joined \subseteq Days
PlanExact == planned => task \in Tasks /\ \A d \in Days: offsets[d]=Len(Past(task,d))
NoDuplicates == \A d \in Days: IF planned THEN Prefix(visible[d],Expected(task,d)) ELSE Prefix(visible[d],Past(task,d))
NoLostTask == \A d \in Days: Prefix(Past(task,d),durable[d]) /\ Prefix(durable[d],visible[d])
NoUnplannedBytes == ~planned => \A d \in Days: visible[d]=Past(task,d) /\ durable[d]=visible[d]
ExactReceipt == \A d \in joined: planned /\ durable[d]=Expected(task,d)
====
