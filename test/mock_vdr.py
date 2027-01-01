#!/usr/bin/env python3
"""Imitates the VDR plugin vdrpilot with sample data, to try the web app without a VDR.

    python3 tests/mock_vdr.py --port 3999
    python3 server.py --vdr http://127.0.0.1:3999

With --old it behaves like version 0.8 of the plugin.

Streams need a directory with one second long MPEG-TS segments named v-000001.ts and
so on (--media). Like the plugin it rejects requests that contain an "Origin" header.
"""

import argparse
import base64
import json
import math
import mimetypes
import re
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import quote, unquote, urlsplit

NAMES = ["Das Erste HD", "ZDF HD", "WDR HD Köln", "arte HD", "3sat HD", "KiKA HD", "Bayern 1", "ONE HD", "tagesschau24 HD",
         "phoenix HD", "NDR FS HH HD", "SWR BW HD", "Kein EPG TV", "Verschlüsselt TV"]
TITLES = ["Tagesschau", "heute-journal <b>&amp;", "Lokalzeit aus Köln", "Mit offenen Karten ♥", "Kulturzeit",
          "Die Sendung mit der Maus und noch ein sehr langer Titel, der niemals in drei Zeilen passen wird",
          "Bayern 1 am Abend", "Sturm der Liebe", "tagesschau24", "phoenix vor ort", "Hamburg Journal", "Landesschau"]
# 1 x 1 pixel, grey
JPEG = base64.b64decode("/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgICAgMCAgIDAwMDBAYEBAQEBAgGBgUGCQgKCgkICQkKDA8MCgsOCwkJDRENDg8QEBEQCgwSExIQEw"
                        "8QEBD/yQALCAABAAEBAREA/8wABgAQEAX/2gAIAQEAAD8A0s8g/9k=")


WEB = Path(__file__).resolve().parent.parent / "web"
TYPES = {".js": "text/javascript", ".webmanifest": "application/manifest+json"}


FIELDS = ("frequency", "parameters", "source", "symbolRate", "video", "audio", "teletext", "ca", "sid", "nid", "tid", "rid")


def entry(text):
    """A line of channels.conf."""
    if text.startswith(":"):
        number, name = re.fullmatch(r":(?:@(\d+))?\s*(.*)", text).groups()
        return {"group": True, "name": name.replace("|", ":"), **({"number": int(number)} if number else {})}
    names, *fields = text.split(":")
    if len(fields) != len(FIELDS):
        raise ValueError
    names, _, provider = names.replace("|", ":").partition(";")
    name, _, short = names.rpartition(",") if "," in names else (names, "", "")
    item = {"name": name, "shortName": short, "provider": provider, **dict(zip(FIELDS, fields))}
    return {"id": "-".join(item[f] for f in ("source", "nid", "tid", "sid")), **item}


def line(item):
    if item.get("group"):
        return (f":@{item['number']} " if item.get("number") else ":") + item["name"].replace(":", "|")
    short = f",{item['shortName']}" if item["shortName"] or "," in item["name"] else ""
    provider = f";{item['provider']}" if item["provider"] else ""
    return ":".join([(item["name"] + short + provider).replace(":", "|"), *(item[f] for f in FIELDS)])


