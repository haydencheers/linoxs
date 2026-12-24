// SPDX-License-Identifier: GPL-2.0
//
// Linoxs.app: the environments of linoxs in a window. A front for the
// `linoxs` command next to it (or on the PATH): what it does, the command
// does too, and it shows the command for each.
//
//   start, stop, a shell in Terminal, a desktop (decision 0019), the Linux
//   programs as Mac apps, folders of the Mac shared, memory, CPUs, a larger disk,
//   delete; the programs or Compose services inside, with
//   their memory; new environments
//   and new desktops, with what the command prints while it works.
//
// LINOXS_HOME, if set, is the store, as for the command. --snapshot FILE
// (tests): draw the window once the list has come, as a PNG, and end; with
// --detail NAME, that environment's page; with --new env|desktop, the sheet
// that makes one; with --detail NAME --new resize, the sheet for a larger
// disk. --resize NAME GB (tests): what that sheet's button does, then end.
// --machine NAME MB CPUS (tests): what the Memory and CPUs menus do.
// --inside NAME (tests): what its page says of what runs in it, as text.
// --ui VIEW STEP... (tests): see UITest.swift.
import AppKit
import SwiftUI

// MARK: - the command

enum Linoxs {
    /// linoxs next to the app (build/host/Linoxs.app), or on the PATH
    static let path: String = {
        // UI tests (UITest.swift): a command that records what it is called with
        if let t = ProcessInfo.processInfo.environment["LINOXS_UI_CLI"] { return t }
        let next = Bundle.main.bundleURL.deletingLastPathComponent().appending(path: "linoxs").path
        if FileManager.default.isExecutableFile(atPath: next) { return next }
        for dir in (ProcessInfo.processInfo.environment["PATH"] ?? "").split(separator: ":") + ["/usr/local/bin", "/opt/homebrew/bin"] {
            let p = "\(dir)/linoxs"
            if FileManager.default.isExecutableFile(atPath: p) { return p }
        }
        return next
    }()

    /// Runs it to the end; its standard output, and error, and status
    static func run(_ args: [String]) async -> (out: String, err: String, status: Int32) {
        await withCheckedContinuation { done in
            DispatchQueue.global().async {
                let p = Process(), o = Pipe(), e = Pipe()
                p.executableURL = URL(filePath: path)
                p.arguments = args
                p.standardInput = FileHandle.nullDevice
                p.standardOutput = o
                p.standardError = e
                do { try p.run() } catch {
                    done.resume(returning: ("", "\(path): \(error.localizedDescription)", 127))
                    return
                }
                let out = o.fileHandleForReading.readDataToEndOfFile(), err = e.fileHandleForReading.readDataToEndOfFile()
                p.waitUntilExit()
                done.resume(returning: (String(decoding: out, as: UTF8.self), String(decoding: err, as: UTF8.self), p.terminationStatus))
            }
        }
    }

    /// Runs it, giving each line it prints as it comes; then its status
    static func stream(_ args: [String], line: @escaping @MainActor (String) -> Void) async -> Int32 {
        await withCheckedContinuation { done in
            let p = Process(), o = Pipe()
            p.executableURL = URL(filePath: path)
            p.arguments = args
            p.standardInput = FileHandle.nullDevice
            p.standardOutput = o
            p.standardError = o
            o.fileHandleForReading.readabilityHandler = { h in
                let d = h.availableData
                guard !d.isEmpty else { h.readabilityHandler = nil; return }
                for l in String(decoding: d, as: UTF8.self).split(whereSeparator: \.isNewline) {
                    let s = String(l)
                    Task { @MainActor in line(s) }
                }
            }
            p.terminationHandler = { done.resume(returning: $0.terminationStatus) }
            do { try p.run() } catch { done.resume(returning: 127) }
        }
    }

    /// Starts it and leaves it: a window of its own (gui, desktop)
    static func detach(_ args: [String]) {
        let p = Process()
        p.executableURL = URL(filePath: path)
        p.arguments = args
        p.standardInput = FileHandle.nullDevice
        p.standardOutput = FileHandle.nullDevice
        p.standardError = FileHandle.nullDevice
        try? p.run()
    }

    /// A shell in it, in the Mac's Terminal
    static func shell(_ name: String) {
        let dir = FileManager.default.temporaryDirectory.appending(path: "linoxs-app")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let f = dir.appending(path: "\(name).command")
        var text = "#!/bin/sh\n"
        if let h = ProcessInfo.processInfo.environment["LINOXS_HOME"] { text += "export LINOXS_HOME=\(quoted(h))\n" }
        text += "clear\nexec \(quoted(path)) shell \(quoted(name))\n"
        try? text.write(to: f, atomically: true, encoding: .utf8)
        chmod(f.path, 0o700)
        if UITest.on { detach(["ui-terminal", f.path]); return }	// no Terminal in tests
        NSWorkspace.shared.open([f], withApplicationAt: URL(filePath: "/System/Applications/Utilities/Terminal.app"),
                                configuration: NSWorkspace.OpenConfiguration())
    }

