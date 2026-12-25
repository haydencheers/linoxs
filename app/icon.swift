// SPDX-License-Identifier: GPL-2.0
// Draws Linoxs.app's icon, app/Linoxs.icns: a penguin on the rounded square
// of the Mac's icons. Run after changing it:
//   swift app/icon.swift build/icon.iconset && iconutil -c icns build/icon.iconset -o app/Linoxs.icns
import AppKit

func rgb(_ r: Int, _ g: Int, _ b: Int) -> NSColor {
    NSColor(srgbRed: CGFloat(r) / 255, green: CGFloat(g) / 255, blue: CGFloat(b) / 255, alpha: 1)
}
func oval(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat, _ c: NSColor) {
    c.setFill()
    NSBezierPath(ovalIn: NSRect(x: x, y: y, width: w, height: h)).fill()
}

// On a canvas of 1024, y up
func draw() {
    let square = NSBezierPath(roundedRect: NSRect(x: 100, y: 100, width: 824, height: 824), xRadius: 186, yRadius: 186)
    NSGraphicsContext.saveGraphicsState()
    let shadow = NSShadow()
    shadow.shadowColor = NSColor.black.withAlphaComponent(0.3)
    shadow.shadowBlurRadius = 24
    shadow.shadowOffset = NSSize(width: 0, height: -12)
    shadow.set()
    rgb(30, 80, 160).setFill()
    square.fill()
    NSGraphicsContext.restoreGraphicsState()
    NSGradient(starting: rgb(28, 56, 120), ending: rgb(72, 160, 230))!.draw(in: square, angle: 90)

    let dark = rgb(24, 28, 40), white = rgb(248, 250, 252), orange = rgb(255, 170, 40)

    // feet
    oval(316, 190, 180, 86, orange)
    oval(528, 190, 180, 86, orange)
    // flippers, then the body over their tops
    for side in [CGFloat(-1), 1] {
        NSGraphicsContext.saveGraphicsState()
        let t = NSAffineTransform()
        t.translateX(by: 512 + side * 222, yBy: 450)
        t.rotate(byDegrees: side * 24)
        t.concat()
        oval(-52, -160, 104, 300, dark)
        NSGraphicsContext.restoreGraphicsState()
    }
    oval(282, 224, 460, 600, dark)
    // belly, and the face's two rounds
    oval(337, 250, 350, 390, white)
    oval(362, 548, 162, 182, white)
    oval(500, 548, 162, 182, white)
    // eyes
    for x in [CGFloat(420), 546] {
        oval(x, 612, 58, 72, dark)
        oval(x + 28, 650, 19, 21, white)
    }
    // beak
    orange.setFill()
    let beak = NSBezierPath()
    beak.move(to: NSPoint(x: 438, y: 576))
    beak.curve(to: NSPoint(x: 586, y: 576), controlPoint1: NSPoint(x: 470, y: 628), controlPoint2: NSPoint(x: 554, y: 628))
    beak.curve(to: NSPoint(x: 438, y: 576), controlPoint1: NSPoint(x: 556, y: 505), controlPoint2: NSPoint(x: 468, y: 505))
    beak.fill()
}

let out = CommandLine.arguments[1]
try! FileManager.default.createDirectory(atPath: out, withIntermediateDirectories: true)
for size in [16, 32, 128, 256, 512] {
    for scale in [1, 2] {
        let px = size * scale
        let r = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: px, pixelsHigh: px, bitsPerSample: 8,
                                 samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                                 colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
        NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: r)
        let t = NSAffineTransform()
        t.scale(by: CGFloat(px) / 1024)
        t.concat()
        draw()
        NSGraphicsContext.current!.flushGraphics()
        let name = "icon_\(size)x\(size)\(scale == 2 ? "@2x" : "").png"
        try! r.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: out + "/" + name))
    }
}
