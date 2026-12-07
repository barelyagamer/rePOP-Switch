// RE-SoT: Switch-style button icons for the retail UI sheet (512x256, hash 0x72F72D83).
//
// swift tools/switch-icons.swift port/game/resot_switch_icons_data.h [preview.png]
//
// Draws original icons (no game pixels, no Nintendo artwork): dark rounded
// shapes with white letters, the look of Switch button prompts. Each icon fills
// one rectangle of the sheet (its alpha bounds, 1x sheet pixels) at SCALE times
// the size; the runtime (port/third_party/xboxrecomp/src/kernel/resot_switch_icons.h)
// enlarges the game's sheet by SCALE and paints these over the Xbox icons.
// The controls are positional (input_switch.c), so each icon names the Switch
// button at the same place as the Xbox one it covers:
//   Xbox A (bottom) -> B, B (right) -> A, X (left) -> Y, Y (top) -> X,
//   white -> L, black -> R, left/right trigger -> ZL/ZR, START -> +, BACK -> -.
// The thumbstick icons (dark circles marked L/R) stay: they already fit.
// Icons are drawn upright; the sheet is stored upside down, so the runtime flips.
import AppKit

let SCALE = 2
struct Icon { let name: String; let x0, y0, x1, y1: Int; let text: String; let shape: Int } // shape 0 circle, 1 pill
let icons: [Icon] = [
    Icon(name: "white", x0: 9, y0: 12, x1: 27, y1: 30, text: "L", shape: 1),
    Icon(name: "black", x0: 45, y0: 12, x1: 63, y1: 30, text: "R", shape: 1),
    Icon(name: "y", x0: 6, y0: 46, x1: 27, y1: 67, text: "X", shape: 0),
    Icon(name: "x", x0: 6, y0: 82, x1: 27, y1: 103, text: "Y", shape: 0),
    Icon(name: "b", x0: 6, y0: 119, x1: 27, y1: 140, text: "A", shape: 0),
    Icon(name: "a", x0: 6, y0: 154, x1: 27, y1: 175, text: "B", shape: 0),
    Icon(name: "ltrigger", x0: 42, y0: 103, x1: 60, y1: 119, text: "ZL", shape: 1),
    Icon(name: "rtrigger", x0: 46, y0: 125, x1: 64, y1: 141, text: "ZR", shape: 1),
    Icon(name: "start", x0: 38, y0: 152, x1: 66, y1: 170, text: "+", shape: 1),
    Icon(name: "back", x0: 39, y0: 186, x1: 63, y1: 205, text: "\u{2212}", shape: 1),
]

let fill = NSColor(srgbRed: 0.17, green: 0.17, blue: 0.18, alpha: 1)
let rim = NSColor(srgbRed: 0.62, green: 0.62, blue: 0.64, alpha: 1)

func font(_ size: CGFloat) -> NSFont {
    let base = NSFont.systemFont(ofSize: size, weight: .heavy)
    if let d = base.fontDescriptor.withDesign(.rounded), let f = NSFont(descriptor: d, size: size) { return f }
    return base
}

