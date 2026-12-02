# Lenscord-Protokoll

Eine TCP-Verbindung pro Gerät. Die Geräte-App lauscht auf `127.0.0.1:47800`; der PC
erreicht den Port über USB:

- **iOS:** usbmuxd (Apple Mobile Device Service, Port 27015 am PC), Nachricht `Connect`.
- **Android:** adb-Server (Port 5037 am PC), `host:transport:<serial>` gefolgt von `tcp:47800`.

## Paketformat (Little Endian)

| Bytes | Feld    | Bedeutung                       |
|-------|---------|---------------------------------|
| 4     | length  | Länge der Nutzdaten             |
| 2     | type    | Pakettyp (siehe unten)          |
| 2     | flags   | Bit 0 = Keyframe (nur Video)    |
| n     | payload | Nutzdaten                       |

| Typ | Name            | Richtung     | Nutzdaten |
|-----|-----------------|--------------|-----------|
| 1   | HELLO           | Gerät → PC   | JSON, siehe unten |
| 2   | START           | PC → Gerät   | `{"camera","width","height","fps","codec":"h264"\|"hevc","bitrate"}` |
| 3   | STOP            | PC → Gerät   | leer |
| 4   | VIDEO           | Gerät → PC   | `int64 ptsMicros` + Annex-B-Zugriffseinheit (VPS/SPS/PPS vor jedem Keyframe) |
| 5   | KEYFRAME_REQ    | PC → Gerät   | leer |
| 6   | STATUS          | Gerät → PC   | `{"state":"streaming"\|"idle"\|"error","width","height","fps","codec","bitrate","message"}` |
| 7   | CONTROL         | PC → Gerät   | `{"zoom":2.0}` oder `{"torch":true}` |

Das Gerät sendet `STATUS streaming` **vor** dem ersten Videopaket einer neuen
Konfiguration, damit der PC seinen Decoder vorbereiten kann.

## HELLO

```json
{
  "proto": 1,
  "name": "iPad",
  "model": "iPad13,4",
  "platform": "ios",
  "codecs": ["h264", "hevc"],
  "cameras": [
    {
      "id": "com.apple.avfoundation.avcapturedevice.built-in_video:0",
      "name": "Rückkamera · Weitwinkel",
      "facing": "back",
      "maxZoom": 10.0,
      "torch": true,
      "modes": [ { "w": 3840, "h": 2160, "fps": [60, 50, 48, 30, 25, 24, 15] } ]
    }
  ]
}
```

`modes` enthält jede Auflösung, die Kamera **und** Encoder unterstützen, jeweils mit
allen wählbaren Bildraten (absteigend, erste = Maximum).
