#!/usr/bin/env python3
"""Helper for m3dr-patcher: the parts that are easier in Python than in shell.

  lutris-paths  --kind native|flatpak            Lutris folders as shell variables
  lutris-find   --db DB --games DIR --game-dir D Match3D Reborn entries (JSON)
  lutris-add    --db DB --games DIR ...          adds a Lutris entry (JSON)
  lutris-remove --db DB --games DIR --id N       removes a Lutris entry
  lutris-check  --games DIR --configpath C       problems in an entry's config
  lutris-set    --games DIR --configpath C ...   moves an entry to the patch's Wine, fixes its settings
  runtime       --game-dir D [--manifest M]      checks the game build the patches expect
  reg-file      --out F [--helper CMD] [--prefix P] [--uninstall]   registry changes for the prefix
                                                 (with --prefix: also the launcher checkbox's fonts)
  tv-handlers   --prefix P                       are the TV video handlers registered (64-bit view)
  tick-font     --prefix P                       can the launcher's checkbox show its tick
  webview2      --prefix P [--reg-out F]         is WebView2 installed and set up (F: its settings)
  log-summary   --prefix P                       what the last game session logged
  tv-lookup     --wine W --prefix P --game-dir D looks up one YouTube video with the game's yt-dlp
                                                 under Wine, as a TV does (contacts YouTube)
  find-game     [--folders-in D] DIR...          game ZIPs (and folders) in DIRs, full game or launcher only
  game-zip-url  [--offline]                      size and link of the full game's ZIP
  free-space    --need DIR BYTES ...             is there room (exit 1 and a message if not)
  unpack-game   --zip Z --dest D [--progress]    unpacks the full game's ZIP into a new folder
  update-channel --game-dir D [--switch]         the update server the game uses; --switch moves
                                                 an old install (game 303) to the current one
  vercmp        A B                              prints -1, 0 or 1

Only the Python standard library is used. PyYAML is used when present (it is
wherever native Lutris is installed); otherwise a small reader handles the
simple configs Lutris writes.
"""
import argparse
import base64
import configparser
import glob
import hashlib
import json
import os
import re
import shutil
import signal
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time
import urllib.parse
import urllib.request
import zipfile
import zlib

PRODUCT = "Match3D Reborn"
SLUG = "match3d-reborn"
EXE = "Match3D Reborn.exe"
NATIVE_DLL = os.path.join("Data", "Runtime", "native", "Match3D.Native.dll")

# Registry IDs used by rebornmf.dll (src/rebornmf/rebornmf.c). MediaFoundation
# tries a scheme's handlers in name order and uses the first one that works.
# The http:/https: one must sort before Wine 9+'s own {44cb442b-...}, which
# can't play HLS. The DLL still answers to the old one (patch 1.0), which the
# patcher now removes.
HTTP_CLSID = "{268a16b7-6ca9-45d5-8890-0eb164de5562}"
OLD_HTTP_CLSIDS = ["{5b1f2c3e-8d4a-4e6b-9c71-2a6f0e3d8b41}"]
# Must sort before Wine's {477ec299-...}: MediaFoundation tries file: handlers
# in name order and uses the first one that loads.
FILE_CLSID = "{1c6f0a8e-3b52-4d7e-a9f4-7e2d5c1b6a93}"
SCHEMES = r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows Media Foundation\SchemeHandlers"
SCHEMES32 = r"HKEY_LOCAL_MACHINE\Software\Wow6432Node\Microsoft\Windows Media Foundation\SchemeHandlers"
CLASSES = r"HKEY_LOCAL_MACHINE\Software\Classes\CLSID"
CLASSES32 = r"HKEY_LOCAL_MACHINE\Software\Classes\Wow6432Node\CLSID"

# Lutris entry settings. The patched ntdll.dll skips the TLS callbacks of the
# DLLs named in TLS_ENV; without it the game's anti-tamper freezes the game.
TLS_ENV, TLS_DLL = "WINE_SKIP_TLS_CALLBACKS", "GameAssembly.dll"
DOTNET_ENV = {"DOTNET_EnableWriteXorExecute": "0", "DOTNET_SYSTEM_GLOBALIZATION_INVARIANT": "1"}
# The patched ntdll.dll maps big DLLs from page-aligned copies in this folder of
# the prefix, instead of reading them into each process's memory (about 1 GB less
# private memory for the game and its launcher). Same folder as the Mac launcher's.
ALIGNED_ENV, ALIGNED_DIR = "WINE_ALIGNED_DLL_CACHE", "C:/ProgramData/m3dr-dll-cache"

