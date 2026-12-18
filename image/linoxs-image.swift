// SPDX-License-Identifier: GPL-2.0
//
// linoxs-image: the image store behind `linoxs run --image` (decision 0007).
//
//   linoxs-image resolve REF     print REF's image directory; pull it first
//                                if it is not in the store
//   linoxs-image pull REF        fetch REF again, even if it is there
//   linoxs-image load FILE REF   store the arm64 image in an OCI layout
//                                (directory or tar, e.g. from
//                                `container image save`) as REF
//   linoxs-image list            list the store
//   linoxs-image rm REF...       forget these names, then delete images and
//                                blobs that no name uses any more
//
// The store is $LINOXS_HOME, or ~/.linoxs:
//
//   blobs/sha256/HEX        configs and layers as fetched, digest-checked
//   refs/ENCODED-REF        digests: the image's config, then its layers
//   images/HEX/             one per config digest:
//     rootfs.ext4           the layers, unpacked (mounted read-only)
//     env workdir user entrypoint cmd    what linoxs run needs from the
//                           config, in the format of tools/m5/image-config.sh
//
// Layers are unpacked by a linoxs guest (guest/unpack/linoxs-unpack.c), so
// ownership, modes, case and whiteouts are a Linux kernel's business.
// Registries: anonymous pulls only. Plain HTTP only for localhost.

import CryptoKit
import Foundation

struct Failure: Error { let text: String }

func fail(_ text: String) -> Failure { Failure(text: text) }
func note(_ text: String) { FileHandle.standardError.write(Data("linoxs: \(text)\n".utf8)) }

// MARK: - Digests and names

/// A checked "sha256:HEX" digest. Everything used as a file name comes
/// from here, so a hostile manifest cannot name a path.
struct Digest: Hashable {
    let hex: String
    init(_ s: String) throws {
        let p = s.split(separator: ":", omittingEmptySubsequences: false)
        guard p.count == 2, p[0] == "sha256", p[1].count == 64,
              p[1].allSatisfy({ "0123456789abcdef".contains($0) }) else {
            throw fail("unsupported digest \(s.prefix(90))")
        }
        hex = String(p[1])
    }
    init(of data: Data) { hex = SHA256.hash(data: data).hex }
    var text: String { "sha256:" + hex }
}

extension Sequence where Element == UInt8 {
    var hex: String { map { String(format: "%02x", $0) }.joined() }
}

func sha256(file: URL) throws -> String {
    let h = try FileHandle(forReadingFrom: file)
    defer { try? h.close() }
    var sum = SHA256()
    while let d = try autoreleasepool(invoking: { try h.read(upToCount: 1 << 20) }), !d.isEmpty {
        sum.update(data: d)
    }
    return sum.finalize().hex
}

/// [REGISTRY/]REPOSITORY[:TAG][@DIGEST], with Docker's defaults.
struct Reference {
    var registry = "docker.io", repository: String, tag = "latest"
    var digest: Digest?

    init(_ s: String) throws {
        var rest = Substring(s)
        if let at = rest.firstIndex(of: "@") {
            digest = try Digest(String(rest[rest.index(after: at)...]))
            rest = rest[..<at]
        }
        if let colon = rest.lastIndex(of: ":"), !rest[colon...].contains("/") {
            tag = String(rest[rest.index(after: colon)...])
            rest = rest[..<colon]
        }
        if let slash = rest.firstIndex(of: "/") {
            let first = rest[..<slash]
            if first.contains(".") || first.contains(":") || first == "localhost" {
                registry = String(first)
                rest = rest[rest.index(after: slash)...]
            }
        }
        repository = String(rest)
        if registry == "docker.io" && !repository.contains("/") { repository = "library/" + repository }
        let ok = { (s: String, re: String) in s.range(of: "^(?:\(re))$", options: .regularExpression) != nil }
        guard ok(repository, "[a-z0-9]+(?:[._/-]+[a-z0-9]+)*"), !repository.contains(".."),
              ok(tag, "[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}"),
              ok(registry, "[A-Za-z0-9.-]+(?::[0-9]{1,5})?") else {
            throw fail("\(s): not a valid image name")
        }
    }

