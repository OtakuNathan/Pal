---- MODULE HttpIdleSafety ----
EXTENDS Naturals
CONSTANT Limit
VARIABLES now, last, paused, terminal, event

vars == <<now,last,paused,terminal,event>>
Budget == 2
Init == /\ now=0 /\ last=0 /\ paused=FALSE /\ terminal="open" /\ event="init"
Tick == /\ now<Limit /\ terminal="open"
        /\ now'=now+1 /\ event'="tick"
        /\ UNCHANGED <<last,paused,terminal>>
Network == /\ terminal="open" /\ ~paused
           /\ last'=now /\ event'="network"
           /\ UNCHANGED <<now,paused,terminal>>
Pause == /\ terminal="open" /\ ~paused
         /\ paused'=TRUE /\ event'="pause"
         /\ UNCHANGED <<now,last,terminal>>
Resume == /\ terminal="open" /\ paused
          /\ paused'=FALSE /\ last'=now /\ event'="resume"
          /\ UNCHANGED <<now,terminal>>
Expire == /\ terminal="open" /\ ~paused /\ now-last>=Budget
          /\ terminal'="timeout" /\ event'="expire"
          /\ UNCHANGED <<now,last,paused>>
Finish == /\ terminal="open"
          /\ terminal'="finished" /\ event'="finish"
          /\ UNCHANGED <<now,last,paused>>
Next == Tick \/ Network \/ Pause \/ Resume \/ Expire \/ Finish
Spec == Init /\ [][Next]_vars
DeadlineCorrect == terminal="timeout" => ~paused /\ now-last>=Budget
ResumeFresh == event="resume" => last=now /\ ~paused
ClockBound == last<=now /\ now<=Limit
====
