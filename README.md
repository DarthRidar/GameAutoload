# GameAutoload  `BETA`

<img src="tile/icon0.png" width="160" alt="GameAutoload-Symbol">

> **Beta-Software.** In Entwicklung, kann Fehler enthalten. Nutzung auf eigene Gefahr.

Startet Payloads auf einer gejailbreakten **PS5** automatisch, sobald ein bestimmtes Spiel geöffnet wird.
Ein Hintergrunddienst (Payload für das [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk))
mit eingebauter Weboberfläche auf Port **9479**.

- **Port:** 9479 (Weboberfläche)
- **Firmware:** getestet auf 13.60
- **Updates:** in Payload Manager NG `https://github.com/DarthRidar/GameAutoload` als Quelle hinzufügen –
  jede neue Version erscheint als Release und wird dort als Update angeboten.

Beispiel: SnowRunner (`PPSA04930`) wird gestartet → GameAutoload schickt
`SchneekettenMOD_vX.X.X.elf` an den ELF-Loader.

## Was es macht

- Erkennt laufende Spiele über `/mnt/sandbox/<TITLEID>_000` (prüft alle 0,5 s)
- **Spielauswahl:** liest die installierten Spiele (intern und erweiterter Speicher, PS5 und PS4) mit Name und Symbol aus –
  Spiel antippen statt Title-ID eintippen; Suche, „Neu einlesen“ und manuelle Title-ID als Rückfall
- **Mehrere Payloads pro Spiel:** eine Karte je Spiel, Payloads per Auswahlliste hinzufügen, Reihenfolge mit ▲/▼ –
  sie starten in dieser Reihenfolge (mind. 0,3 s Abstand), jede einzeln an/aus schaltbar
- **Überwachung:** vor jedem Start prüft GameAutoload, ob die Payload schon läuft, und startet sie dann nicht doppelt.
  Erkannt wird sie (1) als von GameAutoload gestarteter Prozess, (2) an einem Prozess mit passendem Namen
  (Dateiname ohne Version, auch gekürzt) oder (3) an ihrem belegten Port – eingetragen oder bekannt
  (ftpsrv 2121, shsrv 2323, klogsrv 3232, websrv 8080, GWEN-RePLAY 8787, SchneekettenMOD 9478).
  **PS5 Overlay (ps5-overlay-kus)** schleust sich in die PS5-Oberfläche ein und beendet seinen Lader – es wird über
  `/data/overlay/running.txt` und seinen Web-Port (8585, ggf. 8282/8989/9876) erkannt und beim Spielende über
  `/api/unload` sauber entladen, wenn GameAutoload es gestartet hat.
  Die Oberfläche zeigt bei jeder Payload live „● läuft“ bzw. „○ läuft nicht“ mit Grund und PID.
- **Kein Doppelstart:** eine gerade gesendete Payload gilt 15 s lang als „wird gestartet“; verschwindet ein Spiel nur kurz
  (z. B. beim Laden), gilt es erst nach 4 s als beendet.
- **Payloads enden mit dem Spiel:** wird das Spiel geschlossen, beendet GameAutoload genau die Prozesse, die es für dieses
  Spiel gestartet hat (erst sauber per SIGTERM, nach 5 s notfalls hart). Pro Payload abschaltbar („Läuft weiter“).
  Payloads, die schon vorher liefen (z. B. per Port-Sperre übersprungen), bleiben unberührt.
- „Jetzt starten“ startet alle aktiven Payloads eines Spiels zum Testen
- Pfad darf eine `.elf` **oder ein Ordner** sein – dann wird die neueste `.elf` darin genommen
  (z. B. `/data/pldmgr/payloads/SchneekettenMOD/`, bleibt nach Updates gültig)
- Optionale Verzögerung pro Payload in Sekunden (z. B. 10 oder 2,5); wird das Spiel vorher beendet, entfällt der Start.
  Änderungen in der Oberfläche werden automatisch gespeichert
- Optionale Port-Sperre: ist der Port schon belegt (Dienst läuft bereits), wird nicht erneut gestartet
- Weboberfläche: laufende Spiele (mit „+ Regel“), Regeln bearbeiten, „Jetzt starten“ zum Testen, Protokoll
- Auswahl aller Payloads aus Payload Manager NG – aus Repos (`payloads/repo/`), hochgeladene (`payloads/local/`),
  alte Ordner (`payloads/<Name>/`) und vom USB-Stick (`/mnt/usbN/pldmgr/`), mit Namen aus `meta.json`
