---- MODULE PluginScopeCleanupSafety ----
EXTENDS PluginScopeCleanupPhase, Naturals, Sequences
\* Two deferred callbacks in stack registration order. A successful
\* receipt retires the exact head; a pending receipt only permits Poll.
VARIABLES stack, seq, receiptToken, receiptSeq, waitingToken, invokes, polls,
          completed, retired, last, priorState, priorStack, priorInvokes
vars == <<state,event,stack,seq,receiptToken,receiptSeq,waitingToken,invokes,polls,
          completed,retired,last,priorState,priorStack,priorInvokes>>
HeadToken == IF Len(stack)>0 THEN stack[Len(stack)] ELSE 0
SafetyInit ==
  /\ Init /\ stack= <<1,2>> /\ seq=0 /\ receiptToken=0 /\ receiptSeq=0 /\ waitingToken=0
  /\ invokes=0 /\ polls=0 /\ completed=0 /\ retired= <<>> /\ last="init"
  /\ priorState=state /\ priorStack=stack /\ priorInvokes=0
Begin ==
  /\ HeadToken>0 /\ seq<4
  /\ ( ( /\ Next /\ event'="Invoke" /\ invokes'=invokes+1 /\ UNCHANGED polls )
       \/ ( /\ Next /\ event'="Poll" /\ polls'=polls+1 /\ UNCHANGED invokes ) )
  /\ seq'=seq+1 /\ last'="begin"
  /\ UNCHANGED <<stack,receiptToken,receiptSeq,waitingToken,completed,retired>>
Settle ==
  /\ HeadToken>0
  /\ receiptToken' \in 1..2 /\ receiptToken'=HeadToken
  /\ receiptSeq' \in 0..4 /\ receiptSeq'=seq
  /\ ( ( /\ Next /\ event'="Pending" /\ waitingToken'=HeadToken /\ UNCHANGED completed )
       \/ ( /\ Next /\ event'="Failure" /\ waitingToken'=0 /\ UNCHANGED completed )
       \/ ( /\ Next /\ event'="Success" /\ waitingToken'=0 /\ completed'=HeadToken ) )
  /\ last'="settle"
  /\ UNCHANGED <<stack,seq,invokes,polls,retired>>
Refuse ==
  /\ state \in {"Invoking","Checking"}
  /\ receiptToken' \in 1..2 /\ receiptSeq' \in 0..4
  /\ (receiptToken'#HeadToken \/ receiptSeq'#seq) /\ last'="refuse"
  /\ UNCHANGED <<state,event,stack,seq,waitingToken,invokes,polls,completed,retired>>
Pop ==
  /\ state="Done" /\ HeadToken>0 /\ completed=HeadToken
  /\ stack'=SubSeq(stack,1,Len(stack)-1) /\ retired'=Append(retired,HeadToken)
  \* The next retained slot is its own unbegun Ready machine.
  /\ state'="Ready" /\ event'="NONE" /\ seq'=0 /\ completed'=0
  /\ last'="pop"
  /\ UNCHANGED <<receiptToken,receiptSeq,waitingToken,invokes,polls>>
SafetyNext ==
  /\ (Begin \/ Settle \/ Refuse \/ Pop)
  /\ priorState'=state /\ priorStack'=stack /\ priorInvokes'=invokes
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactReceipt == last="settle" => receiptToken=HeadToken /\ receiptSeq=seq
RefusalPreserves == last="refuse" => state=priorState /\ stack=priorStack /\ invokes=priorInvokes
LifoRetirement == retired \in {<<>>,<<2>>,<<2,1>>}
JoinedBeforePop == last="pop" => priorState="Done"
NoReinvokePending == last="begin" /\ priorState="Waiting" => state="Checking" /\ invokes=priorInvokes
WaitingExact == state \in {"Waiting","Checking"} => waitingToken=HeadToken
NoEarlyPop == last#"pop" => stack=priorStack
====