// Straight-alpha 0xAARRGGBB pixels of one icon, upright, w*h.
func render(_ ic: Icon) -> (Int, Int, [UInt32]) {
    let w = (ic.x1 - ic.x0 + 1) * SCALE, h = (ic.y1 - ic.y0 + 1) * SCALE
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: w, pixelsHigh: h, bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .deviceRGB, bytesPerRow: w * 4, bitsPerPixel: 32)!
    NSGraphicsContext.saveGraphicsState()
    let ctx = NSGraphicsContext(bitmapImageRep: rep)!
    NSGraphicsContext.current = ctx
    ctx.shouldAntialias = true
    let s = CGFloat(SCALE)
    let box = NSRect(x: 0, y: 0, width: CGFloat(w), height: CGFloat(h)).insetBy(dx: 0.5 * s, dy: 0.5 * s)
    let path: NSBezierPath
    if ic.shape == 0 {
        let d = min(box.width, box.height)
        path = NSBezierPath(ovalIn: NSRect(x: box.midX - d / 2, y: box.midY - d / 2, width: d, height: d))
    } else {
        let r = min(box.width, box.height) * 0.42
        path = NSBezierPath(roundedRect: box, xRadius: r, yRadius: r)
    }
    fill.setFill(); path.fill()
    rim.setStroke(); path.lineWidth = 0.9 * s
    let inner = path.copy() as! NSBezierPath
    inner.addClip()
    path.lineWidth = 1.8 * s; path.stroke() // half of it inside the shape
    // letters: as tall as about half the shape
    let tall = min(box.width, box.height)
    let symbol = ic.text == "+" || ic.text == "\u{2212}"
    var size = tall * (symbol ? 1.0 : ic.text.count > 1 ? 0.52 : 0.66)
    var attrs: [NSAttributedString.Key: Any] = [.font: font(size), .foregroundColor: NSColor.white]
    var str = NSAttributedString(string: ic.text, attributes: attrs)
    while str.size().width > box.width * 0.8 && size > 4 {
        size -= 0.5
        attrs[.font] = font(size)
        str = NSAttributedString(string: ic.text, attributes: attrs)
    }
    // centre on the cap height, not the line box
    let f = attrs[.font] as! NSFont
    let capMid = f.capHeight / 2
    let sz = str.size()
    let baseline = box.midY - capMid
    str.draw(at: NSPoint(x: box.midX - sz.width / 2, y: baseline + f.descender))
    NSGraphicsContext.restoreGraphicsState()
    var out = [UInt32](repeating: 0, count: w * h)
    let data = rep.bitmapData!
    let fr = UInt32(0x2B), fg = UInt32(0x2B), fb = UInt32(0x2E)
    for y in 0..<h {
        for x in 0..<w {
            let o = y * rep.bytesPerRow + x * 4
            let a = UInt32(data[o + 3])
            if a == 0 { out[y * w + x] = (fr << 16) | (fg << 8) | fb; continue }
            // unpremultiply
            func u(_ c: UInt8) -> UInt32 { min(255, (UInt32(c) * 255 + a / 2) / a) }
            out[y * w + x] = (a << 24) | (u(data[o]) << 16) | (u(data[o + 1]) << 8) | u(data[o + 2])
        }
    }
    return (w, h, out)
}

// ---- the controls screen (right half of the sheet): a Switch Lite drawing ----
// The game prints its labels beside fixed line ends (upright sheet rows; left
// edge x 240: 3 Rewind, 67 Move, 104 Cancel, 141 Pause/Menu, 185 Camera,
// 244 Attack; right edge x 510: 3 Special Action, 51 Use Dagger, 100 Cancel,
// 147 Action, 196 Look, 244 Alternate View). Lines to the Lite's own buttons
// would cross the picture (Pause -> + spans the console), so each line ends in
// the Switch button's icon instead, beside a Lite drawn in the middle.
let PAD_X0 = 232, PAD_W = 280, PAD_H = 256          // 1x sheet pixels, upright
let cream = NSColor(srgbRed: 221 / 255, green: 204 / 255, blue: 164 / 255, alpha: 1)

