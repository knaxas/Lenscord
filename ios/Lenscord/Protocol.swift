import Foundation

enum PacketType: UInt16 {
    case hello = 1
    case start = 2
    case stop = 3
    case video = 4
    case keyframeRequest = 5
    case status = 6
    case control = 7
}

enum Proto {
    static let port: UInt16 = 47800
    static let flagKeyframe: UInt16 = 1
    static let maxPacketBytes = 64 * 1024 * 1024

    static func header(type: PacketType, flags: UInt16, length: Int) -> Data {
        var d = Data(capacity: 8)
        withUnsafeBytes(of: UInt32(length).littleEndian) { d.append(contentsOf: $0) }
        withUnsafeBytes(of: type.rawValue.littleEndian) { d.append(contentsOf: $0) }
        withUnsafeBytes(of: flags.littleEndian) { d.append(contentsOf: $0) }
        return d
    }

    static func json(_ object: [String: Any]) -> Data {
        (try? JSONSerialization.data(withJSONObject: object)) ?? Data("{}".utf8)
    }
}