    static func quoted(_ s: String) -> String { "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'" }
}

// MARK: - what there is

struct Env: Decodable, Identifiable, Hashable {
    let Name: String
    let Image: String?
    let State: String
    let Programs: Int
    let Memory: Int64
    let Disk: Int64         // what it takes on the Mac
    let DiskSize: Int64?    // how far it can fill
    let MemorySize: Int64?  // what it has when it starts (update -m, --cpus)
    let Cpus: Int?
    let Desktop: String?
    let Systemd: Bool
    let MacFiles: Bool?     // the Mac's home folder and drives (decision 0024)
    var id: String { Name }
    var running: Bool { State == "running" }
    var diskGB: Int { Int((DiskSize ?? 0) >> 30) }	// as --size counts
}

/// What `linoxs ps --in NAME` tells: what runs inside, and its memory. A
/// Compose project's services, or the programs of any other
struct Inside: Decodable, Equatable {
    struct Item: Decodable, Equatable {
        let Names: String
        let Image: String
        let State: String
        let Status: String
        let Ports: String
        let Memory: Int64?	// nil: it does not run
        let Processes: Int
        let Command: String
        var up: Bool { State == "running" }
    }
    let Kind: String	// compose, programs
    let Items: [Item]

    var compose: Bool { Kind == "compose" }
    /// Services: those that run first. Programs come with the largest first
    var sorted: [Item] { Items.filter(\.up) + Items.filter { !$0.up } }
    var heading: String { compose ? "Compose services" : "Programs" }
    var summary: String {
        let used = bytes(Items.compactMap(\.Memory).reduce(0, +))
        return compose ? "\(Items.filter(\.up).count) of \(Items.count) running, \(used)" : used
    }
    /// What is under an item's name, and at its right
    func detail(_ c: Item) -> String { compose ? c.Image : c.Processes > 1 ? "\(c.Processes) processes" : c.Command }
    func ports(_ c: Item) -> String { c.Ports.replacingOccurrences(of: "->", with: " → ").replacingOccurrences(of: "/tcp", with: "") }

    static func words(_ name: String) -> [String] { ["ps", "-a", "--in", name, "--format", "json"] }

    /// Of NAME, which runs; or why not
    static func ask(_ name: String) async -> Result<Inside, Problem> {
        let r = await Linoxs.run(words(name))
        if r.status == 0, let i = try? JSONDecoder().decode(Inside.self, from: Data(r.out.utf8)) { return .success(i) }
        return .failure(Problem(text: r.err.trimmingCharacters(in: .whitespacesAndNewlines)))
    }
    struct Problem: Error { let text: String }
}

/// A Linux GUI program of an environment, already turned into a Mac .app by
/// `linoxs apps` (cli/apps.c). The grid opens the .app, which runs the program
/// and starts the environment first if it is stopped. The list is read from
/// disk, so it shows even when the environment is not running, and is empty
/// until `linoxs apps` has run for it once.
struct AppItem: Decodable, Identifiable, Hashable {
    let Name: String
    let Path: String
    var id: String { Path }

    static func ask(_ name: String) async -> [AppItem] {
        let r = await Linoxs.run(["apps", name, "--format", "json"])
        if r.status == 0, let l = try? JSONDecoder().decode([AppItem].self, from: Data(r.out.utf8)) { return l }
        return []
    }
}

@MainActor
final class Model: ObservableObject {
    @Published var envs: [Env] = []
    @Published var problem: String?
    @Published var busy: Set<String> = []	// names with a command at work
    @Published var loaded = false

    func refresh() async {
        let r = await Linoxs.run(["ls", "--format", "json"])
        if r.status == 0, let l = try? JSONDecoder().decode([Env].self, from: Data(r.out.utf8)) {
            envs = l
            problem = nil
        } else {
            problem = r.err.isEmpty ? "linoxs ls failed (\(r.status))" : r.err.trimmingCharacters(in: .whitespacesAndNewlines)
        }
        loaded = true
    }

    /// A command about NAME; its error, if any, is shown
    func act(_ name: String, _ args: [String]) {
        busy.insert(name)
        Task {
            let r = await Linoxs.run(args)
            busy.remove(name)
            if r.status != 0 { problem = r.err.trimmingCharacters(in: .whitespacesAndNewlines) }
            await refresh()
        }
    }

    /// A larger disk for NAME, which must be stopped; what went wrong, or nil
    func resize(_ name: String, to gb: Int) async -> String? {
        busy.insert(name)
        let r = await Linoxs.run(resizeWords(name, gb))
        busy.remove(name)
        await refresh()
        return r.status == 0 ? nil : r.err.trimmingCharacters(in: .whitespacesAndNewlines)
    }
}