- Update-Hinweis in der Oberfläche (vergleicht mit der Datei `VERSION` in diesem Repository)
- Läuft dauerhaft, bis in der Oberfläche **Beenden** gedrückt wird

Die Oberfläche nutzt die volle Breite: auf dem Fernseher stehen Spiele nebeneinander, rechts Status,
Browser-Ansicht und Protokoll; auf schmalen Bildschirmen wird alles untereinander angeordnet.

## Medien-Kachel auf der PS5

Jedes Release enthält zusätzlich **`GameAutoload_PS5.pkg`** – eine Kachel für die PS5-Startseite
(Bereich **Medien**, Titel-ID `GAAL00001`). Sie öffnet im PS5-Browser `http://127.0.0.1:9479/`,
also die Oberfläche von GameAutoload direkt auf der Konsole, bedienbar mit dem Controller
(Steuerkreuz + ✕). Das PKG muss nur einmal installiert werden (z. B. über PS5Upload oder einen
PKG-Installer); bei Updates von GameAutoload bleibt die Kachel gleich.

Die Kachel startet die Payload nicht selbst – GameAutoload muss laufen (Autoload im Payload Manager NG).

## Einrichten

1. `GameAutoload_vX.X.X.elf` (aus den Releases) in den Payload Manager kopieren
   (`/data/pldmgr/payloads/GameAutoload/`, z. B. per `make deploy`)
2. In **Payload Manager NG → Autoload** eintragen, damit es nach jedem Jailbreak mitstartet
3. Auf der PS5 die Kachel **GameAutoload** (Medien) öffnen oder im Browser `http://<PS5-IP>:9479/`, **+ Spiel hinzufügen** und das Spiel aus der Liste wählen
4. Payload auswählen, mit **+ Payload** weitere hinzufügen, **Speichern**

## Dateien in `/data/GameAutoload/`

| Datei | Inhalt |
|---|---|
| `rules.txt` | eine Zeile je Payload: `an\|TITLEID\|Name\|Pfad\|Verzögerung ms\|Port\|mit Spiel beenden (1/0)` – gleiche TITLEID = mehrere Payloads, Reihenfolge = Startreihenfolge |
| `loader.txt` | anderer Port des ELF-Loaders (Standard `9021`) |
| `events.log` | Ereignisprotokoll |
| `alive.txt` | Lebenszeichen bzw. „sauber …“ nach regulärem Ende |

Beispiel `rules.txt`:

```
1|PPSA04930|SnowRunner|/data/pldmgr/payloads/SchneekettenMOD/|0|9478
```

## Bauen

```sh
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make                 # GameAutoload_v<Version>.elf
make deploy          # per FTP in den Payload Manager (PS5_HOST=…)
make test            # direkt an Port 9021 senden
make host            # Linux-Testversion
GAMEAUTOLOAD_BASE=/tmp/ga GAMEAUTOLOAD_SANDBOX=/tmp/sb ./GameAutoload.host
```

GitHub Actions baut bei jedem Push. Gibt es zur Version in `VERSION` noch kein Release, wird automatisch
ein Release `vX.Y.Z (Beta)` mit `.elf`, `.elf.json` und der Kachel `GameAutoload_PS5.pkg` erstellt und als *Latest* markiert
(kein Pre-Release, sonst sieht Payload Manager NG es nicht). Neue Version = `VERSION` erhöhen und pushen.

## Hinweise

- Payloads, die Payload Manager NG startet, heißen als Prozess `payload.elf` (sofern sie sich nicht selbst benennen).
  Solche Payloads erkennt die Überwachung nur über ihren Port – bei unbekannten Payloads den Port im Feld **Port** eintragen.
- GameAutoload startet Payloads über den Pfad-Modus des ELF-Loaders (`file:/pfad/x.elf`). Dann trägt der Prozess den
  Dateinamen und lässt sich dem Spiel zuordnen. Ältere Loader ohne diesen Modus bekommen die Datei wie bisher als Bytes.

- Der Start erfolgt, sobald das Spiel läuft – Payloads, die *vor* dem Laden der Spieldaten etwas
  ändern müssen, sollten selbst dauerhaft laufen oder die Verzögerung 0 nutzen.
- Beim Start von GameAutoload bereits laufende Spiele lösen nichts aus.

## Lizenz

GameAutoload steht unter der **GNU General Public License v3.0 oder neuer** (`LICENSE`).
