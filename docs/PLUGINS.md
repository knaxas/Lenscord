# Lenscord-Plugins entwickeln

Plugins verändern das Kamerabild, bevor es an die virtuelle Kamera und die Vorschau geht.
Ein Plugin ist eine Windows-DLL mit einer kleinen C-Schnittstelle. Es lässt sich in C, C++,
Rust, Zig oder jeder anderen Sprache schreiben, die C-Funktionen exportieren kann.

Das kleinste Beispiel liegt in [`sdk/example-plugin`](../sdk/example-plugin): ein
Schwarzweiß-Filter mit einem Regler. Ein vollständiges KI-Plugin mit Dateiauswahl ist
[`plugins/background`](../plugins/background) (Hintergrund ersetzen).

## Aufbau eines Plugins

Ein Plugin ist ein Ordner:

```
mein-plugin/
├─ plugin.json      Beschreibung (Pflicht)
├─ mein_plugin.dll  die eigentliche Logik (Pflicht)
└─ ...              beliebige weitere Dateien, z. B. KI-Modelle oder DLLs, von denen das Plugin abhängt
```

Zum Weitergeben wird der Ordnerinhalt als **ZIP** gepackt. Nutzer installieren es in Lenscord
unter **Plugins → „Plugin installieren (.zip)“**. `plugin.json` darf direkt im ZIP liegen
oder in genau einem Unterordner.

### plugin.json

```json
{
  "id": "mein-plugin",
  "name": "Mein Plugin",
  "version": "1.0.0",
  "author": "Dein Name",
  "description": "Kurze Beschreibung für die Plugin-Liste.",
  "library": "mein_plugin.dll",
  "apiVersion": 2
}
```

| Feld | Bedeutung |
|---|---|
| `id` | Eindeutige Kennung: nur `a-z`, `0-9`, `.`, `_`, `-`, maximal 64 Zeichen. Gleiche ID = gleiches Plugin (Updates überschreiben) |
| `name`, `description`, `author`, `version` | Anzeige in Lenscord |
| `library` | Dateiname der DLL im Plugin-Ordner |
| `apiVersion` | Version der Schnittstelle, aktuell `2`. Plugins für Version `1` laufen weiterhin |

## Die Schnittstelle

Die einzige Header-Datei ist [`sdk/lenscord_plugin.h`](../sdk/lenscord_plugin.h). Die DLL
exportiert genau eine Funktion:

```c
LC_EXPORT const LcPluginApi* lenscord_plugin_get_api(void);
```

Sie liefert eine statische Struktur mit Funktionszeigern:

| Feld | Aufgabe |
|---|---|
| `api_version` | immer `LC_API_VERSION` |
| `params`, `param_count` | Einstellungen, für die Lenscord automatisch Regler anzeigt (darf leer sein) |
| `create(host)` | Instanz anlegen, Modelle laden usw. Rückgabe `NULL` bei Fehler, vorher mit `host->log` den Grund melden |
| `destroy(instance)` | Instanz freigeben |
| `set_param(instance, id, value)` | Neuer Wert einer Einstellung. Wird nach `create` für jede Einstellung einmal aufgerufen |
| `process(instance, frame)` | Bild bearbeiten. Rückgabe `0` = OK |
| `status(instance)` | Optional: kurzer Statustext für die Oberfläche, z. B. „Gesicht erkannt“ |
| `set_text(instance, id, value)` | Ab Version 2, optional: neuer Wert einer Datei-Einstellung (UTF-8-Pfad, leer = nichts gewählt) |
| `source_size(instance, &w, &h)` | Ab Version 2, optional: Kameraquelle, siehe unten |
| `source_read(instance, frame)` | Ab Version 2, optional: Kameraquelle, siehe unten |
| `get_text(instance, id)` | Ab Version 2, optional: aktueller Text einer `LC_PARAM_LINK`-Einstellung. Der Zeiger muss bis zum nächsten Aufruf gültig bleiben |

### Kameraquellen

Ein Plugin kann selbst Kamerabilder liefern, z. B. die mitgelieferte
[WLAN-Kamera](../plugins/wifi-camera). Aktive Kameraquellen erscheinen unter **Kamera** als eigenes
Gerät neben den USB-Geräten und lassen sich dort mit „Als Kamera verwenden“ auswählen. Ist nichts
ausgewählt, springt eine Kameraquelle automatisch ein, solange kein USB-Gerät überträgt.

1. `source_size` schreibt die Bildgröße (gerade Zahlen) und liefert `2`, wenn echte Kamerabilder
   ankommen, `1` für ein Wartebild (z. B. eine Anleitung) und `0`, wenn es nichts zu zeigen gibt.
   Lenscord ruft `source_size` auch dann regelmäßig auf, wenn ein anderes Gerät überträgt, um den
   Zustand in der Geräteliste anzuzeigen.