/// What can be chosen for an environment's memory, in MB: up to the Mac's, and
/// what it has now, if that is something else
func memoryChoices(now: Int) -> [Int] {
    let mac = Int(ProcessInfo.processInfo.physicalMemory >> 20)
    return Set([512, 1024, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768, 49152, 65536, 98304, 131072]
        .filter { $0 <= mac } + (now > 0 ? [now] : [])).sorted()
}
func memoryTitle(_ mb: Int) -> String { mb % 1024 == 0 ? "\(mb / 1024) GB" : "\(mb) MB" }

func cpuChoices(now: Int) -> [Int] {
    Array(1...max(ProcessInfo.processInfo.processorCount, now, 1))
}

func memoryWords(_ name: String, _ mb: Int) -> [String] { ["environment", "update", "-m", "\(mb)M", name] }
func cpuWords(_ name: String, _ n: Int) -> [String] { ["environment", "update", "--cpus", "\(n)", name] }

func resizeWords(_ name: String, _ gb: Int) -> [String] { ["environment", "update", "--size", "\(gb)G", name] }

func bytes(_ n: Int64) -> String { n == 0 ? "–" : ByteCountFormatter.string(fromByteCount: n, countStyle: .file) }

// MARK: - the window

struct Main: View {
    @ObservedObject var model: Model
    @State private var chosen: String?
    @State private var making: Making?

    init(model: Model, chosen: String? = nil) {
        self.model = model
        _chosen = State(initialValue: chosen)
    }

    enum Making: Identifiable { case env, desktop; var id: Int { hashValue } }

    var body: some View {
        NavigationSplitView {
            List(model.envs, selection: $chosen) { e in
                HStack {
                    Image(systemName: e.Desktop != nil ? "menubar.dock.rectangle" : "shippingbox")
                        .foregroundStyle(.secondary)
                    VStack(alignment: .leading) {
                        Text(e.Name)
                        Text(e.Desktop.map { "\(title($0)) desktop" } ?? (e.Image ?? "")).font(.caption).foregroundStyle(.secondary)
                    }
                    Spacer()
                    Circle().fill(e.running ? Color.green : e.State == "paused" ? .orange : .secondary.opacity(0.3))
                        .frame(width: 8, height: 8)
                        .help(e.State)
                }.tag(e.Name)
            }
            .navigationSplitViewColumnWidth(min: 200, ideal: 240)
            .overlay { if model.loaded && model.envs.isEmpty { Text("No environments yet").foregroundStyle(.secondary) } }
            .toolbar {
                ToolbarItem {
                    Menu {
                        Button("Environment…") { making = .env }
                        Button("Desktop…") { making = .desktop }
                    } label: { Label("New", systemImage: "plus") }
                }
            }
        } detail: {
            if let e = model.envs.first(where: { $0.Name == chosen }) {
                Detail(model: model, env: e)
            } else {
                Text("Choose an environment").foregroundStyle(.secondary)
            }
        }
        .safeAreaInset(edge: .bottom) {
            if let p = model.problem {
                HStack {
                    Image(systemName: "exclamationmark.triangle").foregroundStyle(.orange)
                    Text(p).lineLimit(3).textSelection(.enabled)
                    Spacer()
                    Button("OK") { model.problem = nil }
                }.padding(10).background(.bar)
            }
        }
        .sheet(item: $making) { m in
            NewSheet(model: model, desktop: m == .desktop) { name in chosen = name; making = nil }
        }
        .task {
            while !Task.isCancelled {
                await model.refresh()
                if chosen == nil { chosen = model.envs.first?.Name }
                try? await Task.sleep(for: .seconds(3))
            }
        }
    }
}

func title(_ kind: String) -> String { ["xfce": "Xfce", "plasma": "KDE Plasma", "gnome": "GNOME"][kind] ?? kind }

struct Detail: View {
    @ObservedObject var model: Model
    let env: Env
    @State private var inside: Inside?
    @State private var insideProblem: String?
    @State private var apps: [AppItem] = []
    @State private var appsLoaded = false
    @State private var search = ""
    @State private var confirmDelete = false
    @State private var resizing = false
    @State private var size = "1440x900"

