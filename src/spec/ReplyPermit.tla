\* GENERATED from reply_permit.inc -- DO NOT EDIT
\* Concurrent multi-actor single-word CAS model for ReplyPermit.
\* Extend ReplyPermit in a separate module for custom properties or mutants.
---- MODULE ReplyPermit ----
EXTENDS Integers

VARIABLES state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap

vars == <<state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Actors == {"a1", "a2"}
MaxPayload == 0
States == {"Free", "Reserved", "Consumed"}
AllowedTerminals == {}
ExclusiveStates == {}
Snapshots == [mode: States, payload: 0..MaxPayload]
NoSnap == [mode |-> "NONE", payload |-> -1]

PcValues == {"idle", "loaded_Reserve", "loaded_Consume", "loaded_Return"}

Init ==
  /\ state = [mode |-> "Free", payload |-> 0]
  /\ pc = [a \in Actors |-> "idle"]
  /\ obs = [a \in Actors |-> NoSnap]
  /\ owner = "NONE"
  /\ tok = [a \in Actors |-> NoSnap]
  /\ terminal_commits = 0
  /\ stale_commits = 0
  /\ lock_overlap = FALSE

Reserve_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Reserve"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Reserve_CAS(a) ==
  /\ pc[a] = "loaded_Reserve"
  /\ IF obs[a].mode = "Free" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Reserved", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Free" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Consume_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Consume"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Consume_CAS(a) ==
  /\ pc[a] = "loaded_Consume"
  /\ IF obs[a].mode = "Reserved" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Consumed", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Reserved" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Return_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Return"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Return_CAS(a) ==
  /\ pc[a] = "loaded_Return"
  /\ IF obs[a].mode = "Consumed" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Free", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Consumed" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Next ==
  \/ \E a \in Actors : Reserve_Load(a)
  \/ \E a \in Actors : Reserve_CAS(a)
  \/ \E a \in Actors : Consume_Load(a)
  \/ \E a \in Actors : Consume_CAS(a)
  \/ \E a \in Actors : Return_Load(a)
  \/ \E a \in Actors : Return_CAS(a)

TypeOK ==
  /\ state \in Snapshots
  /\ pc \in [Actors -> PcValues]
  /\ obs \in [Actors -> Snapshots \cup {NoSnap}]
  /\ owner \in Actors \cup {"NONE"}
  /\ tok \in [Actors -> Snapshots \cup {NoSnap}]
  /\ terminal_commits \in 0..3
  /\ stale_commits \in 0..1
  /\ lock_overlap \in BOOLEAN

TerminalIrreversible ==
  terminal_commits > 0 => state.mode \in AllowedTerminals

TerminalCommitsAtMostOnce ==
  terminal_commits <= 1

ExclusiveOwnerConsistent ==
  (state.mode \in ExclusiveStates) <=> (owner # "NONE")

NoDataRace == ~lock_overlap

NoStaleTokenCommit == stale_commits = 0

Spec == Init /\ [][Next]_vars
====
