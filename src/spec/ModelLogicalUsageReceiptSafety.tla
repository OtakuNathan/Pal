---- MODULE ModelLogicalUsageReceiptSafety ----
EXTENDS Naturals, FiniteSets
VARIABLES physical, successful, used, expected, logical, last, receipt, owner
vars == <<physical,successful,used,expected,logical,last,receipt,owner>>
Ids == {1,2,3}
Root == {1}

Init ==
  /\ physical={} /\ successful={} /\ used={}
  /\ expected={} /\ logical=0 /\ last="init"
  /\ receipt={} /\ owner=0

\* IDs 1 and 2 represent the exact root and optional joined recovery
\* response. ID 3 can belong to an unrelated physical attempt.
Observe(id) ==
  /\ id \in Ids \ physical
  /\ physical'=physical \cup {id}
  /\ successful' \in {successful, successful \cup {id}}
  /\ last'="observe"
  /\ UNCHANGED <<used,expected,logical,receipt,owner>>

\* Prior host/recovery product models establish physical join and ownership
\* for the finalized terminal. The selected set remains immutable.
Finalize ==
  /\ expected={} /\ Root \subseteq physical
  /\ expected' \in {Root, {1,2}} /\ expected' \subseteq physical
  /\ last'="final"
  /\ UNCHANGED <<physical,successful,used,logical,receipt,owner>>

Settle ==
  /\ expected#{}
  /\ receipt' \in SUBSET Ids /\ owner' \in {1,2}
  /\ IF owner'=1 /\ receipt'=expected /\ receipt' \subseteq (successful \ used)
         THEN /\ logical'=logical+1
              /\ used'=used \cup receipt'
              /\ last'="success"
         ELSE /\ UNCHANGED <<logical,used>> /\ last'="refused"
  /\ UNCHANGED <<physical,successful,expected>>

Next == (\E id \in Ids : Observe(id)) \/ Finalize \/ Settle
Spec == Init /\ [][Next]_vars
ExactReceipt == last="success" => receipt=expected /\ owner=1
PhysicalAlreadyAccounted == used \subseteq successful /\ successful \subseteq physical
OneLogicalSuccess == logical<=1
NoPartialConsumption == used={} \/ used=expected
====
