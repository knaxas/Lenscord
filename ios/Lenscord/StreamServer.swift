import Foundation
import Darwin

final class StreamServer {
    var onConnect: (() -> Void)?
    var onDisconnect: (() -> Void)?
    var onPacket: ((PacketType, UInt16, Data) -> Void)?

    private let lock = NSLock()
    private var clientFd: Int32 = -1
    private var queuedVideoFrames = 0
    private let sendQueue = DispatchQueue(label: "lenscord.send", qos: .userInteractive)
    private var started = false

    func start() {
        guard !started else { return }
        started = true
        let t = Thread { [weak self] in self?.acceptLoop() }
        t.name = "lenscord.accept"
        t.qualityOfService = .userInitiated
        t.start()
    }

    var isConnected: Bool {
        lock.lock(); defer { lock.unlock() }
        return clientFd >= 0
    }

    @discardableResult
    func send(_ type: PacketType, flags: UInt16 = 0, payload: Data, isVideo: Bool = false) -> Bool {
        lock.lock()
        let fd = clientFd
        if fd < 0 { lock.unlock(); return false }
        if isVideo {
            if queuedVideoFrames >= 6 { lock.unlock(); return false }
            queuedVideoFrames += 1
        }
        lock.unlock()

        let header = Proto.header(type: type, flags: flags, length: payload.count)
        sendQueue.async { [weak self] in
            guard let self else { return }
            let ok = self.writeAll(fd, header) && self.writeAll(fd, payload)
            if !ok { shutdown(fd, SHUT_RDWR) }
            if isVideo {
                self.lock.lock(); self.queuedVideoFrames -= 1; self.lock.unlock()
            }
        }
        return true
    }

    private func acceptLoop() {
        while true {
            let listenFd = makeListener()
            if listenFd < 0 { Thread.sleep(forTimeInterval: 1); continue }
            while true {
                let fd = accept(listenFd, nil, nil)
                if fd < 0 {
                    if errno == EINTR || errno == ECONNABORTED { continue }
                    break
                }
                configureClient(fd)
                lock.lock()
                let old = clientFd
                clientFd = fd
                queuedVideoFrames = 0
                lock.unlock()
                if old >= 0 { shutdown(old, SHUT_RDWR) }
                let reader = Thread { [weak self] in self?.readLoop(fd) }
                reader.name = "lenscord.read"
                reader.qualityOfService = .userInitiated
                reader.start()
            }
            close(listenFd)
            Thread.sleep(forTimeInterval: 0.5)
        }
    }

    private func makeListener() -> Int32 {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        if fd < 0 { return -1 }
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = Proto.port.bigEndian
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        if bound != 0 || listen(fd, 4) != 0 {
            close(fd)
            return -1
        }
        return fd
    }

    private func configureClient(_ fd: Int32) {
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, socklen_t(MemoryLayout<Int32>.size))
        var buf: Int32 = 4 * 1024 * 1024
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, socklen_t(MemoryLayout<Int32>.size))
    }

    private func readLoop(_ fd: Int32) {
        onConnect?()
        var header = [UInt8](repeating: 0, count: 8)
        while readAll(fd, &header, 8) {
            let length = Int(UInt32(header[0]) | UInt32(header[1]) << 8 | UInt32(header[2]) << 16 | UInt32(header[3]) << 24)
            let rawType = UInt16(header[4]) | UInt16(header[5]) << 8
            let flags = UInt16(header[6]) | UInt16(header[7]) << 8
            if length > Proto.maxPacketBytes { break }
            var payload = [UInt8](repeating: 0, count: length)
            if length > 0 && !readAll(fd, &payload, length) { break }
            if let type = PacketType(rawValue: rawType) {
                onPacket?(type, flags, Data(payload))
            }
        }
        lock.lock()
        let wasCurrent = clientFd == fd
        if wasCurrent { clientFd = -1 }
        lock.unlock()
        sendQueue.async { close(fd) }
        if wasCurrent { onDisconnect?() }
    }

    private func readAll(_ fd: Int32, _ buffer: inout [UInt8], _ count: Int) -> Bool {
        var done = 0
        while done < count {
            let n = buffer.withUnsafeMutableBytes { recv(fd, $0.baseAddress! + done, count - done, 0) }
            if n <= 0 {
                if n < 0 && errno == EINTR { continue }
                return false
            }
            done += n
        }
        return true
    }

    private func writeAll(_ fd: Int32, _ data: Data) -> Bool {
        if data.isEmpty { return true }
        return data.withUnsafeBytes { raw -> Bool in
            guard let base = raw.baseAddress else { return false }
            var done = 0
            while done < raw.count {
                let n = Darwin.send(fd, base + done, raw.count - done, 0)
                if n <= 0 {
                    if n < 0 && errno == EINTR { continue }
                    return false
                }
                done += n
            }
            return true
        }
    }
}