    var busy: Bool { model.busy.contains(env.Name) }
    var cpus: Int { env.Cpus ?? 1 }
    var memory: Int { Int((env.MemorySize ?? 0) >> 20) }	// MB
    var home: String { FileManager.default.homeDirectoryForCurrentUser.path }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 24) {
                header
                if appsLoaded && apps.isEmpty { buildBanner } else { programs }
                if env.running, inside != nil || insideProblem != nil {
                    InsidePanel(inside: inside, problem: insideProblem)
                }
            }
            .padding(24)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .navigationTitle(env.Name)
        .task(id: "\(env.Name) \(env.State)") { await watchInside() }
        // Reload the grid on select and whenever it starts or stops: a session
        // ending is when linoxs rebuilds the apps on disk (apps_follow)
        .task(id: "\(env.Name) \(env.State)") { await loadApps() }
        .sheet(isPresented: $resizing) { ResizeSheet(model: model, env: env) }
        .confirmationDialog("Delete \(env.Name) and everything in it?", isPresented: $confirmDelete) {
            Button("Delete", role: .destructive) { model.act(env.Name, ["environment", "rm", "-f", env.Name]) }
        } message: {
            Text("Its disk and all that is installed or saved in it go. Folders shared from the Mac stay.")
        }
    }

    // MARK: header

    var header: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .top) {
                VStack(alignment: .leading, spacing: 4) {
                    Text(env.Name).font(.largeTitle.weight(.bold))
                    Text(statusLine).foregroundStyle(.secondary)
                }
                Spacer()
                HStack(spacing: 10) {
                    if busy { ProgressView().controlSize(.small) }
                    if env.running {
                        Button("Shut Down") { model.act(env.Name, ["environment", "stop", env.Name]) }.disabled(busy)
                    } else {
                        Button("Start") { model.act(env.Name, ["environment", "start", env.Name]) }.disabled(busy)
                    }
                    if env.Desktop != nil {
                        Button("Open Desktop") { Linoxs.detach(["desktop", env.Name, size]) }
                            .buttonStyle(.borderedProminent)
                    } else {
                        Button("Open Shell") { Linoxs.shell(env.Name) }
                    }
                    Menu { overflow } label: { Image(systemName: "ellipsis.circle").font(.title2) }
                        .menuStyle(.borderlessButton).fixedSize()
                }
            }
            chips
        }
    }

    var chips: some View {
        HStack(spacing: 18) {
            Label(memoryTitle(memory), systemImage: "memorychip")
            Label("\(cpus) CPU\(cpus == 1 ? "" : "s")", systemImage: "cpu")
            Label("\(env.diskGB) GB disk", systemImage: "internaldrive")
            if env.Systemd { Label("systemd", systemImage: "gearshape.2") }
            if env.MacFiles == true { Label("Mac files", systemImage: "folder.badge.person.crop") }
        }
        .font(.caption).foregroundStyle(.secondary).labelStyle(.titleAndIcon)
    }

    var statusLine: String {
        if busy { return "Working…" }
        if env.running {
            return "Running — \(env.Programs) program\(env.Programs == 1 ? "" : "s"), \(bytes(env.Memory)) in use"
        }
        if let d = env.Desktop { return "Stopped — \(title(d)) desktop" }
        return "Stopped\(env.Image.map { " — \($0)" } ?? "")"
    }

    @ViewBuilder var overflow: some View {
        Button("Open Shell") { Linoxs.shell(env.Name) }
        if env.Desktop != nil {
            Picker("Desktop Size", selection: $size) {
                ForEach(["1280x800", "1440x900", "1680x1050", "1920x1200"], id: \.self) { Text($0) }
            }
        }
        Divider()
        Button("Refresh App List") { rebuildApps() }.disabled(busy)
        Divider()
        Picker(selection: Binding(get: { memory }, set: { model.act(env.Name, memoryWords(env.Name, $0)) })) {
            ForEach(memoryChoices(now: memory), id: \.self) { Text(memoryTitle($0)).tag($0) }
        } label: { Text("Memory") }
        Picker(selection: Binding(get: { cpus }, set: { model.act(env.Name, cpuWords(env.Name, $0)) })) {
            ForEach(cpuChoices(now: cpus), id: \.self) { Text("\($0)").tag($0) }
        } label: { Text("CPUs") }
        Button("Resize Disk…") { resizing = true }.disabled(env.State != "stopped" || busy)
        Divider()
        Button("Share a Folder or File…") { share() }
        if env.running { Button("Share a Folder Now…") { shareNow() } }
        Toggle("Your Mac Home & Drives", isOn: Binding(get: { env.MacFiles ?? false },
                set: { model.act(env.Name, ["environment", "update", $0 ? "--mac-files" : "--no-mac-files", env.Name]) }))
        Divider()
        Button("Delete…", role: .destructive) { confirmDelete = true }
    }

    // MARK: programs grid

    var filtered: [AppItem] {
        search.isEmpty ? apps : apps.filter { $0.Name.localizedCaseInsensitiveContains(search) }
    }

    var programs: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack {
                Text("Programs").font(.title2.weight(.semibold))
                Spacer()
                if !apps.isEmpty {
                    TextField("Search", text: $search)
                        .textFieldStyle(.roundedBorder).frame(width: 220)
                }
            }
            if !appsLoaded {
                HStack { ProgressView().controlSize(.small); Text("Loading…").foregroundStyle(.secondary) }
            } else if filtered.isEmpty {
                Text(search.isEmpty ? "No programs." : "No programs match “\(search)”.")
                    .foregroundStyle(.secondary).padding(.vertical, 8)
            } else {
                LazyVGrid(columns: [GridItem(.adaptive(minimum: 108, maximum: 150), spacing: 16)],
                          alignment: .leading, spacing: 24) {
                    ForEach(filtered) { app in tile(app) }
                }
            }
        }
    }

    func tile(_ app: AppItem) -> some View {
        Button { NSWorkspace.shared.open(URL(filePath: app.Path)) } label: {
            VStack(spacing: 8) {
                Image(nsImage: NSWorkspace.shared.icon(forFile: app.Path))
                    .resizable().frame(width: 52, height: 52)
                Text(app.Name).font(.callout).multilineTextAlignment(.center)
                    .lineLimit(2).fixedSize(horizontal: false, vertical: true)
            }
            .frame(maxWidth: .infinity).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help("Open \(app.Name) in \(env.Name)")
    }

    var buildBanner: some View {
        HStack(spacing: 12) {
            Image(systemName: "square.grid.2x2.fill").font(.title2).foregroundStyle(.tint)
            VStack(alignment: .leading, spacing: 2) {
                Text("No program list yet.")
                Text("Build the list of this environment's apps to open them here and from Spotlight. It starts the environment briefly.")
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            Spacer()
            Button("Build List") { rebuildApps() }.disabled(busy)
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.5), in: RoundedRectangle(cornerRadius: 10))
    }

    // MARK: work

    /// (Re)build the Mac apps (linoxs apps), then reload the grid
    func rebuildApps() {
        Task {
            model.busy.insert(env.Name)
            _ = await Linoxs.run(["apps", env.Name])
            model.busy.remove(env.Name)
            await loadApps()
            await model.refresh()
        }
    }

    func loadApps() async {
        apps = await AppItem.ask(env.Name)
        appsLoaded = true
    }

    /// What runs in it, every 5 seconds while it runs and a window can be seen
    func watchInside() async {
        inside = nil
        insideProblem = nil
        while env.running && !Task.isCancelled {
            if inside == nil || NSApp.occlusionState.contains(.visible) {
                let r = await Inside.ask(env.Name)
                if Task.isCancelled { return }	// another environment's page by now
                switch r {
                case .success(let i): inside = i; insideProblem = nil
                case .failure(let p): insideProblem = p.text
                }
            }
            try? await Task.sleep(for: .seconds(5))
        }
    }

    /// A folder of the Mac in the running machine, at its own path (linoxs share)
    func shareNow() {
        let o = NSOpenPanel()
        o.canChooseDirectories = true
        o.canChooseFiles = false
        o.prompt = "Share"
        o.message = "It appears in \(env.Name) at the same path, until it stops"
        guard let u = UITest.pick(o) else { return }
        model.act(env.Name, ["environment", "share", env.Name, u.path])
    }

    /// A folder or file of the Mac at the same name under /mnt
    func share() {
        let o = NSOpenPanel()
        o.canChooseDirectories = true
        o.canChooseFiles = true
        o.prompt = "Share"
        o.message = "It appears in \(env.Name) under /mnt, from its next start"
        guard let u = UITest.pick(o) else { return }
        model.act(env.Name, ["environment", "update", "-v", "\(u.path):/mnt/\(u.lastPathComponent)", env.Name])
    }
}

