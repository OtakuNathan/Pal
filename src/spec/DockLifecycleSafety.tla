---- MODULE DockLifecycleSafety ----
\* Two independent optional devices. A is the device under fault injection.
\* A receipt belongs to the current attempt. Withdraw preempts any open.
VARIABLES hub, he, a, ae, b, be, socket, published, matching, explicit
H == INSTANCE DockHubPhase WITH state <- hub, event <- he
A == INSTANCE DeviceMountPhase WITH state <- a, event <- ae
B == INSTANCE DeviceMountPhase WITH state <- b, event <- be
vars == <<hub,he,a,ae,b,be,socket,published,matching,explicit>>
SafetyInit == /\ H!Init /\ A!Init /\ B!Init
              /\ socket=FALSE /\ published=FALSE /\ matching=TRUE /\ explicit=FALSE
Quiescent(s) == s \in {"Present","Failed"}
Manage == /\ H!Next
          /\ he'="Joined" => (Quiescent(a) /\ Quiescent(b))
          /\ socket'=(hub'="Running")
          /\ UNCHANGED <<a,ae,b,be,published,matching,explicit>>
Permitted(e) == hub="Running" \/ (hub="Draining" /\ e \in {"Withdraw","Stop","Fault"})
StepA ==
  /\ A!Next /\ Permitted(ae')
  /\ matching' \in BOOLEAN
  /\ (ae'="Register" => matching')
  /\ explicit' \in BOOLEAN
  /\ (ae'="Reset" => explicit')
  /\ published'=(ae'="Register")
  /\ UNCHANGED <<hub,he,b,be,socket>>
StepB == /\ B!Next /\ Permitted(be')
         /\ UNCHANGED <<hub,he,a,ae,socket,published,matching,explicit>>
SafetyNext == Manage \/ StepA \/ StepB
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
SocketIndependent == socket=(hub="Running")
NoEarlyPublication == published=(a="Active")
ExactAttempt == published => matching
ManualRepair == ae="Reset" => explicit
Joined == hub="Closed" => (Quiescent(a) /\ Quiescent(b))
PeerProgress == (hub="Running" /\ b="Present") => ENABLED StepB
====
