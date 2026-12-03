# Modelle des Hintergrund-Plugins

| Datei | Qualitätsstufe | Herkunft | Lizenz |
|---|---|---|---|
| `selfie_segmentation.onnx` | Schnell | Google MediaPipe Selfie Segmentation, ONNX von [onnx-community/mediapipe_selfie_segmentation](https://huggingface.co/onnx-community/mediapipe_selfie_segmentation) | Apache-2.0, Copyright Google LLC |
| `modnet.onnx` | Hoch | MODNet ([ZHKKKe/MODNet](https://github.com/ZHKKKe/MODNet)), ONNX von [Xenova/modnet](https://huggingface.co/Xenova/modnet) | Apache-2.0 |

In der Stufe Hoch arbeiten beide Modelle zusammen: MediaPipe bestimmt robust, wo die Person ist (auch bei
geneigtem Kopf), MODNet liefert die feinen Kanten und Haare. Fehlerhafte Inseln abseits der Person werden entfernt.

Laufzeit: [ONNX Runtime](https://onnxruntime.ai) mit DirectML (MIT) und [DirectML](https://github.com/microsoft/DirectML) (Microsoft-Lizenz für die weitergegebene DirectML.dll).

Alle Berechnungen laufen lokal auf dem PC. Es werden keine Bilder oder Daten übertragen.
