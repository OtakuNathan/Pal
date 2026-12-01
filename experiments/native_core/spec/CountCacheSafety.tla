---- MODULE CountCacheSafety ----
EXTENDS Naturals
CONSTANT MaxGeneration
Digests == 1..2
VARIABLES generation,cachedGeneration,cachedDigest,pendingDigest,pendingGeneration,receipt,joined,success,last,wanted,reused
vars == <<generation,cachedGeneration,cachedDigest,pendingDigest,pendingGeneration,receipt,joined,success,last,wanted,reused>>
Init ==
  /\ generation=1 /\ cachedGeneration=0 /\ cachedDigest=0
  /\ pendingDigest=0 /\ pendingGeneration=0
  /\ receipt=FALSE /\ joined=FALSE /\ success=FALSE
  /\ last="init" /\ wanted=0 /\ reused=FALSE
Submit ==
  /\ pendingDigest=0
  /\ \E digest \in Digests:
    /\ pendingDigest'=digest /\ pendingGeneration'=generation
  /\ receipt'=FALSE /\ joined'=FALSE /\ success'=FALSE /\ last'="submit"
  /\ UNCHANGED <<generation,cachedGeneration,cachedDigest,wanted,reused>>
Receive ==
  /\ pendingDigest#0 /\ ~receipt
  /\ receipt'=TRUE /\ success' \in BOOLEAN /\ last'="receive"
  /\ UNCHANGED <<generation,cachedGeneration,cachedDigest,pendingDigest,pendingGeneration,joined,wanted,reused>>
Join ==
  /\ receipt /\ ~joined /\ pendingDigest#0
  /\ joined'=TRUE /\ last'="join"
  /\ UNCHANGED <<generation,cachedGeneration,cachedDigest,pendingDigest,pendingGeneration,receipt,success,wanted,reused>>
Publish ==
  /\ pendingDigest#0 /\ joined /\ success /\ pendingGeneration=generation
  /\ cachedDigest'=pendingDigest /\ cachedGeneration'=pendingGeneration /\ last'="publish"
  /\ pendingDigest'=0
  /\ UNCHANGED <<generation,pendingGeneration,receipt,joined,success,wanted,reused>>
Discard ==
  /\ pendingDigest#0 /\ joined
  /\ pendingDigest'=0 /\ last'="discard"
  /\ UNCHANGED <<generation,cachedGeneration,cachedDigest,pendingGeneration,receipt,joined,success,wanted,reused>>
Lookup ==
  /\ \E digest \in Digests:
    /\ reused'=(cachedGeneration=generation /\ cachedDigest=digest)
    /\ wanted'=digest
  /\ last'="lookup"
  /\ UNCHANGED <<generation,cachedGeneration,cachedDigest,pendingDigest,pendingGeneration,receipt,joined,success>>
Replace ==
  /\ generation<MaxGeneration /\ generation'=generation+1
  /\ cachedDigest'=0 /\ cachedGeneration'=0 /\ last'="replace"
  /\ UNCHANGED <<pendingDigest,pendingGeneration,receipt,joined,success,wanted,reused>>
Next == Submit \/ Receive \/ Join \/ Publish \/ Discard \/ Lookup \/ Replace
Spec == Init /\ [][Next]_vars
PublishJoined == last="publish" => joined /\ receipt /\ success
GenerationExact == cachedDigest#0 => cachedGeneration=generation
ReuseExact == last="lookup" => reused=(cachedGeneration=generation /\ cachedDigest=wanted)
====