# Code the in-memory patches expect in Match3D.Native.dll. These mirror the
# checks rebornmf.dll makes at runtime (rebornmf.c: match_site; wasd.c: the
# patterns at its top, found by find_move, find_host_checks and
# find_host_checks_calls). Keep them in sync when the patches change. In the
# patterns "??" is an address that game updates move; every other byte must
# match. (wasd.c's GA_HELPER only feeds its log, so it isn't checked here.)
WASD_LAYOUTS = [  # the movement function's layouts (wasd.c: move_layouts); the first that matches is used
    {
        "builds": "up to .313",
        "anchor": (0x188, "38 98 89 00 00 00 0f 84 d3 06 00 00"),  # must occur once; the start is that far before it
        "len": 0x888,
        "code": [  # (offset in the movement function, code)
            (0x000, "40 55 48 8d ac 24 70 fe ff ff 48 81 ec 90 02 00 00"),
            (0x08a, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3f 08 ff 15"),
            (0x159, "b9 e0 f1 63 06 e8"),
        ],
        "slot_loads": [0x096, 0x357, 0x253, 0x2a6, 0x2d9],  # in WASD_SLOTS order
        "host": (0x188, 6),  # (offset, length) of the code the moving host fix replaces
    },
    {
        "builds": ".326",
        "anchor": (0x1bf, "80 b8 89 00 00 00 00 0f 84 4c 06 00 00"),
        "len": 0x8b6,
        "code": [
            (0x000, "40 55 48 8d ac 24 80 fe ff ff 48 81 ec 80 02 00 00"),
            (0x08e, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3b 08 ff 15"),
            (0x190, "b9 e0 f1 63 06 e8"),
        ],
        "slot_loads": [0x09a, 0x377, 0x262, 0x2c0, 0x2fa],
        "host": (0x1c6, 2),
    },
    {
        "builds": ".355",
        "anchor": (0x19d, "84 c0 0f 84 4e 06 00 00"),
        "anchor_call": True,  # the anchor code follows a call of WASD_FLAG_FN at that offset
        "len": 0x831,
        "code": [
            (0x000, "40 55 48 8d ac 24 80 fe ff ff 48 81 ec 80 02 00 00"),
            (0x08e, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3b 08 ff 15"),
            (0x10f, "48 8b 05 ?? ?? ?? ?? 33 d2 b9 32 01 00 00 ff d0 84 c0 0f 85 eb 06 00 00 "
                    "48 8b 05 ?? ?? ?? ?? 33 d2 b9 31 01 00 00 ff d0"),
            (0x16f, "e8 ?? ?? ?? ?? 84 c0 0f 85 96 06 00 00 4c 89 a4 24 78 02 00 00 4c 89 ac 24 70 02 00 00 "
                    "e8 ?? ?? ?? ?? 48 8b f8 48 85 c0 0f 84 5b 06 00 00"),
        ],
        "slot_loads": [0x09a, 0x357, 0x242, 0x2a0, 0x2da],
        "host": (0x1a4, 2),
    },
    {
        "builds": ".392",  # .355's code with a bigger stack frame and longer jumps
        "anchor": (0x19d, "84 c0 0f 84 8d 06 00 00"),
        "anchor_call": True,
        "len": 0x870,
        "code": [
            (0x000, "40 55 48 8d ac 24 70 fe ff ff 48 81 ec 90 02 00 00"),
            (0x08e, "4c 8d 3d ?? ?? ?? ?? 42 8b 4c 3b 08 ff 15"),
            (0x10f, "48 8b 05 ?? ?? ?? ?? 33 d2 b9 32 01 00 00 ff d0 84 c0 0f 85 2a 07 00 00 "
                    "48 8b 05 ?? ?? ?? ?? 33 d2 b9 31 01 00 00 ff d0"),
            (0x16f, "e8 ?? ?? ?? ?? 84 c0 0f 85 d5 06 00 00 4c 89 a4 24 88 02 00 00 4c 89 ac 24 80 02 00 00 "
                    "e8 ?? ?? ?? ?? 48 8b f8 48 85 c0 0f 84 9a 06 00 00"),
        ],
        "slot_loads": [0x09a, 0x357, 0x242, 0x2a0, 0x2da],
        "host": (0x1a4, 2),
    },
]
WASD_SLOTS = [  # (offset from Input.GetKey's pointer, name); read by "call [rip+x]" or "mov rax/r8,[rip+x]"
    (0x00, "Input.GetKey"),
    (0x18, "Camera.main"),
    (0x30, "EventSystem.current"),
    (0x40, "TMP_InputField.isFocused"),
    (0x48, "InputField.isFocused"),
]
WASD_FLAG_FN = ("48 83 ec 28 b9 e0 f1 63 06 e8 ?? ?? ?? ?? 48 8b 08 48 85 c9 74 21 f6 c1 01 75 1c "
                "48 8b 81 b8 00 00 00 48 85 c0 74 10 80 b8 89 00 00 00 00 74 07 b0 01 48 83 c4 28 c3 "
                "32 c0 48 83 c4 28 c3")
WASD_STOP_HEAD = ("40 53 48 83 ec 40 48 8b 02 48 8b da 48 8b 08 48 85 c9 0f 84 f1 00 00 00 "
                  "48 89 74 24 50 48 8b 71 20 48 89 7c 24 58 48 8b 79 28 48 8b ce e8 ?? ?? ?? ?? "
                  "84 c0 0f 84 a9 00 00 00 48 8b cf e8 ?? ?? ?? ?? 84 c0 0f 84 99 00 00 00")
WASD_STOP_AFTER = "84 c0 0f 84 8c 00 00 00"
WASD_FLAG_TEST = "84 c0 0f 84 ?? ?? 00 00"  # wasd.c: FLAG_TEST — the shape of the host-check calls from .343 on
SCN_EXECUTE, SCN_READ, SCN_WRITE = 0x20000000, 0x40000000, 0x80000000
# The start of a TV backend site: mov dword [reg+0x20], imm32 (c7, REX.B only
# for r8..r15). tv_apis reads the rest the way rebornmf.c's match_site does.
TV_SITE = re.compile(rb"\x41?\xc7[\x40-\x43\x45-\x47]\x20", re.S)


def out_json(obj):
    json.dump(obj, sys.stdout, indent=2)
    sys.stdout.write("\n")


# ---------------------------------------------------------------- YAML ----

def yaml_load(text):
    try:
        import yaml  # type: ignore
        return yaml.safe_load(text) or {}
    except ImportError:
        pass
    # Small reader for the nested "key: value" maps Lutris writes.
    root, stack = {}, [(-1, None)]
    stack[0] = (-1, root)
    for raw in text.splitlines():
        if not raw.strip() or raw.lstrip().startswith("#") or raw.lstrip().startswith("- "):
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        key, _, value = raw.strip().partition(":")
        while stack and stack[-1][0] >= indent:
            stack.pop()
        parent = stack[-1][1]
        value = value.strip()
        if not value:
            parent[key] = {}
            stack.append((indent, parent[key]))
            continue
        if value[0] in "'\"" and value[-1] == value[0]:
            value = json.loads(value) if value[0] == '"' else value[1:-1].replace("''", "'")
        elif value in ("true", "false"):
            value = value == "true"
        parent[key.strip("'\"")] = value
    return root


def yaml_str(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    return json.dumps(str(value))  # a JSON string is a valid YAML scalar


def yaml_dump(data, indent=0):
    lines = []
    for key, value in data.items():
        if isinstance(value, dict):
            lines.append(" " * indent + f"{key}:")
            lines.extend(yaml_dump(value, indent + 2))
        else:
            lines.append(" " * indent + f"{key}: {yaml_str(value)}")
    return lines


# -------------------------------------------------------------- Lutris ----

def lutris_paths(kind):
    home = os.path.expanduser("~")
    if kind == "flatpak":
        base = os.path.join(home, ".var", "app", "net.lutris.Lutris")
        config_home, data_home = os.path.join(base, "config"), os.path.join(base, "data")
    else:
        config_home = os.environ.get("XDG_CONFIG_HOME") or os.path.join(home, ".config")
        data_home = os.environ.get("XDG_DATA_HOME") or os.path.join(home, ".local", "share")
    data_dir = os.path.join(data_home, "lutris")
    config_dir = os.path.join(config_home, "lutris")
    if not os.path.isdir(config_dir):  # what Lutris itself does (settings.py)
        config_dir = data_dir
    runner_dir, db = os.path.join(data_dir, "runners"), os.path.join(data_dir, "pga.db")
    conf = configparser.ConfigParser()
    try:
        conf.read(os.path.join(config_dir, "lutris.conf"))
        runner_dir = conf.get("lutris", "runner_dir", fallback=None) or runner_dir
        db = conf.get("lutris", "pga_path", fallback=None) or db
    except configparser.Error:
        pass
    return {
        "LUTRIS_DATA": data_dir,
        "LUTRIS_GAMES": os.path.join(config_dir, "games"),
        "LUTRIS_DB": db,
        "LUTRIS_WINE_DIR": os.path.join(runner_dir, "wine"),
        "LUTRIS_RUNTIME": os.path.join(data_dir, "runtime"),
    }


def read_config(games, configpath):
    path = os.path.join(games, f"{configpath}.yml")
    try:
        with open(path, encoding="utf-8") as f:
            return path, yaml_load(f.read())
    except (OSError, ValueError):
        return path, None


def same_dir(row, cfg, game_dir):
    """True when the entry runs the game in GAME_DIR."""
    exe = str(((cfg or {}).get("game") or {}).get("exe") or "")
    return bool(game_dir) and (
        os.path.realpath(row.get("directory") or "/nonexistent") == os.path.realpath(game_dir)
        or (bool(exe) and os.path.realpath(os.path.dirname(exe)) == os.path.realpath(game_dir)))


def entry_matches(row, cfg, game_dir):
    exe = str(((cfg or {}).get("game") or {}).get("exe") or "")
    name = re.sub(r"[^a-z0-9]", "", f"{row['name']} {row['slug']}".lower())
    if same_dir(row, cfg, game_dir):
        return True
    return row["runner"] == "wine" and ("match3dreborn" in name or exe.endswith(EXE))


def lutris_find(args):
    found = []
    if os.path.exists(args.db):
        db = sqlite3.connect(args.db)
        db.row_factory = sqlite3.Row
        for row in db.execute("select * from games where installed = 1"):
            row = dict(row)
            path, cfg = read_config(args.games, row.get("configpath") or "")
            if not entry_matches(row, cfg, args.game_dir):
                continue
            game, wine, system = (cfg or {}).get("game") or {}, (cfg or {}).get("wine") or {}, (cfg or {}).get("system") or {}
            found.append({
                "id": row["id"], "name": row["name"], "slug": row["slug"], "configpath": row["configpath"],
                "config_file": path, "exe": game.get("exe", ""), "prefix": game.get("prefix", ""),
                "wine_version": wine.get("version", ""), "custom_wine_path": wine.get("custom_wine_path", ""),
                "written_by_patcher": bool(cfg and os.path.exists(path) and "m3dr-linux-patcher" in open(path, encoding="utf-8").read(200)),
                "env": system.get("env") or {}, "overrides": wine.get("overrides") or {},
                "same_dir": same_dir(row, cfg, args.game_dir),
            })
    out_json(found)


def lutris_config(args):
    return {
        "game": {"arch": "win64", "exe": os.path.join(args.game_dir, EXE), "prefix": args.prefix,
                 "working_dir": args.game_dir},
        "system": {"env": {**DOTNET_ENV, TLS_ENV: TLS_DLL, ALIGNED_ENV: ALIGNED_DIR}, "gamescope": False},
        # Never disable mscoree here: Wine needs it to load the launcher's .NET files.
        "wine": {"dxvk": True, "dxvk_version": args.dxvk, "overrides": {"winemenubuilder.exe": "d"},
                 "version": args.wine_version},
    }


def lutris_add(args):
    ts = int(time.time())
    configpath = f"{SLUG}-{ts}"
    os.makedirs(args.games, exist_ok=True)
    header = [f"# Written by m3dr-linux-patcher {args.patcher_version} "
              "(https://github.com/kinragiez/m3dr-unix-patcher)."]
    with open(os.path.join(args.games, f"{configpath}.yml"), "w", encoding="utf-8") as f:
        f.write("\n".join(header + yaml_dump(lutris_config(args))) + "\n")
    shutil.copy2(args.db, f"{args.db}.m3dr-backup-{ts}")
    db = sqlite3.connect(args.db)
    cols = {r[1] for r in db.execute("pragma table_info(games)")}
    row = {"name": PRODUCT, "sortname": "", "slug": SLUG, "platform": "Windows", "runner": "wine",
           "directory": args.game_dir, "installed": 1, "installed_at": ts, "configpath": configpath,
           "has_custom_banner": 0, "has_custom_icon": 0, "has_custom_coverart_big": 0, "playtime": 0.0}
    row = {k: v for k, v in row.items() if k in cols}
    cur = db.execute(f"insert into games ({', '.join(row)}) values ({', '.join('?' * len(row))})", list(row.values()))
    db.commit()
    out_json({"id": cur.lastrowid, "configpath": configpath, "backup": f"{args.db}.m3dr-backup-{ts}"})


def lutris_remove(args):
    db = sqlite3.connect(args.db)
    row = db.execute("select configpath from games where id = ?", (args.id,)).fetchone()
    if not row:
        sys.exit(f"no Lutris game with id {args.id}")
    shutil.copy2(args.db, f"{args.db}.m3dr-backup-{int(time.time())}")
    db.execute("delete from games where id = ?", (args.id,))
    db.commit()
    path = os.path.join(args.games, f"{row[0]}.yml")
    if os.path.exists(path):
        os.replace(path, path + ".removed")
    print(f"removed Lutris entry {args.id} (config kept as {path}.removed)")


def tls_skip_set(env):
    names = re.split(r"[,; ]+", str((env or {}).get(TLS_ENV, "")))
    return any(n.lower() == TLS_DLL.lower() for n in names)


def is_disabled(order):
    return str(order).replace(" ", "").lower() in ("", "d", "disabled")


def env_overrides_without_mscoree(value):
    """WINEDLLOVERRIDES without a group that disables mscoree (None: no change)."""
    groups, changed = [], False
    for group in str(value).split(";"):
        names, eq, order = group.partition("=")
        if eq and is_disabled(order) and any(n.strip().lower() == "mscoree" for n in names.split(",")):
            names = ",".join(n for n in names.split(",") if n.strip().lower() != "mscoree")
            changed = True
            if not names.strip():
                continue
        groups.append(names + eq + order)
    return ";".join(groups) if changed else None


def mscoree_disabled(wine, env):
    overrides = wine.get("overrides") if isinstance(wine.get("overrides"), dict) else {}
    return ("mscoree" in overrides and is_disabled(overrides["mscoree"])) or \
        env_overrides_without_mscoree((env or {}).get("WINEDLLOVERRIDES", "")) is not None


def lutris_check(args):
    """Prints one problem per line; nothing when the entry looks right.

    --route legacy: the entry still uses Wine 8.3 (patch 1.0's setup), which
    needs the ncrypt override instead of the TLS skip."""
    path, cfg = read_config(args.games, args.configpath)
    if cfg is None:
        print(f"FAIL config file missing or unreadable: {path}")
        return
    game, wine, system = cfg.get("game") or {}, cfg.get("wine") or {}, cfg.get("system") or {}
    exe = game.get("exe") or ""
    if not os.path.isfile(exe):
        print(f"FAIL game exe not found: {exe or '(not set)'}")
    if not game.get("prefix"):
        print("FAIL no Wine prefix set")
    elif not os.path.isdir(os.path.join(game["prefix"], "drive_c")):
        print(f"FAIL Wine prefix doesn't exist yet: {game['prefix']}")
    env = system.get("env") or {}
    if args.route == "legacy":
        if str((wine.get("overrides") or {}).get("ncrypt", "")).replace(" ", "") not in ("n,b", "native,builtin"):
            print("FAIL DLL override ncrypt=n,b missing (on Wine 8.3 the launcher's update check fails without it)")
    elif not tls_skip_set(env):
        print(f"FAIL environment variable {TLS_ENV}={TLS_DLL} missing (the game freezes at startup without it)")
    if mscoree_disabled(wine, env):
        print("FAIL a DLL override turns mscoree off, so the launcher can't start (Wine needs mscoree for its .NET files)")
    for key, want in DOTNET_ENV.items():
        if str(env.get(key, "")) != want:
            print(f"FAIL environment variable {key}={want} missing")
    if args.route != "legacy" and not env.get(ALIGNED_ENV):
        print(f"WARN environment variable {ALIGNED_ENV}={ALIGNED_DIR} missing (the game uses more memory; run: m3dr-patcher update)")
    if wine.get("dxvk") is False:
        print("FAIL DXVK is turned off (the game needs it for Direct3D 11)")
    elif wine.get("dxvk_version") and args.runtime_dir and not os.path.isfile(
            os.path.join(args.runtime_dir, "dxvk", str(wine["dxvk_version"]), "x64", "d3d11.dll")):
        print(f"WARN DXVK {wine['dxvk_version']} isn't in Lutris yet (run: m3dr-patcher update)")
    version = wine.get("version") or ""
    wine_bin = wine.get("custom_wine_path") if version == "custom" else (
        os.path.join(args.wine_dir, version, "bin", "wine") if version and args.wine_dir else "")
    print(f"WINE {wine_bin or '(Lutris default)'}")


class CantRewrite(Exception):
    pass


def section(cfg, name):
    if not isinstance(cfg.get(name), dict):
        cfg[name] = {}
    return cfg[name]


def set_entry(cfg, args):
    """Changes cfg in place; returns what changed, in words."""
    changes = []
    game, wine, system = section(cfg, "game"), section(cfg, "wine"), section(cfg, "system")
    env = section(system, "env")
    if args.wine_version and wine.get("version") != args.wine_version:
        wine["version"] = args.wine_version
        changes.append(f"Wine version: {args.wine_version}")
    if args.prefix and game.get("prefix") != args.prefix:
        game["prefix"] = args.prefix
        changes.append(f"Wine prefix: {args.prefix}")
    if not tls_skip_set(env):
        old = str(env.get(TLS_ENV, "")).strip(" ,;")
        env[TLS_ENV] = f"{old},{TLS_DLL}" if old else TLS_DLL
        changes.append(f"environment variable {TLS_ENV}={env[TLS_ENV]}")
    for key, want in DOTNET_ENV.items():
        if str(env.get(key, "")) != want:
            env[key] = want
            changes.append(f"environment variable {key}={want}")
    if not env.get(ALIGNED_ENV):
        env[ALIGNED_ENV] = ALIGNED_DIR
        changes.append(f"environment variable {ALIGNED_ENV}={ALIGNED_DIR}")
    overrides = wine.get("overrides") if isinstance(wine.get("overrides"), dict) else {}
    if "ncrypt" in overrides:
        del overrides["ncrypt"]
        changes.append("DLL override for ncrypt removed (only Wine 8.3 needed it)")
    if "mscoree" in overrides and is_disabled(overrides["mscoree"]):
        del overrides["mscoree"]
        changes.append("DLL override that turned mscoree off removed")
    fixed = env_overrides_without_mscoree(env.get("WINEDLLOVERRIDES", ""))
    if fixed is not None:
        env["WINEDLLOVERRIDES"] = fixed
        changes.append("mscoree removed from WINEDLLOVERRIDES (it must stay on)")
    return changes


def dump_config(cfg, text):
    try:
        import yaml  # type: ignore
        return yaml.safe_dump(cfg, default_flow_style=False)
    except ImportError:
        pass
    # Without PyYAML only a config that the small reader reads back exactly
    # (one this patcher wrote) is rewritten, so nothing in it gets lost.
    body = [line for line in text.splitlines() if line.strip() and not line.lstrip().startswith("#")]
    if yaml_dump(yaml_load(text)) != body:
        raise CantRewrite("this Lutris config needs PyYAML (python3-yaml) to be changed safely")
    return "\n".join(yaml_dump(cfg)) + "\n"


def lutris_set(args):
    """Prints CHANGED lines (or UNCHANGED); FAIL lines and exit 3 if it can't."""
    path = os.path.join(args.games, f"{args.configpath}.yml")
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
        cfg = yaml_load(text)
    except (OSError, ValueError) as e:
        print(f"FAIL can't read {path}: {e}")
        sys.exit(3)
    changes = set_entry(cfg, args)
    if not changes:
        print("UNCHANGED")
        return
    try:
        body = dump_config(cfg, text)
    except CantRewrite as e:
        print(f"FAIL {e}. Change these in Lutris (Configure) yourself: {'; '.join(changes)}")
        sys.exit(3)
    if not args.dry_run:
        verb = "Written" if text.startswith("# Written by m3dr-linux-patcher") else "Changed"
        header = f"# {verb} by m3dr-linux-patcher {args.patcher_version} (https://github.com/kinragiez/m3dr-unix-patcher).\n"
        backup = f"{path}.m3dr-backup-{int(time.time())}"
        shutil.copy2(path, backup)
        with open(path + ".m3dr-new", "w", encoding="utf-8") as f:
            f.write(header + body)
        os.replace(path + ".m3dr-new", path)
        print(f"BACKUP {backup}")
    for change in changes:
        print(f"CHANGED {change}")


# ------------------------------------------------------------- runtime ----

class PE:
    def __init__(self, path):
        self.f = open(path, "rb")
        head = self.f.read(4096)
        nt = struct.unpack_from("<I", head, 0x3c)[0]
        if head[nt:nt + 4] != b"PE\0\0":
            raise ValueError("not a PE file")
        count = struct.unpack_from("<H", head, nt + 6)[0]
        opt_size = struct.unpack_from("<H", head, nt + 20)[0]
        sec = nt + 24 + opt_size
        self.sections = []
        for i in range(count):
            vsize, va, rsize, raw = struct.unpack_from("<IIII", head, sec + i * 40 + 8)
            chars = struct.unpack_from("<I", head, sec + i * 40 + 36)[0]
            self.sections.append((va, max(vsize, rsize), raw, rsize, chars))

    def read(self, rva, size):
        for va, vsize, raw, rsize, _ in self.sections:
            if va <= rva < va + vsize:
                if rva - va + size > rsize:
                    return b""
                self.f.seek(raw + rva - va)
                return self.f.read(size)
        return b""

    def code(self):
        for va, _, raw, rsize, chars in self.sections:
            if chars & 0x20000000:  # IMAGE_SCN_MEM_EXECUTE
                self.f.seek(raw)
                yield va, self.f.read(rsize)


def code_pattern(pat):
    """A WASD_* pattern as a regular expression ("??" matches any byte)."""
    return b"".join(b"." if t == "??" else re.escape(bytes.fromhex(t)) for t in pat.split())


def wasd_sites(pe):
    """Finds the WASD fix's code the way wasd.c does. Returns what of the
    movement code didn't match ("" if it all did), whether the moving and
    the stopping host checks were found, and — only when no layout matched —
    whether wasd.c's call-based host-check fallback would find its two sites
    (None: not tried; False: the shape changed; True: both sites would patch)."""
    code = list(pe.code())

    def in_section(rva, size, flags):
        return any(va <= rva and rva + size <= va + vsize and chars & flags == flags
                   for va, vsize, _, _, chars in pe.sections)

    def matches(rva, pat):
        return re.fullmatch(code_pattern(pat), pe.read(rva, len(pat.split())), re.S) is not None

    def find(pat, call_to=None):
        if call_to is None:
            rx = re.compile(code_pattern(pat), re.S)
            return [va + m.start() for va, data in code for m in rx.finditer(data)]
        rx = re.compile(rb"\xe8(?=(....)" + code_pattern(pat) + rb")", re.S)
        return [va + m.start() for va, data in code for m in rx.finditer(data)
                if va + m.start() + 5 + struct.unpack("<i", m.group(1))[0] == call_to]

    def fits(site, size):  # plan_patch: the new code fits into one aligned 8-byte block
        block = site & ~7
        return site - block + size <= 8 and in_section(block, 8, SCN_EXECUTE)

    def rip_load(rva):  # wasd.c: rip_load
        op = pe.read(rva, 7)
        if op[:2] == b"\xff\x15":
            return rva + 6 + struct.unpack_from("<i", op, 2)[0]
        if op[:3] in (b"\x48\x8b\x05", b"\x4c\x8b\x05"):
            return rva + 7 + struct.unpack_from("<i", op, 3)[0]
        return None

    flag_fn = find(WASD_FLAG_FN)
    flag_fn = flag_fn[0] if len(flag_fn) == 1 else None

    def host_check_calls():
        # wasd.c: find_host_checks_calls — from .343 on both host checks are
        # "call FLAG_FN; test al,al; je"; when no layout matches, the fallback
        # patches them. False: the shape changed or isn't unique; True: both
        # sites would patch.
        if flag_fn is None:
            return False
        calls = find(WASD_STOP_AFTER, flag_fn)
        head = len(WASD_STOP_HEAD.split())
        stop = calls[0] if len(calls) == 1 and calls[0] >= head and \
            in_section(calls[0] - head, head, SCN_EXECUTE) and matches(calls[0] - head, WASD_STOP_HEAD) else None
        if stop is None:
            return False
        sites = find(WASD_FLAG_TEST, flag_fn)
        if len(sites) != 2 or stop not in sites:
            return False
        move = sites[1] if sites[0] == stop else sites[0]
        return (fits(move, 5) or fits(move + 5, 2)) and (fits(stop, 5) or fits(stop + 5, 2))

    def find_move_as(layout):  # wasd.c: find_move_as
        anchor, anchor_code = layout["anchor"]
        if layout.get("anchor_call") and flag_fn is None:
            return "movement code", -1
        anchors = find(anchor_code, flag_fn) if layout.get("anchor_call") else find(anchor_code)
        start = anchors[0] - anchor if len(anchors) == 1 else -1
        if start < 0 or not in_section(start, layout["len"], SCN_EXECUTE) or \
                not all(matches(start + off, pat) for off, pat in layout["code"]):
            return "movement code", start
        slots = []
        for load, (offset, name) in zip(layout["slot_loads"], WASD_SLOTS):
            slot = rip_load(start + load)
            if slot is None or (slots and slot != slots[0] + offset) or not in_section(slot, 8, SCN_READ | SCN_WRITE):
                return name, start
            slots.append(slot)
        return "", start

    bad = "movement code"
    for layout in WASD_LAYOUTS:
        why, start = find_move_as(layout)
        if not why:
            break
        if why != "movement code":
            bad = why
    else:
        return bad, False, False, host_check_calls()
    moving = fits(start + layout["host"][0], layout["host"][1])
    calls = find(WASD_STOP_AFTER, flag_fn) if flag_fn is not None else []
    head = len(WASD_STOP_HEAD.split())
    stopping = len(calls) == 1 and calls[0] >= head and in_section(calls[0] - head, head, SCN_EXECUTE) and \
        matches(calls[0] - head, WASD_STOP_HEAD) and fits(calls[0], 5)
    return "", moving, stopping, None


def tv_store(data, i):
    """rebornmf.c: parse_store. (length, base, disp, size, reg or -1, imm) of
    "mov [base+disp8], imm/reg" at data[i], or None."""
    rex = data[i] if data[i] & 0xf0 == 0x40 else 0
    n = i + (1 if rex else 0)
    if rex & 8 or n + 3 > len(data):
        return None
    op, modrm, disp = data[n], data[n + 1], data[n + 2]
    if modrm & 0xc0 != 0x40 or modrm & 7 == 4:
        return None
    base, n = modrm & 7 | (rex & 1) << 3, n + 3
    if op in (0xc7, 0xc6):
        size = 4 if op == 0xc7 else 1
        if modrm & 0x38 or rex not in (0, 0x41) or n + size > len(data):
            return None
        return n + size - i, base, disp, size, -1, int.from_bytes(data[n:n + size], "little")
    if op in (0x89, 0x88):
        reg = modrm >> 3 & 7 | (rex & 4) << 1
        if op == 0x88 and not rex and reg >= 4:
            return None
        return n - i, base, disp, 4 if op == 0x89 else 1, reg, 0
    return None


def tv_xor_self(data, i):
    """rebornmf.c: parse_xor_self. (length, register) of "xor rN,rN" at data[i], or None."""
    rex = data[i] if data[i] & 0xf0 == 0x40 else 0
    n = i + (1 if rex else 0)
    if rex & 0x0a or n + 2 > len(data) or data[n] not in (0x31, 0x33) or data[n + 1] & 0xc0 != 0xc0:
        return None
    modrm = data[n + 1]
    if modrm >> 3 & 7 != modrm & 7 or bool(rex & 4) != bool(rex & 1):
        return None
    return n + 2 - i, modrm & 7 | (rex & 1) << 3


def tv_site(data, i):
    """rebornmf.c: match_site. (length, videoApi value) of the site at data[i], or None."""
    a = tv_store(data, i)
    if not a or a[2] != 0x20 or a[3] != 4 or a[4] >= 0:
        return None
    n, zero = i + a[0], -1
    x = tv_xor_self(data, n)
    if x:
        n, zero = n + x[0], x[1]
    b = tv_store(data, n)
    if not b or b[1] != a[1] or b[2] != 0x48 or b[3] != 4:
        return None
    n += b[0]
    c = tv_store(data, n)
    if not c or c[1] != a[1] or c[2] != 0x5c or c[3] != 1:
        return None
    n += c[0]
    if (b[5] != 0) if b[4] < 0 else (zero >= 0 and b[4] != zero):
        return None
    if (c[5] != 0) if c[4] < 0 else (c[4] != (zero if zero >= 0 else b[4])):
        return None
    return n - i, a[5]


def tv_apis(pe):
    """The videoApi values of the sites rebornmf.c's find_sites would find."""
    apis = []
    for va, data in pe.code():
        pos = 0
        while True:
            m = TV_SITE.search(data, pos)
            if not m:
                break
            site = tv_site(data, m.start()) if m.start() + 24 <= len(data) else None  # find_sites: SITE_MAX
            if site and site[1] <= 0xff:
                apis.append(site[1])
                pos = m.start() + site[0]
            else:
                pos = m.start() + 1
    return apis


def release_info(game_dir):
    files = sorted(glob.glob(os.path.join(game_dir, ".local", "installed-manifest*.json")), key=os.path.getmtime)
    for path in reversed(files):
        try:
            with open(path, encoding="utf-8") as f:
                payload = json.loads(base64.b64decode(json.load(f)["payload"]))
            return payload.get("releaseId", ""), payload.get("sequence")
        except (OSError, ValueError, KeyError):
            continue
    return "", None


def runtime(args):
    result = {"release": "", "native_sha256": "", "tested": False, "checks": [], "ok": True}
    result["release"], _ = release_info(args.game_dir)
    path = os.path.join(args.game_dir, NATIVE_DLL)
    if not os.path.isfile(path):
        result["checks"].append(["WARN", "runtime", "Match3D.Native.dll isn't there yet; the launcher downloads it "
                                 "on the first start. Run the check again after that."])
        out_json(result)
        return
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    result["native_sha256"] = h.hexdigest()
    if args.manifest:
        with open(args.manifest, encoding="utf-8") as f:
            tested = json.load(f).get("tested_runtime", [])
        result["tested"] = any(t.get("native_sha256") == result["native_sha256"] for t in tested)
    pe = PE(path)

    apis = tv_apis(pe)
    winrt = apis.count(2)
    if winrt == 2:
        result["checks"].append(["OK", "TV video", "the 2 places that pick the TV video backend are where expected"])
    elif winrt == 0 and apis.count(0) >= 2:
        result["checks"].append(["OK", "TV video", "the runtime already uses MediaFoundation; no patch needed"])
    else:
        result["checks"].append(["FAIL", "TV video", f"found {winrt} backend sites (expected 2): this runtime "
                                 "build changed, so TVs will stay on \"Loading video...\""])

    bad, moving, stopping, fallback = wasd_sites(pe)
    detail = f" ({bad})" if bad and bad != "movement code" else ""
    if not bad:
        result["checks"].append(["OK", "WASD keys", "found the movement code"])
        for what, ok in (("WASD moving in rooms you host", moving), ("WASD stopping in rooms you host", stopping)):
            result["checks"].append(["OK", what, "found the check to skip"] if ok else
                                    ["FAIL", what, "this runtime build changed; WASD stays off in rooms you host"])
    elif fallback:
        # wasd.c: find_move() matched no layout, but the call-based host-check
        # fallback still patches the two login-check calls.
        result["checks"].append(["WARN", "WASD keys", f"the movement code changed{detail}: the stuck "
                                 "Ctrl/Alt fix switches itself off, but the host-check fallback keeps "
                                 "WASD working in rooms you host — fallback in use, needs a new layout"])
    else:
        result["checks"].append(["FAIL", "WASD keys", f"the movement code changed{detail}; the stuck "
                                 "Ctrl/Alt fix and the host fix switch themselves off"])
    result["ok"] = all(c[0] == "OK" for c in result["checks"])
    out_json(result)


# ------------------------------------------------------- the game files ----
#
# Since December 2026 the website's "Download for Windows" ZIP holds only the
# launcher (Match3D Reborn.exe and .dll, for updating an old install). The
# full game is a separate ZIP whose link is in the launcher. A game folder has
# the launcher and a Data folder.

DOWNLOADS = "https://downloads.match3d.top/match3d-downloads"
# The update server the launcher reads from Data/projectchat.client.json.
# Installs from before December 2026 (game 303) point at the old one, which
# gets no new versions; the developers' own update tool switches them over.
CHANNEL_URL = DOWNLOADS + "/classic-v2/manifest.json"
CHANNEL_KEY = "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEUZRpuvopt7aX0prxwJLs/4lpLyM9yUFzHLwbVMrxwin2aORNBCYZdgeUul4nF0rwqTf9RPM/0z7oz1cSeZhuDQ=="
OLD_CHANNEL_URLS = (DOWNLOADS + "/updates/current/manifest.json",
                    "https://downloads.match3d.space/match3d-downloads/updates/current/manifest.json",
                    "https://reborn.match3d.space/updates/current/manifest.json")
OLD_CHANNEL_KEY = "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEQ5JeH31tMDcjhO1pSdqcED8REFAdYY9PTYoWl+Q+ApKapPZDCXIObev2VgGfDuEq/qD2J8P5UA2UaZyUwNYLpA=="
CLIENT_JSON = (os.path.join("Data", "projectchat.client.json"), "projectchat.client.json")
LAUNCHER_DLL = "Match3D Reborn.dll"
# The full game's ZIP when this patch was made. game-zip-url looks for a newer
# link in the newest launcher first.
GAME_ZIP_URL = DOWNLOADS + "/client/325/c29fb6d543a03125/Match3D-Reborn-Client.zip"
GAME_ZIP_RE = re.compile(re.escape(DOWNLOADS) + r"/client/\d+/[0-9a-f]{16}/Match3D-Reborn-Client\.zip")
USER_AGENT = "m3dr-patcher"  # the download server refuses Python's own


# Files that may be in a launcher-only folder the game goes into (.local: the
# launcher's logs and state).
KEEP_IN_GAME_DIR = {"m3dr-patcher", "m3dr-patcher-macos", ".DS_Store", ".local"}


def fail(msg):
    print(msg)
    sys.exit(1)


def gb(n):
    return f"{n / 1e9:.1f} GB"


def zip_kind(names):
    """("game" or "launcher", the folder inside the ZIP), or ("", "")."""
    exe = next((n for n in names if (n == EXE or n.endswith("/" + EXE)) and not n.startswith("__MACOSX/")), None)
    if exe is None:
        return "", ""
    top = exe[: -len(EXE)]
    return ("game" if any(n.startswith(top + "Data/") for n in names) else "launcher"), top


def folder_kind(d):
    if not os.path.isfile(os.path.join(d, EXE)):
        return ""
    return "game" if os.path.isdir(os.path.join(d, "Data")) else "launcher"


def listdir(d):
    try:
        return sorted(os.listdir(d))
    except OSError:
        return []


def find_game(args):
    """Prints "zip PATH" and "dir PATH" for the full game, "launcher-zip PATH"
    and "launcher-dir PATH" for the launcher alone, for the ZIPs in each DIR
    (or a ZIP given as DIR). Folders only inside --folders-in (Safari unpacks
    downloaded ZIPs there). A ZIP that opens is complete: browsers download
    under another name."""
    seen = set()
    for d in args.dirs:
        given = os.path.isfile(d)
        for name in [os.path.basename(d)] if given else listdir(d):
            path = os.path.realpath(os.path.join(os.path.dirname(d), name) if given else os.path.join(d, name))
            if path in seen:
                continue
            seen.add(path)
            if (given or name.lower().endswith(".zip")) and os.path.isfile(path):
                try:
                    with zipfile.ZipFile(path) as zf:
                        kind, _ = zip_kind(zf.namelist())
                except (OSError, zipfile.BadZipFile):
                    continue
                if kind:
                    print(("zip " if kind == "game" else "launcher-zip ") + path)
            elif args.folders_in and os.path.realpath(d) == os.path.realpath(args.folders_in) and os.path.isdir(path):
                for sub in [path] + [os.path.join(path, s) for s in listdir(path)]:
                    kind = folder_kind(sub) if os.path.isdir(sub) else ""
                    if kind:
                        print(("dir " if kind == "game" else "launcher-dir ") + sub)
                        break


def http(url, head=False, limit=64 << 20):
    """The body of url (bytes), or for head=True its size (int); None if it
    can't be fetched. curl or wget when there (a private Python may have no
    certificates), else urllib."""
    if shutil.which("curl"):
        cmd = ["curl", "-fsSL", "--connect-timeout", "15", "--max-time", "300", "-A", USER_AGENT]
        cmd += ["-I", url] if head else ["--max-filesize", str(limit), url]
    elif shutil.which("wget"):
        cmd = ["wget", "-q", "-T", "60", "-U", USER_AGENT] + (["-S", "--spider", url] if head else ["-O", "-", url])
    else:
        cmd = None
    try:
        if cmd:
            r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=330)
            if r.returncode != 0:
                return None
            if not head:
                return r.stdout
            sizes = re.findall(r"(?im)^\s*content-length:\s*(\d+)", (r.stdout + r.stderr).decode("latin-1"))
            return int(sizes[-1]) if sizes else None
        req = urllib.request.Request(url, method="HEAD" if head else "GET", headers={"User-Agent": USER_AGENT})
        with urllib.request.urlopen(req, timeout=60) as resp:
            return int(resp.headers.get("Content-Length") or 0) or None if head else resp.read(limit)
    except (OSError, ValueError, subprocess.SubprocessError):
        return None


def newest_game_zip_url():
    """The full game ZIP's link in the newest launcher on the update server."""
    data = http(CHANNEL_URL)
    try:
        payload = json.loads(base64.b64decode(json.loads(data)["payload"]))
        entry = next(f for f in payload["files"] if f["path"] == LAUNCHER_DLL)
        url = (f"{DOWNLOADS}/classic-v2/files/{urllib.parse.quote(LAUNCHER_DLL)}"
               f"?release={urllib.parse.quote(str(payload['releaseId']))}&sha256={entry['sha256']}")
    except (TypeError, ValueError, KeyError, StopIteration):
        return None
    dll = http(url)
    if not dll or hashlib.sha256(dll).hexdigest() != entry["sha256"].lower():
        return None
    # .NET keeps its strings in UTF-16, at even or odd offsets.
    for text in (dll.decode("utf-16-le", "ignore"), dll[1:].decode("utf-16-le", "ignore"), dll.decode("latin-1")):
        m = GAME_ZIP_RE.search(text)
        if m:
            return m.group(0)
    return None


def game_zip_url(args):
    """Prints "SIZE URL"; SIZE is 0 when the server can't be reached.
    M3DR_GAME_ZIP_URL (tests only) replaces the link."""
    if args.offline:
        print(0, GAME_ZIP_URL)
        return
    test_url = os.environ.get("M3DR_GAME_ZIP_URL")
    for url in [test_url] if test_url else dict.fromkeys(u for u in (newest_game_zip_url(), GAME_ZIP_URL) if u):
        size = http(url, head=True)
        if size:
            print(size, url)
            return
    print(0, GAME_ZIP_URL)


def existing_dir(d):
    d = os.path.abspath(d)
    while not os.path.isdir(d):
        d = os.path.dirname(d)
    return d


def free_space(args):
    need = {}
    for d, n in args.need:
        d = existing_dir(d)
        entry = need.setdefault(os.stat(d).st_dev, [0, shutil.disk_usage(d).free, d])
        entry[0] += int(n)
    short = [f"{gb(n)} free space in {d} (there is {gb(free)})" for n, free, d in need.values()
             if free < n + (512 << 20)]
    if short:
        fail("this needs " + " and ".join(short))


def unpack_game(args):
    dest = os.path.abspath(args.dest)
    try:
        zf = zipfile.ZipFile(args.zip)
    except (OSError, zipfile.BadZipFile) as e:
        fail(f"can't open {args.zip}: {e}")
    kind, top = zip_kind(zf.namelist())
    if kind != "game":
        fail(f"{args.zip} isn't the full game" + (" (it's only the game's launcher)" if kind else ""))
    members = [i for i in zf.infolist() if i.filename.startswith(top) and i.filename != top]
    # A folder with only the launcher in it (the website's ZIP) can take the
    # game: the game has the same files.
    in_zip = {i.filename[len(top):].split("/")[0] for i in members}
    extra = [n for n in listdir(dest) if n not in in_zip and n not in KEEP_IN_GAME_DIR] if os.path.isdir(dest) else []
    if os.path.exists(dest) and (not os.path.isdir(dest) or extra):
        fail(f"{dest} isn't an empty folder; choose a new or empty one")
    total = sum(i.file_size for i in members)
    parent = os.path.dirname(dest)
    os.makedirs(parent, exist_ok=True)
    free = shutil.disk_usage(parent).free
    if free < total + (256 << 20):
        fail(f"unpacking needs {gb(total)} free space in {parent}; there is {gb(free)}")
    # Unpacked next to the folder first, so a stopped unpack never looks like a game folder.
    work = dest + ".m3dr-unpacking"
    if os.path.lexists(work):
        shutil.rmtree(work)
    os.makedirs(work)
    root = os.path.realpath(work) + os.sep
    done, shown, tty = 0, 0, args.progress and sys.stderr.isatty()
    try:
        for info in members:
            target = os.path.realpath(os.path.join(work, info.filename[len(top):]))
            if not target.startswith(root):
                continue                                   # skip unsafe paths
            if info.is_dir():
                os.makedirs(target, exist_ok=True)
                continue
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with zf.open(info) as src, open(target, "wb") as out:   # zipfile checks each file's CRC
                shutil.copyfileobj(src, out, 1 << 20)
            done += info.file_size
            pct = done * 100 // max(total, 1)
            if args.progress and pct // 10 != shown // 10 or tty and pct != shown:
                sys.stderr.write(f"\r  - unpacked {pct}%" if tty else f"  - unpacked {pct}%\n")
                sys.stderr.flush()
                shown = pct
    except (zipfile.BadZipFile, zlib.error, EOFError) as e:
        shutil.rmtree(work, ignore_errors=True)
        fail(f"the ZIP is damaged ({e}); delete {args.zip} and download it again")
    except OSError as e:
        shutil.rmtree(work, ignore_errors=True)
        fail(f"couldn't unpack {args.zip}: {e}")
    if tty:
        sys.stderr.write("\n")
    if os.path.isdir(dest):
        for name in os.listdir(work):
            os.replace(os.path.join(work, name), os.path.join(dest, name))
        os.rmdir(work)
    else:
        os.rename(work, dest)
    print(dest)


def update_channel(args):
    """Prints current, old PATH, other URL or missing; with --switch, an old
    install's file gets the current server (a backup is kept): switched BACKUP."""
    path = next((p for p in (os.path.join(args.game_dir, c) for c in CLIENT_JSON) if os.path.isfile(p)), None)
    if not path:
        print("missing")
        return
    with open(path, "rb") as f:
        raw = f.read()
    try:
        cfg = json.loads(raw.decode("utf-8-sig"))
        upd = cfg.get("update") or {}
        url, key = upd.get("manifestUrl", ""), upd.get("publicKeySpki", "")
    except (ValueError, AttributeError):
        print("other unreadable")
        return
    if url == CHANNEL_URL and key == CHANNEL_KEY:
        print("current")
        return
    if url not in OLD_CHANNEL_URLS or key != OLD_CHANNEL_KEY:
        print("other " + (url or "none"))
        return
    if not args.switch:
        print("old " + path)
        return
    # Only the two values change; the rest of the file stays byte for byte.
    new = raw
    for old, cur in ((url, CHANNEL_URL), (key, CHANNEL_KEY)):
        quoted = json.dumps(old).encode()
        if new.count(quoted) != 1:
            fail(f"{path} doesn't look as expected; nothing changed")
        new = new.replace(quoted, json.dumps(cur).encode())
    check = json.loads(new.decode("utf-8-sig"))
    if check["update"] != dict(upd, manifestUrl=CHANNEL_URL, publicKeySpki=CHANNEL_KEY) or \
            {k: v for k, v in check.items() if k != "update"} != {k: v for k, v in cfg.items() if k != "update"}:
        fail(f"{path} doesn't look as expected; nothing changed")
    backup = path + ".before-m3dr-update-channel"
    if os.path.exists(backup):
        backup += time.strftime("-%Y%m%d-%H%M%S")
    shutil.copy2(path, backup)
    tmp = path + ".m3dr-new"
    with open(tmp, "wb") as f:
        f.write(new)
    os.replace(tmp, path)
    print("switched " + backup)


# ------------------------------------------------------------ registry ----

def reg_escape(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')


# The launcher draws its "Play automatically after updating" box as the text
# characters U+2610 (off) and U+2611 (on) in "Segoe UI". Wine has no Segoe UI,
# so GDI+ uses Wine's Tahoma, which has neither character: both states look
# like the same empty box. Wine fills characters a font lacks from the fonts in
# its font link (this key, "FILE,FAMILY" entries), so the patch adds fonts that
# have them to Tahoma's list: Linux ones first, then Mac ones. Wine skips the
# ones that aren't installed.
FONT_LINK_KEY = r"Software\Microsoft\Windows NT\CurrentVersion\FontLink\SystemLink"
TICK_FONTS = ["DejaVuSans.ttf,DejaVu Sans", "NotoSansSymbols2-Regular.ttf,Noto Sans Symbols2",
              "FreeSans.ttf,FreeSans", "Apple Symbols.ttf,Apple Symbols", "Arial Unicode.ttf,Arial Unicode MS"]
MAC_FONT_DIRS = ["/System/Library/Fonts", "/System/Library/Fonts/Supplemental", "/Library/Fonts"]


def reg_values(path, keys):
    """{key: {value name: the text after "name"=}} from a Wine registry file such as system.reg,
    for the KEYS asked for, all in lower case (keys that aren't there are left out)."""
    want = {k.lower() for k in keys}
    found, cur = {}, None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("["):
                k = line[1:line.find("]")].replace("\\\\", "\\").lower()
                cur = found.setdefault(k, {}) if k in want else None
            elif cur is not None:
                m = re.match(r'"((?:[^"\\]|\\.)*)"=(.*?)\s*$', line)
                if m:
                    cur[m.group(1).lower()] = m.group(2)
    return found


def reg_str(raw):
    """A string value (plain, str(2) or str(7)) from reg_values, unescaped (a list's strings end
    in NUL characters), or None."""
    m = re.match(r'(?:str(?:\([27]\))?:)?"(.*)"$', raw or "")
    if not m:
        return None
    return re.sub(r'\\(x[0-9a-fA-F]{1,4}|[0-7]{1,3}|.)', lambda e: (
        chr(int(e.group(1)[1:], 16)) if e.group(1)[0] == "x" else
        chr(int(e.group(1), 8)) if e.group(1)[0] in "01234567" else
        {"a": "\a", "b": "\b", "t": "\t", "n": "\n", "v": "\v", "f": "\f", "r": "\r",
         "e": "\x1b"}.get(e.group(1), e.group(1))), m.group(1))


def reg_dword(raw):
    m = re.match(r"dword:([0-9a-fA-F]{8})$", raw or "")
    return int(m.group(1), 16) if m else None


def wine_reg_string(path, key, name):
    """A string value from a Wine registry file (reg_str), or None."""
    return reg_str(reg_values(path, [key]).get(key.lower(), {}).get(name.lower()))


def tahoma_link(prefix):
    """The "FILE,FAMILY" entries of Tahoma's font link in the prefix ([] if none)."""
    value = wine_reg_string(os.path.join(prefix, "system.reg"), FONT_LINK_KEY, "Tahoma")
    return [e for e in (value or "").split("\0") if e]


def tick_font_lines(prefix, uninstall):
    """.reg lines that add TICK_FONTS to the end of Tahoma's font link, or take
    them out again; none when there's nothing to change. Wine writes that list
    itself when a prefix is made (and again when the code page or DPI
    changes), so the prefix's own list is kept and only ours are added."""
    try:
        entries = tahoma_link(prefix)
    except OSError:
        return []
    ours = {e.lower() for e in TICK_FONTS}
    new = [e for e in entries if e.lower() not in ours] + ([] if uninstall else TICK_FONTS)
    if new == entries:
        return []
    data = "hex(7):" + ",".join("%02x" % b for b in ("\0".join(new) + "\0\0").encode("utf-16-le")) if new else "-"
    return [f"[HKEY_LOCAL_MACHINE\\{FONT_LINK_KEY}]", f'"Tahoma"={data}', ""]


def tick_font(args):
    """ok, missing (Tahoma's font link lacks the fonts) or nofont (none of the
    fonts is installed, as far as fontconfig or the Mac's font folders tell)."""
    try:
        entries = {e.lower() for e in tahoma_link(args.prefix)}
    except OSError:
        entries = set()
    if not all(e.lower() in entries for e in TICK_FONTS):
        print("missing")
        return
    files = {e.split(",")[0].lower() for e in TICK_FONTS}
    if sys.platform == "darwin":
        have = {n.lower() for d in MAC_FONT_DIRS if os.path.isdir(d) for n in os.listdir(d)}
    else:
        try:
            out = subprocess.run(["fc-list", "--format", "%{file}\n"], capture_output=True, text=True, timeout=30).stdout
        except (OSError, subprocess.SubprocessError):
            print("ok")  # can't tell
            return
        have = {os.path.basename(p).lower() for p in out.splitlines()}
    print("ok" if files & have else "nofont")


# Microsoft Edge WebView2 in the prefix is optional ("m3dr-patcher webview2" installs it): the game
# shows Reborn Social and Browse poses in it. Wine 11.23 draws it only when msedgewebview2.exe
# sees Windows 8 (reg_file sets that in every prefix). Its installer also adds Microsoft Edge
# Update, which would run in the prefix at every game start (two scheduled tasks and the
# edgeupdate service) and update WebView2 past the tested version. docs/how-it-works.md, part 10.
WV2_CLIENT = r"Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
WV2_APPDEFAULTS = r"Software\Wine\AppDefaults\msedgewebview2.exe"
WV2_LOCATION = r"C:\Program Files (x86)\Microsoft\EdgeWebView\Application"
EDGE_SERVICES = ("edgeupdate", "edgeupdatem")
EDGE_TASKS = "MicrosoftEdgeUpdateTask*"


def webview2_state(prefix):
    """{"state", "version", "services"}. state: missing; or, with the version, broken (registered
    but its files are gone), blank (Wine draws it blank: no Windows 8 setting), updater (Microsoft
    Edge Update still runs in the prefix) or ok. services: Edge Update's services in the prefix."""
    machine = [f"Software\\Wow6432Node\\{WV2_CLIENT}", f"Software\\{WV2_CLIENT}"]
    services = [f"System\\ControlSet001\\Services\\{s}" for s in EDGE_SERVICES]
    out = {"state": "missing", "version": "", "services": []}
    try:
        hklm = reg_values(os.path.join(prefix, "system.reg"), machine + services)
    except OSError:
        return out
    try:
        hkcu = reg_values(os.path.join(prefix, "user.reg"), [f"Software\\{WV2_CLIENT}", WV2_APPDEFAULTS])
    except OSError:
        hkcu = {}
    out["services"] = [s for s in EDGE_SERVICES if f"system\\controlset001\\services\\{s}" in hklm]
    for regs, key in [(hklm, k) for k in machine] + [(hkcu, f"Software\\{WV2_CLIENT}")]:
        values = regs.get(key.lower(), {})
        version = reg_str(values.get("pv")) or ""
        if version and version != "0.0.0.0":
            break
    else:
        return out
    out["version"] = version
    location = reg_str(values.get("location")) or WV2_LOCATION
    exe = os.path.join(prefix, "drive_c", *location[3:].split("\\"), version, "msedgewebview2.exe")
    tasks = glob.glob(os.path.join(prefix, "drive_c", "windows", "system32", "tasks", EDGE_TASKS))
    auto = [s for s in out["services"]
            if reg_dword(hklm[f"system\\controlset001\\services\\{s}"].get("start")) == 2]
    if not location.lower().startswith("c:\\") or not os.path.isfile(exe):
        out["state"] = "broken"
    elif (reg_str(hkcu.get(WV2_APPDEFAULTS.lower(), {}).get("version")) or "").lower() != "win8":
        out["state"] = "blank"
    elif tasks or auto:
        out["state"] = "updater"
    else:
        out["state"] = "ok"
    return out


def webview2(args):
    """Prints the state and the version (webview2_state). --reg-out FILE also writes the .reg file
    that sets what WebView2 needs: Windows 8 for msedgewebview2.exe and Microsoft Edge Update's
    services started only on demand (the patcher deletes Edge Update's scheduled tasks itself)."""
    st = webview2_state(args.prefix)
    if args.reg_out:
        lines = ["Windows Registry Editor Version 5.00", "",
                 f"[HKEY_CURRENT_USER\\{WV2_APPDEFAULTS}]", '"Version"="win8"', ""]
        for s in st["services"]:
            lines += [f"[HKEY_LOCAL_MACHINE\\System\\CurrentControlSet\\Services\\{s}]", '"Start"=dword:00000003', ""]
        with open(args.reg_out, "w", encoding="utf-16") as f:
            f.write("\r\n".join(lines) + "\r\n")
    print(f"{st['state']} {st['version']}".strip())


def reg_file(args):
    """The .reg file that registers the TV handlers, or (--uninstall) removes
    them. Import it with "reg import FILE /reg:64": the paths below then name
    the 64-bit view and, under Wow6432Node, the 32-bit one."""
    dll = r"C:\windows\system32\rebornmf.dll"
    lines = ["Windows Registry Editor Version 5.00", ""]

    def drop(schemes, classes, clsids):
        for scheme in ("http:", "https:", "file:"):
            lines.extend([f"[{schemes}\\{scheme}]"] + [f'"{c}"=-' for c in clsids] + [""])
        for c in clsids:
            lines.extend([f"[-{classes}\\{c}]", ""])

    ours = OLD_HTTP_CLSIDS + [HTTP_CLSID, FILE_CLSID]
    # Removed first in both cases. Patch 1.0 wrote its keys to the 32-bit view
    # on Wine 8.3, where the 64-bit game doesn't look, and its http CLSID sorts
    # after Wine 11's own http handler.
    drop(SCHEMES32, CLASSES32, ours)
    drop(SCHEMES, CLASSES, ours if args.uninstall else OLD_HTTP_CLSIDS)
    if args.uninstall:
        lines += ["[-HKEY_CURRENT_USER\\Software\\Match3DRebornTV]", ""]
    else:
        for clsid, name in ((HTTP_CLSID, "Match3D Reborn TV http scheme handler"),
                            (FILE_CLSID, "Match3D Reborn TV backend switch (file: pass-through)")):
            key = f"{CLASSES}\\{clsid}"
            lines += [f"[{key}]", f'@="{reg_escape(name)}"', "",
                      f"[{key}\\InprocServer32]", f'@="{reg_escape(dll)}"', '"ThreadingModel"="Both"', ""]
        for scheme in ("http:", "https:"):
            lines += [f"[{SCHEMES}\\{scheme}]", f'"{HTTP_CLSID}"="Match3D Reborn TV http scheme handler"', ""]
        lines += [f"[{SCHEMES}\\file:]", f'"{FILE_CLSID}"="Match3D Reborn TV backend switch"', ""]
        lines += ["[HKEY_CURRENT_USER\\Software\\Match3DRebornTV]", f'"HelperCommand"="{reg_escape(args.helper)}"', ""]
        # WinForms in the launcher calls user32.GetThreadDpiHostingBehavior
        # (missing in Wine 8.3) unless the launcher sees Windows 8.1. Kept on
        # Wine 11.23, where it was tested that way.
        lines += ["[HKEY_CURRENT_USER\\Software\\Wine\\AppDefaults\\Match3D Reborn.exe]", '"Version"="win81"', ""]
        # WebView2 (Reborn Social, Browse poses) draws on Wine 11.23 only when it sees Windows 8.
        # Without WebView2 in the prefix this does nothing.
        lines += [f"[HKEY_CURRENT_USER\\{WV2_APPDEFAULTS}]", '"Version"="win8"', ""]
    if args.prefix:
        lines += tick_font_lines(args.prefix, args.uninstall)
    with open(args.out, "w", encoding="utf-16") as f:  # UTF-16 with BOM, like regedit
        f.write("\r\n".join(lines) + "\r\n")


def reg_sections(path):
    """{key in lower case: value names in lower case} from a Wine .reg file."""
    sections, cur = {}, None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("["):
                cur = sections.setdefault(line[1:line.find("]")].replace("\\\\", "\\").lower(), set())
            elif cur is not None and line.startswith('"'):
                cur.add(line[1:line.find('"', 1)].lower())
    return sections


def tv_handlers(args):
    """ok, old (patch 1.0's http CLSID), 32bit (only where the 64-bit game
    doesn't look; patch 1.0 did that on Wine 8.3) or missing."""
    try:
        sec = reg_sections(os.path.join(args.prefix, "system.reg"))
    except OSError:
        print("missing")
        return

    def registered(view, http):
        def has(scheme, clsid):
            key = f"software\\{view}microsoft\\windows media foundation\\schemehandlers\\{scheme}"
            return clsid.lower() in sec.get(key, set())
        return has("file:", FILE_CLSID) and has("http:", http) and has("https:", http)

    classes = all(f"software\\classes\\clsid\\{c.lower()}\\inprocserver32" in sec for c in (FILE_CLSID, HTTP_CLSID))
    if registered("", HTTP_CLSID) and classes:
        print("ok")
    elif any(registered("", c) for c in OLD_HTTP_CLSIDS):
        print("old")
    elif any(registered("wow6432node\\", c) for c in [HTTP_CLSID] + OLD_HTTP_CLSIDS):
        print("32bit")
    else:
        print("missing")


# ----------------------------------------------------------------- logs ----

def log_summary(args):
    user = os.environ.get("USER") or os.path.basename(os.path.expanduser("~"))
    # Wine 11 keeps the user's temp folder in AppData/Local/Temp, Wine 8.3 in Temp.
    home = os.path.join(args.prefix, "drive_c", "users", user)
    found = [p for p in (os.path.join(home, "AppData", "Local", "Temp", "rebornmf.log"),
                         os.path.join(home, "Temp", "rebornmf.log")) if os.path.isfile(p)]
    path = max(found, key=os.path.getmtime) if found else ""
    if not path:
        print("INFO no game session logged yet (start the game once)")
        return
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    start = max((i for i, l in enumerate(lines) if "tv patch: game process" in l), default=None)
    if start is None:
        print("INFO the log has no game session yet")
        return
    session = lines[start:]
    when = session[0][:8]
    text = "\n".join(session)

    def has(s):
        return s in text

    print(f"INFO last game session started at {when} (log: {path})")
    m = re.search(r"tv patch: (\d+) of (\d+) sites patched", text)
    if m and m.group(1) == m.group(2) != "0":
        print("OK   TV video backend switched to MediaFoundation")
    elif has("runtime changed - nothing patched"):
        print("FAIL TV video: the runtime build changed, the backend switch did nothing")
    elif has("tv patch: already applied"):
        print("OK   TV video: runtime already uses MediaFoundation")
    else:
        print("WARN TV video: the backend switch didn't run (was the game window opened?)")
    if not has("d3d bridge: installed"):
        print("WARN video picture bridge not installed")
    elif has("no keyed mutex here"):
        print("OK   video picture bridge installed (with its own keyed mutex, which DXVK-macOS lacks; "
              "copies every video frame)")
    elif has("bridging all of them"):
        print("OK   video picture bridge installed (copies every video frame: this Wine can't share them)")
    else:
        print("OK   video picture bridge installed")
    # The seeking hook is for Wine 8.3's media engine. Wine 11.23 seeks by
    # itself, so there the hook switches itself off ("seeking not added").
    if has("seeking added"):
        print("OK   video seeking added")
    elif args.native_seeking:
        print("OK   video seeking: Wine does it itself (the patch adds it only on Wine 8.3)")
    else:
        print("WARN video seeking not added")
    if has("host-check fallback in use"):
        print("WARN WASD host-check fallback in use (no layout for this build): WASD works in rooms "
              "you host, the Ctrl/Alt fix stays off; needs a new layout")
    elif has("wasd: host check skipped ("):
        print("OK   WASD works in rooms you host")
    elif has("runtime build differs"):
        print("FAIL WASD fix: the runtime build changed, the fix switched itself off")
    elif has("wasd: host check skipped in "):
        print("WARN WASD host check was only partly applied (check rebornmf.log)")
    elif has("REBORN_WASD_HOSTFIX=0"):
        print("INFO WASD host fix turned off with REBORN_WASD_HOSTFIX=0")
    # social.c: the Reborn Social button and Browse poses (build 360+) need WebView2. Without
    # it the patch opens the site in the browser; with it (it draws if Wine reports Windows 8
    # to msedgewebview2.exe) it keeps the game's picture off the view.
    wv2_views = set(re.findall(r"social: Reborn(Social|Library)View\d* opens in WebView2", text))
    if has("social: no WebView2 here, and the browser didn't start"):
        print("WARN the Reborn Social button couldn't start your web browser; "
              "open https://social.match3d.top/ yourself")
    elif wv2_views and has("the game draws WebView2's page itself"):
        pass   # on a Mac: reported with the pictures below
    elif wv2_views:
        names = " and ".join(n for k, n in (("Social", "Reborn Social"), ("Library", "Browse poses"))
                             if k in wv2_views)
        print(f"OK   {names} opened inside the game (WebView2)")
    elif has("social: the Reborn Social button opens") and "(WebView2 installed now)" in text:
        print("OK   WebView2 is installed: Reborn Social and Browse poses open inside the game")
    elif has("social: the Reborn Social button opens"):
        print("OK   the Reborn Social button opens social.match3d.top in your web browser")
    elif has("social: REBORN_SOCIAL_BROWSER=0"):
        print("INFO Reborn Social browser fallback turned off with REBORN_SOCIAL_BROWSER=0")
    elif re.search(r"social: .*the Reborn Social button stays as it is", text):
        print("WARN the Reborn Social button fallback didn't install (the game's code changed); "
              "open https://social.match3d.top/ yourself")
    # wv2mirror.c: Wine for macOS can't show WebView2's window over the game, so there the game
    # draws the page itself, from pictures Edge sends through WebView2's DevTools channel.
    def view_names(pattern):
        found = set(re.findall(pattern, text))
        return " and ".join(n for k, n in (("Social", "Reborn Social"), ("Library", "Browse poses"))
                            if k in found)
    shown = view_names(r"webview2: Reborn(Social|Library)View\d*: Edge's page shows in the game window")
    empty = view_names(r"webview2: Reborn(Social|Library)View\d*: no picture from Edge")
    if has("webview2: REBORN_WEBVIEW2_MIRROR=0"):
        print("INFO drawing WebView2's page in the game (Mac) is turned off with REBORN_WEBVIEW2_MIRROR=0")
    elif re.search(r"webview2: .*Reborn Social and Browse poses stay invisible", text):
        print("FAIL Reborn Social and Browse poses can't be shown on this Mac (the game's code changed)")
    elif has("the game draws WebView2's page itself"):
        if shown:
            print(f"OK   {shown} opened in the game (the patch draws the page on a Mac)")
        if empty:
            print(f"WARN {empty} stayed empty: Edge sent no picture")
        if has("can't decode Edge's picture"):
            print("WARN the patch couldn't read Edge's pictures: Reborn Social and Browse poses may stay empty")
        if has("can't create the window for Edge's page"):
            print("WARN the patch couldn't open its window for Reborn Social and Browse poses")
        if has("Edge may stop drawing"):
            print("WARN Edge's settings for the game couldn't be set: Reborn Social and Browse poses may "
                  "stay empty")
        if has("can't watch the game's clicks"):
            print("WARN after typing in Reborn Social, clicking the game may not give the keys back to it")
        if not (shown or empty):
            if wv2_views:
                print("WARN Reborn Social or Browse poses opened, but Edge sent no picture yet")
            else:
                print("OK   Reborn Social and Browse poses will be drawn by the game (WebView2 on a Mac)")
    # winhttp.c: Browse poses downloads with WinHTTP, which the runtime's socket filter stops
    # under Wine unless the patch connects it with ConnectEx. Patches before 1.4.1 also logged
    # the TV player's first, refused try to reach the helper on 127.0.0.1 as a failed download,
    # so a failure only counts when no download got through.
    if has("winhttp: a download couldn't connect") and not has("winhttp: a download connected"):
        print("WARN a Browse poses download couldn't reach match3d.top (check your connection)")
    elif has("winhttp: WinHTTP connects with ConnectEx"):
        print("OK   Browse poses can download the poses you pick")
    elif has("winhttp: REBORN_WINHTTP_CONNECTEX=0"):
        print("INFO Browse poses download fix turned off with REBORN_WINHTTP_CONNECTEX=0")
    elif has("Browse poses can't download"):
        print("WARN the Browse poses download fix didn't install; picked poses won't play")
    limits = re.findall(r"textures: limit was \d+ \([^)]*\), now \d+ \(([^)]*)\)", text)
    if has("textures: REBORN_TEXTURE_LIMIT=") and "isn't 0 to" in text:
        print("WARN REBORN_TEXTURE_LIMIT must be 0 (full size), 1 (half), 2 (quarter) or 3 (eighth)")
    elif re.search(r"textures: .*(nothing changed|stopped)", text):
        print("WARN texture limit (REBORN_TEXTURE_LIMIT): Unity's setting wasn't found or didn't take; "
              "textures stay full size")
    elif limits:
        print(f"OK   textures {limits[-1]} (REBORN_TEXTURE_LIMIT)")
    elif has("from the next frame on"):
        print("INFO texture limit (REBORN_TEXTURE_LIMIT) ready, not applied yet")
    # The player reloads a live stream right after it starts (hook_Load in
    # d3dbridge.c), which opens the link a second time; count each TV once.
    reloads = len(re.findall(r"rebornmf: player \d+: Load: reloading the live stream", text))
    # A TV started during a Twitch ad opens its link again once the stream is
    # on (livestream.c); that's another recording of the same stream.
    reloads += len(re.findall(r"rebornmf: player \d+: the stream is on after a Twitch ad, opening it again", text))
    opened = max(len(re.findall(r"rebornmf: open http", text)) - reloads, 0)
    ready = max(len(re.findall(r"rebornmf: ready http", text)) - reloads, 0)
    failed = len(re.findall(r"rebornmf: failed http", text))
    if opened:
        print(f"INFO TV links opened: {opened}, ready to play: {ready}, failed: {failed}")
    cleared = re.findall(r"tv lookups: deleted (\S+), left by a cut-off", text)
    if cleared:
        print(f"OK   TV lookups: deleted {len(cleared)} folder(s) a cut-off lookup left behind "
              "(they made every TV say \"video unavailable\")")
    if has("tv lookups: could not delete"):
        print("WARN TV lookups: a folder a cut-off lookup left behind couldn't be deleted, so every TV says "
              "\"video unavailable\"; close the game and delete the _ME*.tmp folder in the game folder's "
              ".local/tv-tools-cache/extract-312")
    timeouts = len(re.findall(r"no reply from helper", text))
    unreachable = len(re.findall(r"helper not reachable", text))
    if has("could not start helper"):
        print("FAIL the TV download helper didn't start; check python3 and ffmpeg (m3dr-patcher check)")
    elif unreachable and ready:
        # It was started but answered only after the DLL stopped waiting
        # (10 s before patch 1.2.0, 30 s since).
        print(f"WARN {unreachable} TV link(s) failed: the TV download helper wasn't answering yet; "
              "links opened later played")
    elif unreachable:
        print("FAIL the TV download helper didn't answer; check python3 and ffmpeg (m3dr-patcher check) "
              "and ~/.cache/match3d-reborn-tv/helper.log")
    elif timeouts:
        # rebornmf.dll before the fix gave up after Wine 11's 21 s default
        # while the helper was still downloading a long video.
        print(f"WARN {timeouts} TV link(s) failed because the patch stopped waiting for the download helper; "
              "the current patch waits until the video is ready (run: m3dr-patcher update)")
    elif re.search(r"rebornmf: helper: \d+ live streams are not supported", text):
        # A helper from before live-stream support (still running, or an old install)
        # answering the current DLL.
        print("WARN a TV link was a live stream (Twitch or YouTube live), which the patch running then couldn't play; "
              "if this shows again after your next game, close the game and run: m3dr-patcher update")
    elif re.search(r"rebornmf: helper: \d+", text):
        print("WARN the TV download helper couldn't get a link; see ~/.cache/match3d-reborn-tv/helper.log")
    # Live streams (Twitch, YouTube live): the helper records them and the DLL
    # plays the recording while it grows (livestream.c). A reload (see above)
    # opens a second recording, so reloads don't count as streams.
    live = len(re.findall(r"rebornmf: live \w+: playing the recording while it grows", text)) - reloads
    if live > 0:
        print(f"INFO live streams (Twitch, YouTube live) played: {live}")
    # Videos from an HLS link play while the helper downloads them (the game
    # gives up on a TV after 45 seconds, too soon for a long video).
    growing = len(re.findall(r"rebornmf: video \w+: playing the download while it grows", text))
    if growing:
        print(f"INFO videos played while downloading: {growing}")
    if re.search(r"rebornmf: player \d+: Load: not reloading the live stream again", text):
        print("WARN the video player kept restarting a live stream (more than 3 times in a minute); "
              "if a live TV froze, open the link again")
    if has("helper: bad live reply"):
        print("FAIL the TV download helper and the patch don't match; run: m3dr-patcher update")
    if re.search(r"rebornmf: (live|video) \w+: could not (reach the helper|start the hold thread)", text):
        print("WARN a TV lost its connection to the TV download helper and stopped after a short while")
    if re.search(r"rebornmf: live \w+: unknown media source", text):
        print("WARN a live stream was opened by an unknown Wine media source; it may stop after a few seconds")


# A TV link goes to the game's runtime (TvRunner312 in Match3D.Runtime.dll), which looks it up
# with Data/MediaTools/yt-dlp.exe and these options (the timeouts and retries are ours). When
# YouTube distrusts an internet connection, it answers such lookups with "Sign in to confirm
# you're not a bot" while a browser on the same connection still plays the video, and the TV
# says "video unavailable" before the patch is involved. tv-lookup runs one lookup the same way
# under the entry's Wine, so "check" can tell that apart from problems on this PC.
TV_TEST_URL = "https://www.youtube.com/watch?v=jNQXAC9IVRw"  # "Me at the zoo", YouTube's first video
TV_FORMAT = ("best[height<=720][vcodec^=avc1][acodec!=none]/best[height<=720][protocol^=m3u8][acodec!=none]/"
             "bestvideo[height<=720][vcodec^=avc1][protocol^=m3u8]+bestaudio[protocol^=m3u8]/"
             "best[height<=720][ext=mp4][acodec!=none]/best[height<=?720][ext=mp4][protocol^=http]"
             "[vcodec!^=?av01][vcodec!^=?av1][vcodec!^=?vp][acodec!=?none]")


def win_path(prefix, path):
    """path as the prefix's Windows programs see it (the drive with the longest match), or ""."""
    path = os.path.realpath(path)
    drives = os.path.join(prefix, "dosdevices")
    best, root = "", ""
    for name in sorted(os.listdir(drives)) if os.path.isdir(drives) else []:
        if len(name) != 2 or name[1] != ":" or not name[0].isalpha():
            continue
        target = os.path.realpath(os.path.join(drives, name)).rstrip("/")
        if (path == target or path.startswith(target + "/")) and (not best or len(target) > len(root)):
            best, root = name.upper(), target
    if not best:
        return ""
    return best + (path[len(root):].replace("/", "\\") or "\\")


def kill_marked(token):
    """Kills the yt-dlp and deno processes a timed-out lookup left running. Wine passes the
    environment on to child processes; a wineserver and Wine services that the lookup started
    have the mark too, so only these two programs are matched, by name."""
    mark = ("M3DR_TV_LOOKUP=" + token).encode()
    for pid in os.listdir("/proc") if os.path.isdir("/proc") else []:
        if not pid.isdigit():
            continue
        try:
            with open(f"/proc/{pid}/environ", "rb") as f:
                if mark not in f.read().split(b"\0"):
                    continue
            with open(f"/proc/{pid}/cmdline", "rb") as f:
                cmd = f.read().split(b"\0")[0].lower()
            if cmd.endswith((b"yt-dlp.exe", b"deno.exe")):
                os.kill(int(pid), signal.SIGKILL)
        except OSError:
            pass


def tv_lookup(args):
    tools = os.path.join(args.game_dir, "Data", "MediaTools")
    ytdlp, deno = os.path.join(tools, "yt-dlp.exe"), os.path.join(tools, "deno.exe")
    if not os.path.isfile(ytdlp):
        print("INFO not tested: the game has no Data/MediaTools/yt-dlp.exe (it comes with game updates)")
        return
    if not os.path.isfile(args.wine):
        print(f"INFO not tested: Wine not found ({args.wine})")
        return
    if not os.path.isfile(os.path.join(args.prefix, "system.reg")):  # Wine would make a new prefix
        print("INFO not tested: the Wine prefix doesn't exist")
        return
    win_ytdlp = win_path(args.prefix, ytdlp)
    if not win_ytdlp:
        print("INFO not tested: the game folder has no drive letter in the Wine prefix")
        return
    work = tempfile.mkdtemp(prefix="m3dr-tv-lookup.")
    if not win_path(args.prefix, work):  # a prefix without Z: sees only its own folders
        shutil.rmtree(work, ignore_errors=True)
        inside = os.path.join(args.prefix, "drive_c", "windows", "temp")
        if not os.path.isdir(inside):
            print("INFO not tested: the Wine prefix has no drive for a temporary folder")
            return
        work = tempfile.mkdtemp(prefix="m3dr-tv-lookup.", dir=inside)
    token = os.urandom(8).hex()
    name = " (\"Me at the zoo\")" if args.url == TV_TEST_URL else ""
    print(f"INFO looking up a test video{name} with the game's yt-dlp, as a TV does", flush=True)
    try:
        for d in ("temp", "deno"):
            os.mkdir(os.path.join(work, d))
        # Wine sets TEMP and TMP from the prefix's registry, whatever Linux says, so a batch
        # file sets them: yt-dlp unpacks itself there. Paths come in through the environment,
        # which Wine converts properly, and the batch file stays ASCII.
        js = ' --js-runtimes "deno:%M3DR_DENO%"' if os.path.isfile(deno) else ""
        bat = ("@echo off\r\n"
               'set "TEMP=%M3DR_TEMP%"\r\nset "TMP=%M3DR_TEMP%"\r\n'
               "set HTTP_PROXY=\r\nset HTTPS_PROXY=\r\nset ALL_PROXY=\r\nset PYTHON=\r\n"
               '"%M3DR_YTDLP%" --ignore-config --no-plugin-dirs --no-remote-components --no-cookies'
               " --no-cookies-from-browser --no-cache-dir --no-js-runtimes" + js +
               " --no-playlist --skip-download --dump-single-json --no-warnings --socket-timeout 15"
               " --retries 2 --extractor-retries 2 --use-extractors youtube.*,-generic"
               f' --format "{TV_FORMAT}" "%M3DR_URL%"\r\n')
        with open(os.path.join(work, "lookup.bat"), "w", newline="") as f:
            f.write(bat)
        env = dict(os.environ, WINEPREFIX=args.prefix, WINEDEBUG="-all",
                   WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d", M3DR_TV_LOOKUP=token,
                   M3DR_TEMP=win_path(args.prefix, os.path.join(work, "temp")), M3DR_YTDLP=win_ytdlp,
                   M3DR_DENO=win_path(args.prefix, deno), M3DR_URL=args.url,
                   DENO_DIR=win_path(args.prefix, os.path.join(work, "deno")), DENO_NO_UPDATE_CHECK="1")
        # The lookup draws nothing. Under a Wine virtual desktop, each program Wine starts sets up
        # OpenGL (EGL), the first one (start.exe) in 32 bits, and 32-bit Mesa can abort there
        # with std::bad_alloc before yt-dlp starts. Pointing EGL at no driver skips that.
        env["__EGL_VENDOR_LIBRARY_FILENAMES"] = os.path.join(work, "no-egl.json")
        for attempt in (1, 2):
            # Output goes to files: a wineserver that this run starts keeps pipes open after it ends.
            started, timed_out = time.monotonic(), False
            with open(os.path.join(work, "out"), "w+b") as fo, open(os.path.join(work, "err"), "w+b") as fe:
                p = subprocess.Popen([args.wine, "cmd", "/c", "lookup.bat"], cwd=work, env=env,
                                     stdin=subprocess.DEVNULL, stdout=fo, stderr=fe)
                try:
                    p.wait(timeout=args.timeout)
                except subprocess.TimeoutExpired:
                    timed_out = True
                    p.kill()
                    p.wait()
                    for _ in range(2):  # yt-dlp may have been starting deno
                        kill_marked(token)
                        time.sleep(0.5)
                secs = time.monotonic() - started
                fo.seek(0)
                fe.seek(0)
                out, err = fo.read(), fe.read()
            # Wine itself stopped before yt-dlp said anything: once more.
            wine_died = (not timed_out and not out.strip() and b"ERROR:" not in err and b"[PYI-" not in err
                         and re.search(rb"terminate called|std::bad_alloc|Unhandled exception", err))
            if not wine_died:
                break
    finally:
        shutil.rmtree(work, ignore_errors=True)
    try:
        info = json.loads(out.decode("utf-8", "replace"))
    except ValueError:
        info = None
    if isinstance(info, dict) and (info.get("url") or info.get("requested_formats")):
        print(f"OK   YouTube lookups work: the game's yt-dlp found the test video in {secs:.0f} seconds")
        return
    lines = [l.strip() for l in err.decode("utf-8", "replace").splitlines() if l.strip()]
    error = next((l for l in lines if l.startswith("ERROR:")), "")
    pyi = next((l for l in lines if "[PYI-" in l), "")
    msg = re.sub(r"^ERROR:\s*", "", error)[:200]
    if timed_out:
        print(f"WARN the test lookup took longer than {args.timeout} seconds; the game gives up on a TV link "
              "after 45, so its TVs would say \"video unavailable\"")
    elif wine_died:  # the game starts yt-dlp itself, without this step
        print(f"INFO not tested: Wine stopped while starting the test lookup, before yt-dlp ran "
              f"({lines[-1][:120] if lines else 'no message'}). Run the check again")
    elif re.search(r"not a bot", error, re.I):
        print("WARN YouTube refuses the game's video lookups from this internet connection right now (\"Sign in "
              "to confirm you're not a bot\"), so most YouTube links on TVs say \"video unavailable\". That's "
              "YouTube's decision, not the patch: Windows players on the same connection get the same. It "
              "usually clears by itself; restarting your router can help if that gives you a new internet "
              "address. Twitch links still work")
    elif "Requested format is not available" in error:
        print("WARN YouTube found the test video but offered no version the game can play (\"Requested format "
              "is not available\"). YouTube's bot check can cause this too. If it lasts, the game's yt-dlp may "
              "be too old for YouTube, and only a game update fixes that")
    elif pyi or not lines and not out:
        print(f"FAIL the game's yt-dlp.exe doesn't start under Wine ({pyi[:200] or 'no output'}), so every TV "
              "link says \"video unavailable\". Open an issue with \"m3dr-patcher report\"")
    elif re.search(r"Unable to download (webpage|API)|getaddrinfo|resolve|timed out|unreachable|"
                   r"Connection (refused|reset|aborted)|TransportError", error, re.I):
        print(f"WARN couldn't reach YouTube for the test lookup: {msg}")
    else:
        print(f"WARN the game's yt-dlp couldn't look up the test video: {msg or (lines[-1][:200] if lines else 'no answer')}")


def vercmp(args):
    def key(v):
        return [int(x) if x.isdigit() else x for x in re.split(r"[.\-]", v.lstrip("v"))]
    a, b = key(args.a), key(args.b)
    print((a > b) - (a < b))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("lutris-paths"); s.add_argument("--kind", default="native"); s.set_defaults(
        fn=lambda a: print("\n".join(f"{k}={json.dumps(v)}" for k, v in lutris_paths(a.kind).items())))
    s = sub.add_parser("lutris-find"); s.add_argument("--db"); s.add_argument("--games"); s.add_argument("--game-dir", default="")
    s.set_defaults(fn=lutris_find)
    s = sub.add_parser("lutris-add")
    for opt in ("--db", "--games", "--game-dir", "--prefix", "--wine-version", "--dxvk", "--patcher-version"):
        s.add_argument(opt, required=True)
    s.set_defaults(fn=lutris_add)
    s = sub.add_parser("lutris-remove"); s.add_argument("--db"); s.add_argument("--games"); s.add_argument("--id", type=int)
    s.set_defaults(fn=lutris_remove)
    s = sub.add_parser("lutris-check"); s.add_argument("--games"); s.add_argument("--configpath"); s.add_argument("--wine-dir", default="")
    s.add_argument("--runtime-dir", default="")
    s.add_argument("--route", choices=("new", "legacy", "other"), default="new")
    s.set_defaults(fn=lutris_check)
    s = sub.add_parser("lutris-set"); s.add_argument("--games", required=True); s.add_argument("--configpath", required=True)
    s.add_argument("--patcher-version", required=True); s.add_argument("--wine-version", default="")
    s.add_argument("--prefix", default=""); s.add_argument("--dry-run", action="store_true")
    s.set_defaults(fn=lutris_set)
    s = sub.add_parser("runtime"); s.add_argument("--game-dir", required=True); s.add_argument("--manifest")
    s.set_defaults(fn=runtime)
    s = sub.add_parser("reg-file"); s.add_argument("--out", required=True); s.add_argument("--helper", default="")
    s.add_argument("--prefix", default=""); s.add_argument("--uninstall", action="store_true"); s.set_defaults(fn=reg_file)
    s = sub.add_parser("tv-handlers"); s.add_argument("--prefix", required=True); s.set_defaults(fn=tv_handlers)
    s = sub.add_parser("tick-font"); s.add_argument("--prefix", required=True); s.set_defaults(fn=tick_font)
    s = sub.add_parser("webview2"); s.add_argument("--prefix", required=True); s.add_argument("--reg-out", default="")
    s.set_defaults(fn=webview2)
    s = sub.add_parser("log-summary"); s.add_argument("--prefix", required=True)
    s.add_argument("--native-seeking", action="store_true"); s.set_defaults(fn=log_summary)
    s = sub.add_parser("tv-lookup"); s.add_argument("--wine", required=True); s.add_argument("--prefix", required=True)
    s.add_argument("--game-dir", required=True); s.add_argument("--url", default=TV_TEST_URL)
    s.add_argument("--timeout", type=int, default=60); s.set_defaults(fn=tv_lookup)
    s = sub.add_parser("find-game"); s.add_argument("dirs", nargs="+"); s.add_argument("--folders-in", default="")
    s.set_defaults(fn=find_game)
    s = sub.add_parser("game-zip-url"); s.add_argument("--offline", action="store_true"); s.set_defaults(fn=game_zip_url)
    s = sub.add_parser("free-space"); s.add_argument("--need", nargs=2, action="append", required=True, metavar=("DIR", "BYTES"))
    s.set_defaults(fn=free_space)
    s = sub.add_parser("unpack-game"); s.add_argument("--zip", required=True); s.add_argument("--dest", required=True)
    s.add_argument("--progress", action="store_true"); s.set_defaults(fn=unpack_game)
    s = sub.add_parser("update-channel"); s.add_argument("--game-dir", required=True); s.add_argument("--switch", action="store_true")
    s.set_defaults(fn=update_channel)
    s = sub.add_parser("vercmp"); s.add_argument("a"); s.add_argument("b"); s.set_defaults(fn=vercmp)
    args = p.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
