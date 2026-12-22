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
//   linoxs-image login [-u USER] [-p PASSWORD | --password-stdin] [REGISTRY]
//   linoxs-image logout [REGISTRY]     default: Docker Hub
//
// The store is $LINOXS_HOME, or ~/.linoxs:
//
//   blobs/sha256/HEX        configs and layers as fetched, digest-checked
//   refs/ENCODED-REF        digests: the image's config, then its layers
//   images/HEX/             one per config digest:
//     rootfs.ext4           the layers, unpacked (mounted read-only)
//     env workdir user entrypoint cmd stopsignal    what linoxs run needs from the
//                           config, in the format of tools/m5/image-config.sh
//
// Layers are unpacked by a linoxs guest (guest/unpack/linoxs-unpack.c), so
// ownership, modes, case and whiteouts are a Linux kernel's business.
// Plain HTTP only for localhost. Logins are in the macOS keychain, or in the
// file that LINOXS_LOGINS names (passwords readable in it; for tests, and
// where there is no keychain).

import CryptoKit
import Foundation
import Security

struct Failure: Error { let text: String }

func fail(_ text: String) -> Failure { Failure(text: text) }
func note(_ text: String) { FileHandle.standardError.write(Data("linoxs: \(text)\n".utf8)) }

/// The architecture to pull: arm64, or amd64 with --platform linux/amd64
/// (decision 0022: run under QEMU, for compatibility only).
var wanted = "arm64"

/// An image directory's architecture; images from before this was kept are arm64.
func arch(of dir: URL) -> String {
    (try? String(contentsOf: dir.appending(path: "arch"), encoding: .utf8))?
        .trimmingCharacters(in: .whitespacesAndNewlines).nonEmpty ?? "arm64"
}

extension String { var nonEmpty: String? { isEmpty ? nil : self } }

/// --platform: linux/arm64 (also linux/arm64/v8, linux) or linux/amd64.
func platform(_ v: String) throws -> String {
    switch v {
    case "linux/arm64", "linux/arm64/v8", "linux/aarch64", "linux": return "arm64"
    case "linux/amd64", "linux/x86_64", "linux/amd64/v1", "linux/amd64/v2": return "amd64"
    default: throw fail("--platform \(v): linux/arm64, or linux/amd64 under emulation")
    }
}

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
    init(hex: String) { self.hex = hex }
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
    var base: String { Self.api(registry) + repository }

    static func isLocal(_ host: String?) -> Bool { host == "localhost" || host == "127.0.0.1" }
    static func api(_ registry: String) -> String {
        let host = registry == "docker.io" ? "registry-1.docker.io" : registry
        return (isLocal(String(host.split(separator: ":")[0])) ? "http" : "https") + "://\(host)/v2/"
    }
}

// MARK: - Logins

struct Login: Codable {
    let user, password: String
    var header: String { "Basic " + Data("\(user):\(password)".utf8).base64EncodedString() }
}

enum Logins {
    static let file = ProcessInfo.processInfo.environment["LINOXS_LOGINS"].flatMap { $0.isEmpty ? nil : $0 }

