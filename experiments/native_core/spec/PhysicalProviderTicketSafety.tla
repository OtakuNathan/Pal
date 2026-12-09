---- MODULE PhysicalProviderTicketSafety ----
EXTENDS ChannelHubPhase, Naturals
\* A bounded pair of language-owned physical instances for one logical hub.
\* Logical hub edges are the generated relation. The language adapter's
\* setup/stop receipts are inputs, not a second registration authority.
VARIABLES ticket, nextTicket, retired, attempted, startOK, registered, closing,
          quiesced, stopped, clean, joined, request, priorTicket, priorClosing, last
vars == <<state,event,ticket,nextTicket,retired,attempted,startOK,registered,closing,
          quiesced,stopped,clean,joined,request,priorTicket,priorClosing,last>>
Effects == <<attempted,startOK,registered,closing,quiesced,stopped,clean,joined>>
TicketInit ==
  /\ Init /\ ticket=0 /\ nextTicket=1 /\ retired={}
  /\ attempted=FALSE /\ startOK=FALSE /\ registered=FALSE /\ closing=FALSE
  /\ quiesced=FALSE /\ stopped=FALSE /\ clean=TRUE /\ joined=FALSE
  /\ request=0 /\ priorTicket=0 /\ priorClosing=FALSE /\ last="init"
Claim ==
  /\ state="Absent" /\ ticket=0 /\ nextTicket<=2
  /\ Next /\ event'="Discover"
  /\ ticket'=nextTicket /\ nextTicket'=nextTicket+1
  /\ attempted'=FALSE /\ startOK'=FALSE /\ registered'=FALSE /\ closing'=FALSE
  /\ quiesced'=FALSE /\ stopped'=FALSE /\ clean'=TRUE /\ joined'=FALSE
  /\ last'="claim" /\ UNCHANGED <<retired,request>>
Begin ==
  /\ ticket#0 /\ ~attempted /\ ~closing
  /\ Next /\ event'="BeginTransition" /\ last'="begin"
  /\ UNCHANGED <<ticket,nextTicket,retired,Effects,request>>
Attempt ==
  /\ state="Transitioning" /\ ~attempted /\ ~closing
  /\ attempted'=TRUE /\ startOK' \in BOOLEAN
  /\ last'="attempt"
  /\ UNCHANGED <<state,event,ticket,nextTicket,retired,registered,closing,quiesced,stopped,clean,joined,request>>
Register ==
  /\ attempted /\ startOK /\ ~registered /\ ~closing
  /\ Next /\ event'="RegisterTransport" /\ registered'=TRUE /\ last'="register"
  /\ UNCHANGED <<ticket,nextTicket,retired,attempted,startOK,closing,quiesced,stopped,clean,joined,request>>
RequestClose ==
  /\ ticket#0 /\ attempted /\ request' \in 1..2
  /\ closing'=(closing \/ request'=ticket)
  /\ last'="request"
  /\ UNCHANGED <<state,event,ticket,nextTicket,retired,attempted,startOK,registered,quiesced,stopped,clean,joined>>
Quiesce ==
  /\ closing /\ ~quiesced
  /\ quiesced'=TRUE /\ clean' \in {clean,FALSE} /\ last'="quiesce"
  /\ UNCHANGED <<state,event,ticket,nextTicket,retired,attempted,startOK,registered,closing,stopped,joined,request>>
Stop ==
  /\ closing /\ quiesced /\ ~stopped
  /\ stopped'=TRUE /\ clean' \in {clean,FALSE} /\ last'="stop"
  /\ UNCHANGED <<state,event,ticket,nextTicket,retired,attempted,startOK,registered,closing,quiesced,joined,request>>
Join ==
  /\ stopped /\ clean /\ ~joined
  /\ joined'=TRUE /\ last'="join"
  /\ UNCHANGED <<state,event,ticket,nextTicket,retired,attempted,startOK,registered,closing,quiesced,stopped,clean,request>>
Remove ==
  /\ joined /\ ticket#0
  /\ Next /\ event'="BeginRemove" /\ last'="remove"
  /\ UNCHANGED <<ticket,nextTicket,retired,Effects,request>>
Release ==
  /\ joined /\ ticket#0
  /\ Next /\ event'="RemoveComplete"
  /\ retired'=retired \cup {ticket} /\ ticket'=0 /\ last'="release"
  /\ UNCHANGED <<nextTicket,Effects,request>>
TicketNext ==
  /\ (Claim \/ Begin \/ Attempt \/ Register \/ RequestClose \/ Quiesce \/ Stop \/ Join \/ Remove \/ Release)
  /\ priorTicket'=ticket /\ priorClosing'=closing
TicketSpec == TicketInit /\ [][TicketNext]_vars
NoReusedTicket == ticket=0 \/ ticket \notin retired
NoStaleClose == (last="request" /\ request#priorTicket) => closing=priorClosing /\ ticket=priorTicket
StartupBeforeRegister == registered => attempted /\ startOK
QuiesceBeforeStop == stopped => quiesced
CleanJoin == joined => stopped /\ clean
ExactRetirement == last="release" => joined /\ priorTicket \in retired
====
