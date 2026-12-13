import SwiftUI
import UIKit
import UniformTypeIdentifiers
import WebKit

struct OaiofWebView: UIViewRepresentable {
    func makeCoordinator() -> Coordinator {
        Coordinator()
    }

    func makeUIView(context: Context) -> WKWebView {
        let config = WKWebViewConfiguration()
        config.userContentController.add(context.coordinator, name: "oaiof")
        let webView = WKWebView(frame: .zero, configuration: config)
        webView.navigationDelegate = context.coordinator
        context.coordinator.webView = webView

        if let htmlUrl = Bundle.main.url(forResource: "index", withExtension: "html"),
           let html = try? String(contentsOf: htmlUrl, encoding: .utf8) {
            webView.loadHTMLString(html, baseURL: htmlUrl.deletingLastPathComponent())
        }
        return webView
    }

    func updateUIView(_ uiView: WKWebView, context: Context) {}

    final class Coordinator: NSObject, WKScriptMessageHandler, WKNavigationDelegate, UIDocumentPickerDelegate {
        weak var webView: WKWebView?
        private struct Export {
            let reqId: String
            let file: URL
            let copy: Bool
        }
        private enum Operation {
            case opening
            case exporting(Export)
        }

        private let workspace = DocumentWorkspace()
        private let worker = DispatchQueue(label: "com.oaiof.documents", qos: .userInitiated)
        private var sources = [String: URL]()
        private var operation: Operation?
        private var busy = false

        func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
            evalJs("window.oaiofHost.setPlatformLabel('iOS WKWebView');")
        }

        func userContentController(_ controller: WKUserContentController, didReceive message: WKScriptMessage) {
            guard let raw = message.body as? String,
                  let data = raw.data(using: .utf8),
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let action = obj["action"] as? String else { return }
            let reqId = obj["reqId"] as? String ?? ""
            if action == "releaseDocument" {
                if let path = obj["path"] as? String, let file = sources.removeValue(forKey: path) {
                    let files = workspace
                    worker.async { files.discard(file) }
                }
                return
            }
            let pdf = action == "exportPdf"
            let copy = pdf || (obj["exportCopy"] as? Bool ?? false)
            guard action == "openDialog" || action == "saveFile" || pdf else { return }
            guard !busy, operation == nil else {
                let message = "请等待当前文件操作完成。"
                if action == "openDialog" { showError(message) }
                else { reportFailure(reqId, copy: copy, message: message) }
                return
            }
            if action == "openDialog" {
                let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.data, .content], asCopy: true)
                if !present(picker, operation: .opening) { showError("无法打开文件选择器。") }
                return
            }

            let sourcePath = obj["path"] as? String ?? ""
            let source = sources[sourcePath]
            guard sourcePath.isEmpty || source != nil else {
                reportFailure(reqId, copy: copy, message: "找不到编辑用的源文件，请重新打开文档。")
                return
            }
            let title = obj["title"] as? String ?? "document"
            let html = obj["html"] as? String ?? ""
            let isSaveAs = obj["isSaveAs"] as? Bool ?? false
            var ext = (obj["forcedExt"] as? String ?? "").lowercased()
            if pdf {
                ext = ".pdf"
            } else if !isSaveAs, !copy, let file = source {
                ext = "." + file.pathExtension.lowercased()
            } else if ext.isEmpty {
                ext = ".docx"
            }
            // Use the document HTML, never a screenshot of the live editor.
            let outputExt = ext
            let files = workspace
            busy = true
            worker.async {
                let result = Result { try files.write(html: html, source: source, title: title, ext: outputExt) }
                DispatchQueue.main.async {
                    self.busy = false
                    switch result {
                    case .success(let file):
                        let export = Export(reqId: reqId, file: file, copy: copy)
                        let picker = UIDocumentPickerViewController(forExporting: [file], asCopy: true)
                        if !self.present(picker, operation: .exporting(export)) {
                            files.discard(file)
                            self.reportFailure(reqId, copy: copy, message: "无法打开保存位置选择器。")
                        }
                    case .failure(let error):
                        self.reportFailure(reqId, copy: copy, message: error.localizedDescription)
                    }
                }
            }
        }

        private func present(_ picker: UIDocumentPickerViewController, operation: Operation) -> Bool {
            guard let root = webView?.window?.rootViewController else { return false }
            var parent = root
            while let presented = parent.presentedViewController { parent = presented }
            guard !parent.isBeingDismissed else { return false }
            self.operation = operation
            picker.delegate = self
            parent.present(picker, animated: true)
            return true
        }

        func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
            if case .exporting(let export)? = operation {
                workspace.discard(export.file)
                evalJs("window.oaiofHost.onSaveCancelled(\(jsQuote(export.reqId)));")
            }
            operation = nil
        }

        func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
            guard let picked = urls.first else {
                documentPickerWasCancelled(controller)
                return
            }
            guard let pending = operation else { return }
            operation = nil
            switch pending {
            case .opening:
                let files = workspace
                busy = true
                worker.async {
                    let result = Result { try files.open(picked) }
                    DispatchQueue.main.async {
                        self.busy = false
                        switch result {
                        case .success(let document):
                            let (file, html) = document
                            self.sources[file.path] = file
                            self.evalJs("window.oaiofHost.openDocument(\(self.jsQuote(file.path)), " +
                                "\(self.jsQuote(picked.lastPathComponent)), \(self.jsQuote(html)));")
                        case .failure(let error):
                            self.showError(error.localizedDescription)
                        }
                    }
                }
            case .exporting(let export):
                if export.copy {
                    workspace.discard(export.file)
                    notifyExport(export.reqId, ok: true, message: picked.lastPathComponent)
                } else {
                    // The destination belongs to Files. Keep our own immutable
                    // source for subsequent edits, even if the user renamed it.
                    sources[export.file.path] = export.file
                    notifySave(reqId: export.reqId, path: export.file.path, title: picked.lastPathComponent,
                               ok: true, err: "")
                }
            }
        }

        private func showError(_ message: String) {
            evalJs("window.oaiofHost.showError(\(jsQuote(message)));")
        }

        private func reportFailure(_ reqId: String, copy: Bool, message: String) {
            if copy { notifyExport(reqId, ok: false, message: message) }
            else { notifySave(reqId: reqId, path: "", title: "", ok: false, err: message) }
        }

        private func notifyExport(_ reqId: String, ok: Bool, message: String) {
            evalJs("window.oaiofHost.onExportDone(\(jsQuote(reqId)), \(ok ? "true" : "false"), \(jsQuote(message)));")
        }

        private func notifySave(reqId: String, path: String, title: String, ok: Bool, err: String) {
            evalJs("window.oaiofHost.onFileSaved(\(jsQuote(reqId)), \(jsQuote(path)), \(jsQuote(title)), \(ok ? "true" : "false"), \(jsQuote(err)));")
        }

        private func evalJs(_ script: String) {
            DispatchQueue.main.async {
                self.webView?.evaluateJavaScript(script, completionHandler: nil)
            }
        }

        private func jsQuote(_ s: String) -> String {
            if let data = try? JSONSerialization.data(withJSONObject: [s]),
               let arr = String(data: data, encoding: .utf8),
               arr.count >= 2 {
                return String(arr.dropFirst().dropLast())
            }
            return "\"\""
        }
    }
}
