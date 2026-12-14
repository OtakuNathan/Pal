---- MODULE ResidentHistoryRevision ----
EXTENDS FiniteSets, Naturals
(* Payload guard model, independent of the generated disk phase machine.
   Abstract tokens stand for immutable record values. A detached capture
   may outlive its source and may be presented against a different base. *)
Ids == {"a", "b"}
Keys == [Ids -> 0..1]
Cursors == [table: 1..2, keys: Keys]
Empty == [table |-> 0, keys |-> [i \in Ids |-> 0]]
VARIABLES live, disk, ack, capture, last
vars == <<live,disk,ack,capture,last>>
Base(h, c) == IF h.table=c.table THEN h ELSE Empty
Required(b,c) == {i \in Ids: c.keys[i]#0 /\ (b.table=0 \/ b.keys[i]#c.keys[i])}
Overlay(b,c,changed,d) ==
  [table |-> c.table,
   keys |-> [i \in Ids |-> IF c.keys[i]=0 THEN 0
                              ELSE IF i \in changed THEN c.keys[i] ELSE d.keys[i]]]
Init ==
  /\ live \in Cursors
  /\ disk=Empty /\ ack=Empty
  /\ capture=[base |-> Empty, current |-> live, changed |-> Required(Empty,live)]
  /\ last="init"
Mutate ==
  /\ live' \in Cursors /\ last'="mutate"
  /\ UNCHANGED <<disk,ack,capture>>
Capture ==
  /\ capture'=[base |-> Base(ack,live), current |-> live, changed |-> Required(Base(ack,live),live)]
  /\ last'="capture" /\ UNCHANGED <<live,disk,ack>>
Malformed ==
  /\ \E s \in SUBSET Ids: s#capture.changed /\ capture'=[capture EXCEPT !.changed=s]
  /\ last'="malformed" /\ UNCHANGED <<live,disk,ack>>
Accept ==
  /\ (capture.base=Empty \/ capture.base=ack)
  /\ capture.changed=Required(capture.base,capture.current)
Commit ==
  /\ Accept
  /\ disk'=Overlay(capture.base,capture.current,capture.changed,disk)
  /\ ack'=capture.current /\ last'="commit"
  /\ UNCHANGED <<live,capture>>
Unknown ==
  /\ Accept
  /\ disk' \in {disk,Overlay(capture.base,capture.current,capture.changed,disk)}
  /\ ack'=Empty /\ last'="unknown"
  /\ UNCHANGED <<live,capture>>
FullWrite ==
  /\ disk' \in Cursors /\ ack'=Empty /\ last'="full"
  /\ UNCHANGED <<live,capture>>
Read ==
  /\ ack'=Empty /\ last'="read"
  /\ UNCHANGED <<live,disk,capture>>
Next == Mutate \/ Capture \/ Malformed \/ Commit \/ Unknown \/ FullWrite \/ Read
Spec == Init /\ [][Next]_vars
ExactImage == last="commit" => disk=capture.current
AckMatches == ack=Empty \/ ack=disk
UnknownInvalidates == last="unknown" => ack=Empty
====
