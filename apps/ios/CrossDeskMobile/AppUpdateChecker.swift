import Foundation
import Combine

// One task per session. URLSession's default serial delegate queue owns the buffer.
final class ReleaseResponseDelegate: NSObject, URLSessionDataDelegate, @unchecked Sendable {
    private let maximumBytes = 8 * 1024 * 1024
    private let completion: (Data?) -> Void
    private var body: Data?

    init(completion: @escaping (Data?) -> Void) {
        self.completion = completion
    }

    func urlSession(_ session: URLSession, task: URLSessionTask,
                    willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest,
                    completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask,
                    didReceive response: URLResponse,
                    completionHandler: @escaping (URLSession.ResponseDisposition) -> Void) {
        guard (response as? HTTPURLResponse)?.statusCode == 200,
              response.expectedContentLength <= Int64(maximumBytes) else {
            body = nil
            completionHandler(.cancel)
            return
        }
        body = Data()
        completionHandler(.allow)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
        guard let count = body?.count else { return }
        guard data.count <= maximumBytes - count else {
            body = nil
            dataTask.cancel()
            return
        }
        body?.append(data)
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        let result = error == nil ? body : nil
        body = nil
        session.finishTasksAndInvalidate()
        DispatchQueue.main.async { self.completion(result) }
    }
}

/// Main-thread checks of published iOS builds in this fork.
final class AppUpdateChecker: ObservableObject {
    enum Status { case idle, checking, upToDate, available, failed }
    // Fetchers complete asynchronously on the main thread.
    typealias Fetch = (@escaping (Data?) -> Void) -> (() -> Void)
    @Published private(set) var status: Status = .idle
    @Published private(set) var availableVersion = ""
    @Published private(set) var releaseURL: URL?
    var updateAvailable: Bool { !availableVersion.isEmpty && releaseURL != nil }
    let currentVersion: String

    typealias Compare = (String, Data) -> [String: String]?
    private let compare: Compare
    private let fetch: Fetch
    private let now: () -> Date
    private var nextAutomaticCheck: Date?
    private var statusBeforeCheck: Status = .idle
    private var enabled = false
    private var generation = UUID()
    private var cancelRequest: (() -> Void)?

    static func installedVersion(marketing: String, tag: String?) -> String {
        guard let tag else { return marketing }
        let tagged: Substring
        if tag.hasPrefix("ios-v") { tagged = tag.dropFirst(5) }
        else if tag.hasPrefix("v") { tagged = tag.dropFirst() }
        else { return marketing }
        return tagged.split(separator: "-").first.map(String.init) == marketing ? String(tagged) : marketing
    }

    init(currentVersion: String,
         compare: @escaping Compare,
         fetch: @escaping Fetch = AppUpdateChecker.fetchReleases,
         now: @escaping () -> Date = Date.init) {
        self.currentVersion = currentVersion
        self.compare = compare
        self.fetch = fetch
        self.now = now
    }

    deinit {
        cancelRequest?()
    }

    func setEnabled(_ value: Bool) {
        guard enabled != value else { return }
        enabled = value
        if enabled { checkIfNeeded(); return }
        generation = UUID()
        cancelRequest?()
        cancelRequest = nil
        if status == .checking {
            status = statusBeforeCheck
        }
    }

    /// Reuse this run's result for six hours; failed requests can retry after 15 minutes.
    func checkIfNeeded() {
        if let nextAutomaticCheck, now() < nextAutomaticCheck { return }
        checkNow()
    }

    /// Manual checks bypass the automatic cooldown, but still require consent and foreground.
    func checkNow() {
        guard enabled, status != .checking else { return }
        statusBeforeCheck = status
        status = .checking
        let token = UUID()
        generation = token
        cancelRequest = fetch { [weak self] data in
            guard let self, self.enabled, self.generation == token else { return }
            self.cancelRequest = nil
            // A cancelled request does not consume the automatic-check interval.
            self.nextAutomaticCheck = self.now().addingTimeInterval(15 * 60)
            guard let data, let update = self.compare(self.currentVersion, data),
                  let version = update["version"] else {
                self.status = .failed
                return
            }
            self.availableVersion = version
            self.releaseURL = version.isEmpty ? nil : update["url"].flatMap(URL.init(string:))
            self.status = self.updateAvailable ? .available : .upToDate
            self.nextAutomaticCheck = self.now().addingTimeInterval(6 * 60 * 60)
        }
    }

    static func fetchReleases(_ completion: @escaping (Data?) -> Void) -> (() -> Void) {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpShouldSetCookies = false
        configuration.urlCredentialStorage = nil
        configuration.timeoutIntervalForResource = 15
        let session = URLSession(configuration: configuration, delegate: ReleaseResponseDelegate(completion: completion),
                                 delegateQueue: nil)
        let url = URL(string: "https://api.github.com/repos/vshia98/crossdesk/releases?per_page=100")!
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 15)
        request.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
        request.setValue("CrossDesk-Update-Check", forHTTPHeaderField: "User-Agent")
        let task = session.dataTask(with: request)
        task.resume()
        return { task.cancel(); session.invalidateAndCancel() }
    }
}