/// What runs inside an environment that runs: a Compose project's services, or
/// its programs, the largest first. A card below the grid, fresh every 5
/// seconds while the page can be seen.
struct InsidePanel: View {
    let inside: Inside?
    let problem: String?
    @State private var all = false
    private let few = 8	// a desktop has dozens of programs

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Text(inside?.heading ?? "Running").font(.title3.weight(.semibold))
                Spacer()
                if let i = inside, !i.Items.isEmpty { Text(i.summary).font(.caption).foregroundStyle(.secondary) }
            }
            if let i = inside {
                let list = all || i.compose ? i.sorted : Array(i.sorted.prefix(few))
                if i.Items.isEmpty { Text("Nothing running.").foregroundStyle(.secondary) }
                ForEach(Array(list.enumerated()), id: \.offset) { idx, c in
                    row(i, c)
                    if idx < list.count - 1 { Divider() }
                }
                if !i.compose && i.Items.count > few {
                    Button(all ? "Show Fewer" : "Show All \(i.Items.count)") { all.toggle() }.buttonStyle(.link)
                }
            }
            if let p = problem {
                Label(p, systemImage: "exclamationmark.triangle").font(.caption).textSelection(.enabled)
            }
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(.quaternary.opacity(0.4), in: RoundedRectangle(cornerRadius: 10))
    }

    func row(_ i: Inside, _ c: Inside.Item) -> some View {
        HStack {
            if i.compose {
                Circle().fill(c.Status.contains("(unhealthy)") ? Color.red : c.up ? .green
                              : c.State == "restarting" ? .orange : .secondary.opacity(0.3))
                    .frame(width: 8, height: 8)
            }
            VStack(alignment: .leading) {
                Text(c.Names)
                Text(i.detail(c)).font(.caption).foregroundStyle(.secondary).lineLimit(1).truncationMode(.middle)
            }
            Spacer()
            if i.compose {
                VStack(alignment: .trailing) {
                    Text(c.Status)
                    if !c.Ports.isEmpty { Text(i.ports(c)).font(.caption) }
                }.foregroundStyle(.secondary)
            }
            Text(c.Memory.map(bytes) ?? "–").monospacedDigit().frame(minWidth: 76, alignment: .trailing)
                .help("Memory it uses now")
        }
        .accessibilityElement(children: .combine)
    }
}

