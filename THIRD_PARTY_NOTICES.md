# Hinweise zu eingebetteter Software

GameAutoload steht unter der **GNU General Public License v3.0 oder neuer** (siehe `LICENSE`).

## ps5-web-browser-fullscreen

GameAutoload enthält die Payloads `web-browser-fullscreen.elf` und `web-browser-restore.elf`, unverändert gebaut aus
<https://github.com/owendswang/ps5-web-browser-fullscreen> am Commit `371a5dfa4ca427ae6187e3138e0e0eba04625362`
(festgehalten in `vendor/WBF_COMMIT`). Der vollständige Quellcode ist dort verfügbar; die CI dieses Repositorys
baut ihn aus genau diesem Stand (`make wbf`).

- Lizenz: GPL-3.0-or-later
- Urheber: owendswang und Mitwirkende

Laut dem Projekt verwendet es außerdem (übernommen aus dessen README, Abschnitt *Credits*):

- PS5 Payload SDK, John Tornblom und Mitwirkende – GPLv3-or-later
- PS5 Web File Manager (owendswang) – GPLv3-or-later
- ftpsrv, John Tornblom und Mitwirkende – GPLv3-or-later
- PS5 Payload Manager (itsPLK) – GPLv3
- Hermes, Meta Platforms, Inc. and affiliates – MIT (Bytecode-Definitionen, siehe unten)

### Hermes (MIT)

MIT License

Copyright (c) Meta Platforms, Inc. and affiliates.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
