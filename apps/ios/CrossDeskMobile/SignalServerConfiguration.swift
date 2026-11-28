import Foundation

struct SignalServerConfiguration: Equatable {
    let host: String
    let signalPort: Int

    static let directOnly = Self(host: "", signalPort: 0)
    private static let customServerKey = "crossdesk.mobile.custom-signal-server"

    static func loadCustom(defaults: UserDefaults = .standard, allowedHost: (String) -> Bool) -> Self? {
        guard let saved = defaults.dictionary(forKey: customServerKey),
              let host = (saved["host"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
              allowedHost(host),
              let port = saved["port"] as? Int, (1...65535).contains(port) else { return nil }
        return Self(host: host, signalPort: port)
    }

    static func saveCustom(_ server: Self?, defaults: UserDefaults = .standard) {
        if let server {
            defaults.set(["host": server.host, "port": server.signalPort], forKey: customServerKey)
        } else {
            defaults.removeObject(forKey: customServerKey)
        }
    }
}
