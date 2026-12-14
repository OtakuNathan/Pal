---- MODULE NativeMarkerCarrierSafety ----
EXTENDS ModelHostStreamPhase, Naturals
VARIABLES left, generation, carrierLeft, carrierGeneration, offered, accepted,
          superseded, markerMatches, compactClaim, compactSent, last, sentLeft, sentGeneration
vars == <<state,event,left,generation,carrierLeft,carrierGeneration,offered,accepted,
          superseded,markerMatches,compactClaim,compactSent,last,sentLeft,sentGeneration>>
SafetyInit == Init /\ left=1 /\ generation=1 /\ carrierLeft=1 /\ carrierGeneration=1
              /\ offered=FALSE /\ accepted=FALSE /\ superseded=FALSE
              /\ markerMatches \in BOOLEAN /\ compactClaim=FALSE /\ compactSent=FALSE
              /\ last="init" /\ sentLeft=0 /\ sentGeneration=0
Capture == /\ ~offered /\ ~superseded /\ state="Prepared" /\ offered'=TRUE
           /\ carrierLeft'=left /\ carrierGeneration'=generation /\ last'="capture"
           /\ UNCHANGED <<state,event,left,generation,accepted,superseded,markerMatches,compactClaim,compactSent,sentLeft,sentGeneration>>
Accept == /\ offered /\ ~accepted /\ ~superseded /\ left=carrierLeft /\ generation=carrierGeneration
          /\ accepted'=TRUE /\ last'="accept"
          /\ UNCHANGED <<state,event,left,generation,carrierLeft,carrierGeneration,offered,superseded,markerMatches,compactClaim,compactSent,sentLeft,sentGeneration>>
ReplaceLeft == /\ left=1 /\ left'=2 /\ last'="replace_left"
               /\ UNCHANGED <<state,event,generation,carrierLeft,carrierGeneration,offered,accepted,superseded,markerMatches,compactClaim,compactSent,sentLeft,sentGeneration>>
ReplaceImage == /\ generation=1 /\ generation'=2 /\ superseded'=TRUE /\ last'="replace_image"
                /\ UNCHANGED <<state,event,left,carrierLeft,carrierGeneration,offered,accepted,markerMatches,compactClaim,compactSent,sentLeft,sentGeneration>>
Open == /\ accepted /\ ~superseded /\ left=carrierLeft /\ generation=carrierGeneration
         /\ Next /\ event'="Publish" /\ last'="open"
         /\ UNCHANGED <<left,generation,carrierLeft,carrierGeneration,offered,accepted,superseded,markerMatches,compactClaim,compactSent,sentLeft,sentGeneration>>
Submit == /\ accepted /\ ~superseded /\ left=carrierLeft /\ generation=carrierGeneration
           /\ Next /\ event'="BeginPull" /\ last'="submit" /\ sentLeft'=left /\ sentGeneration'=generation
           /\ UNCHANGED <<left,generation,carrierLeft,carrierGeneration,offered,accepted,superseded,markerMatches,compactClaim,compactSent>>
Refuse == /\ (superseded \/ left#carrierLeft) /\ Next /\ event'="BeginPull" /\ last'="refuse"
           /\ UNCHANGED <<left,generation,carrierLeft,carrierGeneration,offered,accepted,superseded,markerMatches,compactClaim,compactSent,sentLeft,sentGeneration>>
Join == /\ Next /\ event' \in {"PullJoined","BeginClose","Join"} /\ last'="join"
         /\ UNCHANGED <<left,generation,carrierLeft,carrierGeneration,offered,accepted,superseded,markerMatches,compactClaim,compactSent,sentLeft,sentGeneration>>
Claim == /\ accepted /\ ~superseded /\ ~compactClaim /\ generation=carrierGeneration
          /\ compactClaim'=TRUE /\ last'="claim"
          /\ UNCHANGED <<state,event,left,generation,carrierLeft,carrierGeneration,offered,accepted,superseded,markerMatches,compactSent,sentLeft,sentGeneration>>
Compact == /\ compactClaim /\ ~compactSent /\ ~superseded /\ markerMatches
           /\ compactSent'=TRUE /\ last'="compact"
           /\ UNCHANGED <<state,event,left,generation,carrierLeft,carrierGeneration,offered,accepted,superseded,markerMatches,compactClaim,sentLeft,sentGeneration>>
SafetyNext == Capture \/ Accept \/ ReplaceLeft \/ ReplaceImage \/ Open \/ Submit \/ Refuse \/ Join \/ Claim \/ Compact
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactLeft == last="submit" => sentLeft=carrierLeft
ExactGeneration == last="submit" => sentGeneration=carrierGeneration /\ ~superseded
ExactCompact == compactSent => compactClaim /\ markerMatches
====
