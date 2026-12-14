---- MODULE ResidentStorageLaneSafety ----
EXTENDS Naturals
VARIABLES js, je, ars, ae
J == INSTANCE ResidentJournalSlot WITH state <- js, event <- je
A == INSTANCE ResidentJournalSlot WITH state <- ars, event <- ae
vars == <<js,je,ars,ae>>
Init == J!Init /\ A!Init

JournalAdmit ==
  /\ ars="Idle"
  /\ J!Next /\ je'="Admit"
  /\ UNCHANGED <<ars,ae>>
ArchiveAdmit ==
  /\ js="Idle"
  /\ A!Next /\ ae'="Admit"
  /\ UNCHANGED <<js,je>>
JournalJoin ==
  /\ J!Next /\ je'="Join"
  /\ UNCHANGED <<ars,ae>>
ArchiveJoin ==
  /\ A!Next /\ ae'="Join"
  /\ UNCHANGED <<js,je>>

\* The sole resident-affine caller prechecks both close guards before
\* publishing either close transition. Destruction after producer join
\* is the separate lost-consumer disposition in the slot safety model.
CloseBoth ==
  /\ J!Next /\ je'="Close"
  /\ A!Next /\ ae'="Close"

Next == JournalAdmit \/ ArchiveAdmit \/ JournalJoin \/ ArchiveJoin \/ CloseBoth
Spec == Init /\ [][Next]_vars
SingleFlight == ~(js="Running" /\ ars="Running")
CloseTogether == (js="Closed") = (ars="Closed")
====
