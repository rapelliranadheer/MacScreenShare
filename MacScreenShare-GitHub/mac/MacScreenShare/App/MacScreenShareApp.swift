import SwiftUI

@main
struct MacScreenShareApp: App {
    @StateObject private var controller = AppController()

    var body: some Scene {
        MenuBarExtra {
            MenuBarContentView(controller: controller)
                .frame(width: 340)
                .padding(12)
        } label: {
            Image(systemName: controller.viewerConnected
                  ? "display.2"
                  : (controller.isRunning ? "rectangle.on.rectangle" : "display"))
        }
        .menuBarExtraStyle(.window)
    }
}

struct MenuBarContentView: View {
    @ObservedObject var controller: AppController

    var body: some View {
        VStack(alignment: .leading, spacing: 9) {
            HStack {
                Circle()
                    .fill(statusColor)
                    .frame(width: 8, height: 8)
                Text(controller.statusText)
                    .font(.headline)
                    .lineLimit(1)
                    .minimumScaleFactor(0.8)
                Spacer()
            }

            if let error = controller.lastError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Divider()

            VStack(alignment: .leading, spacing: 5) {
                HStack {
                    Text("Native Viewer")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Copy") { controller.copyNativeAddress() }
                        .controlSize(.small)
                }
                Text(controller.nativeAddress)
                    .font(.system(.body, design: .monospaced))
                    .textSelection(.enabled)

                HStack {
                    Text("Browser Fallback")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("Copy") { controller.copyURL() }
                        .controlSize(.small)
                }
                Text(controller.localURL)
                    .font(.system(.caption, design: .monospaced))
                    .foregroundStyle(.secondary)
                    .textSelection(.enabled)

                HStack {
                    Text("PIN")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button("New") { controller.regeneratePIN() }
                        .controlSize(.small)
                    Button("Copy") { controller.copyPIN() }
                        .controlSize(.small)
                }
                Text(controller.pin)
                    .font(.system(size: 20, weight: .semibold, design: .monospaced))
                    .tracking(2)
                    .textSelection(.enabled)
            }

            Divider()

            VStack(alignment: .leading, spacing: 6) {
                Picker("Scale", selection: $controller.displayPreset) {
                    ForEach(DisplayPreset.allCases) { preset in
                        Text(preset.label).tag(preset)
                    }
                }
                .controlSize(.small)

                Picker("Codec", selection: $controller.codec) {
                    ForEach(VideoCodec.allCases) { c in
                        Text(c.label).tag(c)
                    }
                }
                .controlSize(.small)

                HStack {
                    Picker("FPS", selection: $controller.targetFPS) {
                        Text("60").tag(60)
                        Text("90").tag(90)
                        Text("120").tag(120)
                    }
                    .controlSize(.small)

                    Picker("Mbps", selection: $controller.bitrateMbps) {
                        Text("25").tag(25)
                        Text("35").tag(35)
                        Text("50").tag(50)
                        Text("65").tag(65)
                        Text("80").tag(80)
                    }
                    .controlSize(.small)
                }

                Picker("Web Priority", selection: $controller.qualityMode) {
                    ForEach(StreamQualityMode.allCases) { mode in
                        Text(mode.label).tag(mode)
                    }
                }
                .controlSize(.small)
            }

            Divider()

            Toggle("Clipboard Sync (Mac ↔ Windows)", isOn: $controller.clipboardSyncEnabled)
            Toggle("Forward Mac Audio to Windows", isOn: $controller.audioForwardingEnabled)
            Toggle("Zero-Lag Local Cursor (Windows)", isOn: $controller.localCursor)
            Toggle("Map Windows Ctrl → Mac Cmd", isOn: $controller.mapCtrlToCmd)
            Toggle("Map Windows Alt → Mac Option", isOn: $controller.mapAltToOption)
            Toggle("Launch at Login", isOn: Binding(
                get: { controller.launchAtLogin },
                set: { controller.setLaunchAtLogin($0) }
            ))

            Divider()

            VStack(alignment: .leading, spacing: 4) {
                HStack {
                    Text("Screen Recording")
                        .font(.caption)
                    Spacer()
                    if controller.hasScreenPermission {
                        Text("Granted").font(.caption).foregroundStyle(.green)
                    } else {
                        Button("Request") { controller.requestScreenPermission() }
                            .controlSize(.mini)
                    }
                }
                HStack {
                    Text("Accessibility")
                        .font(.caption)
                    Spacer()
                    if controller.hasAccessibilityPermission {
                        Text("Granted").font(.caption).foregroundStyle(.green)
                    } else {
                        Button("Request") { controller.requestAccessibilityPermission() }
                            .controlSize(.mini)
                    }
                }
            }

            Divider()

            HStack(spacing: 8) {
                if controller.isRunning {
                    Button("Stop Display") { controller.stop() }
                        .buttonStyle(.borderedProminent)
                        .tint(.red)
                    if controller.viewerConnected {
                        Button("Kick") { controller.disconnectViewer() }
                    }
                } else {
                    Button("Start Extended Display") { controller.start() }
                        .buttonStyle(.borderedProminent)
                }
                Spacer()
                Button("Displays") { controller.openDisplaySettings() }
            }

            HStack {
                Spacer()
                Button("Quit") {
                    controller.stop()
                    NSApplication.shared.terminate(nil)
                }
                .controlSize(.small)
            }
        }
        .onAppear {
            controller.refreshPermissions()
        }
    }

    private var statusColor: Color {
        if controller.nativeConnected { return .green }
        if controller.viewerConnected { return .mint }
        if controller.isRunning { return .orange }
        return .gray
    }
}
