# ListenBrainz

The engine that plays the music submits it to ListenBrainz, so listens are
counted with Melody closed too. Any server that speaks ListenBrainz's API
will do: listenbrainz.org, or one you run yourself. No API key is needed,
only your user token.

1. Open **Settings → Scrobbling**. Under **ListenBrainz**, the server is
   `https://api.listenbrainz.org` unless you give another -- your own
   server's address, as you would give it to any ListenBrainz client.
2. Paste your **user token**. On listenbrainz.org it is on your settings
   page; a server of your own shows it in its settings.
3. Press **Use this account** for each engine that should submit what it
   plays. The engine checks the token with the server first: a token the
   server does not take is said beside the engine, and nothing is kept.

The server and token are kept on this computer, for the next engine you hand
them to. Each engine keeps its own copy, private to it, in
`listenbrainz.json` in its state directory, and never sends the token back
out. **Stop** makes an engine forget the account and the listens it has not
sent yet.

Tick **Only submit tracks in the library** to leave out files played from
elsewhere and streams. The choice is told to every engine listed that has
the account.

What counts as a listen is the same as for [Last.fm](lastfm.md): artist,
title, longer than 30 seconds, and half of it or four minutes heard,
whichever comes first. When it starts, the track is said to be playing.
A track in the library goes with its MusicBrainz recording, release and
artist ids from its tags, so ListenBrainz knows exactly which recording it
is.

While the server cannot be reached, or is busy, listens wait in the engine
and are sent once it is back, many at once; up to 10,000 wait. A listen the
server refuses is dropped and said, the rest still sent. If the server stops
taking the token, the engine stops sending until you hand the account over
again.

`melody-cli listenbrainz love` loves the track playing, by its MusicBrainz
recording id when the library has one; `unlove` takes it back, and
`listenbrainz status` says how listens go. A track without an id is named by
artist and title, which listenbrainz.org does not take but a server of your
own may.
