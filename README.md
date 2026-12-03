# Lenscord

Mit Lenscord wird ein iPhone, iPad oder Android-Gerät per USB zur Windows-Webcam.
Es gibt keine künstlichen Grenzen: Jede Auflösung und Bildrate, die Kamera und
Hardware-Encoder des Geräts schaffen (z. B. **3840 × 2160 @ 60 fps**), kann gewählt werden
und erscheint in Windows als echte Kamera („Lenscord Kamera“) für Zoom, Teams, OBS,
Discord, die Windows-Kamera-App usw.

## Installation

Alle Downloads gibt es auf der **Releases**-Seite des Repositorys:

- **Windows 11:** `Lenscord-Setup-x.y.z.exe` herunterladen und starten. Der Installer richtet App und virtuelle Kamera in einem Schritt ein.
- **Android:** `Lenscord-x.y.z-Android.apk` auf dem Handy öffnen und installieren.
- **iPhone / iPad:** `Lenscord-x.y.z-iOS.ipa` mit Sideloadly installieren (siehe unten).

## Aufbau

```
 Gerät (iOS / Android)                         Windows-PC
 ┌──────────────────────────┐   USB    ┌───────────────────────────────────────────────┐
 │ Kamera ─► HW-Encoder     │ ───────► │ Lenscord.exe                                  │
 │ (H.264/HEVC, 4K60)       │ usbmuxd  │  ├ Geräteerkennung (usbmuxd / adb)            │
 │ TCP 127.0.0.1:47800      │ / adb    │  ├ HW-Decoder (Media Foundation + D3D11)      │
 └──────────────────────────┘          │  ├ Vorschau (GPU) + Oberfläche (Dear ImGui)   │
                                        │  └ Shared Memory ─┐                           │
                                        │                   ▼                           │
                                        │ LenscordVCam.dll (im Windows-Frame-Server)    │
                                        │  └ virtuelle Kamera via MFCreateVirtualCamera │
                                        └───────────────────────────────────────────────┘
```

| Ordner     | Inhalt |
|------------|--------|
| `app/`     | Windows-App in C++ (Oberfläche, USB-Transport, Decoder, Vorschau) |
| `vcam/`    | Virtuelle Kamera: Media-Foundation-Quelle (COM-DLL) |
| `common/`  | Gemeinsame Definitionen (Protokoll, Shared-Memory-Layout) |
| `ios/`     | iOS/iPadOS-App (Swift, AVFoundation + VideoToolbox) |
| `android/` | Android-App (Kotlin, Camera2 + MediaCodec) |
| `tools/`   | Gerätesimulator zum Testen ohne Handy |
| `plugins/` | Mitgelieferte Plugins (Hintergrund) |
| `sdk/`     | Plugin-Schnittstelle und Beispiel-Plugin |
| `docs/`    | Protokoll- und Plugin-Dokumentation |

## Voraussetzungen (PC)

