#!/usr/bin/env python3
"""Local helper that makes Match3D Reborn TV videos playable under Wine 8.3.

Wine 8.3's MediaFoundation can't open http(s) URLs or HLS playlists.
rebornmf.dll (the http/https scheme handler in the game's prefix) asks this
helper to "prepare" a TV media URL. The helper downloads it once with ffmpeg
(HLS or MP4), remuxes it into an ordinary MP4 file without re-encoding, and
returns the file's Windows path (Z:\\...). Wine then plays the file like the
login-screen video.

  GET /health            -> "ok"
  GET /prepare?url=URL   -> 200 + Windows path when the file is ready,
                            or 502 + reason (e.g. live streams).
  GET /prepare?url=URL&live=1
                         -> the same, but for a live stream (Twitch, YouTube
                            live) the helper records it into a growing file
                            and answers 200 "LIVE <id> <Windows path>" once
                            the first seconds are in. rebornmf.dll plays that
                            file while it grows.
  GET /prepare?url=URL&live=1&grow=1
                         -> the same, and an HLS video that isn't live is
                            downloaded into a growing file too, answering
                            200 "GROW <id> <seconds> <Windows path>" once the
                            first seconds are in. The game gives up on a TV
                            after 45 seconds, and a long video takes longer
                            than that to download.
  GET /hold?id=ID        -> keeps recording ID going while the connection is
                            open; sends "end" when the stream ended or the
                            download finished, "wait" every few seconds
                            during a Twitch ad break (nothing new is recorded
                            then), and "restart" when a TV that started during
                            a Twitch ad should open its link again. Closing it
                            stops the recording and deletes the file.
  GET /twitch/ID.m3u8    -> recording ID's Twitch playlist without its ads,
                            for ffmpeg (TwitchFeed).

Files live in ~/.cache/match3d-reborn-tv/ and are deleted after a day, or
sooner when the cache passes 4 GB. On Linux the helper exits when the game
closes, so Steam does not keep the session "running"; where there is no
/proc (macOS), or if the game is never seen, it exits after 3 idle hours.
"""
import calendar
import hashlib
import http.server
import os
import re
import secrets
import select
import signal
import socketserver
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import urllib.request

PORT = int(os.environ.get("REBORN_TV_HELPER_PORT", "47851"))
CACHE = os.path.expanduser(os.environ.get("REBORN_TV_CACHE", "~/.cache/match3d-reborn-tv"))
MAX_AGE_S = 24 * 3600
MAX_CACHE_BYTES = 4 * 1024**3
IDLE_EXIT_S = 3 * 3600
JOB_TIMEOUT_S = 30 * 60
LIVE_MAX_S = 6 * 3600       # a recording stops after this long
LIVE_FIRST_S = 60           # wait this long for a recording's first seconds
LIVE_UNCLAIMED_S = 30       # a recording nobody plays for this long is stopped
TWITCH_AD_MAX_S = 6 * 60    # a Twitch ad break longer than this ends the recording
TWITCH_LIST = 15            # segments the playlist without ads lists
AD_PING_S = 5               # during an ad break, tell the DLL this often that the stream goes on
FFMPEG = os.environ.get("REBORN_TV_FFMPEG", "ffmpeg")

os.makedirs(CACHE, exist_ok=True)
LOG = open(os.path.join(CACHE, "helper.log"), "a", buffering=1)
jobs = {}            # url -> Job
jobs_lock = threading.Lock()
recordings = {}      # id -> Recording
rec_lock = threading.Lock()
last_activity = time.time()


def log(msg):
    LOG.write(time.strftime("%Y-%m-%d %H:%M:%S ") + msg + "\n")


def redact(url):
    """Media URLs carry a capability token; keep logs free of it."""
    return re.sub(r"/[0-9a-fA-F]{24,}", "/<id>", url)


# macOS's own CA bundle. python.org's Python for macOS has no CA certificates
# until its "Install Certificates" step runs, so https fetches would fail.
MACOS_CA = "/etc/ssl/cert.pem"


