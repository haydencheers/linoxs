// SPDX-License-Identifier: GPL-2.0
//
// UI tests (tools/app/ui-test.py): the app's own views in a window, their
// controls found by their names and pressed, as a person would. The app reads
// and presses its own accessibility tree, so no permission is needed.
//
//   --ui VIEW STEP...   VIEW: main:NAME, new:env, new:desktop or menubar
//
//   press:TITLE          a button, also one of a sheet or dialog
//   menu:TITLE[/TITLE]   an item of a menu: of the page's ⋯, of the menu bar
//   type:N:TEXT          into the Nth text field (from 0) of the front window
//   toggle:TITLE         a switch or checkbox
//   shows:TEXT           fails unless the window says TEXT
//
// LINOXS_UI_CLI is the command the app runs in place of linoxs; LINOXS_UI_PICK
// is what a file panel answers.
import AppKit
import SwiftUI

@MainActor
enum UITest {
    nonisolated static var on: Bool { ProcessInfo.processInfo.environment["LINOXS_UI_CLI"] != nil }

    /// What a file panel chose; under test, without showing it
    static func pick(_ panel: NSOpenPanel) -> URL? {
        if on { return ProcessInfo.processInfo.environment["LINOXS_UI_PICK"].map { URL(filePath: $0) } }
        return panel.runModal() == .OK ? panel.url : nil
    }

    static var model: Model!
    static var window: NSWindow!

