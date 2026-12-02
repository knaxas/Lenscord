import Foundation
import VideoToolbox
import CoreMedia

final class VideoEncoder {
    var onEncoded: ((Data, Int64, Bool) -> Void)?

    private var session: VTCompressionSession?
    private var isHEVC = false
    private let lock = NSLock()
    private var forceKeyframe = false

    func configure(width: Int, height: Int, fps: Int, hevc: Bool, bitrate: Int) -> Bool {
        invalidate()
        isHEVC = hevc
        var spec: [CFString: Any] = [:]
        if !hevc, #available(iOS 14.5, *) {
            spec[kVTVideoEncoderSpecification_EnableLowLatencyRateControl] = true
        }
        var s: VTCompressionSession?
        let status = VTCompressionSessionCreate(
            allocator: nil, width: Int32(width), height: Int32(height),
            codecType: hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264,
            encoderSpecification: spec.isEmpty ? nil : spec as CFDictionary,
            imageBufferAttributes: nil, compressedDataAllocator: nil,
            outputCallback: nil, refcon: nil, compressionSessionOut: &s)
        guard status == noErr, let session = s else { return false }

        func set(_ key: CFString, _ value: CFTypeRef) { VTSessionSetProperty(session, key: key, value: value) }
        set(kVTCompressionPropertyKey_RealTime, kCFBooleanTrue)
        set(kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse)
        set(kVTCompressionPropertyKey_ProfileLevel,
            hevc ? kVTProfileLevel_HEVC_Main_AutoLevel : kVTProfileLevel_H264_High_AutoLevel)
        set(kVTCompressionPropertyKey_AverageBitRate, NSNumber(value: bitrate))
        set(kVTCompressionPropertyKey_ExpectedFrameRate, NSNumber(value: fps))
        set(kVTCompressionPropertyKey_MaxKeyFrameInterval, NSNumber(value: fps * 2))
        set(kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, NSNumber(value: 2))
        let bytesPerSecond = Double(bitrate) * 1.5 / 8.0
        set(kVTCompressionPropertyKey_DataRateLimits, [NSNumber(value: bytesPerSecond), NSNumber(value: 1)] as CFArray)
        VTCompressionSessionPrepareToEncodeFrames(session)

        lock.lock()
        self.session = session
        forceKeyframe = true
        lock.unlock()
        return true
    }

    func requestKeyframe() {
        lock.lock(); forceKeyframe = true; lock.unlock()
    }

    func encode(_ sampleBuffer: CMSampleBuffer) {
        lock.lock()
        let session = self.session
        let key = forceKeyframe
        forceKeyframe = false
        lock.unlock()
        guard let session, let imageBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let props: CFDictionary? = key ? [kVTEncodeFrameOptionKey_ForceKeyFrame: kCFBooleanTrue!] as CFDictionary : nil
        VTCompressionSessionEncodeFrame(session, imageBuffer: imageBuffer, presentationTimeStamp: pts,
                                        duration: .invalid, frameProperties: props, infoFlagsOut: nil) {
            [weak self] status, _, encoded in
            guard status == noErr, let encoded, let self else { return }
            self.handle(encoded)
        }
    }

    func invalidate() {
        lock.lock()
        let s = session
        session = nil
        lock.unlock()
        if let s {
            VTCompressionSessionCompleteFrames(s, untilPresentationTimeStamp: .invalid)
            VTCompressionSessionInvalidate(s)
        }
    }

    private func handle(_ sample: CMSampleBuffer) {
        guard CMSampleBufferDataIsReady(sample), let block = CMSampleBufferGetDataBuffer(sample) else { return }

        var isKey = true
        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false) as? [[CFString: Any]],
           let first = attachments.first, let notSync = first[kCMSampleAttachmentKey_NotSync] as? Bool {
            isKey = !notSync
        }

        let startCode: [UInt8] = [0, 0, 0, 1]
        var out = Data()
        var nalLengthSize = 4

        if let format = CMSampleBufferGetFormatDescription(sample) {
            var count = 0
            var headerLength: Int32 = 4
            if isHEVC {
                CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, parameterSetIndex: 0, parameterSetPointerOut: nil,
                                                                   parameterSetSizeOut: nil, parameterSetCountOut: &count,
                                                                   nalUnitHeaderLengthOut: &headerLength)
            } else {
                CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, parameterSetIndex: 0, parameterSetPointerOut: nil,
                                                                   parameterSetSizeOut: nil, parameterSetCountOut: &count,
                                                                   nalUnitHeaderLengthOut: &headerLength)
            }
            nalLengthSize = Int(headerLength)
            if isKey {
                for i in 0..<count {
                    var ptr: UnsafePointer<UInt8>?
                    var size = 0
                    let st = isHEVC
                        ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, parameterSetIndex: i, parameterSetPointerOut: &ptr,
                                                                             parameterSetSizeOut: &size, parameterSetCountOut: nil,
                                                                             nalUnitHeaderLengthOut: nil)
                        : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, parameterSetIndex: i, parameterSetPointerOut: &ptr,
                                                                             parameterSetSizeOut: &size, parameterSetCountOut: nil,
                                                                             nalUnitHeaderLengthOut: nil)
                    if st == noErr, let ptr {
                        out.append(contentsOf: startCode)
                        out.append(ptr, count: size)
                    }
                }
            }
        }

        let total = CMBlockBufferGetDataLength(block)
        var avcc = Data(count: total)
        let copied = avcc.withUnsafeMutableBytes { raw -> OSStatus in
            CMBlockBufferCopyDataBytes(block, atOffset: 0, dataLength: total, destination: raw.baseAddress!)
        }
        guard copied == noErr else { return }

        avcc.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            let bytes = raw.bindMemory(to: UInt8.self)
            var offset = 0
            while offset + nalLengthSize <= total {
                var len = 0
                for i in 0..<nalLengthSize { len = (len << 8) | Int(bytes[offset + i]) }
                offset += nalLengthSize
                if len <= 0 || offset + len > total { break }
                out.append(contentsOf: startCode)
                out.append(bytes.baseAddress! + offset, count: len)
                offset += len
            }
        }

        let pts = CMSampleBufferGetPresentationTimeStamp(sample)
        let micros = pts.isValid ? Int64(CMTimeGetSeconds(pts) * 1_000_000) : 0
        onEncoded?(out, micros, isKey)
    }
}
