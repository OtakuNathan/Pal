---- MODULE GenerationPinSafety ----
EXTENDS TLC
VARIABLES pin, reader, current, collected, everReleased
vars == <<pin, reader, current, collected, everReleased>>
Init == /\ pin = "Absent" /\ reader = FALSE /\ current = TRUE /\ collected = FALSE /\ everReleased = FALSE
AcquirePin == /\ pin \in {"Absent", "Live"}
              /\ (pin = "Live" \/ current)
              /\ pin' = "Live"
              /\ UNCHANGED <<reader, current, collected, everReleased>>
ReleasePin == /\ pin = "Live"
              /\ pin' = "Released" /\ everReleased' = TRUE
              /\ UNCHANGED <<reader, current, collected>>
TakeReader == /\ pin = "Live" /\ ~reader /\ ~collected
              /\ reader' = TRUE
              /\ UNCHANGED <<pin, current, collected, everReleased>>
DropReader == /\ reader /\ reader' = FALSE
              /\ UNCHANGED <<pin, current, collected, everReleased>>
PublishNext == /\ current /\ current' = FALSE
               /\ UNCHANGED <<pin, reader, collected, everReleased>>
Collect == /\ ~current /\ pin # "Live" /\ ~reader /\ ~collected
           /\ collected' = TRUE
           /\ UNCHANGED <<pin, reader, current, everReleased>>
Next == AcquirePin \/ ReleasePin \/ TakeReader \/ DropReader \/ PublishNext \/ Collect
TypeOK == /\ pin \in {"Absent", "Live", "Released"}
          /\ reader \in BOOLEAN /\ current \in BOOLEAN
          /\ collected \in BOOLEAN /\ everReleased \in BOOLEAN
NoCollectedPin == collected => pin # "Live"
NoCollectedReader == collected => ~reader
NoCollectedHead == collected => ~current
NoReacquire == everReleased => pin = "Released"
Spec == Init /\ [][Next]_vars
====