def ssl_context():
    ctx = ssl.create_default_context()
    if sys.platform == "darwin" and os.path.exists(MACOS_CA):
        ctx.load_verify_locations(MACOS_CA)
    return ctx


SSL_CONTEXT = ssl_context()


def fetch_text(url):
    with urllib.request.urlopen(url, timeout=30, context=SSL_CONTEXT) as r:
        return r.read(2_000_000).decode("utf-8", "replace")


def hls_info(url):
    """(live, seconds) for an HLS playlist, or its first variant: live if it
    has no #EXT-X-ENDLIST, and the length of the segments it lists."""
    text = fetch_text(url)
    if "#EXT-X-STREAM-INF" in text:
        lines = [l.strip() for l in text.splitlines()]
        for i, l in enumerate(lines):
            if l.startswith("#EXT-X-STREAM-INF"):
                nxt = next((x for x in lines[i + 1:] if x and not x.startswith("#")), None)
                if nxt:
                    text = fetch_text(urllib.parse.urljoin(url, nxt))
                break
    seconds = sum(float(x) for x in re.findall(r"#EXTINF:\s*([0-9.]+)", text))
    return "#EXTINF" in text and "#EXT-X-ENDLIST" not in text, seconds


def is_live_hls(url):
    return hls_info(url)[0]


def looks_like_hls(url):
    path = urllib.parse.urlsplit(url).path.lower()
    return path.endswith(".m3u8") or path.endswith("/root")


def cleanup():
    now = time.time()
    files = []
    with rec_lock:
        recording = {os.path.basename(j.path) for j in recordings.values()}
    for name in os.listdir(CACHE):
        if name.endswith(".mp4.part"):
            # A download's temporary file; one whose job is gone is left over
            # from a helper that was killed mid-download. The check and the
            # unlink run under the jobs lock, so a job started in the meantime
            # keeps its file.
            with jobs_lock:
                active = any(name == hashlib.sha256(url.encode()).hexdigest()[:32] + ".mp4.part"
                             for url, j in jobs.items() if not j.done.is_set())
                if not active:
                    try:
                        os.unlink(os.path.join(CACHE, name))
                    except FileNotFoundError:
                        pass
            continue
        if not name.endswith(".mp4"):
            continue
        p = os.path.join(CACHE, name)
        if name.startswith("live-"):
            # Recordings are deleted when they stop; these are left over
            # from a helper that didn't get to it.
            if name not in recording:
                try:
                    os.unlink(p)
                except FileNotFoundError:
                    pass
            continue
        try:
            st = os.stat(p)
        except FileNotFoundError:
            continue
        if now - st.st_mtime > MAX_AGE_S:
            os.unlink(p)
        else:
            files.append((st.st_mtime, st.st_size, p))
    total = sum(f[1] for f in files)
    for _, size, p in sorted(files):
        if total <= MAX_CACHE_BYTES:
            break
        os.unlink(p)
        total -= size


class LiveStream(Exception):
    pass


def iso_time(text):
    """Seconds since 1970 for an ISO 8601 date (2026-12-18T09:12:05.793Z), or None."""
    m = re.match(r"(\d{4})-(\d\d)-(\d\d)T(\d\d):(\d\d):(\d\d)(\.\d+)?(Z|[+-]\d\d:?\d\d)?$", text.strip())
    if not m:
        return None
    seconds = calendar.timegm(tuple(int(x) for x in m.groups()[:6]) + (0, 0, 0)) + float(m.group(7) or 0)
    zone = m.group(8)
    if zone and zone != "Z":
        offset = int(zone[1:3]) * 3600 + int(zone[-2:]) * 60
        seconds += -offset if zone[0] == "+" else offset
    return seconds


def hls_attrs(text):
    """The KEY=VALUE pairs of an HLS tag's attribute list."""
    return {k: v.strip('"') for k, v in re.findall(r'([A-Z0-9-]+)=("[^"]*"|[^,]*)', text)}


