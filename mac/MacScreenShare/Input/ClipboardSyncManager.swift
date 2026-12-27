import Foundation
import AppKit

/// Polls NSPasteboard.general for plain-text changes while active and syncs UTF-8 text
/// with the native Windows viewer (`0x50 CLIPBOARD_TEXT`), preventing echo loops.
final class ClipboardSyncManager {
    private static let maxTextBytes = 256 * 1024

    private var timer: DispatchSourceTimer?
    private let queue = DispatchQueue(label: "com.local.MacScreenShare.clipboard", qos: .utility)
    private var lastChangeCount: Int = 0
    private var isActive = false

    var onLocalTextChanged: ((String) -> Void)?

    func start() {
        queue.async { [weak self] in
            guard let self, !self.isActive else { return }
            self.isActive = true
            DispatchQueue.main.sync {
                self.lastChangeCount = NSPasteboard.general.changeCount
            }

            let t = DispatchSource.makeTimerSource(queue: self.queue)
            t.schedule(deadline: .now() + 0.35, repeating: 0.35)
            t.setEventHandler { [weak self] in
                self?.checkLocalPasteboard()
            }
            t.resume()
            self.timer = t
        }
    }

    func stop() {
        queue.async { [weak self] in
            guard let self else { return }
            self.isActive = false
            self.timer?.cancel()
            self.timer = nil
        }
    }

    /// Applies clipboard text received from Windows without echoing it back to Windows.
    func applyRemoteText(_ text: String) {
        guard !text.isEmpty, text.utf8.count <= Self.maxTextBytes else { return }
        DispatchQueue.main.async { [weak self] in
            let pb = NSPasteboard.general
            if pb.string(forType: .string) == text {
                self?.queue.async {
                    self?.lastChangeCount = pb.changeCount
                }
                return
            }
            pb.clearContents()
            pb.setString(text, forType: .string)
            let newCount = pb.changeCount
            self?.queue.async {
                self?.lastChangeCount = newCount
            }
        }
    }

    private func checkLocalPasteboard() {
        guard isActive else { return }
        var changedText: String?
        var newCount = lastChangeCount

        DispatchQueue.main.sync {
            let pb = NSPasteboard.general
            if pb.changeCount != self.lastChangeCount {
                newCount = pb.changeCount
                if let str = pb.string(forType: .string),
                   !str.isEmpty,
                   str.utf8.count <= Self.maxTextBytes {
                    changedText = str
                }
            }
        }

        lastChangeCount = newCount
        if let changedText {
            onLocalTextChanged?(changedText)
        }
    }

    deinit {
        timer?.cancel()
    }
}
