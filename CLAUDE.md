# PS5-Payload – Grundregeln (gelten für dieses Repo)

Sprache: Kommunikation, Kommentare, UI-Texte, Commit-Nachrichten und Doku auf **Deutsch**.
In C-Kommentaren und Benachrichtigungen ohne Umlaute schreiben (ae/oe/ue), in HTML/README mit Umlauten.

## Zielsystem
- PS5 mit Jailbreak, Firmware 13.60, dauerhaft offline. Kein etaHEN – Payloads startet **Payload Manager NG** (pldmgr).
- ELF-Loader: `127.0.0.1:9021`. Payload-Ordner: `/data/pldmgr/payloads/<Name>/` mit `<Name>_vX.Y.Z.elf` + `.elf.json`.
- Eigene Daten einer Payload liegen in `/data/<Name>/` (nie direkt in `/data/` streuen).
- Spielerkennung: `/mnt/sandbox/<TITLEID>_000` existiert, solange das Spiel läuft. `NPXS*` = System.
- Payloads an elfldr als `file:/pfad/x.elf?pipe=0\n` schicken (Prozess heißt dann wie die Datei); rohe Bytes nur als Rückfall
  (dann heißt jeder Prozess `payload.elf`). Prozesse über `sysctl(KERN_PROC)`; Identität = PID + Startzeit, Zombies = beendet.

## Aufbau einer Payload (immer gleich)
- Eine Datei `main.c` (C, ps5-payload-sdk), Build mit `-DPS5_BUILD -DVERSION=\"…\"`.
  PS5-spezifisches (z. B. `sceKernelSendNotificationRequest`) in `#ifdef PS5_BUILD`, damit `make host` unter Linux baut.
- Kopfkommentar: was die Payload tut, Port der Oberfläche, Liste aller Dateien in `/data/<Name>/`.
- Hintergrunddienst: `setsid()`, SIGHUP ignorieren, SIGTERM/SIGINT = sauber beenden, SIGPIPE ignorieren.
- Der HTTP-Port ist zugleich **Sperre gegen Doppelstart** (bind schlägt fehl → Benachrichtigung „Laeuft bereits“, Ende).
- Läuft dauerhaft, bis **Beenden** in der Oberfläche (`POST /api/quit`) oder SIGTERM.
- `notify()` = PS5-Benachrichtigung mit App-Name + Eintrag in `events.log`.
- `events.log` (auf ca. 24 KB begrenzt, alte Hälfte → `.alt`), `alive.txt` alle 10 s, „sauber <Zeit>“ beim regulären Ende;
  beim Start wird erkannt, ob der vorige Lauf abgebrochen ist.
- Umgebungsvariablen `<NAME>_BASE`, `<NAME>_SANDBOX`, `<NAME>_PORT` für Host-Tests.

## Oberfläche
- Eingebaute Web-UI: `ui.html` → `ui.h` (per `mkui.py`), ausgeliefert auf `/`, Daten über `/api/state` (JSON).
- Stil: dunkel, viel Blau (wie ProsperoEden, nur blauer), Karten, Variablen `--bg/--card/--line/--blue/--ice`.
- Steuerkreuz-Navigation (`nav()`), damit die Seite im PS5-Browser mit dem Controller bedienbar ist.
- Update-Hinweis: vergleicht mit `VERSION` auf `raw.githubusercontent.com/DarthRidar/<Repo>/main/VERSION`.
- **Beta**-Kennzeichnung in Titel, UI, README und Releases.
- Layout für den Fernseher: volle Breite (max. ~1840 px), Inhalte nebeneinander (Karten-Raster, Seitenleiste),
  unter ~1250 px untereinander. Nicht alles hochkant stapeln.
- Texte mit Umlauten erzeugt die Oberfläche; der C-Dienst liefert für Meldungen an die UI Kürzel.
- Keine `confirm`/`prompt`/`alert` – der PS5-Browser unterdrückt sie teils; eigene Dialoge (`ask()`) verwenden.
- Medien-Kachel: `tile/param.json` (eigene Titel-ID, `deeplinkUri` = `http://127.0.0.1:<Port>/`) + `tile/icon0.png` (512×512,
  Quelle `icon.svg`); die CI baut daraus mit kvnhrt/ps5-browser-app `<Name>_PS5.pkg` und hängt es an jedes Release.

## Lizenz
- GameAutoload ist **GPL-3.0-or-later**. Neue Dateien mit `SPDX-License-Identifier`.
- Keine Fremd-Payloads einbetten, die in die PS5-Oberfläche (ShellUI) eingreifen – die Vollbild-Funktion
  (ps5-web-browser-fullscreen) war unzuverlässig und wurde in v0.8.0 entfernt.

## Überwachung
- Vor jedem Start prüfen, ob die Payload schon läuft: selbst gestartet (PID+Startzeit) → Prozessname (Stamm ohne
  Version/.elf, gekürzte Namen) → Port (eingetragen oder `KNOWN[]`, ggf. aus Statusdatei). Nie doppelt starten, Fremdes nie beenden.
- Bekannte Payloads in `KNOWN[]` (main.c): Präfix, Port, optional Statusdatei `<pid> <port>` und HTTP-Befehl zum Entladen –
  nötig für Payloads, die sich in einen anderen Prozess einschleusen (z. B. ps5-overlay-kus in SceShellUI), weil deren
  Lader-Prozess sofort endet. Eigene Payloads mit fester Port-Nummer dort aufnehmen.

## Build & Release
- `VERSION`-Datei (z. B. `0.1.0`) ist die einzige Versionsquelle. Payload-Datei heißt immer `<Name>_vX.Y.Z.elf`.
- Makefile-Ziele: `all`, `deploy` (FTP Port 2121 in den pldmgr-Ordner, alte Versionen löschen, `.elf.json` per `mkjson.py`),
  `test` (socat → 9021), `host`, `clean`.
- GitHub Actions: SDK von `ps5-payload-dev/sdk` (latest) laden, bauen, Artefakt hochladen.
  Jeder Push auf main mit neuer `VERSION` erzeugt automatisch Tag + Release „vX.Y.Z (Beta)“ mit `.elf` + `.elf.json`,
  **`prerelease: false`, `make_latest: true`** – Payload Manager NG liest nur das neueste (Latest-)Release für Auto-Updates.
- Jede veröffentlichte Änderung bekommt eine neue Version (VERSION erhöhen), damit sie als Release erscheint.
- README nennt Port und getestete Firmware (Payload Manager NG schlägt daraus Port/Kategorie vor).
- Vor dem Commit: `make host` ohne Warnungen und ein kurzer Host-Test mit simuliertem `/mnt/sandbox` und Loader-Port.
