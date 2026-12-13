---- MODULE MemorySwapLaunchCustody ----
EXTENDS Naturals
\* Detached row/head observations are not a worker reservation. The
\* existing generated MemorySwapPhase and recovery model own topology.
VARIABLES phase, head, row, paused, provider, plan, seen, explicit, last
vars == <<phase,head,row,paused,provider,plan,seen,explicit,last>>
Heads == {"source","candidate","other"}
LaunchInit ==
  /\ phase="active" /\ head="source" /\ row=1 /\ paused=TRUE /\ provider="expected"
  /\ plan=[head |-> "source", row |-> 0]
  /\ seen=[head |-> "source", row |-> 0, paused |-> FALSE, provider |-> "expected"]
  /\ explicit=FALSE /\ last="init"
Prepare ==
  /\ phase="active" /\ head#"other"
  /\ \E resume \in BOOLEAN: ~paused \/ resume
  /\ plan'=[head |-> head, row |-> row] /\ last'="prepare"
  /\ UNCHANGED <<phase,head,row,paused,provider,seen,explicit>>
ChangeRow ==
  /\ row<3 /\ row'=row+1 /\ paused' \in BOOLEAN
  /\ last'="local_change"
  /\ UNCHANGED <<phase,head,provider,plan,seen,explicit>>
ChangeHead ==
  /\ head' \in Heads /\ head'#head /\ last'="head_change"
  /\ UNCHANGED <<phase,row,paused,provider,plan,seen,explicit>>
ChangeProvider ==
  /\ provider' \in {"expected","different"} /\ provider'#provider /\ last'="provider_change"
  /\ UNCHANGED <<phase,head,row,paused,plan,seen,explicit>>
Claim ==
  /\ phase="active" /\ head#"other" /\ plan.row#0
  /\ head=plan.head /\ row=plan.row /\ provider="expected"
  /\ explicit' \in BOOLEAN /\ (~paused \/ explicit') /\ (~paused \/ row<3)
  /\ seen'=[head |-> head,row |-> row,paused |-> paused,provider |-> provider]
  /\ paused'=FALSE /\ row'=IF paused THEN row+1 ELSE row
  /\ last'="claim"
  /\ UNCHANGED <<phase,head,provider,plan>>
Supersede ==
  /\ phase="active" /\ head="other"
  /\ phase'="superseded" /\ paused'=FALSE /\ last'="supersede"
  /\ UNCHANGED <<head,row,provider,plan,seen,explicit>>
LaunchNext == Prepare \/ ChangeRow \/ ChangeHead \/ ChangeProvider \/ Claim \/ Supersede
LaunchSpec == LaunchInit /\ [][LaunchNext]_vars
ExactHead == last="claim" => seen.head=plan.head
ExactRow == last="claim" => seen.row=plan.row
ExactProfile == last="claim" => seen.provider="expected"
ExplicitPaused == last="claim" => ~seen.paused \/ explicit
NoSupersededClaim == last="claim" => phase="active"
====
