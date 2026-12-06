# yt-dlp → Ludo Plugin Conversion Progress

Tracks how each plugin in `plugins/` maps to its upstream extractor in
`C:\Projects\yt-dlp\yt_dlp\extractor\`. Last audited: 2026-12-05.

## Status legend

| Status | Meaning |
|---|---|
| **Complete** | Primary extractor behaviour (URL validation + media extraction) is ported and current. |
| **Partial** | Primary video path works, but some upstream extractor classes (playlists, series, live, search, auth) are not ported. |
| **Specialized** | Deliberately implements a narrow subset of a much larger upstream extractor. |
| **Unsupported** | Upstream extractor is marked `_WORKING = False` or requires capabilities Ludo lacks (JS signing / DRM). |
| **No upstream** | Site is not supported by yt-dlp; the plugin is custom. |
| **Helper** | Shared module, not a site conversion. |

## Progress table

| Ludo plugin | yt-dlp extractor(s) | Status | Notes |
|---|---|---|---|
| `academicearth.lua` | `academicearth.py` (`AcademicEarthCourseIE`) | Partial | Scrapes `lecture-preview` links; queues only those matching `plugins/youtube.lua` (`music.youtube.com/watch` + 11-char id) and reports the rest by host. |
| `abcotvs.lua` | `abcotvs.py` (`ABCOTVSIE`, `ABCOTVSClipsIE`) | Complete | Story API (`api.abcotvs.com/v2/content`) and clips API; `_SITE_MAP` call letters; m3u8 → HLS, else mp4. |
| `acfun.lua` | `acfun.py` (`AcFunVideoIE`, `AcFunBangumiIE`) | Complete | `window.videoInfo` / `window.bangumiData`, `ksPlayJson` → HLS reps; multi-part titles. |
| `aeonco.lua` | `aeonco.py` (`AeonCoIE`) | Partial | JSON-LD `embedUrl` resolved, but the host is always Vimeo or YouTube — reported as unsupported (no Vimeo plugin; youtube plugin is music-only). |
| `agalega.lua` | `agalega.py` (`AGalegaIE`) | Complete | JWT from `fetch-api/jwt/token`, then `content_resources` API → HLS. |
| `aitube.lua` | `aitube.py` (`AitubeKZVideoIE`) | Complete | Metadata from `__NEXT_DATA__`; media is a fixed HLS endpoint keyed by id. |
| `alphaporno.lua` | `alphaporno.py` (`AlphaPornoIE`) | Complete | `video_url` JS field + RDFa `<meta>` metadata. |
| `altcensored.lua` | `altcensored.py` (`AltCensoredIE`) | Complete | Maps to the `youtube-<id>` archive.org item and queues it. `AltCensoredChannelIE` not ported. |
| `amadeustv.lua` | `amadeustv.py` (`AmadeusTVIE`) | Complete | Nuxt `item.video` → Tencent QCloud `getplayinfo` API → renditions. |
| `amara.lua` | `amara.py` (`AmaraIE`) | Complete | Mirrors upstream: a resolvable `music.youtube.com/watch` source is delegated, a plain YouTube/Vimeo source is reported as unsupported, and any other URL is downloaded directly. Subtitles not fetched (no attachment path). |
| `apa.lua` | `apa.py` (`APAIE`) | Partial | Player `options` → progressive MP4 or HLS. JWPlatform-hosted embeds are reported as unsupported (no jwplatform plugin). |
| `aparat.lua` | `aparat.py` (`AparatIE`) | Complete | Lenient `options` parse (JS literal), embed fallback, `multiSRC` → mp4/HLS. |
| `archiveorg.lua` | `archiveorg.py` (`ArchiveOrgIE`) | Complete | Embed `<play-av playlist>` + metadata API; per-file downloads, entry filtering, private-file skip. `YoutubeWebArchiveIE` not ported. |
| `arnes.lua` | `arnes.py` (`ArnesIE`) | Complete | Public video API → renditions, best resolution. |
| `baidu.lua` | `baidu.py` (`BaiduVideoIE`) | Complete | Playlist metadata + episode URLs via `app.video.baidu.com`; matches extractor. |
| `bannedvideo.lua` | `bannedvideo.py` (`BannedVideoIE`) | Complete | Public GraphQL `getVideo` → direct MP4 or HLS. Comments not fetched. |
| `beatport.lua` | `beatport.py` (`BeatportIE`) | Complete | `window.Playables` → preview only (full tracks are purchase-gated). |
| `beeg.lua` | `beeg.py` (`BeegIE`) | Complete | `store.externulls.com` facts API → highest `fl_cdn_*` HLS rendition. |
| `berufetv.lua` | `berufetv.py` (`BerufeTVIE`) | Complete | `d.video-cdn.net` player JSON → progressive MP4 preferred, else `auto` HLS. |
| `bild.lua` | `bild.py` (`BildIE`) | Complete | `,view=json` sibling endpoint → MP4 preferred over HLS. |
| `bigo.lua` | `bigo.py` (`BigoIE`) | Complete | HLS stream via `m3u8`; also queues thumbnail snapshot. |
| `bilibili.lua` | `bilibili.py` (`BiliBiliIE`, `BiliBiliBangumiIE`, `BiliBiliBangumiSeasonIE`, `BiliBiliBangumiMediaIE`) | Partial | Normal video/festival; bangumi episodes (`play/ep`), seasons (`play/ss`), and media pages (`media/md`) now expand to episode downloads. Intl (bilibili.tv), live, audio, space lists not ported. |
| `bitchute.lua` | `bitchute.py` (`BitChuteIE`) | Complete | `video`, `embed`, `torrent` paths; media/title/channel APIs. `BitChuteChannelIE` not ported. |
| `bitmovin.lua` | `bitmovin.py` (`BitmovinIE`) | Complete | Public `/<id>/config` endpoint → HLS + title/poster. |
| `blerp.lua` | `blerp.py` (`BlerpIE`) | Complete | Public GraphQL `biteById` → mp3. Only the needed fields are requested. |
| `blogger.lua` | `blogger.py` (`BloggerIE`) | Complete | `var VIDEO_CONFIG` streams; container/duration read from the `play_url` query string. |
| `bluesky.lua` | `bluesky.py` (`BlueskyIE`) | Complete | Post-thread + blob/service-endpoint resolution. |
| `bpb.lua` | `bpb.py` (`BpbIE`) | Complete | `<bpb-player :sources>` Vue attribute (HTML-escaped JS) → highest-resolution source. |
| `breitbart.lua` | `breitbart.py` (`BreitBartIE`) | Complete | The URL id is a JWPlayer media id, so the manifest URL is deterministic. |
| `btvplus.lua` | `btvplus.py` (`BTVPlusIE`) | Complete | `videoUrl` → player JSON → `config` → videojs `sources` (HLS). |
| `bunnycdn.lua` | `bunnycdn.py` (`BunnyCdnIE`) | Partial | `originalUrl` (HEAD-verified) → `<source>` list. MediaCage activation/ping streams reported as unsupported. |
| `caltrans.lua` | `caltrans.py` (`CaltransIE`) | Partial | `routePlace`/`locationName`/`videoStreamURL` from the camera script → live HLS, saved as a **snapshot** of the current playlist window (no continuous recording). |
| `canalc2.lua` | `canalc2.py` (`Canalc2IE`) | Complete | `file="…"` entries; RTMP skipped (Ludo cannot play it), http(s) source used. |
| `ccc.lua` | `ccc.py` (`CCCIE`) | Complete | `data-id` → `public/events/<id>` JSON → highest h264 rendition. `CCCPlaylistIE` not ported. |
| `chilloutzone.lua` | `chilloutzone.py` (`ChilloutzoneIE`) | Partial | base64 `cozVidData` → native `mediaUrl`. YouTube/Vimeo-hosted clips are reported as unsupported. |
| `cinetecamilano.lua` | `cinetecamilano.py` (`CinetecaMilanoIE`) | Complete | `api/catalogo/<id>` → `drm.hls`. A 500 is reported as login-required. |
| `clipchamp.lua` | `clipchamp.py` (`ClipchampIE`) | Partial | `storage_location` must be `cf_stream`; other backends are reported. HLS only (no DASH). |
| `clyp.lua` | `clyp.py` (`ClypIE`) | Complete | `api.clyp.it/<id>` → secure mp3/ogg; the page `?token=` is forwarded for private clips. |
| `coub.lua` | `coub.py` (`CoubIE`) | Partial | Highest `file_versions.html5.video` rendition. Loops carry separate audio, which Ludo cannot mux — reported. |
| `cracked.lua` | `cracked.py` (`CrackedIE`) | Complete | `CK_vidSrc` / `<video src>`; YouTube-only articles reported as unsupported. |
| `cultureunplugged.lua` | `cultureunplugged.py` (`CultureUnpluggedIE`) | Complete | `movie-data/cu-<id>.json` → direct MP4. |
| `dailymotion.lua` | `dailymotion.py` (`DailymotionIE`) | Complete | `video`, `embed/video`, `swf/video`, `player.html`, `dai.ly`, `lequipe.fr`, `geo.dailymotion.com`. Playlist/search/user not ported. |
| `douyu.lua` | `douyutv.py` (`DouyuShowIE`, `DouyuTVIE`) | Unsupported | Show VOD metadata only — stream URL requires JS signing. Live (`DouyuTVIE`) also JS-signed. |
| `dropbox.lua` | `dropbox.py` (`DropboxIE`) | Complete | Supports `/scl/fi`, `/scl/fo`, `/e/scl/fi`, `/s`, `/sh`; always requests `dl=1`. Password-protected shares not handled. |
| `facebook.lua` | `facebook.py` (`FacebookIE`, `FacebookReelIE`) | Partial | Relay/`playable_url*`, VideoConfig, progressive MP4, `<video>`, reel watch fallback. Login wall needs `facebook_cookies.txt`. |
| `gdrive.lua` | `googledrive.py` (`GoogleDriveIE`) | Partial | `file/d/`, `uc/open/download?id=`, `video.google.com/get_player?docid=`, `drive.usercontent.google.com`. `GoogleDriveFolderIE` not ported. |
| `generic.lua` | `generic.py` (`GenericIE`) | Partial | Direct-file extensions + HEAD Content-Type check. Upstream embed/OG parsing is far broader by design. |
| `instagram.lua` | `instagram.py` (`InstagramIE`) | Complete | REST API → GraphQL → embed fallbacks; videos, reels, carousels. User/tag/story extractors not ported. |
| `iqiyi.lua` | `iqiyi.py` (`IqiyiIE`, `IqIE`, `IqAlbumIE`) | Partial | Domestic `iqiyi.com`/`pps.tv` with MD5 signing. `iq.com` needs JS `cmd5x` signing — not supported. |
| `mediafire.lua` | — | No upstream | Custom plugin; MediaFire is not a yt-dlp extractor. |
| `pinterest.lua` | `pinterest.py` (`PinterestIE`) | Complete | Pin video via `PinResource/get`. `PinterestCollectionIE` (boards) not ported; board URLs rejected. |
| `spotify.lua` | — | No upstream | Custom plugin. yt-dlp has no Spotify extractor; download is preview-clip only (Widevine DRM). |
| `telegram.lua` | `telegram.py` (`TelegramEmbedIE`) | Complete | Embed page parsing; multi-video posts; matches extractor. |
| `tencent.lua` | `tencent.py` (`VQQVideoIE`, `VQQSeriesIE`, `WeTvEpisodeIE`, `WeTvSeriesIE`) | Partial | Signed `getvinfo` HLS for `v.qq.com` + `wetv.vip`; series pages (`x/cover/SID.html`, `wetv.vip/play/SID`) expand to episodes. `iflix` not ported. |
| `tiktok.lua` | `tiktok.py` (`TikTokIE`) | Complete | `SIGI_STATE` → `__UNIVERSAL_DATA_FOR_REHYDRATION__` → regex, plus SHA-256 WAF proof-of-work. `@user/video`, `share/video`, `embed`, `tiktokv.com`. Users/collections/live not ported. |
| `tube8.lua` | `tube8.py` (`Tube8IE`) | Unsupported | Upstream extractor is `_WORKING = False`; page format is dead. Plugin retained as best-effort. |
| `tumblr.lua` | `tumblr.py` (`TumblrIE`) | Complete | Blog API → oEmbed → embed page → page scrape; plus NPF image sets. |
| `twitch.lua` | `twitch.py` (`TwitchVodIE`, `TwitchStreamIE`, `TwitchClipsIE`) | Partial | Clips (GraphQL), VODs/live (usher HLS). Collections/videos/clips playlists not ported. |
| `twitter.lua` | `twitter.py` (`TwitterIE`, `TwitterCardIE`) | Complete | Embedded JSON, `video.twimg.com`, meta fallbacks. Photos/broadcasts/spaces/t.co not ported. |
| `vidio.lua` | `vidio.py` (`VidioIE`, `VidioLiveIE`, `VidioPremierIE`) | Complete | VOD + live + premier, free/premium, HLS via `m3u8`; premier series (`/premier/<id>/<slug>`) expands to episode downloads. |
| `xiaohongshu.lua` | `xiaohongshu.py` (`XiaoHongShuIE`) | Complete | `__INITIAL_STATE__`, stream `masterUrl`/`backupUrls`, `originVideoKey`. |
| `youku.lua` | `youku.py` (`YoukuIE`, `YoukuShowIE`) | Partial | `ups.youku.com` signed HLS for `v_show`/player/tudou; show pages (`list.youku.com/show/id_*`) expand to episode downloads. |
| `youtube.lua` | `youtube/` package | Specialized | Pure-Lua `music.youtube.com/watch` audio only; skips ciphered / PO-token / auth formats. |
| `m3u8.lua` | — | Helper | HLS master/media parsing, AES-128 decryption, byte-range segments. |
| `utils.lua` | — | Helper | Shared filename/JSON/cookie helpers. |

## Changes applied in this audit (2026-12-05)

| Plugin | Change |
|---|---|
| `dropbox.lua` | Validate now accepts `/s/`, `/sh/`, `/scl/fi/`, `/scl/fo/`, `/e/scl/fi/` and optional `www.`; process always requests `dl=1`. |
| `gdrive.lua` | Validate/id extraction now covers `file/d/`, `uc/open/download?id=`, `video.google.com/get_player?docid=`, `docs.google.com`, `drive.usercontent.google.com`. |
| `bitchute.lua` | Added `/torrent/<id>` URL support (`BitChuteIE`). |
| `tiktok.lua` | Validate now matches `tiktokv.com`, `share/video`, and `embed` URLs (`TikTokIE`). |
| `pinterest.lua` | Board URLs are rejected instead of failing in `process()`; only `PinterestIE` pins are handled. |
| `dailymotion.lua` | Added `embed/video`, `swf/video`, and `player*.html?video=` URL forms. |

### Playlist / series expansion (2026-12-05)

Multi-item extractors now expand to per-episode downloads by re-queuing each
episode URL through `ludo.addURL()` (the same non-blocking plugin pipeline a
pasted URL uses), so every episode gets its own extraction and filename.

| Plugin | Added |
|---|---|
| `bilibili.lua` | `BiliBiliBangumiIE` (episode → single download, incl. `playurlSSRData` + `pgc/player/web/v2/playurl`), `BiliBiliBangumiSeasonIE` (`play/ss` → episodes), `BiliBiliBangumiMediaIE` (`media/md` → season → episodes). |
| `vidio.lua` | `VidioPremierIE`: `/premier/<id>/<slug>` playlists paged via `content_profiles/<id>/playlists` → queue every watch page. |
| `tencent.lua` | `VQQSeriesIE` (`x/cover/SID.html`, `data-vid` tiles) and `WeTvSeriesIE` (`wetv.vip/play/SID`, `play-video__link`). |
| `youku.lua` | `YoukuShowIE`: `list.youku.com/show/id_*` JSONP listing pages (`/show/module`, `/show/episode`) → queue every episode link. |

### `a*.py` batch (2026-12-05)

The `a*` extractor set is 58 files / ~200 classes. Only the self-contained ones
were ported — those whose media comes from a public JSON API or a page scrape.
The following were deliberately **not** ported, with reasons:

| Extractor(s) | Reason not ported |
|---|---|
| `aenetworks`, `amcnetworks`, `adultswim`, `abc`, `abcnews`, `ard`, `arte`, `atresplayer`, `amazonminitv` | Built on broadcaster/platform SDKs (`theplatform`, `turner`, `nbc`, `adobepass`) requiring provider auth tokens or DRM. |
| `adobepass`, `appleconnect`, `amazon`, `abematv`, `adn`, `afreecatv`, `allstar`, `aenetworks` | Require an account/login session or paid entitlement. |
| `adobeconnect` (`_WORKING = False`), `aol` (`_WORKING = False`) | Upstream marks the extractor broken/retired; no working backend to port. |
| `anvato`, `arcpublishing`, `amp`, `aws`, `anvato` | Hosted-platform extractors keyed on proprietary embed ids, not user-facing URL schemes. |
| `acast`, `art19`, `audius`, `audiomack`, `audiodraft`, `applepodcasts`, `alphaporno`-style audio-only feeders | Podcast/audio platforms; still portable but out of scope for this batch (no media we can resolve without their per-show APIs). |
| `archiveorg.YoutubeWebArchiveIE`, `altcensored.AltCensoredChannelIE`, `abcotvs` playlists, `acfun` search | Secondary playlist/channel extractors inside ported files; only the primary extractor was converted. |

New plugins from this batch: `academicearth`, `abcotvs`, `acfun`, `aeonco`,
`agalega`, `aitube`, `alphaporno`, `altcensored`, `amadeustv`, `amara`, `apa`,
`aparat`, `archiveorg`, `arnes` — all validated with fixture-based tests
(`71 checks`: URL routing plus extraction/queueing behaviour).

### `b*.py` batch (2026-12-06)

39 unported `b*` extractors; 12 were portable (public JSON API or page scrape)
and became plugins. The rest were deliberately skipped:

| Extractor(s) | Reason not ported |
|---|---|
| `bbc`, `bet`, `brightcove`, `boxcast`, `beacon` (partly), `aenetworks`-style | Built on `theplatform`/`mtvservices`/`brightcove` platform SDKs needing signed tokens. |
| `brainpop`, `blackboardcollaborate`, `bundesliga`, `businessinsider`, `bloomberg`, `buzzfeed`, `byutv`, `bfmtv`, `bibeltv`, `br`, `bundestag` | Require an account, an entitlement, or a provider API key not exposed publicly. |
| `behindkink` (`_WORKING = False`), `bfi` (`_WORKING = False`), `bleacherreport` (`_WORKING = False`) | Upstream marks the extractor broken/retired. |
| `bostonglobe` | Only re-hosts Brightcove embeds; nothing to extract without a brightcove plugin. |
| `biobiochiletv` | Delegates to the rudo.video extractor, which is not ported. |
| `bandcamp`, `bandlab`, `bongacams`, `boosty`, `beeg`-adjacent audio sites | Still portable, but out of scope for this batch (each needs its own per-site API negotiation). |
| `bilibili` (25+ sub-extractors), `bandcamp` album/user, `bunnycdn` MediaCage | Secondary playlist/channel/extractor variants; only the primary path was converted. |

New plugins from this batch: `bannedvideo`, `beatport`, `beeg`, `berufetv`,
`bild`, `bitmovin`, `blerp`, `blogger`, `bpb`, `breitbart`, `btvplus`,
`bunnycdn` — validated with fixture-based tests (`50 checks`: URL routing plus
extraction/queueing behaviour).

Bugs caught by those tests and fixed before landing:
- `beeg`: the optional leading `-` was written unescaped, so it acted as a Lua
  quantifier and every URL failed to match.
- `bpb`: the Vue `:sources` attribute is HTML-escaped (`&#39;`), so it must be
  unescaped before the JS object literal can be read.
