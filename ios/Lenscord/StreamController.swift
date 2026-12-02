import AVFoundation
import UIKit

final class StreamController: ObservableObject {
    enum State: Equatable {
        case waiting
        case connected
        case streaming(String)
        case error(String)
    }

    @Published private(set) var state: State = .waiting
    @Published private(set) var cameraAllowed = true

    private let server = StreamServer()
    private let camera = CameraCapture()
    private let encoder = VideoEncoder()
    private let work = DispatchQueue(label: "lenscord.control", qos: .userInitiated)
    private var streaming = false

    init() {
        server.onConnect = { [weak self] in self?.clientConnected() }
        server.onDisconnect = { [weak self] in self?.work.async { self?.stopStreaming(sendStatus: false); self?.publish(.waiting) } }
        server.onPacket = { [weak self] type, _, payload in self?.work.async { self?.handle(type, payload) } }

        camera.onFrame = { [weak self] buffer in self?.encoder.encode(buffer) }
        encoder.onEncoded = { [weak self] data, pts, key in
            guard let self else { return }
            var payload = Data(capacity: data.count + 8)
            withUnsafeBytes(of: pts.littleEndian) { payload.append(contentsOf: $0) }
            payload.append(data)
            if !self.server.send(.video, flags: key ? Proto.flagKeyframe : 0, payload: payload, isVideo: true) {
                self.encoder.requestKeyframe()
            }
        }
    }

    func start() {
        switch AVCaptureDevice.authorizationStatus(for: .video) {
        case .authorized:
            server.start()
        case .notDetermined:
            AVCaptureDevice.requestAccess(for: .video) { [weak self] ok in
                DispatchQueue.main.async {
                    self?.cameraAllowed = ok
                    if ok { self?.server.start() }
                }
            }
        default:
            cameraAllowed = false
        }
    }

    private func clientConnected() {
        let device = UIDevice.current
        var sysInfo = utsname()
        uname(&sysInfo)
        let model = withUnsafeBytes(of: &sysInfo.machine) { raw in
            String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self)
        }
        let hello: [String: Any] = [
            "proto": 1,
            "name": device.name,
            "model": model,
            "platform": "ios",
            "codecs": ["h264", "hevc"],
            "cameras": CameraCapture.describe(),
        ]
        server.send(.hello, payload: Proto.json(hello))
        publish(.connected)
    }

    private func handle(_ type: PacketType, _ payload: Data) {
        let json = (try? JSONSerialization.jsonObject(with: payload)) as? [String: Any] ?? [:]
        switch type {
        case .start: startStreaming(json)
        case .stop: stopStreaming(sendStatus: true); publish(.connected)
        case .keyframeRequest: encoder.requestKeyframe()
        case .control:
            if let zoom = json["zoom"] as? Double { camera.setZoom(zoom) }
            if let torch = json["torch"] as? Bool { camera.setTorch(torch) }
        default: break
        }
    }

    private func startStreaming(_ cfg: [String: Any]) {
        let cameraId = cfg["camera"] as? String ?? ""
        let width = cfg["width"] as? Int ?? 1920
        let height = cfg["height"] as? Int ?? 1080
        let fps = cfg["fps"] as? Int ?? 30
        let hevc = (cfg["codec"] as? String) == "hevc"
        var bitrate = cfg["bitrate"] as? Int ?? 0
        if bitrate <= 0 { bitrate = Int(Double(width * height * fps) * 0.1) }

        stopStreaming(sendStatus: false)
        guard encoder.configure(width: width, height: height, fps: fps, hevc: hevc, bitrate: bitrate) else {
            return fail("Encoder unterstützt \(width)×\(height) @ \(fps) nicht")
        }
        let status: [String: Any] = ["state": "streaming", "width": width, "height": height, "fps": fps,
                                     "codec": hevc ? "hevc" : "h264", "bitrate": bitrate]
        server.send(.status, payload: Proto.json(status))
        guard camera.start(cameraId: cameraId, width: width, height: height, fps: fps) != nil else {
            encoder.invalidate()
            return fail("Kamera unterstützt \(width)×\(height) @ \(fps) fps nicht")
        }
        streaming = true
        publish(.streaming("\(width) × \(height) · \(fps) fps · \(hevc ? "HEVC" : "H.264")"))
    }

    private func stopStreaming(sendStatus: Bool) {
        if streaming {
            camera.stop()
            encoder.invalidate()
            streaming = false
        }
        if sendStatus { server.send(.status, payload: Proto.json(["state": "idle"])) }
    }

    private func fail(_ message: String) {
        server.send(.status, payload: Proto.json(["state": "error", "message": message]))
        publish(.error(message))
    }

    private func publish(_ s: State) {
        DispatchQueue.main.async { self.state = s }
    }
}