func renderPad() -> [UInt32] {
    let S = CGFloat(SCALE), W = PAD_W * SCALE, H = PAD_H * SCALE
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: W, pixelsHigh: H, bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .deviceRGB, bytesPerRow: W * 4, bitsPerPixel: 32)!
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)!
    // sheet x/y (1x, upright, y down) -> canvas point
    func P(_ x: CGFloat, _ y: CGFloat) -> NSPoint { NSPoint(x: (x - CGFloat(PAD_X0)) * S, y: CGFloat(H) - y * S) }
    func R(_ x0: CGFloat, _ y0: CGFloat, _ x1: CGFloat, _ y1: CGFloat) -> NSRect {
        let a = P(x0, y1), b = P(x1, y0); return NSRect(x: a.x, y: a.y, width: b.x - a.x, height: b.y - a.y)
    }
    let lw: CGFloat = 1.3 * S
    func line(_ pts: [(CGFloat, CGFloat)]) {
        let path = NSBezierPath(); path.lineWidth = lw; path.lineJoinStyle = .miter
        path.move(to: P(pts[0].0, pts[0].1)); for q in pts.dropFirst() { path.line(to: P(q.0, q.1)) }
        cream.setStroke(); path.stroke()
    }
    func stroke(_ path: NSBezierPath, _ w: CGFloat = 1.3) { path.lineWidth = w * S; cream.setStroke(); path.stroke() }
    func circle(_ x: CGFloat, _ y: CGFloat, _ r: CGFloat) -> NSBezierPath { NSBezierPath(ovalIn: R(x - r, y - r, x + r, y + r)) }
    // the Lite
    stroke(NSBezierPath(roundedRect: R(298, 88, 322, 96), xRadius: 3 * S, yRadius: 3 * S))   // L
    stroke(NSBezierPath(roundedRect: R(422, 88, 446, 96), xRadius: 3 * S, yRadius: 3 * S))   // R
    let body = NSBezierPath(roundedRect: R(290, 92, 454, 164), xRadius: 15 * S, yRadius: 15 * S)
    NSColor(srgbRed: 0.10, green: 0.10, blue: 0.11, alpha: 0.55).setFill(); body.fill()
    stroke(body, 1.5)
    stroke(NSBezierPath(roundedRect: R(328, 103, 416, 153), xRadius: 2 * S, yRadius: 2 * S))  // screen
    stroke(circle(309, 117, 8)); stroke(circle(309, 117, 4.5), 1.0)                            // left stick
    let d = NSBezierPath()                                                                    // d-pad
    for (dx, dy) in [(0.0, -1.0), (1.0, 0.0), (0.0, 1.0), (-1.0, 0.0)] {
        let c = P(309 + 6.5 * CGFloat(dx), 144 + 6.5 * CGFloat(dy)); let r = 3.0 * S
        d.appendOval(in: NSRect(x: c.x - r, y: c.y - r, width: 2 * r, height: 2 * r))
    }
    stroke(d, 1.0)
    for (dx, dy) in [(0.0, -1.0), (1.0, 0.0), (0.0, 1.0), (-1.0, 0.0)] {                    // A B X Y
        stroke(circle(435 + 7 * CGFloat(dx), 117 + 7 * CGFloat(dy), 3.2), 1.0)
    }
    stroke(circle(435, 145, 8)); stroke(circle(435, 145, 4.5), 1.0)                            // right stick
    line([(316, 102), (321, 102)])                                                              // -
    line([(423, 102), (428, 102)]); line([(425.5, 99.5), (425.5, 104.5)])                                // +
    // label lines and their buttons
    struct G { let x: CGFloat; let y: CGFloat; let text: String; let kind: Int }  // 0 face, 1 shoulder, 2 stick, 3 small
    let left: [(CGFloat, G)] = [(3, G(x: 262, y: 26, text: "ZL", kind: 1)), (67, G(x: 262, y: 67, text: "L", kind: 2)),
                                (104, G(x: 262, y: 104, text: "\u{2212}", kind: 3)), (141, G(x: 262, y: 141, text: "+", kind: 3)),
                                (185, G(x: 262, y: 185, text: "R", kind: 2)), (244, G(x: 262, y: 222, text: "Y", kind: 0))]
    let right: [(CGFloat, G)] = [(3, G(x: 487, y: 24, text: "ZR", kind: 1)), (51, G(x: 487, y: 51, text: "X", kind: 0)),
                                 (100, G(x: 487, y: 100, text: "A", kind: 0)), (147, G(x: 487, y: 147, text: "B", kind: 0)),
                                 (196, G(x: 487, y: 196, text: "R", kind: 1)), (244, G(x: 487, y: 223, text: "L", kind: 1))]
    func glyph(_ g: G) {
        let r: CGFloat = g.kind == 3 ? 7.5 : 10
        let box = g.kind == 1 ? R(g.x - 12, g.y - 8.5, g.x + 12, g.y + 8.5) : R(g.x - r, g.y - r, g.x + r, g.y + r)
        let path = g.kind == 1 ? NSBezierPath(roundedRect: box, xRadius: 8.5 * S, yRadius: 8.5 * S) : NSBezierPath(ovalIn: box)
        fill.setFill(); path.fill()
        path.lineWidth = 1.2 * S; rim.setStroke(); path.stroke()
        if g.kind == 2 { let inner = NSBezierPath(ovalIn: box.insetBy(dx: 2.6 * S, dy: 2.6 * S)); inner.lineWidth = 0.8 * S; rim.setStroke(); inner.stroke() }
        let symbol = g.kind == 3
        let f = font((symbol ? 15 : g.text.count > 1 ? 9.5 : (g.kind == 2 ? 10 : 12.5)) * S)
        let str = NSAttributedString(string: g.text, attributes: [.font: f, .foregroundColor: NSColor.white])
        let sz = str.size()
        str.draw(at: NSPoint(x: box.midX - sz.width / 2, y: box.midY - f.capHeight / 2 + f.descender))
    }
    for (row, g) in left {
        let edge = g.kind == 1 ? 12.0 : (g.kind == 3 ? 7.5 : 10.0)
        if row == g.y { line([(236, row + 0.3), (g.x - CGFloat(edge), row + 0.3)]) }
        else { let yEnd = row < g.y ? g.y - CGFloat(g.kind == 1 ? 8.5 : 10) : g.y + 10
               line([(236, row + 0.3), (g.x, row + 0.3), (g.x, yEnd)]) }
        glyph(g)
    }
    for (row, g) in right {
        let edge = g.kind == 1 ? 12.0 : 10.0
        if row == g.y { line([(512, row + 0.3), (g.x + CGFloat(edge), row + 0.3)]) }
        else { let yEnd = row < g.y ? g.y - 8.5 : g.y + 8.5
               line([(512, row + 0.3), (g.x, row + 0.3), (g.x, yEnd)]) }
        glyph(g)
    }
    NSGraphicsContext.restoreGraphicsState()
    var out = [UInt32](repeating: 0, count: W * H)
    let data = rep.bitmapData!
    for y in 0..<H { for x in 0..<W {
        let o = y * rep.bytesPerRow + x * 4, a = UInt32(data[o + 3])
        if a == 0 { out[y * W + x] = 0x00DDCCA4; continue }
        func u(_ c: UInt8) -> UInt32 { min(255, (UInt32(c) * 255 + a / 2) / a) }
        out[y * W + x] = (a << 24) | (u(data[o]) << 16) | (u(data[o + 1]) << 8) | u(data[o + 2])
    } }
    return out
}

