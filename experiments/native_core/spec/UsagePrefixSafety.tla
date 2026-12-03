---- MODULE UsagePrefixSafety ----
EXTENDS Naturals

Requests == 1..2
Profiles == 1..2
Policies == 1..2
Responses == {"a", "b"}
Empty == [p \in Profiles |-> [k \in Policies |-> <<>>]]

VARIABLES issuedAt, measuredPolicy, latest, profile, livePolicy, published, expected
vars == <<issuedAt, measuredPolicy, latest, profile, livePolicy, published, expected>>

Init ==
  /\ issuedAt = [r \in Requests |-> 0] /\ measuredPolicy = [r \in Requests |-> 0]
  /\ latest = 0 /\ profile = 1 /\ livePolicy = 1
  /\ published = Empty /\ expected = Empty

Measure(r) ==
  /\ issuedAt[r] = 0
  /\ issuedAt' = [issuedAt EXCEPT ![r] = profile] /\ measuredPolicy' = [measuredPolicy EXCEPT ![r] = livePolicy]
  /\ latest' = r
  /\ UNCHANGED <<profile, livePolicy, published, expected>>

Refresh ==
  /\ profile' = 3 - profile
  /\ UNCHANGED <<issuedAt, measuredPolicy, latest, livePolicy, published, expected>>

ChangePolicy ==
  /\ livePolicy' = 3 - livePolicy
  /\ UNCHANGED <<issuedAt, measuredPolicy, latest, profile, published, expected>>

\* r identifies the immutable measured facts. The returning operation owns
\* wanted, which can differ from the most recent measurement on this scope.
Settle(r, wanted, response) ==
  /\ issuedAt[r] # 0
  /\ published' = IF r = wanted
                     THEN [published EXCEPT ![profile][measuredPolicy[r]] = <<r, response>>]
                     ELSE published
  /\ expected' = IF wanted = r
                    THEN [expected EXCEPT ![profile][measuredPolicy[wanted]] = <<wanted, response>>]
                    ELSE expected
  /\ UNCHANGED <<issuedAt, measuredPolicy, latest, profile, livePolicy>>

Next == (\E r \in Requests : Measure(r)) \/ Refresh \/ ChangePolicy
        \/ (\E r, wanted \in Requests, response \in Responses : Settle(r, wanted, response))
Spec == Init /\ [][Next]_vars
ExactPublication == published = expected
====