    var name: String { "\(registry)/\(repository)" + (digest.map { "@" + $0.text } ?? ":" + tag) }
    var short: String {
        var n = name
        for p in ["docker.io/library/", "docker.io/"] where n.hasPrefix(p) { n = String(n.dropFirst(p.count)); break }
        return n
    }
    var fileName: String { name.replacingOccurrences(of: "/", with: "%2F") }
    var base: String {
        let host = registry == "docker.io" ? "registry-1.docker.io" : registry
        let bare = host.split(separator: ":")[0]
        let scheme = bare == "localhost" || bare == "127.0.0.1" ? "http" : "https"
        return "\(scheme)://\(host)/v2/\(repository)"
    }
}

// MARK: - Manifests

struct Descriptor: Decodable {
    struct Platform: Decodable { let architecture, os: String }
    let mediaType: String?
    let digest: String
    let size: Int64
    let platform: Platform?
}

/// An index (manifests) or an image manifest (config and layers).
struct Manifest: Decodable {
    let manifests: [Descriptor]?
    let config: Descriptor?
    let layers: [Descriptor]?
}

struct ImageConfig: Decodable {
    struct Run: Decodable {
        let Env, Entrypoint, Cmd: [String]?
        let WorkingDir, User: String?
    }
    let architecture, os: String
    let config: Run?
}

func decode<T: Decodable>(_ type: T.Type, _ data: Data, _ what: String) throws -> T {
    do { return try JSONDecoder().decode(type, from: data) } catch { throw fail("\(what): not understood: \(error)") }
}

/// Where blobs come from: a registry, or an OCI layout on disk.
protocol Source {
    func manifest(_ digest: Digest?) async throws -> Data
    func blob(_ d: Descriptor, to file: URL) async throws
}

// MARK: - Registry

final class Registry: NSObject, Source, URLSessionTaskDelegate, @unchecked Sendable {
    let ref: Reference
    private let lock = NSLock()
    private var token: String?
    private lazy var session: URLSession = {
        let c = URLSessionConfiguration.ephemeral
        c.httpAdditionalHeaders = ["User-Agent": "linoxs"]
        c.timeoutIntervalForRequest = 60
        return URLSession(configuration: c, delegate: self, delegateQueue: nil)
    }()

    init(_ ref: Reference) { self.ref = ref }

    static let accept = [
        "application/vnd.oci.image.index.v1+json", "application/vnd.oci.image.manifest.v1+json",
        "application/vnd.docker.distribution.manifest.list.v2+json",
        "application/vnd.docker.distribution.manifest.v2+json",
    ].joined(separator: ", ")

    // Blobs usually redirect to a CDN, which must not see our token.
    func urlSession(_ s: URLSession, task: URLSessionTask, willPerformHTTPRedirection r: HTTPURLResponse,
                    newRequest: URLRequest) async -> URLRequest? {
        var n = newRequest
        if n.url?.scheme != "https" && task.originalRequest?.url?.scheme == "https" { return nil }
        if n.url?.host != task.originalRequest?.url?.host { n.setValue(nil, forHTTPHeaderField: "Authorization") }
        return n
    }

    private func currentToken() -> String? { lock.withLock { token } }

    private func request(_ path: String) throws -> URLRequest {
        guard let u = URL(string: "\(ref.base)/\(path)") else { throw fail("bad URL for \(ref.name)") }
        var r = URLRequest(url: u)
        if path.hasPrefix("manifests/") { r.setValue(Self.accept, forHTTPHeaderField: "Accept") }
        if let t = currentToken() { r.setValue("Bearer \(t)", forHTTPHeaderField: "Authorization") }
        return r
    }

