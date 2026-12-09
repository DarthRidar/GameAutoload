#!/usr/bin/env python3
"""Erzeugt die Beschreibungsdatei fuer den Payload Manager (<datei>.elf.json).
Aufruf: mkjson.py <gebaute.elf> <Dateiname auf der PS5>"""
import hashlib, json, sys, time
elf, name = sys.argv[1], sys.argv[2]
ver = open("VERSION").read().strip()
data = open(elf, "rb").read()
json.dump({
    "name": "GameAutoload",
    "filename": name,
    "url": "https://github.com/DarthRidar/GameAutoload",
    "source": "local",
    "source_direct": "Local",
    "description": "Startet Payloads automatisch beim Spielstart (Oberflaeche: Port 9479)",
    "last_update": time.strftime("%Y-%m-%d"),
    "version": "v" + ver,
    "checksum": hashlib.sha256(data).hexdigest(),
    "category": "Utilities & Tools",
    "downloaded_at": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
    "install_source": "local",
    "install_source_detail": "make deploy",
    "source_name": "Local",
}, open(name + ".json", "w"), indent=2)
print("  %s  sha256 %s" % (name, hashlib.sha256(data).hexdigest()[:16]))