class TwitchFeed:
    """A Twitch live stream without its ads, as a playlist for ffmpeg.

    Twitch puts its ads, and its "Commercial break in progress" screen, into
    the stream itself, at their own picture size (1080p while the game asks
    for 720p). Wine's video player stops for good where the size changes.
    This playlist lists only the stream's own segments: Twitch titles them
    "live" (#EXTINF:2.000,live), an ad's say "Amazon|..." and lie inside an
    ad's #EXT-X-DATERANGE (CLASS="twitch-stitched-ad") or a stream source
    other than "live" (CLASS="twitch-stream-source"). They are numbered on
    their own, so during an ad break ffmpeg sees no new segments and waits:
    the TV holds its picture, then goes on. The last segments stay listed, so
    the playlist is never empty."""

    def __init__(self, url):
        self.url = url
        self.lock = threading.Lock()
        self.segments = []      # (number, uri, init uri, seconds): the stream's own, newest last
        self.count = 0          # the stream's own segments so far
        self.last_seq = None    # the newest Twitch segment number looked at
        self.target = 6         # #EXT-X-TARGETDURATION
        self.marked = False     # the playlist marks the stream's own segments or its ads
        self.in_ad = False      # the newest segment is an ad
        self.ad_since = None
        self.ended = False      # #EXT-X-ENDLIST
        self.on_ad = None       # called with True when an ad break starts, False when it ends

    @staticmethod
    def open(url):
        """A TwitchFeed for URL, or None if it isn't a Twitch playlist that
        marks its ads."""
        text = fetch_text(url)
        if "#EXT-X-TWITCH-" not in text and 'CLASS="twitch-' not in text:
            return None
        feed = TwitchFeed(url)
        feed.refresh(text)
        return feed if feed.marked else None

    def refresh(self, text=None):
        """Reads the playlist and adds its new segments that aren't ads."""
        if text is None:
            text = fetch_text(self.url)
        ads, sources, found = [], [], []
        seq, init, date, title, seconds = 0, None, None, None, 0.0
        for line in text.splitlines():
            line = line.strip()
            tag, _, value = line.partition(":")
            if tag == "#EXT-X-MEDIA-SEQUENCE":
                seq = int(value)
            elif tag == "#EXT-X-TARGETDURATION":
                self.target = max(1, int(float(value)))
            elif tag == "#EXT-X-ENDLIST":
                self.ended = True
            elif tag == "#EXT-X-DATERANGE":
                a = hls_attrs(value)
                start = iso_time(a.get("START-DATE", ""))
                if start is None:
                    continue
                if a.get("CLASS") == "twitch-stitched-ad" or a.get("ID", "").startswith("stitched-ad-"):
                    end = iso_time(a.get("END-DATE", ""))
                    length = a.get("DURATION") or a.get("PLANNED-DURATION")
                    if end is None and length:
                        end = start + float(length)
                    if end is not None:
                        ads.append((start, end))
                elif a.get("CLASS") == "twitch-stream-source" and "X-TV-TWITCH-STREAM-SOURCE" in a:
                    sources.append((start, a["X-TV-TWITCH-STREAM-SOURCE"]))
            elif tag == "#EXT-X-MAP":
                init = urllib.parse.urljoin(self.url, hls_attrs(value).get("URI", ""))
            elif tag == "#EXT-X-PROGRAM-DATE-TIME":
                date = iso_time(value)
            elif tag == "#EXTINF":
                length, _, title = value.partition(",")
                seconds = float(length)
            elif line and not line.startswith("#"):
                found.append((seq, urllib.parse.urljoin(self.url, line), init, seconds, (title or "").strip(), date))
                seq += 1
                date = date + seconds if date is not None else None
                title = None
        sources.sort()
        marked = bool(ads) or any(s != "live" for _, s in sources) or \
            any(f[4] == "live" or "Amazon" in f[4] for f in found)
        with self.lock:
            self.marked = self.marked or marked
            if found and self.last_seq is not None and found[-1][0] < self.last_seq - 100:
                self.last_seq = None  # Twitch started counting again
            newest_ad = None
            for seq, uri, init, seconds, title, date in found:
                ad = title != "live"
                if date is not None:
                    source = [s for start, s in sources if start <= date + 0.001]
                    ad = ad or any(start <= date < end for start, end in ads) or bool(source and source[-1] != "live")
                if self.last_seq is not None and seq <= self.last_seq:
                    continue
                self.last_seq = seq
                newest_ad = ad
                if not ad:
                    self.count += 1
                    self.segments.append((self.count, uri, init, seconds))
            del self.segments[:-TWITCH_LIST]
            if newest_ad is None or newest_ad == self.in_ad:
                return
            self.in_ad = newest_ad
            self.ad_since = time.time() if newest_ad else None
        if self.on_ad:
            self.on_ad(newest_ad)

    def playlist(self):
        """The playlist without ads, after reading Twitch's again. None once
        an ad break has gone on too long."""
        for attempt in range(3):
            try:
                self.refresh()
                break
            except (OSError, ValueError):
                if attempt == 2:
                    raise
                time.sleep(1)
        with self.lock:
            if self.in_ad and time.time() - self.ad_since > TWITCH_AD_MAX_S:
                return None
            first = self.segments[0][0] if self.segments else self.count + 1
            lines = ["#EXTM3U", "#EXT-X-VERSION:6", "#EXT-X-TARGETDURATION:%d" % self.target,
                     "#EXT-X-MEDIA-SEQUENCE:%d" % first]
            init = None
            for _, uri, seg_init, seconds in self.segments:
                if seg_init and seg_init != init:
                    lines.append('#EXT-X-MAP:URI="%s"' % seg_init)
                    init = seg_init
                lines += ["#EXTINF:%.3f," % seconds, uri]
            if self.ended:
                lines.append("#EXT-X-ENDLIST")
        return "\n".join(lines) + "\n"