- **Windows 11** (virtuelle Kameras per `MFCreateVirtualCamera` gibt es erst ab Windows 11)
- Visual Studio 2022+ oder Build Tools mit „Desktopentwicklung mit C++“ und Windows-11-SDK
- Für iPhone/iPad: App **„Apple Devices“** aus dem Microsoft Store (oder iTunes). Sie liefert den USB-Dienst.
- Für Android: **Android Platform-Tools** (adb). Liegt `adb.exe` im PATH, im Android-SDK
  oder neben `Lenscord.exe` (auch in `platform-tools\`), wird es automatisch gefunden.
- Optional für HEVC: „HEVC-Videoerweiterungen“ aus dem Microsoft Store

## Windows-App bauen

```bat
build.bat
```

Das Ergebnis liegt in `build\bin\`: `Lenscord.exe`, `LenscordVCam.dll` und
`LenscordFakeDevice.exe` (Testwerkzeug). Dear ImGui und nlohmann/json lädt CMake beim
ersten Build automatisch herunter.

### Kameratreiber installieren (einmalig)

Starte `Lenscord.exe` und klicke rechts auf **„Kameratreiber installieren“**. Das braucht
Administratorrechte. Die DLL wird nach `C:\Program Files\Lenscord\` kopiert und
registriert, weil der Windows-Kameradienst Dateien im Benutzerordner nicht lesen darf.

Alternativ per Kommandozeile mit Admin-Rechten: `Lenscord.exe --install` bzw. `--uninstall`.

Passt der installierte Treiber nicht zur App (z. B. nach einem Neubau der DLL), zeigt Lenscord
**„Kameratreiber aktualisieren“** an. Ein Klick genügt.

## Neue Version veröffentlichen

Der Workflow `.github/workflows/build.yml` baut bei jedem Push alles in der Cloud.
Die Dateien liegen dann unter **Actions → Build → Artifacts**.
Ein öffentliches Release mit Installer entsteht, sobald ein **Versions-Tag** gepusht wird:

```bash
git tag v1.0.0
git push origin v1.0.0
```

GitHub baut daraufhin alle Plattformen und legt unter **Releases** eine neue Version an mit:

| Datei | Inhalt |
|---|---|
| `Lenscord-Setup-1.0.0.exe` | Windows-Installer inkl. Kameratreiber, Startmenü-Eintrag und Deinstallation |
| `Lenscord-1.0.0-Windows-portable.zip` | Windows ohne Installation |
| `Lenscord-1.0.0-Android.apk` | Android-App |
| `Lenscord-1.0.0-iOS.ipa` | iOS-App (Installation per Sideloadly) |
| `SHA256SUMS.txt` | Prüfsummen aller Dateien |

Zusätzlich erhält jede Datei einen **Herkunftsnachweis** (GitHub Artifact Attestation).
Damit lässt sich belegen, dass sie aus genau diesem Quellcode gebaut wurde.
Tags mit Bindestrich (z. B. `v1.1.0-beta1`) werden als Vorabversion markiert.

### Android-Signaturschlüssel (einmalig)

Android installiert Updates nur, wenn jede Version mit **demselben Schlüssel** signiert ist.
Den Schlüssel bekommt GitHub über vier Repository-Secrets
(*Settings → Secrets and variables → Actions → New repository secret*):

`ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`, `ANDROID_KEY_PASSWORD`

Fehlen sie, baut GitHub trotzdem, verwendet aber jedes Mal einen anderen Wegwerf-Schlüssel.
Die Schlüsseldatei gehört **nie** ins Repository und muss sicher aufbewahrt werden:
Geht sie verloren, kann die App nie wieder aktualisiert werden.

### iPhone / iPad installieren

Installiere [Sideloadly](https://sideloadly.io) unter Windows, schließe das Gerät an, ziehe
die `.ipa` hinein und melde dich mit deiner Apple-ID an. Danach auf dem Gerät unter
*Einstellungen → Allgemein → VPN & Geräteverwaltung* dem Entwickler vertrauen. Ab iOS 16
muss außerdem der *Entwicklermodus* aktiv sein (*Einstellungen → Datenschutz & Sicherheit*).
Mit einer kostenlosen Apple-ID läuft die Signatur nach **7 Tagen** ab. Dann einfach erneut
mit Sideloadly installieren.
## Benutzung

1. Gerät per USB anschließen, die **Lenscord-App auf dem Gerät öffnen** und im Vordergrund lassen.
   iOS und Android erlauben keinen Kamerazugriff im Hintergrund.
2. `Lenscord.exe` starten. Das Gerät erscheint links und die Übertragung startet automatisch.
3. Rechts Kamera, Auflösung, Bildrate, Codec und Bitrate wählen.
   **„Maximale Qualität“** wählt die stärkste Kombination, z. B. 4K mit 60 fps.
4. In Zoom/Teams/OBS/… die Kamera **„Lenscord Kamera“** auswählen.

Optionen:

- **Horizontal spiegeln:** gilt für Vorschau und virtuelle Kamera.
- **Format der App übernehmen:** Fordert z. B. Teams 1080p30 an, wird das Gerät
  automatisch darauf umgestellt. Sonst liefert das Gerät die gewählte Qualität, und der
  Treiber skaliert auf das angeforderte Format (Seitenverhältnis bleibt erhalten, Ränder
  werden beschnitten).
- **Hardware-Decoding (GPU):** Standard. Fällt bei Problemen automatisch auf die CPU zurück.

Die virtuelle Kamera bietet die Modi des Geräts und gängige Formate (bis 4K60) an.
Ist kein Gerät verbunden, zeigt sie ein dunkles „Kein Signal“-Bild.

## Plugins

Lenscord selbst ist „nur“ die Kamera. Zusätzliche Funktionen kommen als Plugins, die man im Tab
**Plugins** ein- und ausschaltet, einstellt und installiert. Jedes Plugin bearbeitet das Bild,
bevor es die virtuelle Kamera erreicht. Effekte sind also in Zoom, Teams, OBS usw. sichtbar.

### Mitgeliefert: Hintergrund

Ersetzt deinen Hintergrund durch ein eigenes Bild oder zeichnet ihn weich, wie bei Zoom. Eine KI
schneidet dich aus dem Bild aus, komplett lokal auf dem PC.

| Einstellung | Wirkung |
|---|---|
| Hintergrund | Eigenes Bild, Weichzeichnen, Video in Endlosschleife oder dein Bildschirm (für Präsentationen) |
| Hintergrundbild | Beliebiges Foto (JPG, PNG, …). Es wird passend zugeschnitten |
| Hintergrundvideo | MP4, MOV, WMV, … Läuft ohne Ton in Endlosschleife |
| Bildschirm Nr. | Welcher Monitor als Hintergrund gezeigt wird. Er wird vollständig angezeigt, nicht beschnitten |
| Unschärfe | Stärke des Weichzeichners |
| Personengröße / Position | Verkleinert dich und setzt dich z. B. unten rechts in die Präsentation |
| Qualität | **Hoch** kombiniert zwei KI-Modelle: MediaPipe erkennt robust die ganze Person (auch bei geneigtem Kopf), MODNet trennt einzelne Haare sauber. **Schnell** nutzt nur MediaPipe und braucht kaum Leistung |
| Kantenschärfe | Wie weich der Übergang zwischen dir und dem Hintergrund ist |
| Grafikkarte nutzen | Qualität Hoch auf der Grafikkarte (DirectML, NVIDIA/AMD/Intel) |
| Maske anzeigen | Zeigt zur Kontrolle, was als Person erkannt wird |

Rechenzeit bei 4K und 60 fps: etwa 13 ms pro Bild mit „Hoch“ auf der Grafikkarte, etwa 5 ms mit
„Schnell“. Weichzeichnen kostet ein paar Millisekunden mehr.

Für Präsentationen in Lenscord **„Horizontal spiegeln“ ausschalten**, sonst erscheint die Schrift des
Bildschirms spiegelverkehrt.

### Mitgeliefert: WLAN-Kamera

Nutzt die Kamera jedes Handys übers WLAN, **ohne Kabel und ohne App**. Lenscord startet dafür eine kleine,
verschlüsselte Webseite im Heimnetz:

1. Plugin einschalten. Unter **Kamera** erscheint „WLAN-Kamera“ als Gerät neben den USB-Geräten.
   Anklicken zeigt rechts einen QR-Code.
2. Handy ins gleiche WLAN, QR-Code scannen (oder die angezeigte Adresse `https://<PC-IP>:47900` öffnen).
3. Kamera erlauben und „Kamera starten“ tippen.
4. In Lenscord „Als Kamera verwenden“ klicken. Eine laufende USB-Übertragung wird dabei beendet.

Ohne Auswahl springt die WLAN-Kamera automatisch ein, solange kein USB-Gerät überträgt.

**Sicherheitswarnung im Browser:** Browser geben die Kamera nur über HTTPS frei. Lenscord erzeugt dafür
auf jedem PC ein eigenes Zertifikat, das der Browser zunächst nicht kennt. Die Warnung lässt sich
einmal bestätigen oder dauerhaft entfernen: Auf der Handyseite unter „Sicherheitswarnung dauerhaft
entfernen“ das Lenscord-Zertifikat laden und installieren (iOS: Profil installieren und unter
Allgemein › Info › Zertifikatsvertrauenseinstellungen einschalten; Android: Sicherheit › Verschlüsselung
& Anmeldedaten › CA-Zertifikat installieren). Das Zertifikat ist technisch auf private Adressen
(`10.x`, `172.16–31.x`, `192.168.x`) beschränkt und kann keine Webseiten im Internet beglaubigen. Der
private Schlüssel verlässt den PC nicht.

Beim ersten Start fragt die Windows-Firewall, ob Lenscord im Netzwerk erreichbar sein darf. Für
**private Netzwerke** erlauben. Die Verzögerung ist etwas höher als per USB, je nach WLAN etwa 100 bis
200 ms. Bei schwachem WLAN auf der Handyseite 480p oder 720p wählen.

### Eigene Plugins

Plugins sind DLLs mit einer kleinen C-Schnittstelle (`sdk/lenscord_plugin.h`). Eine Anleitung
steht in [docs/PLUGINS.md](docs/PLUGINS.md), ein kopierfertiges Beispiel in `sdk/example-plugin`.
## Testen ohne Handy

```bat
build\bin\LenscordFakeDevice.exe
set LENSCORD_DIRECT=1
build\bin\Lenscord.exe
```

Der Simulator verhält sich wie die Geräte-App und sendet ein bewegtes Testbild.
Er kodiert in Software, daher erreicht er in 4K nicht ganz 60 fps.

## Fehlerbehebung

| Problem | Lösung |
|---------|--------|
| „Apple-Gerätedienst fehlt“ | App „Apple Devices“ installieren, Gerät entsperren und „Vertrauen“ bestätigen |
| iPad erkannt, aber „Lenscord-App öffnen“ | App auf dem Gerät starten. Läuft sie, das Kabel neu einstecken |
| Android „USB-Debugging erlauben“ | Dialog auf dem Handy bestätigen („Immer erlauben“) |
| „adb nicht gefunden“ | Platform-Tools installieren oder `adb.exe` neben `Lenscord.exe` legen |
| Kamera fehlt in Zoom/Teams | Kameratreiber installieren, Lenscord geöffnet lassen und die Videokonferenz-App neu starten |
| Ruckeln bei 4K60 | Bitrate senken, USB-3-Kabel/-Port nutzen oder HEVC wählen |

## Lizenz

Lenscord steht unter der [MIT-Lizenz](LICENSE). Verwendete Bibliotheken: siehe [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