let args = CommandLine.arguments
var text = """
/* Generated by tools/switch-icons.swift -- do not edit. Original drawings (dark
 * rounded shapes, white letters); no game pixels. Rectangles are in 1x pixels of
 * the retail UI sheet (512x256, stored upside down); pixels are 0xAARRGGBB,
 * straight alpha, upright, \(SCALE)x the rectangle's size. */
#ifndef RESOT_SWITCH_ICONS_DATA_INCLUDED
#define RESOT_SWITCH_ICONS_DATA_INCLUDED
#define RESOT_SWITCH_ICONS_SCALE \(SCALE)u

"""
var table = "static const struct { uint16_t x0, y0, x1, y1; const uint32_t *px; } s_resot_switch_icons[] = {\n"
var previews: [(Int, Int, [UInt32])] = []
for ic in icons {
    let (w, h, px) = render(ic)
    previews.append((w, h, px))
    text += "static const uint32_t s_resot_switch_icon_\(ic.name)[\(w * h)] = { /* \(ic.text) */\n"
    for row in stride(from: 0, to: px.count, by: 8) {
        text += "    " + px[row..<min(row + 8, px.count)].map { String(format: "0x%08X,", $0) }.joined(separator: " ") + "\n"
    }
    text += "};\n"
    table += "    { \(ic.x0), \(ic.y0), \(ic.x1), \(ic.y1), s_resot_switch_icon_\(ic.name) },\n"
}
text += "\n" + table + "};\n"
let pad = renderPad()
text += "/* the controls screen: x \(PAD_X0)..\(PAD_X0 + PAD_W - 1), all rows (1x), upright, \(SCALE)x */\n"
text += "#define RESOT_SWITCH_PAD_X0 \(PAD_X0)u\n#define RESOT_SWITCH_PAD_W \(PAD_W)u\n#define RESOT_SWITCH_PAD_H \(PAD_H)u\n"
text += "static const uint32_t s_resot_switch_pad[\(pad.count)] = {\n"
for row in stride(from: 0, to: pad.count, by: 8) {
    text += "    " + pad[row..<min(row + 8, pad.count)].map { String(format: "0x%08X,", $0) }.joined(separator: " ") + "\n"
}
text += "};\n#endif\n"
if args.count > 3 { // preview of the pad over the controls screen's dark background
    let W = PAD_W * SCALE, H = PAD_H * SCALE
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: W, pixelsHigh: H, bitsPerSample: 8, samplesPerPixel: 4,
                               hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: W * 4, bitsPerPixel: 32)!
    let d = rep.bitmapData!
    for i in 0..<(W * H) {
        let p = pad[i], a = Double(p >> 24) / 255
        d[i * 4] = UInt8(Double((p >> 16) & 255) * a + 40 * (1 - a)); d[i * 4 + 1] = UInt8(Double((p >> 8) & 255) * a + 50 * (1 - a))
        d[i * 4 + 2] = UInt8(Double(p & 255) * a + 60 * (1 - a)); d[i * 4 + 3] = 255
    }
    try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: args[3]))
}
try! text.write(toFile: args[1], atomically: true, encoding: .utf8)
print("wrote \(args[1]): \(icons.count) icons")

