import SwiftUI

@main
struct LenscordApp: App {
    @StateObject private var controller = StreamController()

    var body: some Scene {
        WindowGroup {
            ContentView()
                .environmentObject(controller)
                .onAppear {
                    UIApplication.shared.isIdleTimerDisabled = true
                    controller.start()
                }
        }
    }
}

struct ContentView: View {
    @EnvironmentObject var controller: StreamController
    @State private var dimmed = false
    @State private var savedBrightness: CGFloat = 0.5

    var body: some View {
        ZStack {
            Color(red: 0.05, green: 0.06, blue: 0.075).ignoresSafeArea()
            VStack(spacing: 22) {
                ZStack {
                    RoundedRectangle(cornerRadius: 18).fill(Color(red: 0.30, green: 0.55, blue: 1.0)).frame(width: 72, height: 72)
                    Circle().fill(.white).frame(width: 40, height: 40)
                    Circle().fill(Color(red: 0.30, green: 0.55, blue: 1.0)).frame(width: 22, height: 22)
                }
                Text("Lenscord").font(.system(size: 30, weight: .semibold)).foregroundColor(.white)

                HStack(spacing: 10) {
                    Circle().fill(statusColor).frame(width: 10, height: 10)
                    Text(statusText).font(.system(size: 18, weight: .medium)).foregroundColor(.white)
                }
                .padding(.horizontal, 18).padding(.vertical, 10)
                .background(statusColor.opacity(0.15)).clipShape(Capsule())

                Text(hintText)
                    .font(.system(size: 15)).foregroundColor(Color(white: 0.6))
                    .multilineTextAlignment(.center).frame(maxWidth: 460)

                if case .streaming = controller.state {
                    Button(action: toggleDim) {
                        Text(dimmed ? "Bildschirm aufhellen" : "Bildschirm abdunkeln")
                            .font(.system(size: 15, weight: .medium))
                            .padding(.horizontal, 18).padding(.vertical, 10)
                            .background(Color(white: 0.15)).foregroundColor(.white).clipShape(Capsule())
                    }
                }
            }
            .padding(32)
        }
        .statusBarHidden(true)
        .onChange(of: controller.state) { s in
            if case .streaming = s {} else if dimmed { toggleDim() }
        }
    }

    private var statusColor: Color {
        switch controller.state {
        case .waiting: return Color(white: 0.55)
        case .connected: return Color(red: 0.30, green: 0.55, blue: 1.0)
        case .streaming: return Color(red: 0.24, green: 0.84, blue: 0.55)
        case .error: return Color(red: 0.94, green: 0.42, blue: 0.42)
        }
    }

    private var statusText: String {
        if !controller.cameraAllowed { return "Kein Kamerazugriff" }
        switch controller.state {
        case .waiting: return "Warte auf PC…"
        case .connected: return "Mit PC verbunden"
        case .streaming(let info): return "Überträgt · \(info)"
        case .error(let msg): return msg
        }
    }

    private var hintText: String {
        if !controller.cameraAllowed { return "Erlaube den Kamerazugriff unter Einstellungen › Lenscord." }
        switch controller.state {
        case .waiting:
            return "Verbinde das Gerät per USB mit dem PC und starte Lenscord unter Windows. Tippe bei Nachfrage auf „Vertrauen“."
        case .connected:
            return "Auflösung und Bildrate wählst du in Lenscord am PC."
        case .streaming:
            return "Lass die App im Vordergrund geöffnet. iOS erlaubt keinen Kamerazugriff im Hintergrund."
        case .error:
            return "Wähle am PC eine andere Auflösung oder Bildrate."
        }
    }

    private func toggleDim() {
        if dimmed {
            UIScreen.main.brightness = savedBrightness
        } else {
            savedBrightness = UIScreen.main.brightness
            UIScreen.main.brightness = 0.01
        }
        dimmed.toggle()
    }
}