/// A larger disk (linoxs update --size). Never smaller: that would cut files off
struct ResizeSheet: View {
    @ObservedObject var model: Model
    let env: Env
    @Environment(\.dismiss) private var dismiss
    @State private var gb: Int
    @State private var working = false
    @State private var problem: String?
    private let now: Int		// as it was when the sheet opened

    init(model: Model, env: Env) {
        self.model = model
        self.env = env
        now = env.diskGB
        _gb = State(initialValue: max(env.diskGB * 2, 1))
    }

    var free: Int {
        // what is free at once: Linux cannot wait for macOS to clear more
        let v = try? URL(filePath: NSHomeDirectory()).resourceValues(forKeys: [.volumeAvailableCapacityKey])
        return (v?.volumeAvailableCapacity ?? 0) >> 30
    }
    var valid: Bool { gb > now && gb <= 9000 }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Resize the Disk of \(env.Name)").font(.headline)
            HStack {
                Text("Up to")
                TextField("Size", value: $gb, format: .number.grouping(.never)).frame(width: 70).multilineTextAlignment(.trailing)
                    .labelsHidden()
                Text("GB")
                Stepper("Size", value: $gb, in: (now + 1)...9000, step: 8).labelsHidden()
                Text("now \(now) GB").foregroundStyle(.secondary)
            }.disabled(working)
            Text("A limit, not space taken: the Mac gives it only what is used (\(free) GB free now). It can grow again later, but never shrink.")
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            Text((["linoxs"] + resizeWords(env.Name, gb)).joined(separator: " "))
                .font(.caption.monospaced()).foregroundStyle(.secondary).textSelection(.enabled)
            if let p = problem {
                Label(p, systemImage: "exclamationmark.triangle").textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
            }
            HStack {
                if working { ProgressView().controlSize(.small); Text("Resizing…").foregroundStyle(.secondary) }
                Spacer()
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction).disabled(working)
                Button("Resize") { resize() }.keyboardShortcut(.defaultAction).disabled(working || !valid)
            }
        }.padding(20).frame(width: 440).interactiveDismissDisabled(working)
    }

    func resize() {
        working = true
        problem = nil
        Task {
            problem = await model.resize(env.Name, to: gb)
            working = false
            if problem == nil { dismiss() }
        }
    }
}

struct NewSheet: View {
    @ObservedObject var model: Model
    let desktop: Bool
    let done: (String) -> Void
    @Environment(\.dismiss) private var dismiss

    /// A desktop shows the Mac's files by default; a plain environment not (decision 0024)
    init(model: Model, desktop: Bool, done: @escaping (String) -> Void) {
        self.model = model
        self.desktop = desktop
        self.done = done
        _macFiles = State(initialValue: desktop)
    }
    @State private var name = ""
    @State private var image = "debian:13"
    @State private var kind = "xfce"
    @State private var systemd = false
    @State private var macFiles: Bool
    @State private var log: [String] = []
    @State private var working = false
    @State private var failed = false

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(desktop ? "New Desktop" : "New Environment").font(.headline)
            Form {
                TextField("Name", text: $name)
                if desktop {
                    Picker("Desktop", selection: $kind) {
                        Text("Xfce").tag("xfce"); Text("KDE Plasma").tag("plasma"); Text("GNOME").tag("gnome")
                    }
                    Text(kind == "gnome" ? "Debian 13 with systemd. A few minutes, about 3 GB."
                         : "Debian 13. A few minutes, about \(kind == "xfce" ? "1.5" : "2") GB.")
                        .font(.caption).foregroundStyle(.secondary)
                } else {
                    TextField("Image", text: $image)
                    Toggle("Run systemd", isOn: $systemd)
                }
                Toggle(isOn: $macFiles) {
                    Text("Your home folder and drives")
                    Text("At the same paths as on the Mac. Can be changed later.")
                }
            }.disabled(working)
            Text(command.joined(separator: " ")).font(.caption.monospaced()).foregroundStyle(.secondary).textSelection(.enabled)
            if !log.isEmpty {
                ScrollViewReader { s in
                    ScrollView {
                        Text(log.joined(separator: "\n")).font(.caption.monospaced()).frame(maxWidth: .infinity, alignment: .leading)
                            .textSelection(.enabled).id("end")
                    }.frame(height: 140).background(.quaternary.opacity(0.4)).onChange(of: log) { s.scrollTo("end", anchor: .bottom) }
                }
            }
            HStack {
                if working { ProgressView().controlSize(.small); Text("Working…").foregroundStyle(.secondary) }
                Spacer()
                Button(failed ? "Close" : "Cancel") { dismiss() }.disabled(working)
                Button("Create") { create() }.keyboardShortcut(.defaultAction).disabled(working || !valid)
            }
        }.padding(20).frame(width: 480)
    }

    var valid: Bool { name.range(of: "^[a-zA-Z0-9][a-zA-Z0-9_.-]*$", options: .regularExpression) != nil && (desktop || !image.isEmpty) }
    var command: [String] {
        let n = name.isEmpty ? "NAME" : name
        return ["linoxs"] + (desktop ? ["desktop", "new", n, kind] + (macFiles ? [] : ["--no-mac-files"])
                             : ["environment", "new", n, image] + (systemd ? ["--init", "systemd"] : []) + (macFiles ? ["--mac-files"] : []))
    }

    func create() {
        working = true
        failed = false
        log = []
        Task {
            let status = await Linoxs.stream(Array(command.dropFirst())) { log.append($0) }
            working = false
            await model.refresh()
            if status == 0 { done(name) } else { failed = true; log.append("(ended with status \(status))") }
        }
    }
}