- `btvplus`: the videojs `sources` key is quoted in the escaped config, and the
  `src` lookup consumed the key's closing quote instead of the value.

### `c*.py` batch (2026-12-06)

63 `c*` extractors; 10 were portable and became plugins. The rest were skipped:

| Extractor(s) | Reason not ported |
|---|---|
| `cbs`, `cbssports`, `comedycentral`, `corus`, `condenast` | Built on `theplatform` / `mtvservices` / Brightcove SDKs needing signed tokens. |
| `cbc`, `ccma`, `ceskatelevize`, `cnet`, `csn`, `curiositystream`, `craftsy`, `cybrary`, `collegehumor`-style | Require an account, entitlement, or DRM. |
| `cbs` (`_WORKING = False`), `cbssports` (3× `_WORKING = False`), `cinemax`, `cliprs`, `closertotruth`, `clubic` | Upstream marks the extractor broken/retired. |
| `cinemax`, `cellebrite` | Depend on unported family extractors (HBO / Vidyard). |
| `croatianfilm` | Only resolves a Vimeo id; needs the vimeo plugin, which Ludo does not have. |
| `cloudflarestream`, `ciscowebex`, `ciscolive`, `canalplus`, `cameroun`-style embed hosts | Embed-only extractors keyed on player ids rather than user-facing pages. |
| `cbc` (8 sub-extractors), `ccc` playlist, `cpac` playlist, `coub` channel, `curiositystream` collections | Secondary playlist/series extractors inside ported files; only the primary path was converted. |

