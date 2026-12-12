---- MODULE TextExchangeSafety ----
EXTENDS TextExchangePhase, Naturals

VARIABLES reads, settled, granted, invoked, ack, pending, failed
vars == <<state, event, reads, settled, granted, invoked, ack, pending, failed>>
SafetyInit ==
  /\ Init /\ reads = 0 /\ settled = 0 /\ ack = 0
  /\ granted = FALSE /\ invoked = FALSE /\ pending = FALSE /\ failed = FALSE

ReadRequest ==
  /\ Next /\ event' = "Read" /\ reads < 2
  /\ reads' = reads + 1 /\ granted' \in BOOLEAN
  /\ pending' = TRUE /\ invoked' = FALSE
  /\ UNCHANGED <<settled, ack, failed>>

AdmitRequest ==
  /\ Next /\ event' = "Admit" /\ granted
  /\ invoked' = TRUE
  /\ UNCHANGED <<reads, settled, granted, pending, ack, failed>>

PrepareReceipt ==
  /\ Next /\ event' \in {"Refuse", "Reply"}
  /\ UNCHANGED <<reads, settled, granted, invoked, pending, ack, failed>>

Settle ==
  /\ Next /\ event' = "Ack"
  /\ ack' \in 1..2 /\ ack' = reads
  /\ settled' = settled + 1 /\ pending' = FALSE
  /\ UNCHANGED <<reads, granted, invoked, failed>>

Close ==
  /\ Next /\ event' \in {"End", "Fail"}
  /\ failed' = (event' = "Fail")
  /\ UNCHANGED <<reads, settled, granted, invoked, pending, ack>>

SafetyNext == ReadRequest \/ AdmitRequest \/ PrepareReceipt \/ Settle \/ Close
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
OneOutstanding == reads = settled + (IF pending THEN 1 ELSE 0)
ExactReceipt == ack = settled
GrantRequired == invoked => granted
JoinAfterSettlement == (state = "Closed" /\ ~failed) => (~pending /\ reads = settled)
====
