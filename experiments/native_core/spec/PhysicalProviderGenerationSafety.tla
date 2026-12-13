---- MODULE PhysicalProviderGenerationSafety ----
EXTENDS PhysicalProviderTicketSafety
\* The same generated hub drives two sequential physical mounts. A peer
\* on another endpoint can pin this package independently. Peer joins
\* are observed receipts, not transitions of this hub.
VARIABLES code, peer, expected, before, released, rotated
snapshot == <<vars,code,peer,expected,before,released,rotated>>
GenerationInit ==
  /\ TicketInit /\ code=0 /\ peer=FALSE /\ expected=0 /\ before=0
  /\ released={} /\ rotated=FALSE
Physical ==
  /\ TicketNext
  /\ code' = IF last'="claim" /\ code=0 THEN ticket' ELSE code
  /\ rotated'=FALSE /\ UNCHANGED <<peer,expected,before,released>>
PeerReceipt ==
  /\ code#0 /\ peer'=~peer /\ rotated'=FALSE
  /\ UNCHANGED <<vars,code,expected,before,released>>
ReleaseCode ==
  /\ code#0 /\ expected' \in 1..2 /\ before'=code
  /\ rotated'=(expected'=code /\ ticket=0 /\ ~peer)
  /\ code' = IF rotated' THEN 0 ELSE code
  /\ released' = IF rotated' THEN released \cup {code} ELSE released
  /\ UNCHANGED <<vars,peer>>
GenerationNext == Physical \/ PeerReceipt \/ ReleaseCode
GenerationSpec == GenerationInit /\ [][GenerationNext]_snapshot
NoStaleRelease == rotated => expected=before
PinnedWhileMounted == (ticket#0 \/ peer) => code#0
NoRetiredCode == code=0 \/ code \notin released
====