New plugins from this batch: `caltrans`, `canalc2`, `ccc`, `chilloutzone`,
`cinetecamilano`, `clipchamp`, `clyp`, `coub`, `cracked`, `cultureunplugged` —
validated with fixture-based tests (`46 checks`: URL routing plus
extraction/queueing behaviour). `chilloutzone`, `clyp` and `coub` were also
checked against the live APIs.

Bugs caught by those tests and fixed before landing:
- `coub`: `(?:view|embed|coubs)` and `coub(?:ID|id)` used regex non-capturing
  groups, which Lua patterns do not support — every coub.com URL failed to
  match. Split into separate anchored alternatives.
- `coub`: the API scheme was derived with `url:match("^https?:")`, which matches
  both schemes and always produced `https`; now always uses `https://` directly
  (the old `http://` form 308-redirects there).
- `caltrans`: `<script[^<]+([^<]+%.m3u8[^<]+)` was greedy across the whole
  script body, so only the tail after the first match was captured and the
  `routePlace`/`videoStreamURL` assignments were lost. It now scans each
  `<script>` body and picks the one mentioning the playlist.

### Embed delegation: queueing is not downloading (2026-12-06)

Several plugins delegate a foreign embed with `ludo.addURL()` and logged
`queued …` on the mere fact that the queue accepted the push. That is not the
same as the URL being downloadable:

