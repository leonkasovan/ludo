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
| `academicearth.lua` | `academicearth.py` (`AcademicEarthCourseIE`) | Complete | Scrapes `lecture-preview` links and queues each via `ludo.addURL`. |
| `abcotvs.lua` | `abcotvs.py` (`ABCOTVSIE`, `ABCOTVSClipsIE`) | Complete | Story API (`api.abcotvs.com/v2/content`) and clips API; `_SITE_MAP` call letters; m3u8 → HLS, else mp4. |
| `acfun.lua` | `acfun.py` (`AcFunVideoIE`, `AcFunBangumiIE`) | Complete | `window.videoInfo` / `window.bangumiData`, `ksPlayJson` → HLS reps; multi-part titles. |
| `aeonco.lua` | `aeonco.py` (`AeonCoIE`) | Complete | JSON-LD `embedUrl` → re-queues the Vimeo/YouTube URL for the matching plugin. |
| `agalega.lua` | `agalega.py` (`AGalegaIE`) | Complete | JWT from `fetch-api/jwt/token`, then `content_resources` API → HLS. |
| `aitube.lua` | `aitube.py` (`AitubeKZVideoIE`) | Complete | Metadata from `__NEXT_DATA__`; media is a fixed HLS endpoint keyed by id. |
| `alphaporno.lua` | `alphaporno.py` (`AlphaPornoIE`) | Complete | `video_url` JS field + RDFa `<meta>` metadata. |
| `altcensored.lua` | `altcensored.py` (`AltCensoredIE`) | Complete | Maps to the `youtube-<id>` archive.org item and queues it. `AltCensoredChannelIE` not ported. |
| `amadeustv.lua` | `amadeustv.py` (`AmadeusTVIE`) | Complete | Nuxt `item.video` → Tencent QCloud `getplayinfo` API → renditions. |
| `amara.lua` | `amara.py` (`AmaraIE`) | Complete | Video API `all_urls[0]` → re-queues the YouTube/Vimeo source. Subtitles not fetched (no attachment path). |
| `apa.lua` | `apa.py` (`APAIE`) | Partial | Player `options` → progressive MP4 or HLS. JWPlatform-hosted embeds are reported as unsupported (no jwplatform plugin). |
| `aparat.lua` | `aparat.py` (`AparatIE`) | Complete | Lenient `options` parse (JS literal), embed fallback, `multiSRC` → mp4/HLS. |
| `archiveorg.lua` | `archiveorg.py` (`ArchiveOrgIE`) | Complete | Embed `<play-av playlist>` + metadata API; per-file downloads, entry filtering, private-file skip. `YoutubeWebArchiveIE` not ported. |
| `arnes.lua` | `arnes.py` (`ArnesIE`) | Complete | Public video API → renditions, best resolution. |
| `baidu.lua` | `baidu.py` (`BaiduVideoIE`) | Complete | Playlist metadata + episode URLs via `app.video.baidu.com`; matches extractor. |
| `bigo.lua` | `bigo.py` (`BigoIE`) | Complete | HLS stream via `m3u8`; also queues thumbnail snapshot. |
| `bilibili.lua` | `bilibili.py` (`BiliBiliIE`, `BiliBiliBangumiIE`, `BiliBiliBangumiSeasonIE`, `BiliBiliBangumiMediaIE`) | Partial | Normal video/festival; bangumi episodes (`play/ep`), seasons (`play/ss`), and media pages (`media/md`) now expand to episode downloads. Intl (bilibili.tv), live, audio, space lists not ported. |
| `bitchute.lua` | `bitchute.py` (`BitChuteIE`) | Complete | `video`, `embed`, `torrent` paths; media/title/channel APIs. `BitChuteChannelIE` not ported. |
| `bluesky.lua` | `bluesky.py` (`BlueskyIE`) | Complete | Post-thread + blob/service-endpoint resolution. |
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