    /// Answer a 401's `Bearer realm=...,service=...,scope=...` challenge.
    private func authenticate(_ challenge: String) async throws {
        var p: [String: String] = [:]
        let re = try NSRegularExpression(pattern: "([a-z_]+)=\"([^\"]*)\"")
        for m in re.matches(in: challenge, range: NSRange(challenge.startIndex..., in: challenge)) {
            p[String(challenge[Range(m.range(at: 1), in: challenge)!])] = String(challenge[Range(m.range(at: 2), in: challenge)!])
        }
        guard challenge.lowercased().hasPrefix("bearer"), let realm = p["realm"], var u = URLComponents(string: realm),
              u.scheme == "https" || ref.base.hasPrefix("http:") else {
            throw fail("\(ref.registry) needs a login, which linoxs does not support yet")
        }
        var q = u.queryItems ?? []
        if let s = p["service"] { q.append(URLQueryItem(name: "service", value: s)) }
        q.append(URLQueryItem(name: "scope", value: p["scope"] ?? "repository:\(ref.repository):pull"))
        u.queryItems = q
        struct Token: Decodable { let token, access_token: String? }
        let (d, r) = try await session.data(from: u.url!)
        guard (r as? HTTPURLResponse)?.statusCode == 200,
              let t = try? JSONDecoder().decode(Token.self, from: d), let v = t.token ?? t.access_token else {
            throw fail("\(ref.registry): no anonymous access to \(ref.repository)")
        }
        lock.withLock { token = v }
    }

    private func check(_ r: URLResponse, _ what: String) throws {
        let code = (r as? HTTPURLResponse)?.statusCode ?? 0
        switch code {
        case 200: return
        case 401, 403, 404: throw fail("\(ref.short): \(what) not found, or it needs a login (HTTP \(code))")
        case 429: throw fail("\(ref.registry): too many requests for now (HTTP 429); try again later")
        default: throw fail("\(ref.registry): HTTP \(code) for \(what)")
        }
    }

    private func challenge(_ r: URLResponse) -> String? {
        guard let h = r as? HTTPURLResponse, h.statusCode == 401 else { return nil }
        return h.value(forHTTPHeaderField: "WWW-Authenticate")
    }

    func manifest(_ digest: Digest?) async throws -> Data {
        let path = "manifests/" + (digest?.text ?? ref.digest?.text ?? ref.tag)
        var (d, r) = try await session.data(for: request(path))
        if let c = challenge(r) {
            try await authenticate(c)
            (d, r) = try await session.data(for: request(path))
        }
        try check(r, "image")
        return d
    }

    func blob(_ desc: Descriptor, to file: URL) async throws {
        let path = "blobs/" + (try Digest(desc.digest)).text
        var last: Error = fail("download failed")
        for attempt in 0..<3 {
            if attempt > 0 { try await Task.sleep(for: .seconds(attempt * 2)) }
            do {
                var (tmp, r) = try await session.download(for: request(path))
                if let c = challenge(r) {	// the token has expired
                    try await authenticate(c)
                    (tmp, r) = try await session.download(for: request(path))
                }
                try check(r, "layer")
                _ = try? FileManager.default.removeItem(at: file)
                try FileManager.default.moveItem(at: tmp, to: file)
                return
            } catch let e as URLError { last = e }
        }
        throw last
    }
}

// MARK: - OCI layout

struct Layout: Source {
    let dir: URL
    func manifest(_ digest: Digest?) async throws -> Data {
        try Data(contentsOf: digest.map { dir.appending(path: "blobs/sha256/\($0.hex)") } ?? dir.appending(path: "index.json"))
    }
    func blob(_ d: Descriptor, to file: URL) async throws {
        try FileManager.default.copyItem(at: dir.appending(path: "blobs/sha256/\(try Digest(d.digest).hex)"), to: file)
    }
}

// MARK: - Store

struct Store {
    let root: URL
    let fm = FileManager.default

    init() throws {
        let home = ProcessInfo.processInfo.environment["LINOXS_HOME"].flatMap { $0.isEmpty ? nil : $0 }
        root = home.map { URL(filePath: $0) } ?? fm.homeDirectoryForCurrentUser.appending(path: ".linoxs")
        // The path goes on the kernel command line as ubd0=FILE.
        if root.path.contains(where: { " ,:".contains($0) }) {
            throw fail("\(root.path): the image store's path must not contain spaces, commas or colons (set LINOXS_HOME)")
        }
        for d in ["blobs/sha256", "refs", "images", "tmp"] {
            try fm.createDirectory(at: root.appending(path: d), withIntermediateDirectories: true)
        }
    }