// MARK: - the menu bar

/// What the menu bar's menu offers: running environments first, each with
/// what can be done with it. A plain list, so that tests can print it.
enum MenuItem: Equatable {
    case header(String)
    case env(name: String, label: String, actions: [String])	// actions' titles, in order
    case divider
    case button(String)
}

func menuItems(_ envs: [Env], loaded: Bool) -> [MenuItem] {
    var items: [MenuItem] = []
    let running = envs.filter(\.running), stopped = envs.filter { !$0.running }
    if envs.isEmpty { items.append(.header(loaded ? "No environments" : "…")) }
    for (heading, group) in [("Running", running), ("Stopped", stopped)] where !group.isEmpty {
        items.append(.header(heading))
        for e in group {
            var actions = ["Terminal"]
            if let d = e.Desktop { actions.append("\(title(d)) Desktop") }
            actions.append(e.running ? "Stop" : "Start")
            let label = e.running ? "\(e.Name) — \(e.Programs) program\(e.Programs == 1 ? "" : "s"), \(bytes(e.Memory))" : e.Name
            items.append(.env(name: e.Name, label: label, actions: actions))
        }
    }
    items.append(.divider)
    if running.count > 1 { items.append(.button("Stop All")) }
    items.append(.button("Open Linoxs"))
    items.append(.button("Quit Linoxs"))
    return items
}

struct MenuBar: View {
    @ObservedObject var model: Model
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        ForEach(Array(menuItems(model.envs, loaded: model.loaded).enumerated()), id: \.offset) { _, item in
            switch item {
            case .header(let t):
                Text(t)
            case .divider:
                Divider()
            case .env(let name, let label, let actions):
                Menu(label) {
                    ForEach(actions, id: \.self) { a in
                        Button(a) { act(a, name) }
                    }
                }
            case .button(let t):
                Button(t) { button(t) }
            }
        }
    }

    func act(_ action: String, _ name: String) {
        switch action {
        case "Terminal": Linoxs.shell(name)
        case "Stop": model.act(name, ["environment", "stop", name])
        case "Start": model.act(name, ["environment", "start", name])
        default: Linoxs.detach(["desktop", name])	// "… Desktop"
        }
    }

    func button(_ t: String) {
        switch t {
        case "Stop All":
            let names = model.envs.filter(\.running).map(\.Name)
            model.act(names.first ?? "", ["environment", "stop"] + names)
        case "Open Linoxs":
            openWindow(id: "main")
            NSApp.activate()
        default:
            NSApp.terminate(nil)
        }
    }
}

// MARK: - the app

@main
struct LinoxsApp: App {
    @StateObject private var model = Model()

