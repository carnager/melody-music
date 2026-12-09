# Last.fm accounts, scrobbling, and loved tracks

Scrobbling is done by the engine that plays the music, so it happens with
Melody closed too. You connect a Last.fm account once in Melody, then
tell each engine to use it.

1. Open **Settings → Scrobbling**. Under **Last.fm**, follow the link to
   register a Last.fm API application. Any name will do; no callback URL is
   needed. Paste the API key and shared secret. No credentials ship with
   Melody.
2. Choose **Connect to Last.fm…** and approve access in your browser. Melody
   notices the approval by itself and shows the account. You never type your
   Last.fm password into Melody.
3. Under **Engines scrobble what they play**, press **Use this account** for
   **This computer**, and for any server with **Another engine…**. Each engine
   keeps its own copy of the session and its own queue of scrobbles waiting to
   be sent, in `lastfm.json` in its state directory. The account also lets
   the engine run Last.fm dynamic playlists.

While Melody waits for your approval, **Cancel** stops asking. It doesn't
undo an approval Last.fm already has. Waiting gives up after five minutes.

The credentials are saved privately on this computer. **Disconnect** removes
them from Melody; engines already given the account keep scrobbling with it.
Melody itself never scrobbles: an engine that was not given the account
scrobbles nothing.

Tick **Only scrobble tracks in the library** to leave out everything the
playing engine's library does not index: files opened from elsewhere, and
streams. Such a track is not sent as "now playing" either. The choice is
told to every engine listed on the page at once, and handed over with the
account; an engine shows ", library only"
after the account it scrobbles as. An engine that cannot be reached keeps
what it had. Tracks are matched
by file: a copy of a library track somewhere else is not the library's.
Disconnecting keeps the choice.

Scrobbling requires artist, title, and duration greater than 30 seconds.
Advancing playback counts toward half the duration or four minutes, whichever
comes first. Pauses, large seeks, stalls, and long observation gaps do not earn
credit. Sparse output reports are accounted for conservatively. Partial
listening progress is not restored after restart; qualified pending scrobbles
are. Each engine's outbox holds up to 1000 submissions and retries transient
failures with backoff; the page shows each engine's waiting count. Reauthorize
an expired session and hand it to the engines again. A lost response can cause a duplicate retry; the provider has no idempotency
key. Provider filtering is reported rather than claimed as a successful scrobble.

Right-click a single track and open **Last.fm** to inspect loved state or choose
**Love track** / **Unlove track**. These actions use Melody's own sign-in. They address the selected artist/title and do
not alter ratings or tags. Network failures are visible and Love/Unlove is not
automatically retried.

To use those changes in a dynamic playlist, select **Loved tracks**, enter the
same Last.fm username, and **Refresh**. The engine asks Last.fm with the API
key of the account it was given, so a Last.fm dynamic playlist works on the
engines that use the account. The library matching and 500-suggestion
boundary of [dynamic playlists](dynamic-playlists.md) apply; there is no
automatic refresh or manual rewriting of the result.
