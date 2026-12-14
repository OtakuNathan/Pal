---- MODULE LiveChannelReplacementSafety ----
EXTENDS LocalChannelCompositionSafety
\* One retained directory entry, at most two transport namespaces. A
\* sibling endpoint can prevent the whole provider from being withdrawn.
VARIABLES generation, previous, sibling, tried, delivered
allVars == <<vars,generation,previous,sibling,tried,delivered>>
LiveInit ==
  /\ Init /\ generation=1 /\ previous=0 /\ sibling=FALSE
  /\ tried=0 /\ delivered=FALSE
LivePhysical ==
  /\ (Discover \/ Begin \/ Setup \/ Register \/ Intent \/ Drain \/ Publish
      \/ Admit \/ Settle \/ Withdraw \/ Join \/ Detach \/ Failed)
  /\ delivered'=FALSE
  /\ UNCHANGED <<generation,previous,sibling,tried>>
Peer ==
  /\ ~closing /\ published /\ sibling'=~sibling /\ delivered'=FALSE
  /\ UNCHANGED <<vars,generation,previous,tried>>
Fence ==
  /\ published /\ ~pending /\ ~sibling /\ BeginClose
  /\ delivered'=FALSE /\ UNCHANGED <<generation,previous,sibling,tried>>
Detached ==
  /\ closing /\ physical="joined" /\ ~registered /\ life="Transitioning"
  /\ H!Next /\ event'="DetachComplete" /\ last'="detached"
  /\ delivered'=FALSE
  /\ UNCHANGED <<physical,registered,published,intent,pending,retired,closing,
                 generation,previous,sibling,tried>>
Reconnect ==
  /\ life="Detached" /\ generation<2
  /\ H!Next /\ event'="BeginTransition"
  /\ physical'="fresh" /\ closing'=FALSE /\ last'="reconnect"
  /\ generation'=generation+1 /\ previous'=generation /\ delivered'=FALSE
  /\ UNCHANGED <<registered,published,intent,pending,retired,sibling,tried>>
Reply ==
  /\ pending /\ tried' \in 1..generation
  /\ delivered'=(tried'=generation)
  /\ UNCHANGED <<vars,generation,previous,sibling>>
LiveNext == LivePhysical \/ Peer \/ Fence \/ Detached \/ Reconnect \/ Reply
LiveSpec == LiveInit /\ [][LiveNext]_allVars
FenceIdle == closing => ~pending /\ ~sibling
FreshRoute == previous=0 \/ generation>previous
ExactRoute == delivered => tried=generation /\ pending /\ published
RetainedPin == ~retired
DetachedClean == life="Detached" => physical="joined" /\ ~published /\ ~registered
====