    private static func item(_ registry: String) -> [CFString: Any] {
        [kSecClass: kSecClassGenericPassword, kSecAttrService: "linoxs registry login", kSecAttrAccount: registry]
    }
    private static func keychain(_ status: OSStatus) throws {
        guard status != errSecSuccess else { return }
        throw fail("macOS keychain: \(SecCopyErrorMessageString(status, nil) as String? ?? "error \(status)")")
    }
    private static func readFile() throws -> [String: Login] {
        guard FileManager.default.fileExists(atPath: file!) else { return [:] }
        return try decode([String: Login].self, Data(contentsOf: URL(fileURLWithPath: file!)), file!)
    }
    /// Never readable by others, not even for a moment.
    private static func writeFile(_ all: [String: Login]) throws {
        let tmp = file! + ".\(getpid())"
        unlink(tmp)
        let fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0o600)
        guard fd >= 0 else { throw fail("\(tmp): \(String(cString: strerror(errno)))") }
        let h = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        try h.write(contentsOf: JSONEncoder().encode(all))
        try h.close()
        guard rename(tmp, file!) == 0 else { throw fail("\(file!): \(String(cString: strerror(errno)))") }
    }

    static func get(_ registry: String) throws -> Login? {
        if file != nil { return try readFile()[registry] }
        var q = item(registry), out: CFTypeRef?
        q[kSecReturnData] = true
        let st = SecItemCopyMatching(q as CFDictionary, &out)
        if st == errSecItemNotFound { return nil }
        try keychain(st)
        return try decode(Login.self, out as? Data ?? Data(), "saved login for \(registry)")
    }

    static func set(_ registry: String, _ login: Login) throws {
        if file != nil {
            var all = try readFile()
            all[registry] = login
            return try writeFile(all)
        }
        _ = try remove(registry)
        var q = item(registry)
        q[kSecAttrLabel] = "linoxs: \(registry)"
        q[kSecValueData] = try JSONEncoder().encode(login)
        try keychain(SecItemAdd(q as CFDictionary, nil))
    }

    static func remove(_ registry: String) throws -> Bool {
        if file != nil {
            var all = try readFile()
            guard all.removeValue(forKey: registry) != nil else { return false }
            try writeFile(all)
            return true
        }
        let st = SecItemDelete(item(registry) as CFDictionary)
        if st == errSecItemNotFound { return false }
        try keychain(st)
        return true
    }

    /// A registry's name as the user types it, also in Docker's old form
    /// https://index.docker.io/v1/.
    static func registry(_ s: String) throws -> String {
        var h = Substring(s)
        for p in ["https://", "http://"] where h.hasPrefix(p) { h = h.dropFirst(p.count) }
        let name = String(h.prefix { $0 != "/" })
        if ["docker.io", "index.docker.io", "registry-1.docker.io"].contains(name) { return "docker.io" }
        guard name.range(of: "^[A-Za-z0-9.-]+(:[0-9]{1,5})?$", options: .regularExpression) != nil else {
            throw fail("\(s): not a valid registry name")
        }
        return name
    }

    static func command(_ args: [String]) async throws {
        var user, password, name: String?, stdin = false, i = 1
        func value(_ o: String) throws -> String {
            i += 1
            guard i < args.count else { throw fail("login: \(o) needs a value") }
            return args[i]
        }
        while i < args.count {
            let a = args[i]
            switch a {
            case "-u", "--username": user = try value(a)
            case "-p", "--password": password = try value(a)
            case "--password-stdin": stdin = true
            case _ where a.hasPrefix("--username="): user = String(a.dropFirst(11))
            case _ where a.hasPrefix("--password="): password = String(a.dropFirst(11))
            case _ where a.hasPrefix("-") || name != nil:
                throw fail("usage: linoxs login [-u USER] [-p PASSWORD | --password-stdin] [REGISTRY]")
            default: name = a
            }
            i += 1
        }
        let reg = try registry(name ?? "docker.io")
        if stdin {
            guard user != nil, password == nil else { throw fail("login: --password-stdin needs -u USER, and no -p") }
            var d = try FileHandle.standardInput.readToEnd() ?? Data()
            while d.last == 10 || d.last == 13 { d.removeLast() }
            password = String(data: d, encoding: .utf8)
        } else if password != nil {
            note("a password on the command line can be seen by other programs; --password-stdin is safer")
        } else if isatty(0) == 0 {
            throw fail("login: no terminal to ask for the password; use --password-stdin")
        }
        if user == nil {
            FileHandle.standardError.write(Data("User name for \(reg): ".utf8))
            user = readLine()
        }
        if password == nil {
            var buf = [CChar](repeating: 0, count: 8192)
            guard readpassphrase("Password or access token: ", &buf, buf.count, RPP_REQUIRE_TTY) != nil else {
                throw fail("login: no password")
            }
            password = String(cString: buf)
        }
        guard let u = user, let p = password, !u.isEmpty, !p.isEmpty, !u.contains(":") else {
            throw fail("login: needs a user name and a password")
        }
        let login = Login(user: u, password: p)
        try await Registry(try Reference("\(reg)/login/check")).verify(login)
        try set(reg, login)
        note("logged in to \(reg) as \(u)")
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
        let WorkingDir, User, StopSignal: String?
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
    private var authorization: String?
    private var login: Login?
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
        if n.url?.host != task.originalRequest?.url?.host || n.url?.port != task.originalRequest?.url?.port { n.setValue(nil, forHTTPHeaderField: "Authorization") }
        return n
    }

    private func request(_ path: String) throws -> URLRequest {
        try request(url: "\(ref.base)/\(path)", path)
    }

    private func request(url: String, _ path: String = "") throws -> URLRequest {
        guard let u = URL(string: url) else { throw fail("bad URL for \(ref.name)") }
        var r = URLRequest(url: u)
        if path.hasPrefix("manifests/") { r.setValue(Self.accept, forHTTPHeaderField: "Accept") }
        if let a = lock.withLock({ authorization }) { r.setValue(a, forHTTPHeaderField: "Authorization") }
        return r
    }

    /// Try a login, before it is saved.
    func verify(_ l: Login) async throws {
        login = l
        let url = Reference.api(ref.registry)
        let (_, r) = try await session.data(for: request(url: url))
        guard let c = challenge(r) else {
            guard (r as? HTTPURLResponse)?.statusCode == 200 else { return try check(r, "registry") }
            return note("\(ref.registry) did not ask for a login, so this one is not checked")
        }
        try await authenticate(c, pull: false)
        let (_, again) = try await session.data(for: request(url: url))
        guard (again as? HTTPURLResponse)?.statusCode == 200 else { throw refused() }
    }

    private func refused() -> Failure { fail("\(ref.registry) refused the user name or password") }

    /// Answer a 401's challenge: `Basic`, with the login itself, or
    /// `Bearer realm=...,service=...,scope=...`, with a token from there.
    private func authenticate(_ challenge: String, pull: Bool = true) async throws {
        if login == nil { login = try Logins.get(ref.registry) }
        if challenge.lowercased().hasPrefix("basic") {
            guard let l = login else { throw fail("\(ref.registry) needs a login: linoxs login \(ref.registry)") }
            return lock.withLock { authorization = l.header }
        }
        var p: [String: String] = [:]
        let re = try NSRegularExpression(pattern: "([a-z_]+)=\"([^\"]*)\"")
        for m in re.matches(in: challenge, range: NSRange(challenge.startIndex..., in: challenge)) {
            p[String(challenge[Range(m.range(at: 1), in: challenge)!])] = String(challenge[Range(m.range(at: 2), in: challenge)!])
        }
        guard challenge.lowercased().hasPrefix("bearer"), let realm = p["realm"], var u = URLComponents(string: realm),
              u.scheme == "https" || (u.scheme == "http" && ref.base.hasPrefix("http:") && Reference.isLocal(u.host)) else {
            throw fail("\(ref.registry) asks for a kind of login that linoxs does not know")
        }
        var q = u.queryItems ?? []
        if let s = p["service"] { q.append(URLQueryItem(name: "service", value: s)) }
        if pull { q.append(URLQueryItem(name: "scope", value: p["scope"] ?? "repository:\(ref.repository):pull")) }
        u.queryItems = q
        struct Token: Decodable { let token, access_token: String? }
        var ask = URLRequest(url: u.url!)
        if let l = login { ask.setValue(l.header, forHTTPHeaderField: "Authorization") }
        let (d, r) = try await session.data(for: ask)
        let code = (r as? HTTPURLResponse)?.statusCode
        if login != nil && (code == 401 || code == 403) {
            throw pull ? fail("\(ref.registry) refused the saved login; linoxs login or logout \(ref.registry)") : refused()
        }
        guard (r as? HTTPURLResponse)?.statusCode == 200,
              let t = try? JSONDecoder().decode(Token.self, from: d), let v = t.token ?? t.access_token else {
            throw fail("\(ref.registry): no access to \(ref.repository) (HTTP \(code ?? 0)); it may need linoxs login \(ref.registry)")
        }
        lock.withLock { authorization = "Bearer \(v)" }
    }

    private func check(_ r: URLResponse, _ what: String) throws {
        let code = (r as? HTTPURLResponse)?.statusCode ?? 0
        switch code {
        case 200: return
        case 401, 403, 404: throw fail("\(ref.short): \(what) not found, or it needs \(login == nil ? "linoxs login \(ref.registry)" : "another login than \(login!.user)") (HTTP \(code))")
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

    /// A request that may change the registry (push): answers a challenge
    /// once, asking for push as well as pull.
    func send(_ method: String, _ url: String, body: URL? = nil, data: Data? = nil,
              type: String? = nil) async throws -> (Data, HTTPURLResponse) {
        func one() async throws -> (Data, URLResponse) {
            var r = try request(url: url.hasPrefix("http") ? url : Reference.api(ref.registry).replacingOccurrences(of: "/v2/", with: "") + url)
            r.httpMethod = method
            if let t = type { r.setValue(t, forHTTPHeaderField: "Content-Type") }
            if let b = body { return try await session.upload(for: r, fromFile: b) }
            if let d = data { return try await session.upload(for: r, from: d) }
            if method == "PUT" || method == "POST" { r.setValue("0", forHTTPHeaderField: "Content-Length") }
            return try await session.data(for: r)
        }
        var (d, r) = try await one()
        if let c = challenge(r) {
            try await authenticate(c.contains("scope=") ? c : c + ",scope=\"repository:\(ref.repository):pull,push\"")
            (d, r) = try await one()
        }
        guard let h = r as? HTTPURLResponse else { throw fail("\(ref.registry): no answer") }
        if h.statusCode == 401 || h.statusCode == 403 {
            throw fail("\(ref.short): the registry refused the push (HTTP \(h.statusCode)); it may need linoxs login \(ref.registry)")
        }
        return (d, h)
    }

    /// Upload a blob unless the registry has it. True if it was sent.
    func put(blob file: URL, _ digest: Digest) async throws -> Bool {
        let (_, have) = try await send("HEAD", "\(ref.base)/blobs/\(digest.text)")
        if have.statusCode == 200 { return false }
        let (_, start) = try await send("POST", "\(ref.base)/blobs/uploads/")
        guard start.statusCode == 202, let loc = start.value(forHTTPHeaderField: "Location") else {
            throw fail("\(ref.registry): could not start an upload (HTTP \(start.statusCode))")
        }
        var u = loc.hasPrefix("http") ? loc : Reference.api(ref.registry).replacingOccurrences(of: "/v2/", with: "") + loc
        u += (u.contains("?") ? "&" : "?") + "digest=" + digest.text.replacingOccurrences(of: ":", with: "%3A")
        let (_, done) = try await send("PUT", u, body: file, type: "application/octet-stream")
        guard done.statusCode == 201 else { throw fail("\(ref.registry): upload of \(digest.text) refused (HTTP \(done.statusCode))") }
        return true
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
        for d in ["blobs/sha256", "refs", "refs-amd64", "images", "tmp"] {
            try fm.createDirectory(at: root.appending(path: d), withIntermediateDirectories: true)
        }
    }

    func blobFile(_ d: Digest) -> URL { root.appending(path: "blobs/sha256/\(d.hex)") }
    func imageDir(_ id: String) -> URL { root.appending(path: "images/\(id)") }
    /// A name's arm64 image is in refs/, its amd64 one in refs-amd64/ (decision
    /// 0022): one name holds both, and a plain run never picks amd64.
    func refFile(_ r: Reference, arch: String = wanted) -> URL {
        root.appending(path: (arch == "amd64" ? "refs-amd64/" : "refs/") + r.fileName)
    }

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

    /// Follow indexes to the manifest for linux/`wanted`, checking every digest.
    func manifest(from src: Source, at pinned: Digest?, name: String) async throws -> Manifest {
        var want = pinned
        for _ in 0..<4 {
            let data = try await src.manifest(want)
            if let w = want, Digest(of: data).hex != w.hex { throw fail("\(name): the manifest does not match its digest") }
            let m = try decode(Manifest.self, data, "\(name): manifest")
            guard let list = m.manifests else { return m }
            let arm = list.first { $0.platform?.os == "linux" && $0.platform?.architecture == wanted }
            guard let pick = arm ?? (list.count == 1 && list[0].platform == nil ? list[0] : nil) else {
                let amd = list.contains { $0.platform?.os == "linux" && $0.platform?.architecture == "amd64" }
                throw fail("\(name): no linux/\(wanted) version of this image" + (wanted == "arm64" && amd ?
                    "; it has linux/amd64, which --platform linux/amd64 runs under emulation, slowly" : ""))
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
        guard c.os == "linux", c.architecture == wanted else {
            throw fail("\(ref.short): is for \(c.os)/\(c.architecture), not linux/\(wanted)" +
                       (c.os == "linux" && c.architecture == "amd64" ? "; --platform linux/amd64 runs it under emulation" : ""))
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
            try build(dir, layers: layers.map { try Digest($0.digest) }, bytes: bytes, run: c.config, arch: c.architecture)
        }
        let used = [cfg.digest] + layers.map { $0.digest }
        try Data(used.map { $0 + "\n" }.joined().utf8).write(to: refFile(ref), options: .atomic)
        return dir
    }

    /// For images stored before this was kept: from the config, still here.
    func addStopSignal(_ dir: URL) {
        let f = dir.appending(path: "stopsignal")
        guard !fm.fileExists(atPath: f.path),
              let d = try? Data(contentsOf: root.appending(path: "blobs/sha256/\(dir.lastPathComponent)")),
              let c = try? JSONDecoder().decode(ImageConfig.self, from: d) else { return }
        try? Data(((c.config?.StopSignal ?? "") + "\n").utf8).write(to: f, options: .atomic)
    }

    /// Unpack the layers into DIR/rootfs.ext4 in a linoxs guest.
    func build(_ dir: URL, layers: [Digest], bytes: Int64, run: ImageConfig.Run?, arch: String = "arm64") throws {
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
        for s in (run?.Env ?? []) + [run?.WorkingDir ?? "", run?.User ?? "", run?.StopSignal ?? ""] where s.contains("\n") {
            throw fail("the image's config has a setting with a line break: \(s.prefix(40))")
        }
        if let e = run?.Env, !e.isEmpty { try put("env", e.map { $0 + "\n" }.joined()) }
        if let w = run?.WorkingDir, !w.isEmpty { try put("workdir", w + "\n") }
        if let u = run?.User, !u.isEmpty { try put("user", u + "\n") }
        if let e = run?.Entrypoint, !e.isEmpty { try put("entrypoint", e.map { $0 + "\0" }.joined()) }
        if let c = run?.Cmd, !c.isEmpty { try put("cmd", c.map { $0 + "\0" }.joined()) }
        try put("stopsignal", (run?.StopSignal ?? "") + "\n")
        try put("layers", layers.map { $0.hex + "\n" }.joined())	// for diff
        try put("arch", arch + "\n")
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

    /// The config and layers a name stands for, as the ref file lists them.
    func parts(_ r: Reference) throws -> (config: Digest, layers: [Digest]) {
        guard lookup(r) != nil, let t = try? String(contentsOf: refFile(r), encoding: .utf8) else {
            throw fail("\(r.short): not in the store")
        }
        let d = try t.split(separator: "\n").map { try Digest(String($0)) }
        return (d[0], Array(d.dropFirst()))
    }

    static func layerType(_ file: URL) -> String {
        let h = (try? FileHandle(forReadingFrom: file))?.readData(ofLength: 4) ?? Data()
        let b = [UInt8](h)
        if b.starts(with: [0x1f, 0x8b]) { return "application/vnd.oci.image.layer.v1.tar+gzip" }
        if b.starts(with: [0x28, 0xb5, 0x2f, 0xfd]) { return "application/vnd.oci.image.layer.v1.tar+zstd" }
        return "application/vnd.oci.image.layer.v1.tar"
    }

    /// An OCI image manifest for a stored name: its bytes and digest.
    func manifestData(_ r: Reference) throws -> Data {
        let (c, layers) = try parts(r)
        func size(_ d: Digest) -> Int { ((try? fm.attributesOfItem(atPath: blobFile(d).path))?[.size] as? Int) ?? 0 }
        let m: [String: Any] = [
            "schemaVersion": 2, "mediaType": "application/vnd.oci.image.manifest.v1+json",
            "config": ["mediaType": "application/vnd.oci.image.config.v1+json", "digest": c.text, "size": size(c)],
            "layers": layers.map { ["mediaType": Self.layerType(blobFile($0)), "digest": $0.text, "size": size($0)] },
        ]
        return try JSONSerialization.data(withJSONObject: m, options: [.sortedKeys])
    }

    /// docker save: an OCI layout with docker's manifest.json too, as a tar.
    func save(_ names: [Reference], to out: String) throws {
        let tmp = root.appending(path: "tmp/\(UUID().uuidString)")
        defer { try? fm.removeItem(at: tmp) }
        try fm.createDirectory(at: tmp.appending(path: "blobs/sha256"), withIntermediateDirectories: true)
        var index: [[String: Any]] = [], docker: [[String: Any]] = []
        func blob(_ d: Digest) throws {
            let to = tmp.appending(path: "blobs/sha256/\(d.hex)")
            if !fm.fileExists(atPath: to.path) { try fm.copyItem(at: blobFile(d), to: to) }	// a clone on APFS
        }
        for r in names {
            let (c, layers) = try parts(r)
            let m = try manifestData(r), md = Digest(of: m)
            try m.write(to: tmp.appending(path: "blobs/sha256/\(md.hex)"))
            try blob(c)
            for l in layers { try blob(l) }
            index.append(["mediaType": "application/vnd.oci.image.manifest.v1+json", "digest": md.text, "size": m.count,
                          "annotations": ["io.containerd.image.name": r.name, "org.opencontainers.image.ref.name": r.tag]])
            docker.append(["Config": "blobs/sha256/\(c.hex)", "RepoTags": [r.short], "Layers": layers.map { "blobs/sha256/\($0.hex)" }])
        }
        try Data(#"{"imageLayoutVersion":"1.0.0"}"#.utf8).write(to: tmp.appending(path: "oci-layout"))
        try JSONSerialization.data(withJSONObject: ["schemaVersion": 2, "mediaType": "application/vnd.oci.image.index.v1+json",
                                                    "manifests": index], options: [.sortedKeys])
            .write(to: tmp.appending(path: "index.json"))
        try JSONSerialization.data(withJSONObject: docker, options: [.sortedKeys]).write(to: tmp.appending(path: "manifest.json"))
        let p = Process()
        p.executableURL = URL(filePath: "/usr/bin/tar")
        p.arguments = ["--no-mac-metadata", "--no-xattrs", "--uid", "0", "--gid", "0", "--uname", "root", "--gname", "root", "-cf", out, "-C", tmp.path,
                       "oci-layout", "index.json", "manifest.json", "blobs"]
        p.environment = ["COPYFILE_DISABLE": "1"]
        try p.run()
        p.waitUntilExit()
        guard p.terminationStatus == 0 else { throw fail("save: tar failed") }
    }

    /// docker import: a tar of files becomes an image of one layer.
    func importTar(_ input: String, as r: Reference, changes: [String], message: String) throws -> Digest {
        let tmp = root.appending(path: "tmp/\(UUID().uuidString)")
        defer { try? fm.removeItem(at: tmp) }
        try fm.createDirectory(at: tmp, withIntermediateDirectories: true)
        let layer = tmp.appending(path: "layer.tar")
        let p = Process()	// any archive tar reads (gzip, xz, ...) becomes a plain one, entries unchanged
        p.executableURL = URL(filePath: "/usr/bin/tar")
        p.arguments = ["--no-mac-metadata", "--no-xattrs", "-cf", layer.path, "@" + input]
        p.environment = ["COPYFILE_DISABLE": "1"]
        try p.run()
        p.waitUntilExit()
        guard p.terminationStatus == 0 else { throw fail("import: \(input): not an archive tar can read") }
        let ld = Digest(hex: try sha256(file: layer))
        _ = rename(layer.path, blobFile(ld).path)
        var run: [String: Any] = [:]
        func words(_ v: String) -> [String] {
            if v.hasPrefix("["), let a = try? JSONSerialization.jsonObject(with: Data(v.utf8)) as? [String] { return a }
            return ["/bin/sh", "-c", v]
        }
        for c in changes {
            let parts = c.split(separator: " ", maxSplits: 1).map(String.init)
            guard parts.count == 2 else { throw fail("import: --change \(c): not understood") }
            let v = parts[1].trimmingCharacters(in: .whitespaces)
            switch parts[0].uppercased() {
            case "ENV":
                let kv = v.contains("=") ? v : v.replacingOccurrences(of: " ", with: "=", options: [], range: v.range(of: " "))
                run["Env", default: [String]()] = (run["Env"] as? [String] ?? []) + [kv]
            case "CMD": run["Cmd"] = words(v)
            case "ENTRYPOINT": run["Entrypoint"] = words(v)
            case "WORKDIR": run["WorkingDir"] = v
            case "USER": run["User"] = v
            case "STOPSIGNAL": run["StopSignal"] = v
            case "LABEL", "EXPOSE", "VOLUME", "ONBUILD": break	// kept by docker; nothing here uses them
            default: throw fail("import: --change \(parts[0]): not one docker takes")
            }
        }
        let now = ISO8601DateFormatter().string(from: Date())
        let config: [String: Any] = [
            "architecture": "arm64", "os": "linux", "created": now, "config": run,
            "rootfs": ["type": "layers", "diff_ids": [ld.text]],
            "history": [["created": now, "created_by": "linoxs import", "comment": message]],
        ]
        let cd = try JSONSerialization.data(withJSONObject: config, options: [.sortedKeys])
        let cfg = Digest(of: cd)
        try cd.write(to: blobFile(cfg))
        let c = try decode(ImageConfig.self, cd, "import: config")
        let dir = imageDir(cfg.hex)
        if !fm.fileExists(atPath: dir.appending(path: "rootfs.ext4").path) {
            let bytes = ((try? fm.attributesOfItem(atPath: blobFile(ld).path))?[.size] as? Int64) ?? 0
            try build(dir, layers: [ld], bytes: bytes, run: c.config)
        }
        try Data("\(cfg.text)\n\(ld.text)\n".utf8).write(to: refFile(r), options: .atomic)
        return cfg
    }

    /// docker push, with docker's lines.
    func push(_ r: Reference, quiet: Bool) async throws {
        let (c, layers) = try parts(r)
        let reg = Registry(r)
        if !quiet { print("The push refers to repository [\(r.registry)/\(r.repository)]") }
        for d in layers.reversed() + [c] {
            let sent = try await reg.put(blob: blobFile(d), d)
            if !quiet && d != c { print("\(d.hex.prefix(12)): \(sent ? "Pushed" : "Layer already exists")") }
        }
        let m = try manifestData(r)
        let (_, h) = try await reg.send("PUT", "\(r.base)/manifests/\(r.tag)", data: m,
                                        type: "application/vnd.oci.image.manifest.v1+json")
        guard h.statusCode == 201 else { throw fail("\(r.short): the registry refused the manifest (HTTP \(h.statusCode))") }
        let md = Digest(of: m)
        print(quiet ? r.short : "\(r.tag): digest: \(md.text) size: \(m.count)")
    }

    /// Forget names, then drop what nothing names. A run that has an image
    /// open keeps it until it ends (the file is unlinked, not truncated).
    func remove(_ names: [String]) throws {
        for n in names {
            let r = try Reference(n)
            let have = ["arm64", "amd64"].map { refFile(r, arch: $0) }.filter { fm.fileExists(atPath: $0.path) }
            guard !have.isEmpty else { throw fail("\(r.short): not in the store") }
            for f in have { try fm.removeItem(at: f) }
            note("removed \(r.short)")
        }
        var used = Set<String>()
        for f in try ["refs", "refs-amd64"].flatMap({ try fm.contentsOfDirectory(at: root.appending(path: $0), includingPropertiesForKeys: nil) }) {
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
        var a = Array(CommandLine.arguments.dropFirst())
        var platformGiven = false
        do {
            if a.first == "login" { return try await Logins.command(a) }
            if a.first == "logout" && a.count <= 2 {
                let reg = try Logins.registry(a.count == 2 ? a[1] : "docker.io")
                return note(try Logins.remove(reg) ? "logged out of \(reg)" : "not logged in to \(reg)")
            }
            if a.first == "resolve" || a.first == "pull", let i = a.firstIndex(of: "--platform"), i + 1 < a.count {
                wanted = try platform(a[i + 1])
                platformGiven = true
                a.removeSubrange(i...(i + 1))
            }
            let store = try Store()
            try store.lock(exclusive: a.first == "rm" || a.first == "gc")
            switch (a.first, a.count) {
            case ("resolve", 2):
                let r = try Reference(a[1])
                if let d = store.lookup(r), !platformGiven || arch(of: d) == wanted {
                    store.addStopSignal(d)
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
            case ("save", 2...):
                var out = "-", names: [Reference] = [], i = 1
                while i < a.count {
                    if a[i] == "-o" || a[i] == "--output", i + 1 < a.count { out = a[i + 1]; i += 2; continue }
                    if a[i].hasPrefix("--output=") { out = String(a[i].dropFirst(9)); i += 1; continue }
                    if a[i].hasPrefix("-o") && a[i].count > 2 { out = String(a[i].dropFirst(2)); i += 1; continue }
                    if a[i] == "--platform", i + 1 < a.count { i += 2; continue }	// there is only linux/arm64
                    names.append(try Reference(a[i])); i += 1
                }
                guard !names.isEmpty else { throw fail("save: which image? linoxs save [-o FILE] IMAGE...") }
                if out == "-" && isatty(1) != 0 {
                    throw fail("cowardly refusing to save to a terminal. Use the -o flag or redirect")
                }
                try store.save(names, to: out)
            case ("import", 2...):
                var changes: [String] = [], msg = "", rest: [String] = [], i = 1
                while i < a.count {
                    let o = a[i]
                    func value() throws -> String {
                        if let e = o.firstIndex(of: "="), o.hasPrefix("--") { return String(o[o.index(after: e)...]) }
                        if o.count > 2 && !o.hasPrefix("--") { return String(o.dropFirst(2)) }
                        guard i + 1 < a.count else { throw fail("import: \(o) needs a value") }
                        i += 1
                        return a[i]
                    }
                    if o == "-c" || o.hasPrefix("--change") || (o.hasPrefix("-c") && !o.hasPrefix("--")) { changes.append(try value()) }
                    else if o == "-m" || o.hasPrefix("--message") || (o.hasPrefix("-m") && !o.hasPrefix("--")) { msg = try value() }
                    else if o.hasPrefix("--platform") { _ = try value() }
                    else { rest.append(o) }
                    i += 1
                }
                guard rest.count == 2 else {
                    throw fail(rest.count == 1 ? "import: give the image a name (linoxs keeps no unnamed images)"
                                               : "usage: linoxs import [-c CHANGE] [-m MESSAGE] FILE|- REPOSITORY[:TAG]")
                }
                if rest[0].hasPrefix("http://") || rest[0].hasPrefix("https://") { throw fail("import: from a URL: fetch it first, then import the file") }
                print(try store.importTar(rest[0], as: try Reference(rest[1]), changes: changes, message: msg).text)
            case ("push", 2...):
                var quiet = false, names: [String] = []
                for o in a.dropFirst() {
                    if o == "-q" || o == "--quiet" { quiet = true }
                    else if o == "-a" || o == "--all-tags" { throw fail("push: --all-tags: push each name instead") }
                    else if o.hasPrefix("--platform") || o == "--disable-content-trust" { continue }
                    else { names.append(o) }
                }
                guard names.count == 1 else { throw fail("usage: linoxs push [-q] NAME[:TAG]") }
                try await store.push(try Reference(names[0]), quiet: quiet)
            case ("gc", 1):
                try store.remove([])
            case ("tag", 3):
                let from = try Reference(a[1]), to = try Reference(a[2])
                guard store.lookup(from) != nil else { throw fail("\(from.short): not in the store") }
                try Data(contentsOf: store.refFile(from)).write(to: store.refFile(to), options: .atomic)
            case ("rm", 2...):
                try store.remove(Array(a.dropFirst()))
            case ("list", 1):
                try store.list()
            case ("has", 2):	// in the store, without fetching it: status 0, else 1
                exit(store.lookup(try Reference(a[1])) != nil ? 0 : 1)
            default:
                throw fail("usage: linoxs-image resolve|pull REF | load FILE REF | list | has REF | tag REF NEW | rm REF... | gc | login | logout | save | import | push")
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