    init() {
        let a = CommandLine.arguments
        if let i = a.firstIndex(of: "--ui"), i + 1 < a.count { UITest.run(a[i + 1], steps: Array(a[(i + 2)...])) }
        if a.contains("--menu") {	// tests: the menu bar's menu, as text
            Task { @MainActor in
                let m = Model()
                await m.refresh()
                for item in menuItems(m.envs, loaded: m.loaded) {
                    switch item {
                    case .header(let t): print("# \(t)")
                    case .env(_, let label, let actions): print("\(label): \(actions.joined(separator: ", "))")
                    case .divider: print("--")
                    case .button(let t): print("[\(t)]")
                    }
                }
                exit(0)
            }
        }
        if let i = a.firstIndex(of: "--inside"), i + 1 < a.count {
            Task { @MainActor in
                switch await Inside.ask(a[i + 1]) {
                case .success(let x):
                    print("# \(x.heading): \(x.summary)")
                    for c in x.sorted { print([c.Names, x.detail(c), c.Status, x.ports(c), c.Memory.map(bytes) ?? "-"].joined(separator: " | ")) }
                    exit(0)
                case .failure(let p):
                    print(p.text)
                    exit(1)
                }
            }
        }
        if let i = a.firstIndex(of: "--resize"), i + 2 < a.count, let gb = Int(a[i + 2]) {
            Task { @MainActor in
                let m = Model(), bad = await m.resize(a[i + 1], to: gb)
                print(bad ?? "\(a[i + 1]): \(m.envs.first { $0.Name == a[i + 1] }?.diskGB ?? 0) GB")
                exit(bad == nil ? 0 : 1)
            }
        }
        if let i = a.firstIndex(of: "--machine"), i + 3 < a.count, let mb = Int(a[i + 2]), let n = Int(a[i + 3]) {
            Task { @MainActor in
                for words in [memoryWords(a[i + 1], mb), cpuWords(a[i + 1], n)] {
                    let r = await Linoxs.run(words)
                    if r.status != 0 { print(r.err); exit(1) }
                }
                let m = Model()
                await m.refresh()
                let e = m.envs.first { $0.Name == a[i + 1] }
                print("\(a[i + 1]): \(memoryTitle(Int((e?.MemorySize ?? 0) >> 20))), \(e?.Cpus ?? 0) CPUs")
                exit(0)
            }
        }
        if let i = a.firstIndex(of: "--snapshot"), i + 1 < a.count {
            let detail = a.firstIndex(of: "--detail").flatMap { $0 + 1 < a.count ? a[$0 + 1] : nil }
            let new = a.firstIndex(of: "--new").flatMap { $0 + 1 < a.count ? a[$0 + 1] : nil }
            Snapshot.take(to: a[i + 1], detail: detail, new: new)
        }
    }

    var body: some Scene {
        WindowGroup("Linoxs", id: "main") {
            Main(model: model).frame(minWidth: 640, minHeight: 420)
        }
        .commands { CommandGroup(replacing: .newItem) {} }
        // What runs, at a glance, also with the window closed
        MenuBarExtra {
            MenuBar(model: model)
        } label: {
            MenuBarLabel(model: model)
        }
    }
}

/// The menu bar's icon; it keeps the list fresh while the app runs
struct MenuBarLabel: View {
    @ObservedObject var model: Model

    var body: some View {
        let n = model.envs.filter(\.running).count
        Image(systemName: n > 0 ? "terminal.fill" : "terminal")
            .accessibilityLabel(n > 0 ? "Linoxs: \(n) running" : "Linoxs")
            .task {
                while !Task.isCancelled {
                    await model.refresh()
                    try? await Task.sleep(for: .seconds(5))
                }
            }
    }
}

/// Tests: the window as it is drawn once the list has come
@MainActor
enum Snapshot {
    static func take(to path: String, detail: String? = nil, new: String? = nil) {
        Task { @MainActor in
            let model = Model()
            await model.refresh()
            let view: AnyView
            if new == "resize", let e = model.envs.first(where: { $0.Name == detail }) {
                view = AnyView(ResizeSheet(model: model, env: e))
            } else if let n = detail, let e = model.envs.first(where: { $0.Name == n }) {
                view = AnyView(Detail(model: model, env: e))
            } else if let k = new {
                view = AnyView(NewSheet(model: model, desktop: k == "desktop") { _ in })
            } else {
                view = AnyView(Main(model: model))
            }
            let v = NSHostingView(rootView: view.frame(width: 900, height: 560))
            let w = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 900, height: 560),
                             styleMask: [.titled, .fullSizeContentView], backing: .buffered, defer: false)
            w.title = "Linoxs"
            w.contentView = v
            w.orderFrontRegardless()
            try? await Task.sleep(for: .seconds(2))
            if new != nil {	// the sheet draws to a bitmap, also with the display asleep (a grouped form does not)
                var ok = false
                if let r = v.bitmapImageRepForCachingDisplay(in: v.bounds) {
                    v.cacheDisplay(in: v.bounds, to: r)
                    ok = (try? r.representation(using: .png, properties: [:])?.write(to: URL(filePath: path))) != nil
                }
                print(model.envs.map(\.Name).joined(separator: " "))
                exit(ok ? 0 : 1)
            }
            // The system's own picture of the window: the sidebar's list is
            // not in what a view draws to a bitmap
            let p = Process()
            p.executableURL = URL(filePath: "/usr/sbin/screencapture")
            p.arguments = ["-x", "-o", "-l", String(w.windowNumber), path]
            try? p.run()
            p.waitUntilExit()
            let ok = p.terminationStatus == 0 && FileManager.default.fileExists(atPath: path)
            print(model.envs.map(\.Name).joined(separator: " "))
            exit(ok ? 0 : 1)
        }
    }
}
