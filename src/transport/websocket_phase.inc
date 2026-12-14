// One generated relation for connection lifetime; Curl/libuv effects stay
// outside the rulebook. Closed is a detached connection, Stopping is the
// permanently closed admission boundary while libuv handles join.
BEGIN_MACHINE(WebSocketPhase)
  STATE(Fresh)
  STATE(Upgrading)
  STATE(Open)
  STATE(Closed)
  STATE(Stopping)

  EVENT(Begin)
  EVENT(UpgradeVerified)
  EVENT(Detach)
  EVENT(Stop)

  INIT(Fresh)
  TERMINAL(Closed)
  TERMINAL(Stopping)

  ON(Fresh, Begin, Upgrading)
  ON(Upgrading, UpgradeVerified, Open)

  ON(Fresh, Detach, Closed)
  ON(Upgrading, Detach, Closed)
  ON(Open, Detach, Closed)
  ON(Closed, Detach, Closed)
  ON(Stopping, Detach, Stopping)

  ON(Fresh, Stop, Stopping)
  ON(Upgrading, Stop, Stopping)
  ON(Open, Stop, Stopping)
  ON(Closed, Stop, Stopping)
END_MACHINE