2. Lenscord legt einen Puffer in dieser Größe an und ruft `source_read` auf. Das Plugin kopiert sein
   neuestes Bild hinein und liefert `1`, oder `0`, wenn es seit dem letzten Aufruf kein neues Bild gibt.

Die gelieferten Bilder laufen danach wie USB-Bilder durch alle anderen aktiven Plugins, in die virtuelle
Kamera und in die Vorschau. Beide Funktionen werden aus einem eigenen Thread aufgerufen und müssen
schnell zurückkehren.

### Einstellungen (`LcParam`)

| Typ | Darstellung | Wert |
|---|---|---|
| `LC_PARAM_BOOL` | Häkchen | `0` oder `1` |
| `LC_PARAM_FLOAT` | Schieberegler von `min_value` bis `max_value` | Kommazahl |
| `LC_PARAM_INT` | Schieberegler mit ganzen Zahlen | ganze Zahl |
| `LC_PARAM_CHOICE` | Auswahlliste aus `choices` | Index in `choices` |
| `LC_PARAM_FILE` | Dateiname mit „Auswählen …“ und „Entfernen“ | Pfad, kommt über `set_text` |
| `LC_PARAM_LINK` | QR-Code mit Adresse und „Link kopieren“ | nur Anzeige, Text kommt aus `get_text` |

`format` ist ein printf-Format für die Reglerbeschriftung, z. B. `"%.0f %%"`. Bei `LC_PARAM_FILE`
ist es der Dateifilter für den Auswahldialog, z. B. `"Bilder|*.jpg;*.png"`. `description`
erscheint als Tooltip. Lenscord speichert die Werte und stellt sie beim nächsten Start wieder her.

### Das Bild (`LcFrame`)

Bilder kommen im Format **NV12**, so wie sie der Video-Decoder liefert:

- `y`: Helligkeit, `width × height` Bytes, Zeilenabstand `y_stride`
- `uv`: Farbe in halber Auflösung, `width/2 × height/2` Paare aus U und V nebeneinander, Zeilenabstand `uv_stride`
- Werte im Videobereich: Y 16–235, U/V 16–240, neutral (grau) ist U = V = 128
- Farbraum BT.709

Das Plugin verändert das Bild **direkt im Speicher**. Auflösung und Größe dürfen nicht
geändert werden.

## Regeln für schnelle und stabile Plugins

- `process` läuft im Video-Thread. Bei 60 fps bleiben pro Bild etwa 16 ms, **für alle Plugins
  zusammen**. Lenscord zeigt die gemessene Rechenzeit jedes Plugins an.
- Teure Arbeit (z. B. Gesichtserkennung) nicht in jedem Bild machen, sondern Ergebnisse
  weiterverfolgen.
- In `process` möglichst keinen Speicher anlegen, Puffer einmal anlegen und wiederverwenden.
- Abstürze im Plugin fängt Lenscord ab und deaktiviert das Plugin, statt selbst abzustürzen.
  Trotzdem gilt: keine Ausnahmen aus Plugin-Funktionen werfen.
- Plugins werden mit statischer C-Laufzeit gebaut (`/MT`) oder bringen benötigte DLLs selbst
  im Plugin-Ordner mit. Lenscord lädt die Plugin-DLL so, dass DLLs im Plugin-Ordner gefunden werden.

## Bauen

Mit Visual Studio oder den Build Tools:

```bat
cd sdk\example-plugin
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Das Ergebnis ist `build\grayscale.zip`, fertig zum Installieren.

## Testen

1. In Lenscord **Plugins → „Plugin installieren (.zip)“** wählen, oder den Plugin-Ordner direkt
   nach `%LOCALAPPDATA%\Lenscord\plugins\` kopieren und Lenscord neu starten.
2. Plugin in der Liste einschalten. Status, Fehlermeldungen und Rechenzeit stehen rechts.
3. Ohne Handy testen: `LenscordFakeDevice.exe` starten und Lenscord mit gesetzter
   Umgebungsvariable `LENSCORD_DIRECT=1` öffnen. Dann liefert der Simulator ein Testbild.

Meldungen aus `host->log` erscheinen in Lenscord als Fehlertext und im Debug-Output
(z. B. mit [DebugView](https://learn.microsoft.com/sysinternals/downloads/debugview)).

## Wo Plugins liegen

| Ort | Inhalt |
|---|---|
| `<Installationsordner>\plugins\` | Mit Lenscord ausgelieferte Plugins. Können nur deaktiviert werden |
| `%LOCALAPPDATA%\Lenscord\plugins\` | Vom Nutzer installierte Plugins. Gleiche ID ersetzt ein mitgeliefertes Plugin |

## Sicherheit

Plugins sind normale Programme mit vollem Zugriff auf den PC. Lenscord warnt Nutzer davor,
Plugins aus unbekannten Quellen zu installieren. Wer Plugins veröffentlicht, sollte den
Quellcode offenlegen und die ZIP-Dateien über GitHub Actions bauen lassen.