if args.count > 2 { // preview: icons on grey and on cream, 4x
    let z = 4, pad = 8
    let W = previews.reduce(0) { $0 + $1.0 * z + pad } + pad, H = (previews.map { $0.1 }.max()! * z + pad) * 2 + pad
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: W, pixelsHigh: H, bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .deviceRGB, bytesPerRow: W * 4, bitsPerPixel: 32)!
    let d = rep.bitmapData!
    for y in 0..<H { for x in 0..<W {
        let o = y * W * 4 + x * 4
        let bg: [UInt8] = y < H / 2 ? [60, 70, 85] : [221, 204, 164]
        d[o] = bg[0]; d[o + 1] = bg[1]; d[o + 2] = bg[2]; d[o + 3] = 255
    } }
    for half in 0..<2 {
        var x0 = pad
        for (w, h, px) in previews {
            let y0 = pad + half * (H / 2)
            for y in 0..<(h * z) { for x in 0..<(w * z) {
                let p = px[(y / z) * w + x / z]
                let a = Double(p >> 24) / 255
                let o = (y0 + y) * W * 4 + (x0 + x) * 4
                d[o] = UInt8(Double((p >> 16) & 255) * a + Double(d[o]) * (1 - a))
                d[o + 1] = UInt8(Double((p >> 8) & 255) * a + Double(d[o + 1]) * (1 - a))
                d[o + 2] = UInt8(Double(p & 255) * a + Double(d[o + 2]) * (1 - a))
            } }
            x0 += w * z + pad
        }
    }
    try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: args[2]))
    print("preview \(args[2])")
}
