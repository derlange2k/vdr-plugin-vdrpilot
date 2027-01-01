# vdrpilot HTTP API

Complete reference of the HTTP interface of the VDR plugin **vdrpilot**, as of version **0.26.2** (API version 1). For installation, access rules and reverse proxy examples see the [README](README).

- [Basics](#basics)
- [Overview](#overview)
- [Data types](#data-types)
- [Information](#information)
- [Channels](#channels)
- [Programme guide](#programme-guide)
- [Teletext](#teletext)
- [Timers](#timers)
- [Recordings](#recordings)
- [Remote control](#remote-control)
- [Streaming](#streaming)
- [Pictures](#pictures)
- [Server status](#server-status)
- [Errors](#errors)
- [Notes for developers](#notes-for-developers)

## Basics

| | |
|---|---|
| Base address | `http://<vdr>:3080` (the port can be changed in the plugin's setup) |
| Protocol | HTTP/1.1 with keep-alive, IPv4 only, no HTTPS (use a reverse proxy for that) |
| Parameters | Always in the address. Only a few POST requests have a body, which is mentioned there. (0.21.0) It needs a `Content-Length` and may have at most 4 MB. |
| Replies | JSON in UTF-8, unless stated otherwise |
| Times | Seconds since 1970-01-01 00:00 UTC |
| Durations | Seconds |

**Missing fields.** A text without content and a flag that is `false` are left out of the replies under `/api`. A field that is documented as optional below may therefore be missing, which means "empty", "unknown" or `false`.

**Success.** Requests that have nothing to return reply with `{}` and status 200.

**Encoding.** Names and values must be percent-encoded, for example `Tom%20%26%20Jerry`. A `+` in a value is *not* turned into a space.

**HEAD** is accepted wherever GET is.

### Access

There is no login. Access depends on the client's IP address:

| Addresses | Without `vdrpilothosts.conf` | With `vdrpilothosts.conf` |
|---|---|---|
| `/live`, `/s`, `/grab.jpg`, `/stop`, `/status` | Private networks (`10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`, `169.254.0.0/16`) and `127.0.0.0/8` | Addresses in this file |
| `/api`, `/recording` | Addresses in VDR's `svdrphosts.conf` that are also in one of the networks above | Addresses in this file |

Two more checks protect against web pages that try to control VDR:

- Requests with an `Origin` header are rejected with `403 web_page`, so scripts in a browser can't use the API directly. The only exception are the pages of the web app the plugin delivers itself. (0.18.0) See [Use from a web page](#use-from-a-web-page).
- The `Host` header must contain an IP address, a local name or a name allowed with `--host`, otherwise the reply is `403 unknown_host`. The README lists the names that are always accepted. Requests from `127.0.0.1` are exempt.

## Overview

| Method | Address | Purpose | Since |
|---|---|---|---|
| GET | [`/api/info`](#get-apiinfo) | Versions, name and current channel | 0.3.0 |
| GET | [`/api/system`](#get-apisystem) | Tuners, format of the current channel, load of the computer | 0.24.0 |
| GET | [`/api/channels`](#get-apichannels) | Channel list | 0.3.0 |
| GET | [`/api/channellist`](#get-apichannellist) | Channel list with separators, to edit it | 0.21.0 |
| GET | [`/api/channellist/<id>`](#get-apichannellistid) | All data of a channel | 0.21.0 |
| POST | [`/api/channellist`](#post-apichannellist) | Add a channel or a separator | 0.21.0 |
| POST | [`/api/channellist/<id>`](#post-apichannellistid) | Change a channel or a separator | 0.21.0 |
| POST | [`/api/channellist/move`](#post-apichannellistmove) | Move entries | 0.21.0 |
| POST | [`/api/channellist/delete`](#post-apichannellistdelete) | Delete entries | 0.21.0 |
| GET | [`/api/channels.conf`](#get-apichannelsconf) | Export the channel list | 0.21.0 |
| POST | [`/api/channels.conf`](#post-apichannelsconf) | Import a channel list | 0.21.0 |
| GET | [`/api/epg/now`](#get-apiepgnow) | Present programme of all channels | 0.3.0 |
| GET | [`/api/epg/at/<time>`](#get-apiepgattime) | Programme of all channels at a given time | 0.4.0 |
| GET | [`/api/epg/<channel>`](#get-apiepgchannel) | Schedule of one channel | 0.3.0 |
| GET | [`/api/epg/repeats/<channel>/<event>`](#get-apiepgrepeatschannelevent) | Other programmes with the same title | 0.10.0 |
| GET | [`/api/search`](#get-apisearch) | Search the programmes of all channels | 0.17.0 |
| GET | [`/api/teletext/<channel>/<page>`](#get-apiteletextchannelpage) | Decoded teletext page | 0.22.0 |
| GET | [`/api/timers`](#get-apitimers) | Timers | 0.3.0 |
| POST | [`/api/timers`](#post-apitimers) | Create a timer | 0.3.0 |
| POST | [`/api/timers/<id>`](#post-apitimersid) | Change a timer | 0.11.0 |
| DELETE | [`/api/timers/<id>`](#delete-apitimersid) | Delete a timer | 0.3.0 |
| GET | [`/api/recordings`](#get-apirecordings) | Recordings | 0.3.0 |
| GET | [`/api/recordings/<id>`](#get-apirecordingsid) | One recording with its description | 0.3.0 |
| DELETE | [`/api/recordings/<id>`](#delete-apirecordingsid) | Delete a recording | 0.3.0 |
| POST | [`/api/recordings/<id>/play`](#post-apirecordingsidplay) | Replay a recording on the TV set | 0.3.0 |
| POST | [`/api/recordings/<id>/export`](#post-apirecordingsidexport) | Export a recording without commercials as an MKV file | 0.26.0 |
| GET | [`/api/exports`](#get-apiexports) | State of the exports | 0.26.0 |
| DELETE | [`/api/exports/<export>`](#delete-apiexportsexport) | Cancel an export | 0.26.0 |
| POST | [`/api/key/<key>`](#post-apikeykey) | Press a key of the remote control | 0.3.0 |
| POST | [`/api/channel/<channel>`](#post-apichannelchannel) | Switch the TV set to a channel | 0.3.0 |
| GET | [`/live/<channel>/index.m3u8`](#get-livechannelindexm3u8) | Live TV as an HLS stream | 0.1.0 |
| GET | [`/recording/<id>/index.m3u8`](#get-recordingidindexm3u8) | Recording as an HLS stream | 0.5.0 |
| GET | [`/recording/<id>/picture.jpg`](#get-recordingidpicturejpg) | Picture from a recording | 0.7.0 |
| GET | [`/recording/<id>/clip.mp4`](#get-recordingidclipmp4) | Short video without sound from a recording | 0.13.0 |
| GET | [`/logo/<name>.png`](#get-logonamepng) | Logo of a channel | 0.32.0 |
| GET | [`/s/<stream>/…`](#get-sstream) | Playlists and segments of a running stream | 0.1.0, `index.m3u8` 0.8.0 |
| GET | [`/stop`](#get-stop) | End this client's stream | 0.1.0 |
| GET | [`/grab.jpg`](#get-grabjpg) | Current picture including the menu | 0.2.0 |
| GET | [`/status`](#get-status) | Encoder and running streams | 0.1.0 |

## Data types

### Channel parameter

`<channel>` is either the channel number (`1`) or the channel ID (`S19.2E-1-1019-10301`). Prefer the ID: numbers change when the channel list is edited.

### Channel

| Field | Type | Description |
|---|---|---|
| `number` | number | Channel number |
| `id` | string | Channel ID |
| `name` | string | Name |
| `shortName` | string, optional | Short name |
| `provider` | string, optional | Provider |
| `source` | string | Source, e.g. `S19.2E`, `C`, `T` |
| `radio` | `true`, optional | The channel has no picture |
| `encrypted` | `true`, optional | The channel is encrypted. VDR may still be able to decrypt it. |
| `teletext` | `true`, optional | The channel has [teletext](#teletext). (0.22.0) |
| `logo` | string, optional | Address of the channel's [logo](#get-logonamepng) on this server. (0.32.0) |
| `group` | string, optional | Name of the channel group, only in `/api/channels`. Missing for channels above the first group separator. (0.12.0) |

### Event

| Field | Type | Description |
|---|---|---|
| `id` | number | Event ID, only unique within its channel |
| `start` | number | Start time |
| `duration` | number | Duration |
| `title` | string, optional | Title |
| `shortText` | string, optional | Subtitle, often the episode |
| `description` | string, optional | Description. Whether it is included, and how much of it, depends on the address. |

### Timer

| Field | Type | Description |
|---|---|---|
| `id` | number | Timer ID, see [IDs](#ids-of-timers-and-recordings) |
| `channel` | string | Channel ID |
| `title` | string | File name of the recording, may contain folders separated by `~` |
| `active` | `true`, optional | The timer is switched on |
| `recording` | `true`, optional | The timer is recording right now |
| `start`, `stop` | number | Start and end. Missing for repeating timers. |
| `repeating` | `true`, optional | Repeating (weekday) timer |
| `days` | number | Weekdays of a repeating timer, the sum of 1 (Monday), 2 (Tuesday), 4, 8, 16, 32 and 64 (Sunday). (0.11.0) |
| `nextStart`, `nextStop` | number | Start and end of the next recording of a repeating timer, or of the current one. (0.11.0) |

### Recording

| Field | Type | Description |
|---|---|---|
| `id` | number | Recording ID, see [IDs](#ids-of-timers-and-recordings) |
| `name` | string | Name with folders, separated by `~`: `Series~Episode 1` |
| `fullName` | string, optional | Only if VDR has shortened `name`, because it limits the names of directories (options `--vfat` and `--dirnames`): the name with the full title from the programme guide, or with `…` at the end if that isn't known. For display only. (0.20.0) |
| `start` | number | Start time |
| `duration` | number, optional | Length, missing if unknown |
| `new` | `true`, optional | Not watched yet |
| `errors` | `true`, optional | Recorded with reception errors (VDR 2.6.0 or later) |
| `width`, `height` | number, optional | Picture size in pixels. Missing for radio or if not known yet. (0.6.0) |
| `dolby` | `true`, optional | There is a Dolby Digital or Dolby Digital Plus sound track (0.9.0) |
| `dolbyPlus` | `true`, optional | There is a Dolby Digital Plus (E-AC-3) sound track. `dolby` is set, too. (0.36.0) |

### IDs of timers and recordings

VDR assigns new IDs when it is restarted, so an ID from an old list may belong to something else. All requests that take the ID of a timer or recording and change, replay or stream it therefore accept `?start=<start>` with the `start` value from the list. If it doesn't match, nothing happens and the reply is `409 changed`: load the list again.

`start` is optional, but strongly recommended for `DELETE`.

## Information

### GET /api/info

```sh
curl http://vdr:3080/api/info
```

```json
{"api":1,"plugin":"0.24.0","vdr":"2.6.0","name":"vdr","channel":{"number":1,"id":"S19.2E-1-1019-10301","name":"Das Erste HD","provider":"ARD","source":"S19.2E"}}
```

| Field | Type | Description |
|---|---|---|
| `api` | number | API version. It is only increased if existing clients could no longer handle the replies. |
| `plugin` | string | Version of the plugin. Use it to check whether an address is available. |
| `vdr` | string | Version of VDR |
| `name` | string | VDR's name (SVDRP host name in VDR's setup) |
| `channel` | [Channel](#channel), optional | The channel VDR is currently tuned to |

### GET /api/system

(0.24.0) What VDR and its computer are doing, meant to be shown and refreshed every few seconds. The plugin measures at most once a second, no matter how many clients ask.

```json
{"vdr":{"version":"2.6.0","plugin":"0.24.0","timers":3,"recording":1,"channels":214,"recordings":187,"encoder":"h264_vaapi","ffmpeg":"4.4.2"},
 "process":{"load":6.1,"memory":212000000,"uptime":266400},
 "system":{"host":"vdr","os":"Ubuntu 22.04.5 LTS","kernel":"Linux 5.15.0-130-generic","cpu":"Intel(R) Core(TM) i5-10400 CPU @ 2.90GHz","load":22.4,"cores":[31.0,18.2,24.1,16.3],"average":[1.42,1.18,0.97],"temperature":47.0,"memory":{"total":16000000000,"free":11000000000},"swap":{"total":2000000000,"free":2000000000},"uptime":1987200},
 "disk":{"total":8000000000000,"free":2200000000000},
 "live":{"channel":{"number":1,"id":"S19.2E-1-1019-10301","name":"Das Erste HD","source":"S19.2E"},"event":{"id":4711,"start":1798488000,"duration":900,"title":"Tagesschau"},"video":{"codec":"H.264","width":1280,"height":720,"hertz":50.00,"aspect":"16:9","bits":8,"kbps":11340},"audio":[{"codec":"MPEG Audio","name":"Deutsch","channels":2,"sampleRate":48000,"kbps":256}]},
 "tuners":[{"number":1,"device":1,"name":"STV090x Multistandard","type":"DVB-S2","lock":true,"receiving":true,"strength":78,"quality":100,"dBm":-48.2,"cnr":14.6,"source":"S19.2E","frequency":11494000,"sourceName":"Astra 1KR/1L/1M/1N/2C","live":true,"recordings":["Tatort"]}],
 "streams":[]}
```

Whatever the computer or a driver doesn't tell is left out, so every field of `system`, `process` and `tuners` except `number` is optional. The first request takes about 0.3 seconds longer, because the load is measured over a period of time.

| Field | Type | Description |
|---|---|---|
| `vdr` | object | `version` of VDR and of the `plugin`, number of active `timers`, of recordings in progress (`recording`), of `channels` and of `recordings`, the video `encoder` (optional) and the version of `ffmpeg` |
| `process` | object | VDR's own `load` (percent of all cores), `memory` (bytes) and `uptime` (seconds) |
| `system` | object | See below |
| `disk` | object, optional | Space for recordings, `total` and `free` in bytes |
| `live` | object, optional | The current channel, see below |
| `tuners` | list | See below |
| `streams` | list | Running streams with `name`, `recording` (`true` for a recording) and number of `clients` |

Fields of `system`:

| Field | Type | Description |
|---|---|---|
| `host`, `os`, `kernel`, `cpu` | string | Names |
| `load` | number | Load of all cores in percent |
| `cores` | list of numbers | Load of each core in percent |
| `average` | list of numbers | Load average of the last 1, 5 and 15 minutes |
| `temperature` | number | Of the processor, in °C |
| `memory`, `swap` | object | `total` and `free` in bytes. Caches count as free. |
| `uptime` | number | Seconds since the computer has been started |

Fields of `live`:

| Field | Type | Description |
|---|---|---|
| `channel` | [Channel](#channel) | The channel VDR is currently tuned to |
| `event` | [Event](#event), optional | Its present programme, without description |
| `output` | string, optional | Name of the output device. Missing if VDR has none. |
| `replaying` | boolean | The output device plays a recording instead |
| `scanning` | boolean | The format is still being detected. Ask again after one or two seconds. |
| `error` | string, optional | Why the format is unknown: `no_tuner`, `encrypted` or `no_signal` |
| `video` | object, optional | Missing for radio. `codec`, `width`, `height`, `interlaced`, `hertz` (pictures per second, or half pictures if interlaced), `aspect` (e.g. `16:9`), `hdr` (optional), `bits` per color and `kbps` |
| `audio` | list, optional | Audio tracks with `codec`, `name`, `channels`, `sampleRate`, `kbps` and `current` (`true` for the one the output device plays) |

To detect the format, the plugin receives the channel for a few seconds, with the lowest priority: it never takes a tuner from live TV, a recording or a stream. The result is kept for a minute and only renewed while somebody asks.

Fields of a tuner:

| Field | Type | Description |
|---|---|---|
| `number`, `name`, `type` | | Consecutive number of the tuner, its name and its type, e.g. `DVB-S2` |
| `device` | number | (0.24.2) VDR's own number of the device, as in the syslog. It also counts devices without a tuner, e.g. for output |
| `lock` | boolean | It receives a signal. The following fields up to `sourceName` need this. |
| `strength`, `quality` | number | In percent |
| `dBm`, `cnr` | number | Signal strength in dBm and signal-to-noise ratio in dB |
| `source`, `sourceName` | string | E.g. `S19.2E`, and its description from VDR's `sources.conf` |
| `frequency` | number | In kHz |
| `receiving` | boolean | Something is using it |
| `live` | boolean | It is tuned to the current channel, for VDR's live TV |
| `recordings`, `streams` | list of strings | File names of the timers and names of the channels it is most likely used for. VDR doesn't tell exactly if several tuners receive the same transponder. |

## Channels

### GET /api/channels

All channels in the order of VDR's channel list. Group separators aren't listed themselves, but as `group` of the channels below them. The same name may occur more than once.

```json
{"channels":[
{"number":1,"id":"S19.2E-1-1019-10301","name":"Das Erste HD","provider":"ARD","source":"S19.2E","group":"Main channels"},
{"number":2,"id":"S19.2E-1-1011-11110","name":"ZDF HD","provider":"ZDFvision","source":"S19.2E","group":"Main channels"}
]}
```

### GET /api/channellist

The complete channel list with its group separators, to edit it. (0.21.0)

```json
{"entries":[
{"id":"group-1-5f0c1a2b","group":true,"name":"Main channels"},
{"number":1,"id":"S19.2E-1-1019-10301","name":"Das Erste HD","provider":"ARD","source":"S19.2E","timer":true},
{"id":"group-2-91d3e077","group":true,"name":"Radio","number":100},
{"number":100,"id":"S19.2E-1-1093-28400","name":"Bayern 1","provider":"ARD BR","source":"S19.2E","radio":true}
],
"sources":[{"id":"S19.2E","name":"Astra 1KR/1L/1M/1N"}]}
```

Channels have the fields of a [Channel](#channel) without `group`, and `timer` if a timer uses them. Separators have:

| Field | Type | Description |
|---|---|---|
| `id` | string | ID of the separator. It changes with its name, its number and the number of separators above it. |
| `group` | `true` | This is a separator |
| `name` | string, optional | Name of the group |
| `number` | number, optional | The channels below are counted from this number (`:@100` in `channels.conf`) |

`sources` are the sources from VDR's `sources.conf`.

If an ID isn't valid any more, all requests below that change the list reply with `409 changed` and change nothing. Load the list again then.

### GET /api/channellist/\<id\>

All data of a channel. The values are strings and correspond to the fields of a line in VDR's `channels.conf`, see `man 5 vdr`. (0.21.0)

```json
{"id":"S19.2E-1-1019-10301","name":"Das Erste HD","shortName":"","provider":"ARD","frequency":"11494","parameters":"HC23M5O35S1","source":"S19.2E","symbolRate":"22000","video":"5101=27","audio":"5102=deu@3,5103=mis@3;5106=deu@106","teletext":"5104","ca":"0","sid":"10301","nid":"1","tid":"1019","rid":"0"}
```

### POST /api/channellist

Adds a channel or a separator. (0.21.0)

| Parameter | Description |
|---|---|
| `before` | Optional. ID of the entry before which it is inserted, otherwise it is added at the end |
| `group` | `1` for a separator |
| `name` | Name. Optional for a separator with a `number` |
| `number` | Optional, only for a separator: count the channels below from this number |
| `shortName`, `provider`, `frequency`, `parameters`, `source`, `symbolRate`, `video`, `audio`, `teletext`, `ca`, `sid`, `nid`, `tid`, `rid` | Only for a channel, same fields as above. `source`, `sid` and `frequency` are required. |

Reply: `{"id":"…"}` with the ID of the new entry.

```sh
curl -X POST 'http://vdr:3080/api/channellist?group=1&name=News&before=S19.2E-1-1019-10301'
```

`400 bad_channel` has the name of the wrong field in its `message`: `<field>: invalid value`, `<field>: missing` or `source: not in sources.conf`. `409 duplicate_channel` means that there already is a channel with the same source, NID, TID, SID and RID.

### POST /api/channellist/\<id\>

Changes a channel or a separator. The parameters are the same as above except for `before` and `group`; what isn't given remains as it is. Reply: `{"id":"…"}`, the ID may be a new one. Timers keep their channel. (0.21.0)

Depending on its setup ("DVB/Update channels"), VDR updates names, PIDs and other data from what the channel sends.

### POST /api/channellist/move

Moves entries. The request body has their IDs, separated by commas. They keep the order they have in the list. (0.21.0)

| Parameter | Description |
|---|---|
| `before` | Optional. ID of the entry before which they are put, otherwise they are put at the end. It must not be one of the moved entries. |

```sh
curl -X POST --data 'S19.2E-1-1019-10301,S19.2E-1-1011-11110' 'http://vdr:3080/api/channellist/move?before=S19.2E-1-1010-11150'
```

### POST /api/channellist/delete

Deletes entries. The request body has their IDs, separated by commas. Either all of them are deleted or none. If a separator is deleted, the channels below it remain. (0.21.0)

Errors: `409 channel_used` if a timer uses one of the channels, `message` is the name of this channel then. `409 last_channel` if no channel would be left.

### GET /api/channels.conf

The channel list as a file in VDR's format, in UTF-8. (0.21.0)

### POST /api/channels.conf

Imports a file in VDR's format, which is the request body. UTF-8 and ISO-8859-1 are accepted. (0.21.0)

| Parameter | Description |
|---|---|
| `test` | `1`: only check the file and count, change nothing |
| `add` | `1`: only add channels that are missing at the end, together with their separators. Otherwise the file replaces the list. |

```sh
curl -X POST --data-binary @channels.conf 'http://vdr:3080/api/channels.conf?test=1'
```

```json
{"channels":812,"added":14,"removed":3,"kept":1,"duplicates":0}
```

| Field | Description |
|---|---|
| `channels` | Channels in the file |
| `added` | Channels that weren't in the list |
| `removed` | Channels that aren't in the file and are deleted |
| `kept` | Channels that aren't in the file but are used by timers. They are put at the end of the list. |
| `duplicates` | Channels that occur more than once in the file, only the first one counts |

Before the list is changed, it is saved as `channels.conf.vdrpilot` next to VDR's `channels.conf`. The next import overwrites this file.

## Programme guide

The lists of all channels are in no particular order and only contain channels that have a programme. Match them with `/api/channels` by the channel ID; they may contain channels that aren't in that list.

### GET /api/epg/now

The present programme of every channel, as signalled by the broadcaster.

| Parameter | Description |
|---|---|
| `text` | Optional. Include the first bytes of each description, up to 1000. Characters are not cut in half. Default: 0, no descriptions. (0.10.0) |

```sh
curl 'http://vdr:3080/api/epg/now?text=300'
```

```json
{"events":[
{"channel":"S19.2E-1-1019-10301","event":{"id":4711,"start":1798226100,"duration":5400,"title":"Wild Mountains","shortText":"Episode 3","description":"High above the valleys the day begins in thick fog. …"}}
]}
```

`channel` is the channel ID, `event` an [Event](#event).

### GET /api/epg/at/\<time\>

The programme of every channel at the given time. Reply and parameter `text` as for `/api/epg/now`.

```sh
curl http://vdr:3080/api/epg/at/1798226100
```

Errors: `400 bad_time`

### GET /api/epg/\<channel\>

The present and all upcoming programmes of one channel, with their complete descriptions.

```json
{"events":[
{"id":4711,"start":1798226100,"duration":5400,"title":"Wild Mountains","shortText":"Episode 3","description":"…"},
{"id":4712,"start":1798231500,"duration":2700,"title":"News"}
]}
```

Here the list consists of [Events](#event) directly, without `channel`. It is empty if there is no programme for this channel.

Errors: `404 unknown_channel`

### GET /api/epg/repeats/\<channel\>/\<event\>

All other present and upcoming programmes with the same title, on any channel. Upper and lower case doesn't matter for ASCII letters. `<event>` is the `id` of an event of this channel.

The reply looks like that of `/api/epg/now`, sorted by start time, with at most 100 programmes and the first 1000 bytes of each description.

Errors: `404 unknown_channel`, `404 unknown_event`

### GET /api/search

All present and upcoming programmes, on any channel, whose title or short text contains the given words. (0.17.0)

| Parameter | Description |
|---|---|
| `q` | Required. One or more words, separated by spaces (`%20`). All of them must occur, in any order and also as part of a word. Upper and lower case and accents don't matter: `muller` finds "Müller". |
| `descriptions` | Optional. `1` also searches the descriptions. |

```sh
curl 'http://vdr:3080/api/search?q=wild%20mountains&descriptions=1'
```

The reply looks like that of `/api/epg/now`, sorted by start time, with at most 200 programmes and the first 1000 bytes of each description. If there are more, it also contains `"more":true`. Unlike the other lists, it only contains channels that are in VDR's channel list. It is empty if nothing has been found.

Errors: `400 bad_text`

## Teletext

### GET /api/teletext/\<channel\>/\<page\>

A teletext page, 100 to 899, decoded into characters and colours. (0.22.0)

The first request for a channel starts its reception, which needs a tuner unless one already receives the same transponder. The tuner is used with the priority from the plugin's setup, like for a stream. (0.22.1) All pages that come in are kept, so later requests are mostly answered at once. If the page hasn't been received yet, the reply takes up to 8 s and then has `missing`; just ask again. Stations repeat all their pages about every 30 s.

Ask again about every 5 s while a page is displayed: pages change, subpages follow each other, and reception ends 30 s after the last request.

| Parameter | Description |
|---|---|
| `subpage` | Number of the subpage, one of `subpages`. Without it, the one received last is returned, so the reply rotates like on a TV set. |
| `client` | Any constant ID of the device. When it asks for another channel, the previous one is released at once, also if it starts a stream of another channel. Without it, the IP address counts. |

```json
{"channel":"S19.2E-1-1019-10301","name":"Das Erste HD","page":112,"pages":412,"complete":true,
"previous":111,"next":113,"subpage":2,"subpages":[1,2,3],"received":1798300800,"links":[100,113,200,0],
"rows":[{"text":" 112  …","fg":"7777…","bg":"0000…","style":"0000…"}, …],
"jumps":[{"row":7,"column":35,"page":170}]}
```

| Field | Type | Description |
|---|---|---|
| `channel`, `name` | string | The channel |
| `page` | number | Page |
| `pages` | number | Pages received so far |
| `complete` | `true`, optional | Probably all pages have been received. A `missing` page doesn't exist then. |
| `previous`, `next` | number, optional | Neighbouring pages among those received, the first one follows the last |
| `missing` | `true`, optional | The page hasn't been received. The fields below are missing then. |
| `subpage`, `subpages` | number, array, optional | This subpage and all received ones. Missing if the page has none. |
| `received` | number | When the page was received |
| `links` | array, optional | Pages of the red, green, yellow and blue (cyan) key, 0 for none |
| `rows` | array | 25 rows, see below. The first one is the header. |
| `jumps` | array | Page numbers found in the text, with row and column (from 0) of their first digit |

Each row has 40 characters, and each of these strings has one digit per character:

| Field | Description |
|---|---|
| `text` | The characters. Block graphics are characters from U+E000 to U+E07F: the lower 6 bits are the parts of a block with 2 columns and 3 lines (1 top left, 2 top right, 4 middle left, 8 middle right, 16 bottom left, 32 bottom right), 64 means that there are gaps between the parts. |
| `fg`, `bg` | Colours of the character and its background: 0 black, 1 red, 2 green, 3 yellow, 4 blue, 5 magenta, 6 cyan, 7 white |
| `style` | Optional. Sum of 1 (flashing), 2 (hidden until the user wants to see it) and 4 (double height, reaches into the next row, which is blank there) |

Errors: `400 bad_page`, `404 unknown_channel`, `404 no_teletext`, `503 no_tuner`, `503 shutdown`, `504 no_signal`

## Timers

### GET /api/timers

All local timers as a list of [Timers](#timer). Timers of other VDRs (peering) are left out.

```json
{"timers":[
{"id":3,"channel":"S19.2E-1-1019-10301","title":"Wild Mountains","active":true,"start":1798225980,"stop":1798232100},
{"id":5,"channel":"S19.2E-1-1011-11110","title":"News","active":true,"repeating":true,"days":31,"nextStart":1798484400,"nextStop":1798485300}
]}
```

### POST /api/timers

Creates a single timer with priority 50 and lifetime 99.

| Parameter | Description |
|---|---|
| `channel` | Required. Number or ID |
| `start` | Required. Start time |
| `stop` | Required. End time, less than 24 hours after `start` |
| `title` | Required. File name of the recording. `~` separates folders; a colon is replaced. |

Start and end are cut to whole minutes. Any lead and lag time must be included by the client. If the same timer already exists it is switched on and its ID is returned, so the request can safely be repeated.

```sh
curl -X POST 'http://vdr:3080/api/timers?channel=1&start=1798225980&stop=1798232100&title=Wild%20Mountains'
```

```json
{"id":3}
```

Errors: `400 bad_timer`, `404 unknown_channel`

### POST /api/timers/\<id\>

Changes a timer (0.11.0). Only what is given is changed, everything else stays as it is, including priority and lifetime. The channel can't be changed.

| Parameter | Description |
|---|---|
| `start` | Optional, the **current** start time, see [IDs](#ids-of-timers-and-recordings). Leave it out for repeating timers. |
| `newStop` | Optional. New end time |
| `newStart` | Optional. New start time, only together with `newStop` |
| `title` | Optional. New file name, `~` separates folders |
| `days` | Optional. Weekdays from 1 to 127, only for repeating timers |
| `active` | Optional. `1` switches the timer on, `0` off |

For repeating timers only the time of day of `newStart` and `newStop` counts. The new times are used as given, so VPS is switched off for this timer.

While the timer is recording only `newStop` can be changed. Values that are the same as before may be sent for `newStart` and `active`, but not `title` and `days`.

```sh
curl -X POST 'http://vdr:3080/api/timers/3?start=1798225980&newStart=1798225980&newStop=1798233000'
```

Errors: `400 bad_timer`, `404 unknown_timer`, `409 changed`, `409 timer_recording`, `409 timer_automatic`

### DELETE /api/timers/\<id\>

Deletes a timer. If it is recording, the recording is stopped and what has been recorded so far is kept.

| Parameter | Description |
|---|---|
| `start` | Optional, see [IDs](#ids-of-timers-and-recordings). For repeating timers, which have no `start` in the list, leave it out. |

Errors: `404 unknown_timer`, `409 changed`

## Recordings

### GET /api/recordings

All recordings as a list of [Recordings](#recording).

```json
{"recordings":[
{"id":12,"name":"Documentaries~Under the Northern Lights","start":1798139700,"duration":5400,"new":true,"width":3840,"height":2160,"dolby":true}
],"scanning":true,"disk":{"total":7999376588800,"free":2199023255552}}
```

`scanning` is `true` as long as the picture size and sound format of some recordings are still being determined in the background. Load the list again later to get them. The field is missing once all are known.

`disk` tells the disk space for recordings in bytes, `total` and `free`. As in VDR's own menu, deleted recordings that VDR hasn't removed yet count as free. The field is missing if the space can't be determined. (0.14.0)

### GET /api/recordings/\<id\>

One [Recording](#recording) with these additional fields:

| Field | Type | Description |
|---|---|---|
| `channelName` | string, optional | Name of the channel |
| `title` | string, optional | Title from the programme guide |
| `shortText` | string, optional | Subtitle |
| `description` | string, optional | Complete description |
| `size` | number, optional | Size of all files of the recording in bytes, accurate to 1 MB. Missing if unknown. (0.27.1) |

Errors: `404 unknown_recording`

### DELETE /api/recordings/\<id\>

Deletes a recording, as in VDR's own menu.

| Parameter | Description |
|---|---|
| `start` | Optional, see [IDs](#ids-of-timers-and-recordings) |

```sh
curl -X DELETE 'http://vdr:3080/api/recordings/12?start=1798139700'
```

Errors: `404 unknown_recording`, `409 changed`, `409 in_use_timer`, `409 in_use_replay`, `409 in_use_export` (0.26.0), `409 in_use`, `500 cant_delete`

### POST /api/recordings/\<id\>/play

Replays a recording on the TV set. To watch it on the client, see [`/recording/<id>/index.m3u8`](#get-recordingidindexm3u8).

| Parameter | Description |
|---|---|
| `from` | Optional. `begin` starts at the beginning and deletes the saved position. Otherwise VDR continues where it was stopped. |
| `start` | Optional, see [IDs](#ids-of-timers-and-recordings) |

Errors: `404 unknown_recording`, `409 changed`

### POST /api/recordings/\<id\>/export

(0.26.0) Finds the commercials and writes everything else to an MKV file, or to the image of a DVD, in the directory given with the plugin's option `--export`. The recording itself isn't changed. This takes a long time, so the request only adds it to a queue, which is processed in the background with the lowest priority, one recording at a time. See "Exporting recordings" in the [README](README) for the format and how commercials are found.

| Parameter | Description |
|---|---|
| `codec` | Optional, since 0.28.0. `h264` (default) or `h265`, which keeps the resolution and colors of UHD. Older versions ignore it. |
| `cut` | Optional. `0` keeps the whole recording: commercials aren't searched for, and editing marks don't count. |
| `encoder` | Optional, since 0.29.0. `software` (default) or `hardware`. See `encoders` in the [list of exports](#get-apiexports) for what works. Older versions ignore it. |
| `format` | Optional, since 0.37.0. `mkv` (default) or `dvd` for an ISO image of a DVD-Video with at most 4.7 GB. `codec`, `encoder` and `quality` have no effect on a DVD. See `formats` in the [list of exports](#get-apiexports) for what works. Older versions ignore it and create an MKV file. |
| `quality` | Optional, since 0.27.0. `low`, `medium` (default) or `high`, see the README. Older versions ignore it and create larger files. |
| `start` | Optional, see [IDs](#ids-of-timers-and-recordings) |

The reply is an [export](#get-apiexports). If this recording is already being exported or waiting, it is the existing one.

Errors: `400 bad_quality`, `400 bad_codec`, `400 bad_encoder`, `400 bad_format` (0.37.0), `404 unknown_recording`, `409 changed`, `409 in_use_timer`, `409 in_use`, `500 cant_write`, `501 no_export_directory`, `501 no_encoder`, `501 no_dvd` (0.37.0, `dvdauthor` or `genisoimage` is missing), `501 old_format`, `503 too_many_exports`, `503 shutdown`

### GET /api/exports

(0.26.0) The exports since VDR was started, in the order in which they are processed.

```json
{"available":true,"encoders":{"software":["h264","h265"],"hardware":["h264"]},"formats":["mkv","dvd"],"exports":[
 {"id":3,"recording":12,"start":1798139700,"title":"Tatort","format":"mkv","state":"converting","progress":0.412,"remaining":1260,"method":"logo","commercials":3,"duration":5310,"removed":1290}
]}
```

`available` is `false` if the plugin has been started without `--export`.

`encoders` (since 0.29.0, missing if `available` is `false`) lists the codecs that work with each encoder. All of them have been tested with a few pictures, so clients should only offer these. The first request after VDR's start may take a few seconds, because the encoders are still being tested.

`formats` (since 0.37.0, missing if `available` is `false`) lists the possible values of `format`. Without it, only `mkv` is possible.

| Field | Type | Meaning |
|---|---|---|
| `id` | number | Number of the export |
| `recording`, `start` | number | ID and start time of the recording |
| `title` | string | Title of the recording |
| `format` | string | `mkv` or `dvd` (0.37.0) |
| `state` | string | `waiting`, `searching` (for commercials), `converting`, `done` or `failed` |
| `progress` | number | 0 to 1, only while `searching` or `converting`, for each of them separately |
| `remaining` | number, optional | Estimated seconds until the file is complete, only while `converting` |
| `method` | string | How the commercials were found, only in the states `converting` and `done`: `marks` (VDR's editing marks), `logo` (the channel's logo), `none` (nothing was found) or `whole` (requested with `cut=0`, then in every state; since 0.26.2) |
| `commercials` | number | Number of breaks that are left out, with `method` |
| `duration`, `removed` | number | Length of the result and of everything that is left out, in seconds, with `method` |
| `file`, `size` | string, number | Path on the server and bytes, only if `done` |
| `error`, `message` | string | Reason in English, only if `failed` |

### DELETE /api/exports/\<export\>

(0.26.0) Cancels an export, or removes a finished one from the list. A complete file is kept, an incomplete one is deleted.

Errors: `404 unknown_export`

## Remote control

### POST /api/key/\<key\>

Presses a key, like the SVDRP command `HITK`. Upper and lower case doesn't matter.

| Group | Keys |
|---|---|
| Navigation | `Up` `Down` `Left` `Right` `Ok` `Back` `Menu` `Info` |
| Colours | `Red` `Green` `Yellow` `Blue` |
| Digits | `0` … `9` |
| Replay | `Play` `Pause` `Play%2FPause` `Stop` `Record` `FastFwd` `FastRew` `Next` `Prev` |
| Channel and sound | `Channel+` `Channel-` `PrevChannel` `Volume+` `Volume-` `Mute` `Audio` `Subtitles` |
| Menus | `Schedule` `Channels` `Timers` `Recordings` `Setup` `Commands` |
| Other | `Power` `User0` … `User9` |

The slash in `Play/Pause` must be encoded as `%2F`. Some reverse proxies reject this (apache2: `AllowEncodedSlashes`), use `Play` and `Pause` there.

```sh
curl -X POST http://vdr:3080/api/key/Menu
```

The reply comes as soon as VDR has accepted the key, not when it has been handled.

Errors: `404 unknown_key`, `503 keys_disabled`, `503 too_many_keys`

### POST /api/channel/\<channel\>

Switches the TV set to a channel. Returns the [Channel](#channel).

Errors: `404 unknown_channel`, `503 cant_switch`

## Streaming

Streams are HLS (HTTP Live Streaming) with H.264 video in up to five quality levels and AAC stereo sound, one rendition per audio track (at most six). Segments are MPEG-TS. UHD is reduced to at most 1080 lines. HDR (HLG and PQ) and the colours of BT.2020 are converted for normal screens (BT.709), so a stream is never HDR. (0.16.0)

### Clients

`/live`, `/recording/<id>/index.m3u8` and `/stop` accept `?client=<ID>`, any constant string that identifies the device. Without it the IP address is used. This matters behind a reverse proxy, where all clients have the same address.

- A client has one stream at a time. If it starts another one, the previous one ends and its tuner is released.
- Clients that watch the same live channel share a stream, including tuner and encoder. Every client gets a stream of its own for a recording.
- The number of simultaneous streams is limited (setup option, default 2).

### GET /live/\<channel\>/index.m3u8

Starts live TV and returns the master playlist (`application/vnd.apple.mpegurl`). The reply only comes when the stream can be played, which usually takes a few seconds and up to 40 s for encrypted channels. Set the client's timeout accordingly.

| Parameter | Description |
|---|---|
| `client` | Optional, see [Clients](#clients) |

The playlist refers to addresses below `../../s/<stream>/`. Live TV can be rewound for the time set in the plugin's setup (default 60 s). A stream that is no longer requested ends after 20 s.

```swift
let url = URL(string: "http://vdr:3080/live/S19.2E-1-1019-10301/index.m3u8?client=my-device")!
let player = AVPlayer(url: url)
player.play()
```

Errors: `404 unknown_channel`, `501 no_encoder`, `503 no_tuner`, `503 too_many_streams`, `503 shutdown`, `504 no_signal`

### GET /recording/\<id\>/index.m3u8

Streams a recording in its full length, with seeking to any position. No tuner is needed. If the recording is still running, everything recorded before the request can be watched.

| Parameter | Description |
|---|---|
| `client` | Optional, see [Clients](#clients) |
| `start` | Optional, see [IDs](#ids-of-timers-and-recordings) |

Transcoding stops after 60 s without a request and continues by itself with the next one. The stream ends after four hours without a request. VDR's saved position is neither used nor changed.

Errors: `404 unknown_recording`, `409 changed`, `500 unreadable`, `501 old_format`, `501 no_encoder`, `503 too_many_streams`, `503 shutdown`, `504 unplayable`

### GET /s/\<stream\>/…

The parts of a running stream. `<stream>` is a random ID of 128 bits that is only valid while the stream exists.

| Address | Reply |
|---|---|
| `/s/<stream>/index.m3u8` | Master playlist (0.8.0) |
| `/s/<stream>/<rendition>.m3u8` | Playlist of a quality level or an audio track |
| `/s/<stream>/<rendition>/<n>.ts` | Segment (`video/mp2t`) |

Only take these addresses from the playlists, their names may change. The first one is meant for devices that can't log in to a reverse proxy, such as an Apple TV with AirPlay: load `/live/…` or `/recording/…` with the login, read `<stream>` from the playlist and pass on `/s/<stream>/index.m3u8`. See "AirPlay" in the README.

Errors: `404 session_ended` (start the stream again), `404 not_found`

### GET /stop

Ends this client's stream at once and releases the tuner, unless another client is watching it as well. Replies with `{}` even if there was no stream.

| Parameter | Description |
|---|---|
| `client` | Optional, the same as when starting the stream |

## Pictures

All pictures are JPEG (`image/jpeg`) with at most 1920×1080 pixels. Common parameters:

| Parameter | Description |
|---|---|
| `width`, `height` | Optional. Size in pixels |
| `quality` | Optional. 1 to 100, default 80 |

HDR is converted for normal screens here as well. (0.16.0) If only one of `width` and `height` is given, the other one follows from the aspect ratio. If both are given, black bars are added where necessary. Without either the original size is used, up to the maximum.

### GET /grab.jpg

The current picture. Without `channel` it is taken from the output device, including menus and replay, like with the SVDRP command `GRAB`. The output device only scales it if both `width` and `height` are given, and then uses exactly this size without black bars.

If there is no output device, or if a channel is given, the plugin receives the channel itself. The picture may then be about two seconds old. The tuner is used with a very low priority and released 20 s after the last request. The first picture may take up to 8 s, or 20 s for encrypted channels.

| Parameter | Description |
|---|---|
| `width`, `height`, `quality` | See above |
| `channel` | Optional. Number or ID. Default: the channel VDR is tuned to |

```sh
curl -o tv.jpg 'http://vdr:3080/grab.jpg?width=1280&height=720'
```

Errors: `404 no_channel`, `404 unknown_channel`, `501 no_encoder`, `503 no_tuner`, `503 no_picture`, `503 no_decoder`, `504 no_signal`

### GET /logo/\<name\>.png

The logo of a channel as a PNG image. Don't build this address yourself, take it from the field `logo` of the [channel](#channel): it is already URL-encoded and contains the version of the file as `?v=`. As it changes along with the file, the reply can be cached for a year.

The images are delivered as they are in the directory given with `--logos`. They often have wide transparent borders, and some are entirely black or white.

Error: `404`

### GET /recording/\<id\>/picture.jpg

A random picture from the middle part of a recording, avoiding commercials and black pictures. Every request without `position` returns another one, so keep it if it is to stay the same.

To avoid commercials, the plugin looks for the channel's logo, which isn't shown during them: an outline in one of the corners that is at the same place in most of up to 28 pictures from the whole recording. The returned picture shows this logo, and so does the one six seconds later, if possible, so that a clip from there doesn't run into the commercials. This usually takes a second or two, at most about five. Without a logo any picture may be returned. (0.15.0)

The reply has a header `X-Position` with the position of the picture in milliseconds from the beginning of the recording. (0.13.0)

| Parameter | Description |
|---|---|
| `width`, `height`, `quality` | See above |
| `position` | Optional. Milliseconds from the beginning. Returns the key frame at or before this position. With the value of `X-Position` it is the same picture again. (0.13.0) |
| `start` | Optional, see [IDs](#ids-of-timers-and-recordings) |

Errors: `404 unknown_recording`, `404 no_picture` (e.g. radio), `409 changed`, `501 old_format`, `501 no_encoder`

### GET /recording/\<id\>/clip.mp4

A few seconds of a recording as an MP4 file with H.264 video and without sound, for instance as a moving preview. It always has the format 16:9, with black bars if necessary, and 24, 25 or 30 pictures per second. With 960 pixels it needs about 130 KB per second.

The clip is created for every request, one at a time, which takes from a fraction of a second to several seconds. So keep it. It may be shorter than requested at the end of the recording, where the recording was cut, or if the server needs more than 20 s for it.

| Parameter | Description |
|---|---|
| `position` | Milliseconds from the beginning, default 0. The clip starts with the key frame at or before this position, so with the value of `X-Position` it starts with that picture. |
| `seconds` | 1 to 10, default 5 |
| `width` | 160 to 1280, default 640 |
| `start` | Optional, see [IDs](#ids-of-timers-and-recordings) |

```sh
curl -o clip.mp4 'http://vdr:3080/recording/1/clip.mp4?position=1800000&width=960'
```

Errors: `404 unknown_recording`, `404 no_picture` (e.g. radio), `409 changed`, `501 old_format`, `501 no_encoder`

## Server status

### GET /status

Shows which encoder is used and what is being streamed. Meant for diagnosis; `sessions` is empty if nothing is running. The first request after VDR's start may take a few seconds, because the encoders are still being tested. The same is returned by `svdrpsend PLUG vdrpilot STAT`.

```json
{"usable":true,"ffmpeg":"6.1.1","videoEncoder":"h264_vaapi","audioEncoder":"aac","gpuFilters":true,"tried":["…"],"missingDecoders":[],"missingFilters":[],"sessions":[{"channel":"S19.2E-1-1019-10301","name":"Das Erste HD","ready":true,"idleSeconds":1,"bufferPercent":0,"droppedPackets":0,"variants":[{"width":1280,"height":720,"fps":50.000,"kbps":3500}],"audio":["Deutsch","Deutsch (Dolby)"]}]}
```

| Field | Type | Description |
|---|---|---|
| `usable` | boolean | Streaming is possible |
| `ffmpeg` | string | Version of FFmpeg |
| `videoEncoder`, `audioEncoder` | string | Encoders in use |
| `gpuFilters` | boolean | Deinterlacing and scaling are done by the graphics hardware |
| `tried` | list of strings | Result for each encoder that has been tested, with the reason if it doesn't work |
| `missingDecoders`, `missingFilters` | list of strings | Parts that this FFmpeg lacks |
| `sessions` | list | Running streams |

Fields of a stream:

| Field | Type | Description |
|---|---|---|
| `channel` | string | Channel ID, for live TV |
| `recording` | `true` | Instead of `channel`, for a recording |
| `name` | string | Name of the channel or recording |
| `ready` | boolean | The stream can be played |
| `idleSeconds` | number | Time since the last request |
| `bufferPercent` | number | Fill level of the receive buffer. If it keeps growing, the server is too slow. |
| `droppedPackets` | number | Packets lost because the buffer was full |
| `variants` | list | Quality levels with `width`, `height`, `fps` and `kbps` |
| `audio` | list of strings | Names of the audio tracks |

Unlike under `/api`, all fields are always present here, including those that are `false`.

## Errors

Errors have a status other than 200 and this body:

```json
{"error":"unknown_channel","message":"there is no such channel"}
```

`error` is constant and meant for programs. `message` is an English explanation that may change.

### All addresses

| Status | `error` | Meaning |
|---|---|---|
| 403 | `access_denied` | The IP address isn't allowed |
| 403 | `web_page` | The request has an `Origin` header and doesn't come from a page delivered by the plugin |
| 403 | `unknown_host` | The host name isn't known, see `--host` in the README |
| 404 | `not_found` | There is nothing at this address, or not with this method. Also returned by older versions of the plugin for newer addresses. |
| 405 | `method` | Method not supported |
| 413 | `bad_body` | The request body is too large, incomplete or has no length |

### By address

| Status | `error` | Meaning |
|---|---|---|
| 400 | `bad_channel` | A field of the channel is missing or invalid, see `message` |
| 400 | `bad_group` | The name or number of the separator is missing or invalid |
| 400 | `bad_position` | `before` is one of the moved entries |
| 400 | `bad_line` | The file has a line that isn't a channel, `message` has its number |
| 400 | `no_channels` | There are no channels in the file |
| 400 | `bad_text` | There is nothing to search for |
| 400 | `bad_time` | The time is missing or invalid |
| 400 | `bad_timer` | A parameter is missing or invalid, or VDR rejects the timer |
| 400 | `bad_page` | The teletext page isn't a number from 100 to 899 or the subpage is invalid |
| 404 | `unknown_channel` | No such channel |
| 404 | `no_teletext` | The channel has no teletext |
| 404 | `unknown_event` | No such programme on this channel |
| 404 | `unknown_timer` | No such timer |
| 404 | `unknown_recording` | No such recording |
| 404 | `unknown_export` | No such export |
| 404 | `unknown_key` | No such key |
| 404 | `no_channel` | VDR isn't tuned to a channel |
| 404 | `no_picture` | No picture could be read from the recording |
| 404 | `session_ended` | The stream no longer exists, start it again |
| 409 | `changed` | `start` doesn't match or an entry of the channel list doesn't exist any more, load the list again |
| 409 | `duplicate_channel` | There already is a channel with these data |
| 409 | `channel_used` | A timer uses the channel, `message` is its name |
| 409 | `last_channel` | VDR needs at least one channel |
| 409 | `timer_recording` | The timer is recording, only its end can be changed |
| 409 | `timer_automatic` | VDR created this timer from a pattern and adjusts its times itself |
| 409 | `in_use_timer` | The recording is still running |
| 409 | `in_use_replay` | The recording is being replayed on the TV set |
| 409 | `in_use_export` | The recording is being exported |
| 409 | `in_use` | The recording is being edited, copied or moved |
| 500 | `no_backup` | The backup before the import can't be written, nothing has been changed |
| 500 | `cant_delete` | VDR can't delete the recording |
| 500 | `cant_write` | VDR can't write to the directory for exports |
| 500 | `unreadable` | The recording's index can't be read |
| 501 | `no_encoder` | No usable encoder, see `/status`. For exports: the requested encoder doesn't work, `message` tells why |
| 501 | `no_export_directory` | The plugin has been started without `--export` |
| 501 | `old_format` | Recordings made by VDR versions before 1.7 can't be streamed or exported |
| 503 | `too_many_exports` | 50 recordings are already waiting |
| 503 | `cant_switch` | VDR can't switch to this channel |
| 503 | `keys_disabled` | VDR doesn't accept keys at the moment |
| 503 | `too_many_keys` | VDR hasn't handled the previous keys yet |
| 503 | `no_tuner` | No tuner is available |
| 503 | `no_picture` | The channel is a radio station |
| 503 | `no_decoder` | FFmpeg can't decode this channel |
| 503 | `too_many_streams` | The limit of simultaneous streams has been reached |
| 503 | `shutdown` | VDR is shutting down |
| 504 | `no_signal` | Nothing was received in time, or the channel can't be decrypted |
| 504 | `unplayable` | The recording couldn't be started in time |

A reverse proxy may reply with errors of its own, which don't have this format.

## Notes for developers

### Compatibility

- Ignore fields you don't know, new ones may be added at any time.
- Check `plugin` in `/api/info` before using an address or parameter from a later version. Unknown parameters are ignored.

### Use from a web page

The plugin sends no CORS headers and rejects all requests with an `Origin` header, unless they come from a page it has delivered itself. (0.18.0)

The web app is installed with the plugin (0.19.0). The option `--web=<directory>` replaces it by the files in another directory, `--web=off` switches it off. `/` is `index.html`, all other addresses that aren't used by the interface are files. Hidden files and unknown file types are left out. A page counts as its own if the host in `Origin` is the same as in `Host` or `X-Forwarded-Host` and is an IP address, a local name or a name allowed with `--host`. Pages are sent with a `Content-Security-Policy` that only allows scripts and styles from the same host, and with an `ETag`.

Alternatively, a web server delivers the pages and passes on the requests to the plugin without the `Origin` header. Such a server must check by itself that requests come from its own pages. Otherwise any web page could control VDR through it.

### Connections

At most 64 connections are open at the same time. An idle one is closed after 20 s, or earlier if there are too many. The request line and all headers together may have at most 8 KB.

### Trying it without VDR

`make pilot-test` builds a program that serves `/live`, `/recording` and `/status` from files, see "Test without VDR" in the README.
