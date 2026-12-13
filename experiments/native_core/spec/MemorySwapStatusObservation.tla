---- MODULE MemorySwapStatusObservation ----
EXTENDS Naturals
\* A joined read sees the row at its storage observation, not necessarily
\* at its later resident-side callback. The background's terminal commit
\* precedes the retirement receipt. Only the human read may be repeated.
VARIABLES row,running,query,readingActive,snapshot,reported,reportedRunning
vars == <<row,running,query,readingActive,snapshot,reported,reportedRunning>>
Init == /\ row=0 /\ running=TRUE /\ query="none"
        /\ readingActive=FALSE /\ snapshot=0 /\ reported=0 /\ reportedRunning=FALSE
Begin == /\ query="none" /\ query'="reading" /\ readingActive'=running
         /\ UNCHANGED <<row,running,snapshot,reported,reportedRunning>>
Capture == /\ query="reading" /\ query'="joined" /\ snapshot'=row
           /\ UNCHANGED <<row,running,readingActive,reported,reportedRunning>>
Commit == /\ row=0 /\ row'=1
          /\ UNCHANGED <<running,query,readingActive,snapshot,reported,reportedRunning>>
Retire == /\ row=1 /\ running /\ running'=FALSE
          /\ UNCHANGED <<row,query,readingActive,snapshot,reported,reportedRunning>>
Recheck == /\ query="joined" /\ readingActive /\ ~running
           /\ query'="reading" /\ readingActive'=FALSE
           /\ UNCHANGED <<row,running,snapshot,reported,reportedRunning>>
Publish == /\ query="joined" /\ ~(readingActive /\ ~running)
           /\ query'="published" /\ reported'=snapshot /\ reportedRunning'=running
           /\ UNCHANGED <<row,running,readingActive,snapshot>>
Next == Begin \/ Capture \/ Commit \/ Retire \/ Recheck \/ Publish
ObserveSpec == Init /\ [][Next]_vars
IdleObservation == query="published" /\ ~reportedRunning => reported=row
====