def has_first_fragment(path):
    """True once the fragmented MP4 holds its header and one complete fragment."""
    try:
        with open(path, "rb") as f:
            size = os.fstat(f.fileno()).st_size
            offset = 0
            while offset + 8 <= size:
                f.seek(offset)
                box_size, box_type = struct.unpack(">I4s", f.read(8))
                if box_size < 8:
                    return False
                if box_type == b"mdat" and offset + box_size <= size:
                    return True
                offset += box_size
    except (OSError, struct.error):
        pass
    return False


def set_mp4_duration(path, seconds):
    """Writes SECONDS into a fragmented MP4's header (mvhd, tkhd and mdhd).
    ffmpeg leaves them 0 while it writes the file, and writes its index (mfra)
    only at the end, so without this the player would take the video to be as
    long as its first fragment. ffmpeg doesn't touch the header again, and only
    the duration fields are written, so this is safe while it goes on."""
    with open(path, "r+b") as f:
        head = f.read(65536)
        fields = []  # (offset, version, timescale or None for the movie's)

        def walk(offset, end):
            while offset + 8 <= end:
                size, kind = struct.unpack(">I4s", head[offset:offset + 8])
                if size < 8 or offset + size > len(head):
                    return
                version = head[offset + 8]
                if kind in (b"mvhd", b"mdhd"):
                    at = offset + (20 if version == 0 else 28)
                    scale = struct.unpack(">I", head[at:at + 4])[0]
                    fields.append((at + 4, version, scale, kind))
                elif kind == b"tkhd":
                    fields.append((offset + (28 if version == 0 else 36), version, None, kind))
                if kind in (b"moov", b"trak", b"mdia"):
                    walk(offset + 8, offset + size)
                offset += size

        walk(0, len(head))
        movie_scale = next((scale for _, _, scale, kind in fields if kind == b"mvhd"), None)
        if not movie_scale:
            raise RuntimeError("no movie header in the download")
        for at, version, scale, kind in fields:
            value = int(seconds * (scale or movie_scale))
            f.seek(at)
            f.write(struct.pack(">I", min(value, 0xFFFFFFFF)) if version == 0 else struct.pack(">Q", value))