    func blobFile(_ d: Digest) -> URL { root.appending(path: "blobs/sha256/\(d.hex)") }
    func imageDir(_ id: String) -> URL { root.appending(path: "images/\(id)") }
    func refFile(_ r: Reference) -> URL { root.appending(path: "refs/\(r.fileName)") }

    func lookup(_ r: Reference) -> URL? {
        guard let s = try? String(contentsOf: refFile(r), encoding: .utf8),
              let first = s.split(separator: "\n").first, let id = try? Digest(String(first)).hex,
              fm.fileExists(atPath: imageDir(id).appending(path: "rootfs.ext4").path) else { return nil }
        return imageDir(id)
    }

    /// Fetch a blob unless we have it; check its digest either way it came.
    func fetch(_ d: Descriptor, from src: Source) async throws -> URL {
        let digest = try Digest(d.digest), file = blobFile(digest)
        if fm.fileExists(atPath: file.path) { return file }
        let tmp = root.appending(path: "tmp/\(UUID().uuidString)")
        defer { try? fm.removeItem(at: tmp) }
        try await src.blob(d, to: tmp)
        guard try sha256(file: tmp) == digest.hex else { throw fail("\(digest.text): the content does not match its digest") }
        _ = rename(tmp.path, file.path)	// atomic; another pull may have won
        return file
    }

    /// Follow indexes to the linux/arm64 manifest, checking every digest.
    func manifest(from src: Source, at pinned: Digest?, name: String) async throws -> Manifest {
        var want = pinned
        for _ in 0..<4 {
            let data = try await src.manifest(want)
            if let w = want, Digest(of: data).hex != w.hex { throw fail("\(name): the manifest does not match its digest") }
            let m = try decode(Manifest.self, data, "\(name): manifest")
            guard let list = m.manifests else { return m }
            let arm = list.first { $0.platform?.os == "linux" && $0.platform?.architecture == "arm64" }
            guard let pick = arm ?? (list.count == 1 && list[0].platform == nil ? list[0] : nil) else {
                throw fail("\(name): no linux/arm64 version of this image")
            }
            want = try Digest(pick.digest)
        }
        throw fail("\(name): too many nested indexes")
    }

