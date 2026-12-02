import AVFoundation
import UIKit

final class CameraCapture: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate {
    var onFrame: ((CMSampleBuffer) -> Void)?

    private let session = AVCaptureSession()
    private let output = AVCaptureVideoDataOutput()
    private let videoQueue = DispatchQueue(label: "lenscord.video", qos: .userInteractive)
    private var device: AVCaptureDevice?

    private static var deviceTypes: [AVCaptureDevice.DeviceType] {
        var types: [AVCaptureDevice.DeviceType] = [
            .builtInWideAngleCamera, .builtInUltraWideCamera, .builtInTelephotoCamera,
            .builtInTripleCamera, .builtInDualWideCamera, .builtInDualCamera, .builtInTrueDepthCamera,
        ]
        if #available(iOS 17.0, *) { types.append(.external) }
        return types
    }

    static func devices() -> [AVCaptureDevice] {
        AVCaptureDevice.DiscoverySession(deviceTypes: deviceTypes, mediaType: .video, position: .unspecified).devices
    }

    private static func isUsable(_ format: AVCaptureDevice.Format) -> Bool {
        let sub = CMFormatDescriptionGetMediaSubType(format.formatDescription)
        return sub == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange || sub == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
    }

    static func describe() -> [[String: Any]] {
        var cameras: [[String: Any]] = []
        for d in devices() {
            var maxFpsBySize: [String: (Int, Int, Double)] = [:]
            for f in d.formats where isUsable(f) {
                let dim = CMVideoFormatDescriptionGetDimensions(f.formatDescription)
                let maxFps = f.videoSupportedFrameRateRanges.map { $0.maxFrameRate }.max() ?? 30
                let key = "\(dim.width)x\(dim.height)"
                if let cur = maxFpsBySize[key], cur.2 >= maxFps { continue }
                maxFpsBySize[key] = (Int(dim.width), Int(dim.height), maxFps)
            }
            var modes: [[String: Any]] = []
            for (_, v) in maxFpsBySize {
                let maxFps = Int(v.2.rounded(.down))
                var fps = [240, 120, 60, 50, 48, 30, 25, 24, 15].filter { $0 <= maxFps }
                if !fps.contains(maxFps) && maxFps > 0 { fps.insert(maxFps, at: 0) }
                modes.append(["w": v.0, "h": v.1, "fps": fps.sorted(by: >)])
            }
            let facing: String
            switch d.position {
            case .front: facing = "front"
            case .back: facing = "back"
            default: facing = "external"
            }
            cameras.append([
                "id": d.uniqueID,
                "name": displayName(d),
                "facing": facing,
                "maxZoom": Double(min(d.maxAvailableVideoZoomFactor, 15)),
                "torch": d.hasTorch,
                "modes": modes,
            ])
        }
        return cameras
    }

    private static func displayName(_ d: AVCaptureDevice) -> String {
        let side = d.position == .front ? "Frontkamera" : (d.position == .back ? "Rückkamera" : "Kamera")
        switch d.deviceType {
        case .builtInUltraWideCamera: return "\(side) · Ultraweitwinkel"
        case .builtInTelephotoCamera: return "\(side) · Tele"
        case .builtInTripleCamera, .builtInDualWideCamera, .builtInDualCamera: return "\(side) · Automatisch (alle Objektive)"
        case .builtInTrueDepthCamera: return "\(side) · TrueDepth"
        case .builtInWideAngleCamera: return "\(side) · Weitwinkel"
        default: return d.localizedName
        }
    }

