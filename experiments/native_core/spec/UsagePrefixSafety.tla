---- MODULE UsagePrefixSafety ----
EXTENDS Naturals

Requests == 1..2
Profiles == 1..2
Responses == {"a", "b"}
Empty == [p \in Profiles |-> <<>>]

VARIABLES issuedAt, latest, profile, published, expected
vars == <<issuedAt, latest, profile, published, expected>>

Init ==
  /\ issuedAt = [r \in Requests |-> 0] /\ latest = 0 /\ profile = 1
  /\ published = Empty /\ expected = Empty

Measure(r) ==
  /\ issuedAt[r] = 0
  /\ issuedAt' = [issuedAt EXCEPT ![r] = profile] /\ latest' = r
  /\ UNCHANGED <<profile, published, expected>>

Refresh ==
  /\ profile' = 3 - profile
  /\ UNCHANGED <<issuedAt, latest, published, expected>>

\* r identifies the immutable measured facts. The returning operation owns
\* wanted, which can differ from the most recent measurement on this scope.
Settle(r, wanted, response) ==
  /\ issuedAt[r] # 0
  /\ published' = IF r = wanted
                     THEN [published EXCEPT ![profile] = <<r, response>>]
                     ELSE published
  /\ expected' = IF wanted = r
                    THEN [expected EXCEPT ![profile] = <<wanted, response>>]
                    ELSE expected
  /\ UNCHANGED <<issuedAt, latest, profile>>

Next == (\E r \in Requests : Measure(r)) \/ Refresh
        \/ (\E r, wanted \in Requests, response \in Responses : Settle(r, wanted, response))
Spec == Init /\ [][Next]_vars
ExactPublication == published = expected
====