    static func run(_ view: String, steps: [String]) {
        guard on else { print("--ui needs LINOXS_UI_CLI"); exit(2) }
        Task { @MainActor in
            model = Model()
            await model.refresh()
            let root: AnyView
            if view.hasPrefix("main:") {
                root = AnyView(Main(model: model, chosen: String(view.dropFirst(5))))
            } else if view.hasPrefix("new:") {
                root = AnyView(NewSheet(model: model, desktop: view == "new:desktop") { print("made \($0)") })
            } else {
                root = AnyView(VStack { MenuBar(model: model) })
            }
            window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 960, height: 720),
                              styleMask: [.titled, .resizable], backing: .buffered, defer: false)
            window.contentView = NSHostingView(rootView: root.frame(width: 960, height: 720))
            window.orderFrontRegardless()
            for a in ["AXEnhancedUserInterface", "AXManualAccessibility"] {	// SwiftUI builds the tree only then
                NSApp.accessibilitySetValue(true, forAttribute: NSAccessibility.Attribute(rawValue: a))
            }
            await settle()
            for s in steps {
                if let why = await step(s) {
                    print("UI step \(s): \(why)")
                    dump()
                    exit(1)
                }
                await settle()
            }
            exit(0)
        }
    }

    /// Until the commands that were started have ended, and the view has drawn
    static func settle() async {
        for _ in 0..<1200 {
            try? await Task.sleep(for: .milliseconds(500))
            if model.busy.isEmpty { break }
        }
        try? await Task.sleep(for: .milliseconds(700))
        if let p = model.problem { print("problem: \(p)"); model.problem = nil }
    }

    static func step(_ s: String) async -> String? {
        let p = s.split(separator: ":", maxSplits: 1).map(String.init)
        let arg = p.count > 1 ? p[1] : ""
        switch p[0] {
        case "press", "toggle":
            // A control can take a moment: a list to come, a command to end
            for _ in 0..<20 {
                if let e = find({ matches($0, arg) && ["AXButton", "AXCheckBox", "AXRadioButton"].contains(string($0, "accessibilityRole")) }) {
                    if (get(e, "isAccessibilityEnabled") as? Bool) == false { return "it is disabled" }
                    e.perform(NSSelectorFromString("accessibilityPerformPress"))
                    return nil
                }
                try? await Task.sleep(for: .milliseconds(500))
            }
            return "no such button"
        case "menu":
            let path = arg.split(separator: "/").map(String.init)
            // SwiftUI fills a menu when it opens: open it, as a click does,
            // and choose from within its tracking
            var buttons = views(window.contentView!).filter { String(describing: type(of: $0)).contains("PopupButton") }
            var rest = path[...]
            // The menu bar's menus, one to each environment: its button says which
            let named = buttons.filter { b in
                let t = (b as? NSButton)?.title ?? string(b, "accessibilityTitle")
                return t == path[0] || t.hasPrefix(path[0] + " —")
            }
            if !named.isEmpty { buttons = named; rest = path.dropFirst() }
            for b in buttons {
                if await open(b, rest) { return nil }
            }
            return "no such menu item (\(buttons.count) menus: \(seen.joined(separator: ", ")))"
        case "type":
            let q = arg.split(separator: ":", maxSplits: 1).map(String.init)
            let fields = views(front.contentView!).compactMap { $0 as? NSTextField }.filter(\.isEditable)
            guard let n = Int(q[0]), n < fields.count else { return "no such field (\(fields.count))" }
            front.makeFirstResponder(fields[n])
            guard let editor = fields[n].currentEditor() as? NSTextView else { return "it takes no typing" }
            editor.insertText(q.count > 1 ? q[1] : "", replacementRange: NSRange(location: 0, length: editor.string.utf16.count))
            front.makeFirstResponder(nil)	// commits it
            return nil
        case "shows":
            for _ in 0..<20 {
                if find({ string($0, "accessibilityValue").contains(arg) || matches($0, arg) }) != nil { return nil }
                try? await Task.sleep(for: .milliseconds(500))
            }
            return "not on the page"
        default:
            return "no such step"
        }
    }

    static var front: NSWindow { window.attachedSheet ?? window }

    static func get(_ o: NSObject, _ k: String) -> Any? { o.responds(to: NSSelectorFromString(k)) ? o.value(forKey: k) : nil }
    static func string(_ o: NSObject, _ k: String) -> String { get(o, k) as? String ?? "" }
    static func matches(_ o: NSObject, _ name: String) -> Bool {
        ["accessibilityLabel", "accessibilityTitle"].contains { string(o, $0) == name || string(o, $0).hasPrefix(name + ", ") }
    }

    static func find(_ want: (NSObject) -> Bool, in e: Any? = nil, depth: Int = 0) -> NSObject? {
        guard depth < 60, let o = (e ?? front.contentView!) as? NSObject else { return nil }
        if want(o) { return o }
        for c in get(o, "accessibilityChildren") as? [Any] ?? [] {
            if let found = find(want, in: c, depth: depth + 1) { return found }
        }
        return nil
    }

    static func views(_ v: NSView) -> [NSView] { [v] + v.subviews.flatMap(views) }

    static var seen: [String] = []
    static var chose = false

    static func open(_ button: NSView, _ path: ArraySlice<String>) async -> Bool {
        chose = false
        // The menu that opens, which need not be one the button had before
        let began = NotificationCenter.default.addObserver(forName: NSMenu.didBeginTrackingNotification,
                                                           object: nil, queue: nil) { note in
            MainActor.assumeIsolated {
                guard let menu = note.object as? NSMenu else { return }
                // Runs while the menu is open: tracking has a run loop mode of its own
                let t = Timer(timeInterval: 0.6, repeats: false) { _ in
                    MainActor.assumeIsolated {
                        chose = choose(menu, path)
                        menu.cancelTrackingWithoutAnimation()
                    }
                }
                RunLoop.main.add(t, forMode: .common)
            }
        }
        NSApp.activate(ignoringOtherApps: true)
        window.makeKeyAndOrderFront(nil)
        DispatchQueue.main.async {
            if let b = button as? NSButton { b.performClick(nil) } else { _ = button.accessibilityPerformPress() }
        }
        try? await Task.sleep(for: .milliseconds(2000))
        NotificationCenter.default.removeObserver(began)
        return chose
    }

    static func choose(_ menu: NSMenu, _ path: ArraySlice<String>) -> Bool {
        menu.update()
        seen += menu.items.map(\.title).filter { !$0.isEmpty }
        guard let title = path.first,
              let i = menu.items.firstIndex(where: { $0.title == title || $0.title.hasPrefix(title + " —") }) else { return false }
        if path.count == 1 {
            if !menu.items[i].isEnabled { return false }
            menu.performActionForItem(at: i)
            return true
        }
        guard let sub = menu.items[i].submenu else { return false }
        sub.delegate?.menuNeedsUpdate?(sub)
        return choose(sub, path.dropFirst())
    }

    static func dump(_ e: Any? = nil, depth: Int = 0) {
        guard depth < 40, let o = (e ?? front.contentView!) as? NSObject else { return }
        let words = ["accessibilityLabel", "accessibilityTitle", "accessibilityValue"].map { string(o, $0) }.filter { !$0.isEmpty }
        if !words.isEmpty { print("  \(string(o, "accessibilityRole")) \(words.joined(separator: " / "))") }
        for c in get(o, "accessibilityChildren") as? [Any] ?? [] { dump(c, depth: depth + 1) }
    }
}
