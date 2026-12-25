# Official plugins

Plugins that come with Melody: installed with it under
`/usr/share/melody/plugins/`, each **off** until enabled under
**Settings → Plugins**. One of the same name in
`~/.local/share/melody/plugins/` is used instead. They are written as any
plugin is ([docs/plugins.md](../docs/plugins.md)); an official one needs
no account with anyone, and talks to no service of anyone else's -- a
service you run yourself, as dropwatch, Karma and audiodump, it may. Listen
together's server is melody-together, which is part of Melody. Each ships
an icon, from [Lucide](https://lucide.dev) (ISC), shown on its panels' tabs
and in Settings.

| Plugin | What |
| --- | --- |
| [`web-search`](web-search) | Looks the album up on MusicBrainz, Discogs, Bandcamp, Rate Your Music or AllMusic, in the browser. |
| [`lrclib`](lrclib) | Lyrics from lrclib.net, synced where it has them, when the files have none -- kept a month. |
| [`about`](about) | A panel about the playing artist and album: the artist's photo from the engine (custom photo chosen by right-clicking, local artist folder, `.melody/artists`, cache, fanart.tv, Discogs, or Wikipedia), Wikipedia's summaries, where and since when, the album's date, kind and label, and links -- to Discogs, Bandcamp, Rate Your Music and AllMusic too -- from MusicBrainz, Wikidata and Wikipedia, kept a week. Either half can be turned off. Beneath them, the artist's albums missing from the library, from MusicBrainz -- or Discogs, with a token, or dropwatch's list where its plugin is enabled -- each found on Soulseek with Find while the Karma plugin is enabled. |
| [`together`](together) | Listen along with friends: host a room on your melody-together server, or join one with an invite, from Workspace › Run; a panel shows what plays, who listens and the invite. |
| [`dropwatch`](dropwatch) | Your [dropwatch](https://github.com/carnager/dropwatch) in Melody: what the artists it watches released, counted in the status bar and listed in a New releases panel -- read one or all, each found on Soulseek with Find while the Karma plugin is enabled -- and the artist's albums for About's missing albums, at once where MusicBrainz is slow. |
| [`karma`](karma) | Soulseek through your Karma daemon, in a window of its own (Workspace › Soulseek…): search, the folders that answer the best first -- lossless, a free slot -- each downloaded with one press, the downloads with their progress, counted in the status bar, and a folder come put into a list to tag and move. |
| [`audiodump`](audiodump) | CDs ripped by your audiodump daemon, in a window of its own (Workspace › Rip a CD…): the disc in the drive and MusicBrainz's releases for it, or any other -- a digital release too -- chosen in Melody's Identify, which pairs the disc's tracks with each version, Rip, then each track with its progress and AccurateRip's word, counted in the status bar, and a finished rip put into a list to tag and move, its disc ejected. The release chosen stays for the album's next disc. |
| [`musicdiary`](musicdiary) | Listening statistics from your musicdiary server in a Stats panel: period and view filters (`7d` to `All`, Overview, Top artists/albums/tracks with proportional bars and rank changes, Discoveries & comebacks, Explore with clickable genre drill-downs, release eras, artist origins and scrobble milestones, paged & artist-filtered Recent listens, and period-aware playing-artist stats), today's listen count in the status bar, and Open in musicdiary from the context menu. |
| [`scripts`](scripts) | Your own shell commands, run for each new album, when the library changed, every so many minutes, when Melody starts, or by hand from Workspace › Run. |
