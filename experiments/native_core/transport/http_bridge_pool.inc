// Retirement closes admission, not the drain authority of issued handles.
BEGIN_MACHINE(HttpBridgePool)
  STATE(Open)
  STATE(Retired)
  EVENT(Retire)
  INIT(Open)
  TERMINAL(Retired)
  ON(Open, Retire, Retired)
  ON(Retired, Retire, Retired)
END_MACHINE
