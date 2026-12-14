---- MODULE ResponsesItemSafety ----
EXTENDS ResponsesItemPhase, Naturals
CONSTANT Limit
VARIABLES committed,active,kind,blocks,openBlock,askedItem,askedBlock,evidence,last,toolAuthority,withheld,terminalReason
vars == <<state,event,committed,active,kind,blocks,openBlock,askedItem,askedBlock,evidence,last,toolAuthority,withheld,terminalReason>>
Kinds == {"message","reasoning","tool"}
SafetyInit ==
  /\ Init /\ committed=0 /\ active=0 /\ kind="none"
  /\ blocks=0 /\ openBlock=0 /\ askedItem=0 /\ askedBlock=0
  /\ evidence=TRUE /\ last="init"
  /\ toolAuthority={} /\ withheld={} /\ terminalReason="none"
Start ==
  /\ Next /\ event' \in {"Start","Progress"} /\ last'="start"
  /\ UNCHANGED <<committed,active,kind,blocks,openBlock,askedItem,askedBlock,evidence,toolAuthority,withheld,terminalReason>>
OpenItem ==
  /\ Next /\ event'="OpenItem" /\ committed<Limit
  /\ \E i \in 1..Limit:
      /\ i=committed+1 /\ active'=i /\ askedItem'=i
  /\ kind' \in Kinds /\ blocks'=0 /\ last'="openitem"
  /\ UNCHANGED <<committed,openBlock,askedBlock,evidence,toolAuthority,withheld,terminalReason>>
OpenBlock ==
  /\ Next /\ event'="OpenBlock" /\ blocks<Limit /\ kind \in {"message","reasoning"}
  /\ \E i \in 1..Limit:
      /\ i=active /\ askedItem'=i
  /\ \E b \in 1..Limit:
      /\ b=blocks+1 /\ askedBlock'=b /\ openBlock'=b
  /\ last'="openblock"
  /\ UNCHANGED <<committed,active,kind,blocks,evidence,toolAuthority,withheld,terminalReason>>
Text ==
  /\ Next /\ event' \in {"TextDelta","TextDone"}
  /\ \E i \in 1..Limit:
      /\ i=active /\ askedItem'=i
  /\ \E b \in 1..Limit:
      /\ b=openBlock /\ askedBlock'=b
  /\ last'="text"
  /\ UNCHANGED <<committed,active,kind,blocks,openBlock,evidence,toolAuthority,withheld,terminalReason>>
CloseBlock ==
  /\ Next /\ event'="CloseBlock"
  /\ \E i \in 1..Limit:
      /\ i=active /\ askedItem'=i
  /\ \E b \in 1..Limit:
      /\ b=openBlock /\ askedBlock'=b
  /\ evidence'=TRUE /\ last'="closeblock"
  /\ blocks'=blocks+1 /\ openBlock'=0
  /\ UNCHANGED <<committed,active,kind,toolAuthority,withheld,terminalReason>>
Arguments ==
  /\ Next /\ event' \in {"ArgumentDelta","ArgumentDone"} /\ kind="tool"
  /\ \E i \in 1..Limit:
      /\ i=active /\ askedItem'=i
  /\ last'="arguments"
  /\ UNCHANGED <<committed,active,kind,blocks,openBlock,askedBlock,evidence,toolAuthority,withheld,terminalReason>>
CloseItem ==
  /\ Next /\ event'="CloseItem"
  /\ \E i \in 1..Limit:
      /\ i=active /\ askedItem'=i
  /\ evidence'=TRUE /\ last'="closeitem"
  /\ committed'=committed+1 /\ active'=0
  /\ \E incomplete \in BOOLEAN:
      /\ (incomplete => kind="tool")
      /\ withheld'=IF incomplete THEN withheld \cup {active} ELSE withheld
      /\ toolAuthority'=IF kind="tool" /\ ~incomplete THEN toolAuthority \cup {active} ELSE toolAuthority
  /\ UNCHANGED <<kind,blocks,openBlock,askedBlock,terminalReason>>
Settle ==
  /\ Next /\ event'="Settle" /\ evidence'=TRUE /\ last'="settle"
  /\ \E reason \in {"stop","length","filter"}:
      /\ (withheld={} \/ reason \in {"length","filter"})
      /\ terminalReason'=reason
  /\ UNCHANGED <<committed,active,kind,blocks,openBlock,askedItem,askedBlock,toolAuthority,withheld>>
SafetyNext == Start \/ OpenItem \/ OpenBlock \/ Text \/ CloseBlock \/ Arguments \/ CloseItem \/ Settle
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ItemExact == (active#0) = (state \in {"ItemOpen","BlockOpen","BlockTextDone","ArgumentsDone"}) /\ (active#0 => active=committed+1)
BlockExact == (openBlock#0) = (state \in {"BlockOpen","BlockTextDone"}) /\ (openBlock#0 => openBlock=blocks+1 /\ kind \in {"message","reasoning"})
TextExact == last="text" => askedItem=active /\ askedBlock=openBlock
ArgumentsExact == last="arguments" => kind="tool" /\ askedItem=active
CloseBlockExact == last="closeblock" => askedItem=active /\ askedBlock=blocks /\ evidence
CloseItemExact == last="closeitem" => askedItem=committed /\ evidence
SettledExact == state="Settled" => active=0 /\ openBlock=0 /\ evidence
NoIncompleteAuthority == toolAuthority \cap withheld = {}
TerminalWithheld == state="Settled" /\ withheld#{} => terminalReason \in {"length","filter"}
====
