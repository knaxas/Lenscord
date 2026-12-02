## Downloads

| Gerät | Datei |
|---|---|
| **Windows 11 (PC)** | `Lenscord-Setup-{{VERSION}}.exe`: Installer mit Kameratreiber (empfohlen) |
| Windows 11, ohne Installation | `Lenscord-{{VERSION}}-Windows-portable.zip` |
| **Android** | `Lenscord-{{VERSION}}-Android.apk` |
| **iPhone / iPad** | `Lenscord-{{VERSION}}-iOS.ipa`: Installation mit [Sideloadly](https://sideloadly.io) |

## Installation

**Windows:** Setup herunterladen und starten. Erscheint „Der Computer wurde durch Windows geschützt“, auf **„Weitere Informationen“ → „Trotzdem ausführen“** klicken. Diese Warnung kommt, weil das Programm (noch) nicht digital signiert ist. Der Installer richtet die App und die virtuelle Kamera „Lenscord Kamera“ in einem Schritt ein.

**Android:** APK auf dem Gerät öffnen und „Installation aus unbekannten Quellen“ für den Browser bzw. Dateimanager erlauben. Für die USB-Verbindung muss am Handy *Entwickleroptionen → USB-Debugging* aktiv sein.

**iPhone / iPad:** IPA mit Sideloadly installieren, danach unter *Einstellungen → Allgemein → VPN & Geräteverwaltung* dem Entwickler vertrauen. Mit einer kostenlosen Apple-ID muss die App alle 7 Tage neu installiert werden.

## Echtheit prüfen

Alle Dateien wurden öffentlich von GitHub Actions aus genau diesem Quellcode gebaut, nicht auf einem privaten PC. Das lässt sich nachprüfen:

- **Prüfsummen:** `SHA256SUMS.txt` enthält den SHA-256-Wert jeder Datei. Unter Windows prüfen mit `Get-FileHash Lenscord-Setup-{{VERSION}}.exe`.
- **Herkunftsnachweis:** Mit der [GitHub CLI](https://cli.github.com):
  `gh attestation verify Lenscord-Setup-{{VERSION}}.exe --repo {{REPO}}`
- **Virenscan:** Jede Datei kann bei [VirusTotal](https://www.virustotal.com) von rund 70 Scannern geprüft werden.
