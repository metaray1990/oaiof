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
        private var pendingExportUrl: URL?
        private var pendingReqId: String = ""

        func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
            webView.evaluateJavaScript("window.oaiofHost.setPlatformLabel('iOS WKWebView');", completionHandler: nil)
        }

        func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
            guard let raw = message.body as? String,
                  let data = raw.data(using: .utf8),
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let action = obj["action"] as? String else { return }

            let reqId = obj["reqId"] as? String ?? ""
            switch action {
            case "openDialog":
                presentOpenPicker()
            case "saveFile":
                let html = obj["html"] as? String ?? ""
                let title = obj["title"] as? String ?? "document"
                let forcedExt = obj["forcedExt"] as? String ?? ".docx"
                let ext = forcedExt.isEmpty ? ".docx" : forcedExt
                let stem = URL(fileURLWithPath: title).deletingPathExtension().lastPathComponent
                let tmpUrl = FileManager.default.temporaryDirectory.appendingPathComponent("\(stem)\(ext)")
                var errPtr: UnsafeMutablePointer<CChar>? = nil
                let rc = html.withCString { hPtr in
                    tmpUrl.path.withCString { pPtr in
                        oaiof_save_html_to_file(hPtr, pPtr, &errPtr)
                    }
                }
                if rc == 0 {
                    pendingReqId = reqId
                    pendingExportUrl = tmpUrl
                    presentExportPicker(for: tmpUrl)
                } else {
                    let errMsg = errPtr.map { String(cString: $0) } ?? "Save failed"
                    oaiof_free_string(errPtr)
                    notifySave(reqId: reqId, path: "", title: "", ok: false, err: errMsg)
                }
            case "exportPdf":
                guard let wv = webView else { return }
                let title = obj["title"] as? String ?? "document"
                let stem = URL(fileURLWithPath: title).deletingPathExtension().lastPathComponent
                let pdfUrl = FileManager.default.temporaryDirectory.appendingPathComponent("\(stem).pdf")
                wv.createPDF { result in
                    switch result {
                    case .success(let pdfData):
                        try? pdfData.write(to: pdfUrl)
                        self.pendingReqId = reqId
                        self.pendingExportUrl = pdfUrl
                        self.presentExportPicker(for: pdfUrl)
                    case .failure(let error):
                        self.evalJs("window.oaiofHost.onExportDone(\(self.jsQuote(reqId)), false, \(self.jsQuote(error.localizedDescription)));")
                    }
                }
            default:
                break
            }
        }

        private func topViewController() -> UIViewController? {
            guard let scene = UIApplication.shared.connectedScenes.first as? UIWindowScene,
                  let root = scene.windows.first(where: { $0.isKeyWindow })?.rootViewController else { return nil }
            var cur = root
            while let presented = cur.presentedViewController { cur = presented }
            return cur
        }

        private func presentOpenPicker() {
            let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.data, .content], asCopy: true)
            picker.delegate = self
            topViewController()?.present(picker, animated: true)
        }

        private func presentExportPicker(for url: URL) {
            let picker = UIDocumentPickerViewController(forExporting: [url], asCopy: true)
            picker.delegate = self
            topViewController()?.present(picker, animated: true)
        }

        func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
            guard let url = urls.first else { return }
            if let exportUrl = pendingExportUrl, url != exportUrl {
                pendingExportUrl = nil
                notifySave(reqId: pendingReqId, path: url.path, title: url.lastPathComponent, ok: true, err: "")
                return
            }
            var htmlPtr: UnsafeMutablePointer<CChar>? = nil
            var errPtr: UnsafeMutablePointer<CChar>? = nil
            let rc = url.path.withCString { pPtr in
                oaiof_load_file_to_html(pPtr, &htmlPtr, &errPtr)
            }
            if rc == 0, let hp = htmlPtr {
                let html = String(cString: hp)
                evalJs("window.oaiofHost.openDocument(\(jsQuote(url.path)), \(jsQuote(url.lastPathComponent)), \(jsQuote(html)));")
            }
            oaiof_free_string(htmlPtr)
            oaiof_free_string(errPtr)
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
