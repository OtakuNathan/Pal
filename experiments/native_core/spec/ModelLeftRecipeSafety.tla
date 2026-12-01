---- MODULE ModelLeftRecipeSafety ----
EXTENDS ModelLeftPhase, Sequences, Naturals
CONSTANT MaxToken
Recipes == {<<>>,<<1>>,<<2>>,<<3>>,<<1,2>>,<<1,3>>,<<2,1>>,<<2,3>>,<<3,1>>,<<1,2,3>>}
VARIABLES token,nextToken,recipe,compiled,asked,last,priorRecipe,prepared,priorToken,base
vars == <<state,event,token,nextToken,recipe,compiled,asked,last,priorRecipe,prepared,priorToken,base>>
SafetyInit ==
  /\ Init /\ token=0 /\ nextToken=1 /\ recipe= <<>> /\ compiled= <<>>
  /\ asked= <<>> /\ last="init" /\ priorRecipe= <<>> /\ prepared=0 /\ priorToken=0 /\ base=0
Reuse ==
  /\ state="Sealed"
  /\ \E incoming \in Recipes:
       /\ incoming=recipe /\ asked'=incoming
       /\ base'=token /\ prepared'=0 /\ last'="reuse"
  /\ UNCHANGED <<state,event,token,nextToken,recipe,compiled>>
PromoteRecipe ==
  /\ state="Sealed" /\ nextToken<=MaxToken
  /\ \E incoming \in Recipes:
       /\ Len(incoming)>Len(recipe) /\ SubSeq(incoming,1,Len(recipe))=recipe
       /\ asked'=incoming /\ recipe'=incoming
       /\ compiled'=compiled \o SubSeq(incoming,Len(recipe)+1,Len(incoming))
       /\ prepared'=Len(incoming)-Len(recipe)
  /\ base'=token /\ token'=nextToken /\ nextToken'=nextToken+1
  /\ Next /\ event'="Append" /\ last'="append"
Replace ==
  /\ nextToken<=MaxToken
  /\ \E incoming \in Recipes \ {<<>>}:
       /\ asked'=incoming /\ recipe'=incoming /\ compiled'=incoming
       /\ prepared'=Len(incoming)
  /\ base'=token /\ token'=nextToken /\ nextToken'=nextToken+1
  /\ Next /\ event'="Replace" /\ last'="replace"
Forget ==
  /\ state="Sealed" /\ Next /\ event'="Forget" /\ token'=0
  /\ recipe'= <<>> /\ compiled'= <<>> /\ last'="forget" /\ base'=token
  /\ UNCHANGED <<nextToken,asked,prepared>>
SafetyNext ==
  /\ (Reuse \/ PromoteRecipe \/ Replace \/ Forget)
  /\ priorRecipe'=recipe /\ priorToken'=token
SafetySpec == SafetyInit /\ [][SafetyNext]_vars
ExactCompiled == compiled=recipe
ExactReuse == last="reuse" => asked=priorRecipe /\ prepared=0 /\ token=priorToken
ExactAppend == last="append" => SubSeq(asked,1,Len(priorRecipe))=priorRecipe /\ prepared=Len(asked)-Len(priorRecipe)
ExactBase == last \in {"reuse","append","replace","forget"} => base=priorToken
====
