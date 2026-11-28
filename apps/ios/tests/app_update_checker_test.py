"""Run the production event-driven update checker with a deterministic transport."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == "darwin", "requires the Apple Swift runtime")
class AppUpdateCheckerTest(unittest.TestCase):
    def test_visit_session_end_failures_and_lifecycle(self):
        source = Path(__file__).resolve().parents[1] / "CrossDeskMobile/AppUpdateChecker.swift"
        with tempfile.TemporaryDirectory(prefix="crossdesk-app-update-tests-") as directory:
            harness = Path(directory) / "Tests.swift"
            harness.write_text(r'''
import Foundation

func expect(_ condition: @autoclosure () -> Bool, _ message: String) {
    if !condition() { fatalError(message) }
}

@MainActor
func checkResponse(status: Int = 200, length: Int? = nil, chunks: [Data] = [],
                   error: Error? = nil, disposition: URLSession.ResponseDisposition = .allow,
                   expected: Data?) async {
    let session = URLSession(configuration: .ephemeral)
    let url = URL(string: "https://example.invalid/releases")!
    let task = session.dataTask(with: url) // Suspended throughout; no network request.
    defer { task.cancel() }
    let response = HTTPURLResponse(url: url, statusCode: status, httpVersion: "HTTP/1.1",
                                   headerFields: length.map { ["Content-Length": String($0)] } ?? [:])!
    let actual: Data? = await withCheckedContinuation { continuation in
        let delegate = ReleaseResponseDelegate { result in
            expect(Thread.isMainThread, "Release response delivered on main thread")
            continuation.resume(returning: result)
        }
        delegate.urlSession(session, dataTask: task, didReceive: response) { decision in
            expect(decision == disposition, "Reject invalid or oversized headers immediately")
        }
        for chunk in chunks {
            delegate.urlSession(session, dataTask: task, didReceive: chunk)
        }
        delegate.urlSession(session, task: task, didCompleteWithError: error)
    }
    expect(actual == expected, "Return only complete release data within the size limit")
}
@MainActor
final class Fixture {
    var replies: [(Data?) -> Void] = []
    var cancellations = 0
    var time = Date(timeIntervalSince1970: 0)
    lazy var checker = AppUpdateChecker(currentVersion: "0.0.1",
        compare: { installed, bytes in
            guard let value = String(data: bytes, encoding: .utf8) else { return nil }
            return value == installed ? ["version": "", "url": ""] :
                ["version": value, "url": "https://github.com/vshia98/crossdesk/releases/tag/ios-v" + value]
        },
        fetch: { completion in
        self.replies.append(completion)
        return { self.cancellations += 1 }
    }, now: { self.time })
    func reply(_ value: String?) {
        replies.last!(value.map { Data($0.utf8) })
    }
}
@main
enum Tests {
    @MainActor static func main() async {
        let limit = 8 * 1024 * 1024
        let full = Data(repeating: 0, count: limit)
        await checkResponse(length: limit + 1, disposition: .cancel, expected: nil)
        await checkResponse(status: 404, disposition: .cancel, expected: nil)
        await checkResponse(chunks: [Data([1]), Data([2])], expected: Data([1, 2]))
        await checkResponse(length: limit, chunks: [full], expected: full)
        await checkResponse(chunks: [full, Data([1]), Data([2])], expected: nil)
        await checkResponse(chunks: [Data([1])], error: URLError(.cancelled), expected: nil)
        expect(AppUpdateChecker.installedVersion(marketing: "1.7.6", tag: "v1.7.6-2-20261128") == "1.7.6-2-20261128", "Keep the installed release patch")
        expect(AppUpdateChecker.installedVersion(marketing: "1.7.6", tag: "ios-v2.0.0") == "1.7.6", "Use local marketing version for unrelated tags")
        let f = Fixture()
        f.checker.checkNow()
        expect(f.replies.isEmpty, "No checks without consent and foreground")
        f.checker.setEnabled(true)
        f.checker.checkNow()
        f.checker.setEnabled(true)
        expect(f.replies.count == 1, "Deduplicate concurrent checks")
        f.reply("0.0.2")
        expect(f.checker.updateAvailable && f.checker.status == .available, "Show badge")
        f.checker.setEnabled(true)
        expect(f.replies.count == 1, "Duplicate active callbacks do not recheck after completion")
        f.checker.setEnabled(false)
        f.time.addTimeInterval(6 * 60 * 60)
        f.checker.setEnabled(true)
        expect(f.replies.count == 2, "A new visit checks after the automatic cooldown")
        f.reply(nil)
        expect(f.checker.status == .failed && f.checker.updateAvailable,
               "Failed checks retain discovered update")
        f.checker.setEnabled(true)
        expect(f.replies.count == 2, "A failure does not restart the check")
        // The About action explicitly bypasses the automatic cooldown.
        f.checker.checkNow()
        f.checker.checkNow()
        expect(f.replies.count == 3, "Explicit events check again without a cooldown and deduplicate")
        f.reply("0.0.1")
        expect(!f.checker.updateAvailable && f.checker.status == .upToDate,
               "Successful current-version check clears badge")
        f.checker.checkNow()
        let stale = f.replies.last!
        f.checker.setEnabled(false)
        expect(f.cancellations == 1, "Background/revocation cancels request")
        stale(Data("9.0.0".utf8))
        expect(!f.checker.updateAvailable, "Ignore cancelled response")
        f.time.addTimeInterval(6 * 60 * 60)
        f.checker.setEnabled(true)
        stale(Data("9.0.0".utf8))
        expect(f.checker.status == .checking, "Ignore old response during new request")
        f.reply("0.0.2")
        f.checker.setEnabled(false)
        let beforeForeground = f.replies.count
        f.checker.checkNow()
        expect(f.replies.count == beforeForeground, "Session endings in background do not check")
        f.time.addTimeInterval(6 * 60 * 60)
        f.checker.setEnabled(true)
        expect(f.replies.count == beforeForeground + 1, "Check once on return from background")
        expect(f.checker.updateAvailable, "Retain badge while rechecking")
        f.checker.setEnabled(false)
    }
}
''')
            binary = Path(directory) / "app-update-tests"
            subprocess.run(["xcrun", "swiftc", str(source), str(harness), "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
