---- MODULE RuntimeKeyPublication ----
EXTENDS Naturals, FiniteSets
CONSTANTS AllowReplace, IgnoreEvidence, EarlyReceipt
VARIABLES key, durable, first, staged, receipts, evidence, initiallyBroken
Creators == 1..2
Keys == 0..3
Vars == <<key,durable,first,staged,receipts,evidence,initiallyBroken>>

(* Two distinct candidates and one pre-existing deployment key.
   Zero denotes absence. A visible but unsynchronized link may disappear
   on power loss; no resident evidence is admitted before a receipt. *)
Init == /\ key \in {0,3} /\ durable = key /\ first = key
        /\ staged = {} /\ receipts = [i \in Creators |-> 0]
        /\ evidence \in BOOLEAN
        /\ initiallyBroken = (evidence /\ key = 0)
Stage(i) == /\ key = 0 /\ i \notin staged
            /\ (~evidence \/ IgnoreEvidence)
            /\ staged' = staged \cup {i}
            /\ UNCHANGED <<key,durable,first,receipts,evidence,initiallyBroken>>
Link(i) == /\ i \in staged
           /\ staged' = staged \ {i}
           /\ key' = IF key = 0 \/ AllowReplace THEN i ELSE key
           /\ first' = IF key = 0 THEN i ELSE first
           /\ UNCHANGED <<durable,receipts,evidence,initiallyBroken>>
Join(i) == /\ key # 0 /\ i \notin staged
           /\ durable' = IF EarlyReceipt THEN durable ELSE key
           /\ receipts' = [receipts EXCEPT ![i] = key]
           /\ UNCHANGED <<key,first,staged,evidence,initiallyBroken>>
PersistEvidence == /\ durable # 0
                   /\ \E i \in Creators : receipts[i] = durable
                   /\ evidence' = TRUE
                   /\ UNCHANGED <<key,durable,first,staged,receipts,initiallyBroken>>
Crash == /\ IF durable = 0 THEN key' \in {0,key} ELSE key' = durable
         /\ first' = IF key' = 0 THEN 0 ELSE first
         /\ staged' = {} /\ receipts' = [i \in Creators |-> 0]
         /\ UNCHANGED <<durable,evidence,initiallyBroken>>
Next == (\E i \in Creators : Stage(i) \/ Link(i) \/ Join(i)) \/ PersistEvidence \/ Crash
Spec == Init /\ [][Next]_Vars

TypeOK == key \in Keys /\ durable \in Keys /\ first \in Keys
         /\ staged \subseteq Creators /\ receipts \in [Creators -> Keys]
         /\ evidence \in BOOLEAN /\ initiallyBroken \in BOOLEAN
NoRotation == (key = 0 \/ key = first) /\ (durable # 0 => key = durable)
NoRekeyWithEvidence == initiallyBroken => key = 0
ReceiptAfterDurable == \A i \in Creators : receipts[i] # 0 => receipts[i] = durable
====