class Vdr:
    """The state of the pretended VDR."""

    def __init__(self, media=None, picture=None, login=None, clip=None, old=False, hardware=("h264", "h265"), logos=None, dvd=True):
        now = int(time.time())
        self.media, self.login, self.old, self.logos = media, login, old, logos
        self.clip = clip.read_bytes() if clip else None
        self.picture = picture.read_bytes() if picture else JPEG
        self.lock = threading.Lock()
        self.entries = []
        for n, name in enumerate(NAMES):
            if n in (1, 5) and not old:
                self.entries.append({"group": True, "name": "Hauptsender" if n == 1 else "Dritte & mehr"})
            self.entries.append(entry(f"{name};ARD:11494:HC23M5O35S1:S19.2E:22000:{0 if name == 'Bayern 1' else 5101}:5102=deu@3:5104:0:{10301 + n}:1:1019:0"))
        self.renumber()
        self.current = self.channels[0]
        self.base = now - now % 1800
        self.timers = {} if old else {t["id"]: t for t in [
            {"id": 1, "channel": self.channels[0]["id"], "title": "Tatort", "active": True, "recording": True, "start": self.base - 600, "stop": self.base + 6000},
            {"id": 2, "channel": self.channels[1]["id"], "title": "Serien~Krimis~Der Kommissar am Meer", "active": True, "start": self.base + 90000, "stop": self.base + 97200},
            {"id": 3, "channel": self.channels[3]["id"], "title": "Reise durch Island", "start": self.base + 100800, "stop": self.base + 108000},
            {"id": 4, "channel": self.channels[0]["id"], "title": "Nachrichten", "active": True, "repeating": True, "days": 31,
             "nextStart": self.base + 180000, "nextStop": self.base + 181800},
        ]}
        evening = now - now % 86400 - 3600 * 5
        self.recordings = {r["id"]: r for r in [
            {"id": 1, "name": "Tatort~Das Wunder von Wolbeck", "start": evening, "duration": 5400, "new": True, "width": 1280, "height": 720, "dolby": True},
            {"id": 2, "name": "Dokumentationen~%Die Story im Ersten", "start": evening - 90000, "duration": 2700, "width": 3840, "height": 2160},
            {"id": 3, "name": "Tagesschau", "start": evening - 180000, "duration": 24, "errors": True, "width": 720, "height": 576},
            {"id": 4, "name": "@Äpfel und Birnen~%Folge 10", "start": evening - 40000000, "duration": 1500, "new": True, "errors": True, "width": 1920, "height": 1080},
            {"id": 5, "name": "Radionacht", "start": evening - 270000, "duration": 7200},
            {"id": 6, "name": "Filme~%Indiana Jones: Jäger des verlorenen S", "fullName": "Filme~%Indiana Jones: Jäger des verlorenen Schatzes",
             "start": evening - 300000, "duration": 8748, "width": 3840, "height": 2160, "dolby": True, "dolbyPlus": True},
            {"id": 7, "name": "Ein Titel, dessen Rest niemand mehr ken", "fullName": "Ein Titel, dessen Rest niemand mehr ken…",
             "start": evening - 310000, "duration": 3600, "width": 1280, "height": 720},
        ]}
        self.scans = 1
        self.exports, self.next_export = [], 1
        self.formats = ["mkv"] + ["dvd"] * dvd
        self.encoders = {"software": ["h264", "h265"], "hardware": list(hardware)}
        self.sessions = {}
        self.log = []

    def renumber(self):
        """Makes the list of channels from the entries, which may be groups as well."""
        self.channels, number, group = [], 1, None
        for item in self.entries:
            if item.get("group"):
                number = max(number, item.get("number", 0))
                group = item["name"] or group
            else:
                item["number"] = number
                file = f"{item['name'].lower()}.png"
                if self.logos and "/" not in file and (self.logos / file).is_file():
                    item["logo"] = f"/logo/{quote(file)}?v=1"
                number += 1
                self.channels.append({k: item[k] for k in ("number", "id", "name", "provider", "source", "logo") if k in item}
                                     | ({"radio": True} if item["video"].startswith("0") else {}) | ({"teletext": True} if item["teletext"][0] != "0" else {}) | ({"group": group} if group else {}))
        if hasattr(self, "current"):
            self.current = next((c for c in self.channels if c["id"] == self.current["id"]), self.channels[0])

    def system(self):
        """The state of a computer with two tuners, whose load goes up and down."""
        t = time.time()
        cores = [round(22 + 18 * math.sin(t / 9 + n * 1.7) + 6 * math.sin(t * 1.3 + n), 1) for n in range(8)]
        event = next((e for e in self.events(self.current) if e["start"] <= t < e["start"] + e["duration"]), None)
        gb = 10 ** 9
        return {
            "vdr": {"version": "2.6.0", "plugin": "0.24.0", "timers": 3, "recording": 1, "channels": len(self.channels),
                    "recordings": len(self.recordings), "encoder": "h264_vaapi", "ffmpeg": "4.4.2"},
            "process": {"load": round(6 + 2 * math.sin(t / 5), 1), "memory": 212 * 10 ** 6, "uptime": 266400},
            "system": {"host": "vdr", "os": "Ubuntu 22.04.5 LTS", "kernel": "Linux 5.15.0-130-generic", "cpu": "Intel(R) Core(TM) i5-10400 CPU @ 2.90GHz",
                       "load": round(sum(max(c, 0) for c in cores) / 8, 1), "cores": [max(c, 0) for c in cores], "average": [1.42, 1.18, 0.97],
                       "temperature": 47.0, "memory": {"total": 16 * gb, "free": 11 * gb}, "swap": {"total": 2 * gb, "free": 2 * gb}, "uptime": 1987200},
            "disk": {"total": 8000 * gb, "free": 2200 * gb},
            "live": {"channel": self.current, **({"event": {k: event[k] for k in ("id", "start", "duration", "title")}} if event else {}),
                     "video": {"codec": "H.264", "width": 1280, "height": 720, "hertz": 50, "aspect": "16:9", "bits": 8, "kbps": 11340},
                     "audio": [{"codec": "MPEG Audio", "name": "Deutsch", "channels": 2, "sampleRate": 48000, "kbps": 256, "current": True},
                               {"codec": "MPEG Audio", "name": "Audio 2", "channels": 2, "sampleRate": 48000, "kbps": 192},
                               {"codec": "Dolby Digital", "name": "Deutsch", "channels": 6, "sampleRate": 48000, "kbps": 448}]},
            "tuners": [
                {"number": 1, "name": "STV090x Multistandard", "type": "DVB-S2", "lock": True, "receiving": True, "strength": 78 + round(2 * math.sin(t)), "quality": 100,
                 "dBm": -48.2, "cnr": 14.6, "source": "S19.2E", "frequency": 11494000, "sourceName": "Astra 1KR/1L/1M/1N/2C", "live": True, "recordings": ["Tatort"]},
                {"number": 2, "name": "STV090x Multistandard", "type": "DVB-S2", "lock": True, "receiving": True, "strength": 71, "quality": 44,
                 "cnr": 7.1, "source": "S19.2E", "frequency": 11362000, "sourceName": "Astra 1KR/1L/1M/1N/2C", "streams": ["ZDF HD"]},
                {"number": 3, "name": "Montage Technology DS3103", "type": "DVB-S2"}],
            "streams": [{"name": "ZDF HD", "clients": 2}],
        }

    def entry_ids(self):
        """The IDs of all entries. Like in the plugin, those of groups depend on their text and position."""
        groups, ids = 0, []
        for item in self.entries:
            groups += bool(item.get("group"))
            ids.append(f"group-{groups}-{zlib.crc32(line(item).encode()):08x}" if item.get("group") else item["id"])
        return ids

    def used(self, item):
        return any(t["channel"] == item.get("id") for t in self.timers.values())

    def events(self, channel, descriptions=True):
        if channel["name"] == "Kein EPG TV":
            return []
        n = (int(channel["id"].split("-")[3]) - 10301) % 100
        result, start = [], self.base - 600 * (n % 3)
        for i in range(60):
            duration = 1800 + 900 * ((i + n) % 4)
            event = {"id": 1000 * (n + 1) + i, "start": start, "duration": duration, "title": TITLES[(n + i) % len(TITLES)]}
            if i % 2 == 0:
                event["shortText"] = f"Folge {i + 1}"
            if descriptions:
                event["description"] = "Ein rätselhafter Fall.\n" * 5
            result.append(event)
            start += duration
        return result

    def at(self, when):
        return self.found(lambda e: e["start"] <= when < e["start"] + e["duration"])

    def found(self, matches):
        return [{"channel": c["id"], "event": e} for c in self.channels for e in self.events(c) if matches(e)]