class Recording:
    """Records an HLS stream into a growing fragmented MP4 file: a live one
    (SECONDS None) at the live edge, or a whole video (SECONDS long) from the
    start, as fast as it downloads."""

    def __init__(self, url, seconds=None):
        self.id = secrets.token_hex(8)
        self.url = url
        self.seconds = seconds
        self.kind = "live" if seconds is None else "video"
        self.path = os.path.join(CACHE, "live-%s.mp4" % self.id)
        self.holders = 0
        self.unheld_since = time.time()
        self.stopped = False
        self.ready = False
        self.started = time.time()
        self.feed = None
        self.ad_started = time.time()
        self.restart = False    # the DLL should open the link again (sent as "restart")
        source = url
        if seconds is None:
            # A Twitch stream goes through the playlist without its ads
            # (TwitchFeed). Any other stream, or a playlist that can't be
            # read again, is recorded as it is.
            try:
                feed = TwitchFeed.open(url)
            except (OSError, ValueError) as e:
                log("live %s: not checked for Twitch's ads: %s" % (self.id, redact(str(e))))
                feed = None
            if feed and (feed.in_ad or not feed.segments):
                # The TV starts during an ad. The game's player gives up on a
                # TV that takes half a minute to load, so record the ad as it
                # is, and once the stream is on have the TV open the link
                # again: the ad's picture size isn't the stream's.
                threading.Thread(target=self.restart_after_ad, args=(feed,), daemon=True).start()
            elif feed:
                self.feed = feed
                feed.on_ad = self.ad_break
                source = "http://127.0.0.1:%d/twitch/%s.m3u8" % (PORT, self.id)
        self.errors = tempfile.TemporaryFile()
        cmd = [FFMPEG, "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
               "-rw_timeout", "30000000", "-allowed_extensions", "ALL", "-extension_picky", "0",
               "-i", source, "-map", "0:v:0", "-map", "0:a:0?", "-c", "copy", "-bsf:a", "aac_adtstoasc",
               "-t", str(LIVE_MAX_S), "-flush_packets", "1",
               # A fragment per keyframe, written as it completes, so the
               # file can be played while it grows.
               "-movflags", "frag_keyframe+empty_moov+default_base_moof", "-f", "mp4", self.path]
        self.proc = None
        with rec_lock:
            recordings[self.id] = self
        try:
            self.proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                         stderr=self.errors)
        except OSError:
            # No recorder started: don't leave a half-built recording behind
            # (it would block the idle exit and trip stop()). stopped also
            # tells any thread started above (restart_after_ad) to wind down.
            self.stopped = True
            with rec_lock:
                recordings.pop(self.id, None)
            self.errors.close()
            raise
        if seconds is None:
            log("live %s: recording %s%s" % (self.id, redact(url), " without Twitch's ads" if self.feed else ""))
        else:
            log("video %s: downloading %s (%d:%02d)" % (self.id, redact(url), seconds // 60, seconds % 60))
        threading.Thread(target=self.watch, daemon=True).start()

    def error_text(self):
        try:
            self.errors.seek(0)
            return redact(self.errors.read().decode("utf-8", "replace").strip())[-400:]
        except OSError:
            return ""

    def wait_ready(self):
        deadline = time.time() + LIVE_FIRST_S
        while time.time() < deadline:
            if has_first_fragment(self.path):
                if self.seconds is not None:
                    try:
                        set_mp4_duration(self.path, self.seconds)
                    except (OSError, RuntimeError, struct.error) as e:
                        self.stop("bad file")
                        raise RuntimeError("couldn't set the video's length: %s" % e)
                log("%s %s: first seconds in after %.1fs" % (self.kind, self.id, time.time() - self.started))
                self.unheld_since = time.time()
                self.ready = True
                return
            if self.proc.poll() is not None:
                self.stop("ffmpeg failed")
                raise RuntimeError("ffmpeg failed: " + self.error_text())
            time.sleep(0.2)
        self.stop("no data")
        raise RuntimeError("no video from the %s after %d s" % ("live stream" if self.seconds is None else "download",
                                                               LIVE_FIRST_S))

    def restart_after_ad(self, feed):
        """For a TV started during a Twitch ad: once the stream is on, asks the
        DLL (over the hold connection) to open the link again."""
        log("live %s: started during a Twitch ad, the TV restarts when the stream is on" % self.id)
        deadline = time.time() + TWITCH_AD_MAX_S
        while not self.stopped and time.time() < deadline:
            time.sleep(2)
            try:
                feed.refresh()
            except (OSError, ValueError):
                continue
            if not feed.in_ad and feed.segments:
                log("live %s: the stream is on after %.0f s, restarting the TV" % (self.id, time.time() - self.started))
                self.restart = True
                return

    def ad_break(self, on):
        if on:
            self.ad_started = time.time()
            log("live %s: Twitch ad break, the TV holds its picture" % self.id)
        else:
            log("live %s: the stream is back after %.0f s" % (self.id, time.time() - self.ad_started))

    def watch(self):
        """Stops a recording that nobody plays (the game closed, or never came)."""
        while not self.stopped:
            time.sleep(2)
            if self.ready and self.holders == 0 and time.time() - self.unheld_since > LIVE_UNCLAIMED_S:
                self.stop("nobody watching")

    def stop(self, why):
        with rec_lock:
            if self.stopped:
                return
            self.stopped = True
            recordings.pop(self.id, None)
        if self.proc is not None and self.proc.poll() is None:
            # The file gets deleted, so ffmpeg needn't finish it (and a stalled
            # stream can keep it from reacting to a polite stop for seconds).
            self.proc.kill()
            self.proc.wait()
        size = os.path.getsize(self.path) if os.path.exists(self.path) else 0
        try:
            os.unlink(self.path)
        except FileNotFoundError:
            pass
        self.errors.close()
        log("%s %s: stopped (%s) after %.0f s, %.1f MB" % (self.kind, self.id, why, time.time() - self.started,
                                                          size / 1e6))

    def hold(self, conn, send):
        """Keeps the recording while CONN stays open; SEND writes to it."""
        self.holders += 1
        ended = False
        pinged = 0
        restarted = False
        try:
            while True:
                if not ended and self.restart and not restarted:
                    send(b"restart\n")
                    restarted = True
                # During a Twitch ad break nothing new is recorded; "wait"
                # keeps the DLL from taking that for the stream's end.
                if not ended and self.feed and self.feed.in_ad and time.time() - pinged >= AD_PING_S:
                    send(b"wait\n")
                    pinged = time.time()
                if not ended and self.proc.poll() is not None:
                    ended = True
                    if self.seconds is not None and self.proc.returncode == 0:
                        log("video %s: downloaded, %.1f MB in %.0f s" % (
                            self.id, os.path.getsize(self.path) / 1e6, time.time() - self.started))
                    else:
                        log("%s %s: the %s ended (%s)" % (
                            self.kind, self.id, "stream" if self.seconds is None else "download",
                            self.error_text() or "ffmpeg done"))
                    send(b"end\n")
                readable, _, _ = select.select([conn], [], [], 1.0)
                if readable and not conn.recv(64):
                    return  # the DLL closed its end
        except OSError:
            return
        finally:
            self.holders -= 1
            self.unheld_since = time.time()
            if self.holders == 0:
                self.stop("TV closed")


class Job:
    def __init__(self, url):
        self.url = url
        self.done = threading.Event()
        self.path = None
        self.error = None
        self.live = False
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        key = hashlib.sha256(self.url.encode()).hexdigest()[:32]
        final = os.path.join(CACHE, key + ".mp4")
        tmp = final + ".part"
        started = time.time()
        try:
            if os.path.exists(final):
                os.utime(final)
                self.path = final
                return
            hls = looks_like_hls(self.url)
            if hls and is_live_hls(self.url):
                self.live = True
                raise LiveStream("live streams are not supported")
            cmd = [FFMPEG, "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
                   "-rw_timeout", "30000000"]
            if hls:
                # Launcher segment URLs are opaque capability paths without
                # media file extensions.
                cmd += ["-allowed_extensions", "ALL", "-extension_picky", "0"]
            cmd += ["-i", self.url, "-map", "0:v:0", "-map", "0:a:0?", "-c", "copy",
                    "-movflags", "+faststart", "-f", "mp4", tmp]
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=JOB_TIMEOUT_S)
            if p.returncode != 0 or not os.path.exists(tmp) or os.path.getsize(tmp) == 0:
                raise RuntimeError("ffmpeg failed: " + redact(p.stderr.strip())[-400:])
            os.replace(tmp, final)
            self.path = final
            log("ready %s %.1f MB in %.1fs (%s)" % (redact(self.url), os.path.getsize(final) / 1e6,
                                                   time.time() - started, "hls" if hls else "file"))
        except LiveStream as e:
            self.error = str(e)
        except Exception as e:  # report every failure to the caller
            self.error = str(e) or e.__class__.__name__
            log("failed %s: %s" % (redact(self.url), self.error))
            try:
                os.unlink(tmp)
            except FileNotFoundError:
                pass
        finally:
            self.done.set()
            cleanup()


class Handler(http.server.BaseHTTPRequestHandler):
    def reply(self, code, text):
        body = text.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        global last_activity
        last_activity = time.time()
        parts = urllib.parse.urlsplit(self.path)
        if parts.path == "/health":
            return self.reply(200, "ok")
        query = urllib.parse.parse_qs(parts.query)
        if parts.path.startswith("/twitch/"):
            # ffmpeg reads a Twitch stream's playlist without ads here.
            with rec_lock:
                rec = recordings.get(parts.path[len("/twitch/"):].split(".")[0])
            if not rec or not rec.feed:
                return self.reply(404, "no such stream")
            try:
                text = rec.feed.playlist()
            except (OSError, ValueError) as e:
                log("live %s: Twitch's playlist: %s" % (rec.id, redact(str(e))))
                return self.reply(502, "no playlist")
            if text is None:
                log("live %s: the Twitch ad break went on for over %d s" % (rec.id, TWITCH_AD_MAX_S))
                return self.reply(404, "ad break too long")
            body = text.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/vnd.apple.mpegurl")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if parts.path == "/hold":
            with rec_lock:
                live = recordings.get(query.get("id", [""])[0])
            if not live:
                return self.reply(404, "no such recording")
            self.send_response(200)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.end_headers()
            self.wfile.flush()

            def send(data):
                self.wfile.write(data)
                self.wfile.flush()
            live.hold(self.connection, send)
            self.close_connection = True
            last_activity = time.time()
            return
        if parts.path != "/prepare":
            return self.reply(404, "not found")
        url = query.get("url", [""])[0]
        if not re.match(r"https?://", url):
            return self.reply(400, "bad url")
        if query.get("grow") == ["1"] and looks_like_hls(url):
            return self.record(url, query.get("live") == ["1"])
        with jobs_lock:
            job = jobs.get(url)
            if job is None or (job.done.is_set() and job.error):
                job = jobs[url] = Job(url)
        job.done.wait(JOB_TIMEOUT_S + 60)
        last_activity = time.time()
        if job.path:
            return self.reply(200, "Z:" + job.path.replace("/", "\\"))
        if job.live and query.get("live") == ["1"]:
            # Each TV gets its own recording, starting at the live edge.
            try:
                live = Recording(url)
                live.wait_ready()
            except Exception as e:
                log("failed %s: %s" % (redact(url), e))
                return self.reply(502, str(e) or e.__class__.__name__)
            last_activity = time.time()
            return self.reply(200, "LIVE %s Z:%s" % (live.id, live.path.replace("/", "\\")))
        if job.live:
            log("failed %s: %s" % (redact(url), job.error))
        return self.reply(502, job.error or "timed out")

    def record(self, url, live_ok):
        """Plays an HLS link while it downloads: each TV gets its own
        recording, a live stream from the live edge, a video from the start."""
        global last_activity
        try:
            live, seconds = hls_info(url)
            if live and not live_ok:
                raise LiveStream("live streams are not supported")
            rec = Recording(url, None if live else seconds)
            rec.wait_ready()
        except Exception as e:  # report every failure to the caller
            log("failed %s: %s" % (redact(url), e))
            return self.reply(502, str(e) or e.__class__.__name__)
        last_activity = time.time()
        path = "Z:" + rec.path.replace("/", "\\")
        if live:
            return self.reply(200, "LIVE %s %s" % (rec.id, path))
        return self.reply(200, "GROW %s %.3f %s" % (rec.id, seconds, path))

    def log_message(self, fmt, *args):
        pass


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


GAME_EXES = ("match3d reborn.exe", "3dxchat.exe")


def game_running():
    """True if the game is running: the launcher (Match3D Reborn.exe) or the
    Unity client that loads rebornmf.dll (3DXChat.exe), matched by program
    name rather than whole arguments (Steam's launcher processes carry the exe
    path as an argument). False when neither runs; None when /proc cannot be
    read, so the caller keeps its current state instead of guessing."""
    try:
        pids = os.listdir("/proc")
    except OSError:
        return None
    for pid in pids:
        if not pid.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                argv0 = f.read().split(b"\0", 1)[0].decode("utf-8", "replace")
        except OSError:
            continue
        if re.split(r"[\\/]", argv0)[-1].lower() in GAME_EXES:
            return True
    return False


def main():
    try:
        srv = Server(("127.0.0.1", PORT), Handler)
    except OSError:
        return 0  # another helper is already running
    # Detach from the game's terminal/pipes and process group.
    devnull = os.open(os.devnull, os.O_RDWR)
    for fd in (0, 1, 2):
        os.dup2(devnull, fd)
    try:
        os.setsid()
    except OSError:
        pass
    # The group signal below is only safe when the group is ours: after
    # setsid() it is, and so is it when we were already the group leader.
    own_group = os.getpgid(0) == os.getpid()
    log("started on port %d" % PORT)
    cleanup()
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    # The watchdog reads /proc, which Linux has and macOS doesn't: where there
    # is no /proc the idle exit stays the helper's only way out, as before.
    watchdog = os.path.isdir("/proc")
    game_seen = False
    while True:
        if watchdog:
            running = game_running()  # None: /proc unreadable, state unchanged
            if running and not game_seen:
                log("game seen, will exit when it closes")
            if running:
                game_seen = True
            elif running is False and game_seen:
                # Exit with the game, so Steam does not see it as still
                # running: the recordings stop first (deleting their files
                # and killing their ffmpeg), then the process group takes any
                # ffmpeg still downloading. SIGTERM is ignored here so this
                # process survives the group signal and exits with 0.
                log("game closed, exiting")
                with rec_lock:
                    stopped = list(recordings.values())
                for rec in stopped:
                    rec.stop("game closed")
                if own_group:
                    signal.signal(signal.SIGTERM, signal.SIG_IGN)
                    os.killpg(os.getpgid(0), signal.SIGTERM)
                return 0
        busy = any(not j.done.is_set() for j in list(jobs.values())) or recordings
        if not busy and time.time() - last_activity > IDLE_EXIT_S:
            log("idle, exiting")
            return 0
        time.sleep(10 if watchdog else 60)


if __name__ == "__main__":
    sys.exit(main())
