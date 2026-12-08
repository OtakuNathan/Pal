---- MODULE ChannelHubPublicationSafety ----
EXTENDS ChannelHubPublicationPhase, Naturals

(* The native lifecycle reducer supplies an already validated candidate.
   This model checks the exact prepare/commit/abort boundary, separately
   from resource guards compared exhaustively with the legacy reducer. *)
VARIABLES committed, candidate, ticket, serial, attempted, last,
          previousCommitted, previousCandidate, previousTicket

vars == <<state, event, committed, candidate, ticket, serial, attempted, last,
          previousCommitted, previousCandidate, previousTicket>>

SafetyInit ==
  /\ Init /\ committed=0 /\ candidate=0 /\ ticket=0 /\ serial=0
  /\ attempted=0 /\ last="init"
  /\ previousCommitted=0 /\ previousCandidate=0 /\ previousTicket=0

Prepare ==
  /\ serial<3 /\ Next /\ event'="Prepare"
  /\ candidate' \in 0..2
  /\ serial'=serial+1 /\ ticket'=serial'
  /\ last'="prepare" /\ attempted'=0 /\ UNCHANGED committed

Commit ==
  /\ Next /\ event'="Commit"
  /\ \E pin \in 1..3:
       /\ pin=ticket /\ attempted'=pin
  /\ committed'=candidate /\ candidate'=0 /\ ticket'=0
  /\ last'="commit" /\ UNCHANGED serial

Abort ==
  /\ Next /\ event'="Abort"
  /\ \E pin \in 1..3:
       /\ pin=ticket /\ attempted'=pin
  /\ UNCHANGED <<committed,serial>>
  /\ candidate'=0 /\ ticket'=0 /\ last'="abort"

Stale ==
  /\ state="Pending"
  /\ \E pin \in 1..3:
       /\ pin#ticket /\ attempted'=pin
  /\ UNCHANGED <<state,event,committed,candidate,ticket,serial>>
  /\ last'="stale"

SafetyNext ==
  /\ (Prepare \/ Commit \/ Abort \/ Stale)
  /\ previousCommitted'=committed
  /\ previousCandidate'=candidate /\ previousTicket'=ticket

SafetySpec == SafetyInit /\ [][SafetyNext]_vars

ExactPending == (state="Pending") <=> (ticket#0)
NoUncommittedPublication == last#"commit" => committed=previousCommitted
CommitExact ==
  last="commit" => /\ attempted=previousTicket /\ attempted#0
                    /\ committed=previousCandidate /\ ticket=0
AbortExact ==
  last="abort" => /\ attempted=previousTicket /\ attempted#0
                   /\ committed=previousCommitted /\ ticket=0
StalePreservesCandidate ==
  last="stale" => /\ ticket=previousTicket /\ candidate=previousCandidate
====