def shortened(events, text):
    """Only the beginning of the descriptions, by default nothing."""
    for event in (entry["event"] for entry in events):
        event["description"] = event.get("description", "")[:int(text or 0)]
        if not event["description"]:
            del event["description"]
    return {"events": events}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    vdr = None

    def log_message(self, *args):
        pass

    def version_string(self):
        return "vdrpilot"

    def send(self, value, status=200, kind="application/json", **more):
        data = value if isinstance(value, bytes) else (value if isinstance(value, str) else json.dumps(value)).encode()
        self.send_response(status)
        for name, text in {"Content-Type": kind, "Content-Length": str(len(data)), "Cache-Control": "no-store", **more}.items():
            self.send_header(name, text)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(data)

    def error(self, status, code, message="message"):
        self.send({"error": code, "message": message}, status)

    def do_GET(self):
        url = urlsplit(self.path)
        path = [unquote(p) for p in url.path.split("/") if p]
        # Like the plugin, which doesn't take a "+" for a space
        args = {k: unquote(v) for k, e, v in (a.partition("=") for a in url.query.split("&")) if e}
        vdr = self.vdr
        self.body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        with vdr.lock:
            vdr.log.append(f"{self.command} {self.path}")
        if self.headers.get("Origin") not in (None, f"http://{self.headers.get('Host')}"):
            return self.error(403, "web_page", "web pages must not control VDR")
        if vdr.login and self.headers.get("Authorization") != "Basic " + base64.b64encode(vdr.login.encode()).decode():
            self.send_response(401)
            self.send_header("WWW-Authenticate", 'Basic realm="VDR"')
            self.send_header("Content-Length", "0")
            return self.end_headers()
        if path == ["_log"]:
            return self.send(vdr.log)
        if path[:1] == ["api"]:
            return self.api(path[1:], args)
        if path == ["grab.jpg"]:
            return self.send(vdr.picture, kind="image/jpeg")
        if path[:1] == ["recording"] and path[2:] == ["picture.jpg"]:
            if path[1] == "5":
                return self.error(404, "no_picture")
            return self.send(vdr.picture, kind="image/jpeg", **({} if vdr.old else {"X-Position": args.get("position", "1800000")}))
        if path[:1] == ["recording"] and path[2:] == ["clip.mp4"] and not vdr.old:
            return self.send(vdr.clip, kind="video/mp4") if vdr.clip else self.error(501, "no_encoder")
        if path[:1] == ["logo"] and vdr.logos and path[1:] and "/" not in path[1] and (vdr.logos / path[1]).is_file():
            return self.send((vdr.logos / path[1]).read_bytes(), kind="image/png")
        if path == ["stop"]:
            vdr.sessions = {k: s for k, s in vdr.sessions.items() if s["client"] != args.get("client")}
            return self.send({})
        if path == ["status"]:
            return self.send({"sessions": len(vdr.sessions)})
        if len(path) == 3 and path[0] in ("live", "recording") and path[2] == "index.m3u8":
            return self.open(path, args)
        if path[:1] == ["s"]:
            return self.stream(path)
        self.file(path or ["index.html"])

    def file(self, path):
        """A file of the web app, less strict than the plugin."""
        file = WEB.joinpath(*path)
        if ".." in path or any("/" in p for p in path) or not file.is_file():
            return self.error(404, "not_found")
        self.send(file.read_bytes(), kind=TYPES.get(file.suffix) or mimetypes.guess_type(file.name)[0] or "text/plain")

    do_HEAD = do_POST = do_DELETE = do_GET

    # MARK: /api

    def api(self, path, args):
        vdr, get, post, delete = self.vdr, self.command == "GET", self.command == "POST", self.command == "DELETE"
        channel = next((c for c in vdr.channels if path[1:2] == [c["id"]]), None)
        number = int(path[1]) if len(path) > 1 and path[1].isdigit() else 0
        if get and path == ["info"]:
            return self.send({"api": 1, "plugin": "0.8.0" if vdr.old else "0.26.2", "vdr": "2.6.0", "name": "test", "channel": vdr.current})
        if get and path == ["system"] and not vdr.old:
            return self.send(vdr.system())
        if get and path == ["channels"]:
            return self.send({"channels": vdr.channels})
        if path[:1] in (["channellist"], ["channels.conf"]) and not vdr.old:
            return self.channel_list(path, args)
        if get and path == ["epg", "now"]:
            return self.send(shortened(vdr.at(time.time()), args.get("text")))
        if get and path[:2] == ["epg", "at"]:
            return self.send(shortened(vdr.at(int(path[2])), args.get("text")))
        if get and path[:2] == ["epg", "repeats"] and not vdr.old:
            own = next((e for c in vdr.channels if c["id"] == path[2] for e in vdr.events(c) if e["id"] == int(path[3])), None)
            if not own:
                return self.error(404, "unknown_event")
            return self.send({"events": sorted(vdr.found(lambda e: e["title"] == own["title"] and e["id"] != own["id"]),
                                               key=lambda entry: entry["event"]["start"])[:100]})
        if get and path == ["search"] and not vdr.old:
            words = args.get("q", "").lower().split()
            if not words:
                return self.error(400, "bad_text")
            fields = ("title", "shortText", "description")[:3 if args.get("descriptions") == "1" else 2]
            found = sorted(vdr.found(lambda e: all(w in " ".join(e.get(f, "") for f in fields).lower() for w in words)),
                           key=lambda entry: entry["event"]["start"])
            return self.send({"events": found[:200], **({"more": True} if len(found) > 200 else {})})
        if get and path[:1] == ["epg"] and len(path) == 2:
            return self.send({"events": vdr.events(channel, True)}) if channel else self.error(404, "unknown_channel")
        if path == ["timers"] and get:
            return self.send({"timers": list(vdr.timers.values())})
        if path == ["timers"] and post:
            if args["title"] == "Sturm der Liebe":
                return self.error(400, "bad_timer", "VDR doesn't accept this timer")
            new = max(vdr.timers, default=0) + 1
            vdr.timers[new] = {"id": new, "channel": args["channel"], "title": args["title"], "active": True,
                               "start": int(args["start"]), "stop": int(args["stop"])}
            return self.send({"id": new})
        if path[:1] == ["timers"] and (delete or (post and not vdr.old)):
            if number not in vdr.timers:
                return self.error(404, "unknown_timer")
            timer = vdr.timers[number]
            if "start" in timer and str(timer["start"]) != args.get("start"):
                return self.error(409, "changed")
            if delete:
                del vdr.timers[number]
                return self.send({})
            begin, end = ("nextStart", "nextStop") if timer.get("repeating") else ("start", "stop")
            if timer.get("recording") and ("title" in args or "days" in args or args.get("active") == "0"
                                           or int(args.get("newStart", timer[begin])) != timer[begin]):
                return self.error(409, "timer_recording")
            if "newStop" in args:
                timer[begin], timer[end] = int(args.get("newStart", timer[begin])), int(args["newStop"])
            if "title" in args:
                timer["title"] = args["title"]
            if "days" in args:
                timer["days"] = int(args["days"])
            if "active" in args:
                timer["active"] = args["active"] == "1"
            return self.send({})
        if path == ["recordings"] and get:
            vdr.scans -= 1
            return self.send({"recordings": list(vdr.recordings.values()), **({"scanning": True} if vdr.scans >= 0 else {}),
                              **({} if vdr.old else {"disk": {"total": 7999376588800, "free": 2199023255552}})})
        if path[:1] == ["recordings"]:
            recording = vdr.recordings.get(number)
            if not recording:
                return self.error(404, "unknown_recording")
            if get:
                return self.send({**recording, **({} if vdr.old else {"size": 7825522688}), "channelName": "Das Erste HD", "title": "Titel", "shortText": "Kurztext",
                                  "description": "Kommissar Thiel ermittelt.\nEin Fall, der Münster in Atem hält."})
            if str(recording["start"]) != args.get("start"):
                return self.error(409, "changed")
            if post and path[2:] == ["play"]:
                return self.send({})
            if post and path[2:] == ["export"] and not vdr.old:
                if args.get("quality", "medium") not in ("low", "medium", "high"):
                    return self.error(400, "bad_quality")
                if args.get("codec", "h264") not in ("h264", "h265"):
                    return self.error(400, "bad_codec")
                if args.get("encoder", "software") not in ("software", "hardware"):
                    return self.error(400, "bad_encoder")
                if args.get("format", "mkv") not in ("mkv", "dvd"):
                    return self.error(400, "bad_format")
                if args.get("format") == "dvd" and "dvd" not in vdr.formats:
                    return self.error(501, "no_dvd", "dvdauthor and genisoimage not installed")
                if args.get("format") != "dvd" and args.get("codec", "h264") not in vdr.encoders[args.get("encoder", "software")]:
                    return self.error(501, "no_encoder")
                if number == 5:
                    return self.error(409, "in_use_timer")
                for export in vdr.exports:
                    if export["recording"] == number and self.export(export)["state"] not in ("done", "failed"):
                        return self.send(self.export(export))
                vdr.exports = [e for e in vdr.exports if e["recording"] != number]
                vdr.exports.append({"id": vdr.next_export, "recording": number, "start": recording["start"],
                                    "title": recording["name"].split("~")[-1], **({"method": "whole"} if args.get("cut") == "0" else {}),
                                    "format": args.get("format", "mkv"), "since": time.time()})
                vdr.next_export += 1
                return self.send(self.export(vdr.exports[-1]))
            if delete:
                if number == 5:
                    return self.error(409, "in_use_replay")
                del vdr.recordings[number]
                return self.send({})
        if path == ["exports"] and get and not vdr.old:
            return self.send({"available": True, "encoders": vdr.encoders, "formats": vdr.formats, "exports": [self.export(e) for e in vdr.exports]})
        if path[:1] == ["exports"] and delete and not vdr.old:
            count = len(vdr.exports)
            vdr.exports = [e for e in vdr.exports if e["id"] != number]
            return self.send({}) if len(vdr.exports) < count else self.error(404, "unknown_export")
        if path[:1] == ["key"] and post:
            return self.send({})
        if path[:1] == ["channel"] and post and channel:
            vdr.current = channel
            return self.send(channel)
        self.error(404, "not_found")

    def export(self, export):
        """Searches for 10 s and converts for 30 s. Recording 4 fails."""
        item = {k: v for k, v in export.items() if k != "since"}
        t = time.time() - export["since"]
        if t < 2:
            return {**item, "state": "waiting"}
        if t < 12:
            return {**item, "state": "searching", "progress": round((t - 2) / 10, 3)}
        if item["recording"] == 4:
            return {**item, "state": "failed", "error": "export_failed", "message": "can't write /srv/export: No space left on device"}
        item.update({"commercials": 0, "duration": 6600, "removed": 0} if item.get("method") else
                    {"method": "logo", "commercials": 3, "duration": 5310, "removed": 1290})
        if t < 42:
            return {**item, "state": "converting", "progress": round((t - 12) / 30, 3), "remaining": int(42 - t)}
        name = f"/srv/export/{item['title'].replace(' ', '.')}.German"
        if item["format"] == "dvd":
            return {**item, "state": "done", "file": f"{name}.PAL.DVDR-VDR.iso", "size": 4561234567}
        return {**item, "state": "done", "file": f"{name}.720p.HDTV.x264-VDR.mkv", "size": 3412345678}

    # MARK: List of channels

    def channel_list(self, path, args):
        vdr, get, post, delete = self.vdr, self.command == "GET", self.command == "POST", path[1:] == ["delete"]
        ids = vdr.entry_ids()
        if path == ["channels.conf"]:
            if get:
                return self.send("".join(line(item) + "\n" for item in vdr.entries), kind="text/plain; charset=utf-8",
                                 **{"Content-Disposition": 'attachment; filename="channels.conf"'})
            return self.import_channels(args)
        if get and len(path) == 1:
            keys = ("id", "group", "number", "name", "provider", "source", "logo")
            return self.send({"entries": [{**{k: item[k] for k in keys if item.get(k)}, "id": i,
                                           **({"timer": True} if vdr.used(item) else {}),
                                           **({"radio": True} if item.get("video", "1")[0] == "0" else {})}
                                          for i, item in zip(ids, vdr.entries)],
                              "sources": [{"id": "S19.2E", "name": "Astra 1KR/1L/1M/1N"}, {"id": "S13E", "name": "Hotbird"}, {"id": "C", "name": "Cable"}]})
        if get:
            item = next((item for item in vdr.entries if item.get("id") == path[1]), None)
            return self.send({k: v for k, v in item.items() if v and k != "number"}) if item else self.error(404, "unknown_channel")
        wanted = self.body.decode().split(",") if path[1:] in (["move"], ["delete"]) else []
        if wanted and not set(wanted) <= set(ids) or args.get("before") and args["before"] not in ids:
            return self.error(409, "changed")
        chosen = [item for i, item in zip(ids, vdr.entries) if i in wanted]
        target = vdr.entries[ids.index(args["before"])] if args.get("before") else None
        if delete:
            if used := next((item for item in chosen if vdr.used(item)), None):
                return self.error(409, "channel_used", used["name"])
            vdr.entries = [item for item in vdr.entries if item not in chosen]
            vdr.renumber()
            return self.send({})
        if path[1:] == ["move"]:
            vdr.entries = [item for item in vdr.entries if item not in chosen]
            position = vdr.entries.index(target) if target else len(vdr.entries)
            vdr.entries[position:position] = chosen
            vdr.renumber()
            return self.send({})
        if path[1:] and path[1] not in ids:
            return self.error(409, "changed")
        old = vdr.entries[ids.index(path[1])] if path[1:] else {}
        if old.get("group") or args.get("group") == "1":
            new = {"group": True, "name": args.get("name", old.get("name", "")), "number": int(args.get("number", old.get("number", 0)) or 0)}
            if not new["name"] and not new["number"]:
                return self.error(400, "bad_group", "name: missing")
        else:
            new = {k: args.get(k, old.get(k, "")) for k in ("name", "shortName", "provider")} | {f: args.get(f, old.get(f)) or "0" for f in FIELDS}
            if not new["name"]:
                return self.error(400, "bad_channel", "name: missing")
            for field in ("frequency", "symbolRate", "sid", "nid", "tid", "rid"):
                if not new[field].isdigit():
                    return self.error(400, "bad_channel", f"{field}: invalid value")
            for field in ("frequency", "sid"):
                if new[field] == "0":
                    return self.error(400, "bad_channel", f"{field}: missing")
            new = entry(line(new))
            if any(item is not old and item.get("id") == new["id"] for item in vdr.entries):
                return self.error(409, "duplicate_channel")
        if old:
            vdr.entries[ids.index(path[1])] = new
        else:
            vdr.entries.insert(vdr.entries.index(target) if target else len(vdr.entries), new)
        vdr.renumber()
        return self.send({"id": next(i for i, item in zip(vdr.entry_ids(), vdr.entries) if item is new)})

    def import_channels(self, args):
        vdr, new, known, duplicates = self.vdr, [], set(), 0
        for number, text in enumerate(self.body.decode("utf-8", "replace").splitlines(), 1):
            if not text.strip():
                continue
            try:
                item = entry(text.strip())
            except ValueError:
                return self.error(400, "bad_line", f"line {number}: not a channel")
            if item.get("id") in known:
                duplicates += 1
                continue
            if not item.get("group"):
                known.add(item["id"])
            new.append(item)
        if not known:
            return self.error(400, "no_channels")
        old = {item["id"]: item for item in vdr.entries if not item.get("group")}
        missing = [item for i, item in old.items() if i not in known]
        add = args.get("add") == "1"
        kept = [] if add else [item for item in missing if vdr.used(item)]
        reply = {"channels": len(known), "added": len(known - set(old)), "removed": 0 if add else len(missing) - len(kept),
                 "kept": len(kept), "duplicates": duplicates}
        if args.get("test") != "1":
            vdr.entries = vdr.entries + [item for item in new if item.get("id") and item["id"] not in old] if add else new + kept
            vdr.renumber()
        self.send(reply)

    # MARK: Streams

    def open(self, path, args):
        vdr = self.vdr
        if path[0] == "live" and path[1] == vdr.channels[-1]["id"]:
            time.sleep(1)
            return self.error(504, "no_signal", "the channel is encrypted")
        if not vdr.media:
            return self.error(503, "no_tuner", "no free tuner")
        client = args.get("client")
        vdr.sessions = {k: s for k, s in vdr.sessions.items() if s["client"] != client}
        name = f"{len(vdr.log):032x}"
        vdr.sessions[name] = {"client": client, "start": time.time(), "recording": path[0] == "recording"}
        self.master(f"../../s/{name}/")

    def master(self, prefix):
        self.send("#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-INDEPENDENT-SEGMENTS\n"
                  f'#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio",NAME="Deutsch",LANGUAGE="de",DEFAULT=YES,AUTOSELECT=YES,CHANNELS="2",URI="{prefix}a0.m3u8"\n'
                  f'#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio",NAME="Audiodeskription",LANGUAGE="de",DEFAULT=NO,AUTOSELECT=YES,CHANNELS="2",URI="{prefix}a1.m3u8"\n'
                  '#EXT-X-STREAM-INF:BANDWIDTH=1700000,CODECS="avc1.4d401e,mp4a.40.2",RESOLUTION=640x360,FRAME-RATE=25,AUDIO="audio"\n'
                  f"{prefix}v0.m3u8\n", kind="application/vnd.apple.mpegurl")

    def stream(self, path):
        session = self.vdr.sessions.get(path[1])
        if not session:
            return self.error(404, "session_ended", "this stream has ended, open the channel again")
        if path[2:] == ["index.m3u8"]:
            return self.master("")
        files = sorted(self.vdr.media.glob("v-*.ts"))
        if len(path) == 4 and (match := re.fullmatch(r"(\d+)\.ts", path[3])):
            return self.send(files[int(match[1]) % len(files)].read_bytes(), kind="video/mp2t")
        name = path[2].removesuffix(".m3u8")
        text = "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-INDEPENDENT-SEGMENTS\n#EXT-X-TARGETDURATION:1\n"
        if session["recording"]:
            numbers, end = range(len(files)), "#EXT-X-ENDLIST\n"
            text += "#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-MEDIA-SEQUENCE:0\n"
        else:
            last = int(time.time() - session["start"]) + 6
            first = max(0, last - 10)
            numbers, end = range(first, last), ""
            text += f"#EXT-X-MEDIA-SEQUENCE:{first}\n#EXT-X-DISCONTINUITY-SEQUENCE:{max(0, first - 1) // len(files)}\n"
        for n in numbers:
            text += ("#EXT-X-DISCONTINUITY\n" if n and n % len(files) == 0 else "") + f"#EXTINF:1.0,\n{name}/{n}.ts\n"
        self.send(text + end, kind="application/vnd.apple.mpegurl")


def serve(port=0, **options):
    """Starts the server in the background and returns it."""
    handler = type("MockHandler", (Handler,), {"vdr": Vdr(**options)})
    server = ThreadingHTTPServer(("127.0.0.1", port), handler)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, args=(0.05,), daemon=True).start()
    return server


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=3999)
    parser.add_argument("--media", type=Path)
    parser.add_argument("--picture", type=Path)
    parser.add_argument("--clip", type=Path, help="MP4 file for the previews of recordings")
    parser.add_argument("--old", action="store_true", help="behave like version 0.8 of the plugin")
    parser.add_argument("--hardware", default="h264,h265", help="codecs the graphics card can encode, may be empty")
    parser.add_argument("--logos", type=Path, help="directory with logos named like the channels, in lower case")
    parser.add_argument("--login", help="require user:password, like a reverse proxy")
    options = parser.parse_args()
    serve(options.port, media=options.media, picture=options.picture, login=options.login, clip=options.clip, old=options.old, logos=options.logos,
          hardware=[c for c in options.hardware.split(",") if c])
    print(f"http://127.0.0.1:{options.port}/", flush=True)
    threading.Event().wait()
