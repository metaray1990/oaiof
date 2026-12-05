import SwiftUI

@main
struct OaiofApp: App {
    var body: some Scene {
        WindowGroup {
            OaiofWebView()
                .ignoresSafeArea(.container, edges: .bottom)
        }
    }
}