    func add(_ ref: Reference, from src: Source, pinned: Digest?) async throws -> URL {
        let m = try await manifest(from: src, at: pinned, name: ref.short)
        guard let cfg = m.config, let layers = m.layers else { throw fail("\(ref.short): not a container image") }
        let config = try Data(contentsOf: try await fetch(cfg, from: src))
        let c = try decode(ImageConfig.self, config, "\(ref.short): config")
        guard c.os == "linux", c.architecture == "arm64" else {
            throw fail("\(ref.short): is for \(c.os)/\(c.architecture), not linux/arm64")
        }
        let id = try Digest(cfg.digest).hex, dir = imageDir(id)
        if !fm.fileExists(atPath: dir.appending(path: "rootfs.ext4").path) {
            let bytes = layers.reduce(Int64(0)) { $0 + $1.size }
            note("\(ref.short): fetching \(layers.count) layer\(layers.count == 1 ? "" : "s"), "
                 + ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file))
            try await withThrowingTaskGroup(of: Void.self) { g in
                for (n, l) in layers.enumerated() {
                    if n >= 4 { try await g.next() }	// four at a time
                    g.addTask { _ = try await fetch(l, from: src) }
                }
                try await g.waitForAll()
            }
            try build(dir, layers: layers.map { try Digest($0.digest) }, bytes: bytes, run: c.config)
        }
        let used = [cfg.digest] + layers.map { $0.digest }
        try Data(used.map { $0 + "\n" }.joined().utf8).write(to: refFile(ref), options: .atomic)
        return dir
    }

    /// Unpack the layers into DIR/rootfs.ext4 in a linoxs guest.
    func build(_ dir: URL, layers: [Digest], bytes: Int64, run: ImageConfig.Run?) throws {
        let me = URL(filePath: Bundle.main.executablePath!).resolvingSymlinksInPath().deletingLastPathComponent()
        let unpack = me.appending(path: "../guest/unpack-root").standardizedFileURL
        guard fm.fileExists(atPath: unpack.path) else { throw fail("\(unpack.path) not found (run tools/guest/build-unpack.sh)") }
        let tmp = root.appending(path: "tmp/\(UUID().uuidString)")
        try fm.createDirectory(at: tmp, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: tmp) }

        // Sparse: only what is written takes space on the Mac.
        let disk = tmp.appending(path: "rootfs.ext4")
        fm.createFile(atPath: disk.path, contents: nil)
        let h = try FileHandle(forWritingTo: disk)
        try h.truncate(atOffset: UInt64(max(16 << 30, bytes * 10)))
        try h.close()
        let job = tmp.appending(path: "job")
        try fm.createDirectory(at: job, withIntermediateDirectories: true)
        try Data(layers.map { $0.hex + "\n" }.joined().utf8).write(to: job.appending(path: "layers"))

        note("unpacking")
        let p = Process()
        p.executableURL = me.appending(path: "linoxs")
        p.arguments = ["run", "--no-net", "--no-cwd", "-m", "1G", "--root", unpack.path, "--disk", disk.path,
                       "-v", "\(job.path):/job:ro", "-v", "\(root.appending(path: "blobs/sha256").path):/blobs:ro",
                       "linoxs-unpack", "/dev/ubda", "/job/layers", "/blobs"]
        p.standardInput = FileHandle.nullDevice
        // A pipe, never our terminal: Process puts the child in a process
        // group of its own, and macOS suspends a background group that
        // changes a terminal's settings, as the VM's console does.
        let out = Pipe()
        p.standardOutput = out
        p.standardError = out
        try p.run()
        while case let d = out.fileHandleForReading.availableData, !d.isEmpty { FileHandle.standardError.write(d) }
        p.waitUntilExit()
        guard p.terminationReason == .exit, p.terminationStatus == 0 else { throw fail("unpacking the image failed") }
        try fm.removeItem(at: job)

        func put(_ name: String, _ text: String) throws { try Data(text.utf8).write(to: tmp.appending(path: name)) }
        for s in (run?.Env ?? []) + [run?.WorkingDir ?? "", run?.User ?? ""] where s.contains("\n") {
            throw fail("the image's config has a setting with a line break: \(s.prefix(40))")
        }
        if let e = run?.Env, !e.isEmpty { try put("env", e.map { $0 + "\n" }.joined()) }
        if let w = run?.WorkingDir, !w.isEmpty { try put("workdir", w + "\n") }
        if let u = run?.User, !u.isEmpty { try put("user", u + "\n") }
        if let e = run?.Entrypoint, !e.isEmpty { try put("entrypoint", e.map { $0 + "\0" }.joined()) }
        if let c = run?.Cmd, !c.isEmpty { try put("cmd", c.map { $0 + "\0" }.joined()) }
        if rename(tmp.path, dir.path) != 0 && !fm.fileExists(atPath: dir.appending(path: "rootfs.ext4").path) {
            throw fail("\(dir.path): \(String(cString: strerror(errno)))")
        }
    }

    func load(_ path: String, as ref: Reference) async throws -> URL {
        var dir = URL(filePath: path), isDir: ObjCBool = false
        guard fm.fileExists(atPath: path, isDirectory: &isDir) else { throw fail("\(path): no such file") }
        let tmp = root.appending(path: "tmp/\(UUID().uuidString)")
        defer { try? fm.removeItem(at: tmp) }
        if !isDir.boolValue {
            try fm.createDirectory(at: tmp, withIntermediateDirectories: true)
            let p = Process()
            p.executableURL = URL(filePath: "/usr/bin/tar")	// refuses ".." and symlink escapes
            p.arguments = ["-xf", dir.path, "-C", tmp.path]
            try p.run()
            p.waitUntilExit()
            guard p.terminationStatus == 0 else { throw fail("\(path): not a tar archive") }
            dir = tmp
        }
        guard fm.fileExists(atPath: dir.appending(path: "index.json").path) else { throw fail("\(path): not an OCI image layout") }
        return try await add(ref, from: Layout(dir: dir), pinned: nil)
    }

    /// Forget names, then drop what nothing names. A run that has an image
    /// open keeps it until it ends (the file is unlinked, not truncated).
    func remove(_ names: [String]) throws {
        for n in names {
            let r = try Reference(n)
            guard fm.fileExists(atPath: refFile(r).path) else { throw fail("\(r.short): not in the store") }
            try fm.removeItem(at: refFile(r))
            note("removed \(r.short)")
        }
        var used = Set<String>()
        for f in try fm.contentsOfDirectory(at: root.appending(path: "refs"), includingPropertiesForKeys: nil) {
            for l in try String(contentsOf: f, encoding: .utf8).split(separator: "\n") {
                if let d = try? Digest(String(l)) { used.insert(d.hex) }
            }
        }
        // Left by pulls that were killed (we hold the lock: none is running).
        for f in try fm.contentsOfDirectory(at: root.appending(path: "tmp"), includingPropertiesForKeys: nil)
        where UUID(uuidString: f.lastPathComponent) != nil {
            try fm.removeItem(at: f)
        }
        // Only names this store makes: 64 hex digits.
        for dir in ["images", "blobs/sha256"] {
            for f in try fm.contentsOfDirectory(at: root.appending(path: dir), includingPropertiesForKeys: nil)
            where (try? Digest("sha256:" + f.lastPathComponent)) != nil && !used.contains(f.lastPathComponent) {
                try fm.removeItem(at: f)
            }
        }
    }

    /// One user at a time may remove; pulls and runs share. Held until exit.
    func lock(exclusive: Bool) throws {
        let fd = open(root.appending(path: "lock").path, O_RDWR | O_CREAT | O_CLOEXEC, 0o600)
        guard fd >= 0 else { throw fail("\(root.path): \(String(cString: strerror(errno)))") }
        if flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0 {
            note("waiting for another linoxs to finish with the image store")
            while flock(fd, exclusive ? LOCK_EX : LOCK_SH) != 0 && errno == EINTR {}
        }
    }

    func list() throws {
        for f in try fm.contentsOfDirectory(atPath: root.appending(path: "refs").path).sorted() {
            guard let r = try? Reference(f.replacingOccurrences(of: "%2F", with: "/")), let d = lookup(r) else { continue }
            var st = stat()
            stat(d.appending(path: "rootfs.ext4").path, &st)
            let size = ByteCountFormatter.string(fromByteCount: Int64(st.st_blocks) * 512, countStyle: .file)
            print("\(r.short)\t\(d.lastPathComponent.prefix(12))\t\(size)")
        }
    }
}

@main
struct Main {
    static func main() async {
        let a = Array(CommandLine.arguments.dropFirst())
        do {
            let store = try Store()
            try store.lock(exclusive: a.first == "rm")
            switch (a.first, a.count) {
            case ("resolve", 2):
                let r = try Reference(a[1])
                if let d = store.lookup(r) {
                    print(d.path)
                } else {
                    print(try await store.add(r, from: Registry(r), pinned: r.digest).path)
                }
            case ("pull", 2):
                let r = try Reference(a[1])
                _ = try await store.add(r, from: Registry(r), pinned: r.digest)
                note("\(r.short): up to date")
            case ("load", 3):
                let r = try Reference(a[2])
                _ = try await store.load(a[1], as: r)
                note("loaded \(r.short)")
            case ("rm", 2...):
                try store.remove(Array(a.dropFirst()))
            case ("list", 1):
                try store.list()
            default:
                throw fail("usage: linoxs-image resolve|pull REF | load FILE REF | list | rm REF...")
            }
        } catch let e as Failure {
            note(e.text)
            exit(125)
        } catch {
            note(error.localizedDescription)
            exit(125)
        }
    }
}
