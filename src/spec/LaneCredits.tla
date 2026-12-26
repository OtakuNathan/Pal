\* GENERATED from lane_credits.inc -- DO NOT EDIT
\* Concurrent multi-actor single-word CAS model for LaneCredits.
\* Extend LaneCredits in a separate module for custom properties or mutants.
---- MODULE LaneCredits ----
EXTENDS Integers

VARIABLES state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap

vars == <<state, pc, obs, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Actors == {"a1", "a2"}
MaxPayload == 2
States == {"Open", "Closed"}
AllowedTerminals == {"Closed"}
ExclusiveStates == {}
Snapshots == [mode: States, payload: 0..MaxPayload]
NoSnap == [mode |-> "NONE", payload |-> -1]

PcValues == {"idle", "loaded_Acquire", "loaded_Return", "loaded_Close"}

Init ==
  /\ state = [mode |-> "Open", payload |-> 0]
  /\ pc = [a \in Actors |-> "idle"]
  /\ obs = [a \in Actors |-> NoSnap]
  /\ owner = "NONE"
  /\ tok = [a \in Actors |-> NoSnap]
  /\ terminal_commits = 0
  /\ stale_commits = 0
  /\ lock_overlap = FALSE

Acquire_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Acquire"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Acquire_CAS(a) ==
  /\ pc[a] = "loaded_Acquire"
  /\ IF obs[a].mode = "Open" /\ (obs[a].payload > 0) /\ state = obs[a]
     THEN IF obs[a].payload > 0
          THEN LET nextState == [mode |-> "Open", payload |-> obs[a].payload - 1] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Open" /\ (obs[a].payload > 0) /\ state # obs[a]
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
  /\ IF obs[a].mode = "Open" /\ (TRUE) /\ state = obs[a]
     THEN IF obs[a].payload < MaxPayload
          THEN LET nextState == [mode |-> "Open", payload |-> obs[a].payload + 1] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Open" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Close_Load(a) ==
  /\ pc[a] = "idle"
  /\ pc' = [pc EXCEPT ![a] = "loaded_Close"]
  /\ obs' = [obs EXCEPT ![a] = state]
  /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Close_CAS(a) ==
  /\ pc[a] = "loaded_Close"
  /\ IF obs[a].mode = "Open" /\ (TRUE) /\ state = obs[a]
     THEN IF TRUE
          THEN LET nextState == [mode |-> "Closed", payload |-> obs[a].payload] IN
               /\ state' = nextState
               /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ terminal_commits' = terminal_commits + 1
               /\ lock_overlap' = (lock_overlap \/ owner # "NONE")
               /\ UNCHANGED <<owner, tok, stale_commits>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>
     ELSE IF obs[a].mode = "Open" /\ (TRUE) /\ state # obs[a]
          THEN /\ obs' = [obs EXCEPT ![a] = state]
               /\ UNCHANGED <<state, pc, owner, tok, terminal_commits, stale_commits, lock_overlap>>
          ELSE /\ pc' = [pc EXCEPT ![a] = "idle"]
               /\ obs' = [obs EXCEPT ![a] = NoSnap]
               /\ UNCHANGED <<state, owner, tok, terminal_commits, stale_commits, lock_overlap>>

Next ==
  \/ \E a \in Actors : Acquire_Load(a)
  \/ \E a \in Actors : Acquire_CAS(a)
  \/ \E a \in Actors : Return_Load(a)
  \/ \E a \in Actors : Return_CAS(a)
  \/ \E a \in Actors : Close_Load(a)
  \/ \E a \in Actors : Close_CAS(a)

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

CounterNonNegative == state.payload >= 0

Spec == Init /\ [][Next]_vars
====
