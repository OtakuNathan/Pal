---- MODULE ModelSocketReuseSafety ----
EXTENDS Naturals, FiniteSets
CONSTANTS SocketLimit, EpochLimit
Streams == 1..2
Sockets == 1..SocketLimit
Keys == 1..2
VARIABLES epoch, key, active, stamps, idle, validReturn
vars == <<epoch,key,active,stamps,idle,validReturn>>
Init ==
  /\ epoch=0 /\ key=0
  /\ active=[s \in Streams |-> 0]
  /\ stamps=[c \in Sockets |-> 0]
  /\ idle=0 /\ validReturn=TRUE
Switch ==
  /\ epoch<EpochLimit
  /\ key' \in Keys \ {key}
  /\ epoch'=epoch+1 /\ idle'=0
  /\ UNCHANGED <<active,stamps,validReturn>>
Deactivate ==
  /\ key#0 /\ key'=0 /\ idle'=0
  /\ UNCHANGED <<epoch,active,stamps,validReturn>>
AcquireNew(s,c) ==
  /\ key#0 /\ active[s]=0 /\ stamps[c]=0
  /\ active'=[active EXCEPT ![s]=c]
  /\ stamps'=[stamps EXCEPT ![c]=epoch]
  /\ UNCHANGED <<epoch,key,idle,validReturn>>
AcquireIdle(s) ==
  /\ active[s]=0 /\ idle#0
  /\ active'=[active EXCEPT ![s]=idle]
  /\ idle'=0
  /\ UNCHANGED <<epoch,key,stamps,validReturn>>
Return(s) ==
  /\ active[s]#0
  /\ \E success,fresh \in BOOLEAN, keep \in BOOLEAN:
      /\ keep = (success /\ fresh /\ key#0 /\ stamps[active[s]]=epoch)
      /\ idle'=IF keep THEN active[s] ELSE idle
      /\ validReturn'=(validReturn /\ (~keep \/ (success /\ fresh /\ key#0 /\ stamps[active[s]]=epoch)))
  /\ active'=[active EXCEPT ![s]=0]
  /\ UNCHANGED <<epoch,key,stamps>>
DropIdle ==
  /\ idle#0 /\ idle'=0
  /\ UNCHANGED <<epoch,key,active,stamps,validReturn>>
Next == Switch \/ Deactivate \/ DropIdle \/ (\E s \in Streams: AcquireIdle(s) \/ Return(s)) \/ (\E s \in Streams,c \in Sockets: AcquireNew(s,c))
Spec == Init /\ [][Next]_vars
OneOwner == /\ \A a,b \in Streams: a#b /\ active[a]#0 => active[a]#active[b]
            /\ idle#0 => \A s \in Streams: active[s]#idle
IdleCurrent == idle#0 => key#0 /\ stamps[idle]=epoch
ReturnExact == validReturn
====