- `plugins/youtube.lua` only accepts `music.youtube.com/watch` — ordinary
  `www.youtube.com/watch` and `/embed/` URLs are rejected.
- **There is no Vimeo plugin**, so any `vimeo.com` URL has no extractor.
- In `ludocon` there is no worker draining `ludo.addURL()`, so nothing is even
  attempted.

Affected plugins now **report the embed as unsupported** instead of claiming
success: `cracked`, `chilloutzone`, `aeonco`, `amara`, `academicearth`.
`academicearth` still queues any lecture that *is* resolvable (a
`music.youtube.com` link) and reports the rest by host.

`caltrans` remains a **snapshot**, not a recording: `m3u8.download()` fetches
the media playlist once and saves only the segments in that response, which for
a sliding-window live playlist is just the recent past. Continuous recording
would need playlist polling, which is not implemented; the plugin now says so
in its log and here.

### Delegation follow-ups (2026-12-06)

- `amara`: the previous fix rejected *every* source. Upstream only delegates
  when a YouTube/Vimeo extractor is `suitable`; otherwise the API URL is the
  media itself. The plugin now downloads direct media and keeps the
  unsupported message for YouTube and Vimeo.
- `academicearth`: delegation matched on host alone, so a
  `music.youtube.com/playlist?list=…` link was reported as queued even though
  `plugins/youtube.lua` requires `/watch` plus an 11-character `v=`. The check
  now mirrors those conditions exactly.
- `ludocon` had no consumer for `ludo.addURL()`, so every delegating plugin
  reported success against a queue nothing drained. The console now drains it
  after the argument list, using a new non-blocking `task_queue_try_pop()`
  (`task_queue_pop()` blocks forever on an empty queue and is intended for the
  GUI's permanent worker). Same policy as the GUI: plugin match, else direct
  download.

Known issue, not fixed here: in `ludocon` a download that **fails** (e.g. an
unresolvable host) stays in `DOWNLOAD_STATE_RUNNING`, so
`download_manager_has_active()` never clears and the console waits forever.
This is pre-existing and reproducible without any plugin; it is unrelated to
delegation and needs a change to download state handling.
