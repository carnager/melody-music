# ADR-0362: A network connection that stops answering is ended

## Status

Accepted, 2026-11-29. Extends ADR-0222 (protocol framing) and ADR-0223 (TCP
transport).

## Context

- **A client on another computer showed a track that had finished hours
  before.** The engine on the Mac mini was playing; a fresh connection from
  the same desktop read the right track at once. The desktop's own
  connections were still `ESTABLISHED` on its side and gone on the engine's:
  the engine's host had dropped them (the desktop had slept), and nothing had
  told the desktop.
- **TCP cannot tell a quiet peer from a forgotten one.** A peer that has
  forgotten a connection sends nothing; it only answers with a reset when
  something arrives. A client that is only reading -- waiting for events, as
  every window is -- waits for ever on a socket that reports itself open.
- **Everything above the client trusts `Client::connected()`.** Playback's
  reconnect timer, the catalogue link and `melody-cli watch` all reconnect
  when the reader sees the connection end, and only then. So the stale window
  was not a UI fault: the reader never woke.
- **Kernel keepalive is not enough on its own.** Its timings are per-platform
  socket options with defaults of two hours, and a test cannot make a local
  peer stop answering its probes.

## Decision

1. **A TCP client asks after the engine when the connection has been quiet.**
   After 15 seconds with nothing received, the reader sends `session.ping`;
   if nothing at all -- the answer, an event, anything -- arrives in the 10
   seconds after, the connection is ended exactly as if the engine had hung
   up: pending calls fail, `on_closed` runs, `connected()` is false, and every
   caller's existing reconnect path takes over. A dead engine is noticed in at
   most 25 seconds; a connection carrying events never pings at all.
2. **The engine answers `session.ping` ahead of its request queue**, as it
   answers `session.authenticate` on an admitted connection. A slow request
   in front of it must not make a live engine look dead. An older engine
   answers it as an unknown method, which still counts: any answer shows the
   engine is there.
3. **The ping never waits for the write lock.** A writer stuck sending to the
   dead peer holds it; the reader is the thread that must notice. A ping that
   cannot go out is treated as sent, and it is written only when there is
   room for the whole line, so it can never be left half in the socket.
4. **Unix-socket connections and adopted agent connections are not pinged.**
   A local peer cannot forget a connection without closing it, and an agent's
   connection is driven by the engine.

## Consequences

- A desktop that slept, or a server that restarted, reconnects on its own and
  fetches current state through the paths that already exist.
- An idle remote connection costs one small request and answer every 15
  seconds.
- `Client::Liveness` lets a caller choose other timings; the tests use
  milliseconds.