    func start(cameraId: String, width: Int, height: Int, fps: Int) -> (Int, Int, Int)? {
        guard let dev = CameraCapture.devices().first(where: { $0.uniqueID == cameraId })
                ?? AVCaptureDevice.default(for: .video) else { return nil }

        let candidates = dev.formats.filter { f in
            let dim = CMVideoFormatDescriptionGetDimensions(f.formatDescription)
            return CameraCapture.isUsable(f) && Int(dim.width) == width && Int(dim.height) == height &&
                f.videoSupportedFrameRateRanges.contains { $0.maxFrameRate >= Double(fps) - 0.01 }
        }
        let format = candidates.first {
            CMFormatDescriptionGetMediaSubType($0.formatDescription) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        } ?? candidates.first
        guard let format else { return nil }

        session.beginConfiguration()
        session.sessionPreset = .inputPriority
        for input in session.inputs { session.removeInput(input) }
        guard let input = try? AVCaptureDeviceInput(device: dev), session.canAddInput(input) else {
            session.commitConfiguration()
            return nil
        }
        session.addInput(input)
        if session.outputs.isEmpty, session.canAddOutput(output) {
            output.alwaysDiscardsLateVideoFrames = true
            output.setSampleBufferDelegate(self, queue: videoQueue)
            session.addOutput(output)
        }
        output.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String:
                                    CMFormatDescriptionGetMediaSubType(format.formatDescription)]
        if let conn = output.connection(with: .video) {
            if conn.isVideoStabilizationSupported { conn.preferredVideoStabilizationMode = .off }
            applyLandscapeRotation(conn)
            if conn.isVideoMirroringSupported { conn.automaticallyAdjustsVideoMirroring = false; conn.isVideoMirrored = false }
        }
        session.commitConfiguration()

        do {
            try dev.lockForConfiguration()
            dev.activeFormat = format
            let duration = CMTime(value: 1, timescale: CMTimeScale(fps))
            dev.activeVideoMinFrameDuration = duration
            dev.activeVideoMaxFrameDuration = duration
            if dev.isFocusModeSupported(.continuousAutoFocus) { dev.focusMode = .continuousAutoFocus }
            if dev.isExposureModeSupported(.continuousAutoExposure) { dev.exposureMode = .continuousAutoExposure }
            if dev.isWhiteBalanceModeSupported(.continuousAutoWhiteBalance) { dev.whiteBalanceMode = .continuousAutoWhiteBalance }
            if dev.isLowLightBoostSupported { dev.automaticallyEnablesLowLightBoostWhenAvailable = false }
            if !session.isRunning { session.startRunning() }
            dev.activeVideoMinFrameDuration = duration
            dev.activeVideoMaxFrameDuration = duration
            dev.unlockForConfiguration()
        } catch {
            return nil
        }
        device = dev
        return (width, height, fps)
    }

    func stop() {
        if session.isRunning { session.stopRunning() }
        if let d = device, d.hasTorch, (try? d.lockForConfiguration()) != nil {
            d.torchMode = .off
            d.unlockForConfiguration()
        }
        device = nil
    }

    func setZoom(_ factor: Double) {
        guard let d = device, (try? d.lockForConfiguration()) != nil else { return }
        d.videoZoomFactor = max(d.minAvailableVideoZoomFactor, min(CGFloat(factor), d.maxAvailableVideoZoomFactor))
        d.unlockForConfiguration()
    }

    func setTorch(_ on: Bool) {
        guard let d = device, d.hasTorch, (try? d.lockForConfiguration()) != nil else { return }
        d.torchMode = on ? .on : .off
        d.unlockForConfiguration()
    }

    private func applyLandscapeRotation(_ conn: AVCaptureConnection) {
        var flipped = false
        let read = {
            let o = UIApplication.shared.connectedScenes.compactMap { ($0 as? UIWindowScene)?.interfaceOrientation }.first
            flipped = o == .landscapeLeft
        }
        if Thread.isMainThread { read() } else { DispatchQueue.main.sync(execute: read) }
        if #available(iOS 17.0, *) {
            let angle: CGFloat = flipped ? 180 : 0
            if conn.isVideoRotationAngleSupported(angle) { conn.videoRotationAngle = angle }
        } else if conn.isVideoOrientationSupported {
            conn.videoOrientation = flipped ? .landscapeLeft : .landscapeRight
        }
    }

    func captureOutput(_ output: AVCaptureOutput, didOutput sampleBuffer: CMSampleBuffer, from connection: AVCaptureConnection) {
        onFrame?(sampleBuffer)
    }
}
