// Builds the reWW boot splash (1280x720) from the Barely A Gamer banner art.
// usage: make_splash <4.jpg> <out.png> <out.rgb>
import Foundation
import CoreGraphics
import CoreText
import ImageIO
import UniformTypeIdentifiers

let a = CommandLine.arguments
let W = 1280, H = 720
func load(_ p: String) -> CGImage {
    let src = CGImageSourceCreateWithURL(URL(fileURLWithPath: p) as CFURL, nil)!
    return CGImageSourceCreateImageAtIndex(src, 0, nil)!
}
let cs = CGColorSpace(name: CGColorSpace.sRGB)!
let ctx = CGContext(data: nil, width: W, height: H, bitsPerComponent: 8, bytesPerRow: W * 4,
                    space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue | CGBitmapInfo.byteOrder32Big.rawValue)!
ctx.interpolationQuality = .high
// CoreGraphics origin is bottom-left; work in top-left coordinates.
ctx.translateBy(x: 0, y: CGFloat(H)); ctx.scaleBy(x: 1, y: -1)

// Background: rows 227..803 of the 1024x1024 banner (the bright band, 16:9), scaled 1.25x.
let bg = load(a[1]).cropping(to: CGRect(x: 0, y: 227, width: 1024, height: 576))!
ctx.saveGState()
ctx.translateBy(x: 0, y: CGFloat(H)); ctx.scaleBy(x: 1, y: -1)   // draw images upright
ctx.draw(bg, in: CGRect(x: 0, y: 0, width: W, height: H))
ctx.restoreGState()

// Darken the dim strips at the top and bottom and give the text a dark bed.
func vgrad(_ y0: CGFloat, _ y1: CGFloat, _ a0: CGFloat, _ a1: CGFloat) {
    let g = CGGradient(colorsSpace: cs, colors: [CGColor(srgbRed: 0.03, green: 0.01, blue: 0.06, alpha: a0),
                                                  CGColor(srgbRed: 0.03, green: 0.01, blue: 0.06, alpha: a1)] as CFArray,
                       locations: [0, 1])!
    ctx.saveGState(); ctx.clip(to: CGRect(x: 0, y: min(y0, y1), width: CGFloat(W), height: abs(y1 - y0)))
    ctx.drawLinearGradient(g, start: CGPoint(x: 0, y: y0), end: CGPoint(x: 0, y: y1), options: [])
    ctx.restoreGState()
}
vgrad(0, 190, 0.92, 0.0)
vgrad(720, 540, 0.95, 0.0)

func text(_ s: String, font: String, size: CGFloat, color: CGColor, kern: CGFloat = 0) -> (CTLine, CGFloat) {
    let f = CTFontCreateWithName(font as CFString, size, nil)
    let attrs: [NSAttributedString.Key: Any] = [
        NSAttributedString.Key(kCTFontAttributeName as String): f,
        NSAttributedString.Key(kCTForegroundColorAttributeName as String): color,
        NSAttributedString.Key(kCTKernAttributeName as String): kern]
    let line = CTLineCreateWithAttributedString(NSAttributedString(string: s, attributes: attrs))
    return (line, CGFloat(CTLineGetTypographicBounds(line, nil, nil, nil)))
}
func draw(_ l: CTLine, x: CGFloat, baseline: CGFloat, glow: CGColor? = nil) {
    ctx.saveGState()
    if let g = glow { ctx.setShadow(offset: .zero, blur: 14, color: g) }
    ctx.textMatrix = CGAffineTransform(scaleX: 1, y: -1)
    ctx.textPosition = CGPoint(x: x, y: baseline)
    CTLineDraw(l, ctx)
    ctx.restoreGState()
}
let white = CGColor(srgbRed: 1, green: 1, blue: 1, alpha: 1)
let soft = CGColor(srgbRed: 0.86, green: 0.82, blue: 0.95, alpha: 1)
let purple = CGColor(srgbRed: 0.62, green: 0.45, blue: 1.0, alpha: 1)
let glowP = CGColor(srgbRed: 0.45, green: 0.25, blue: 0.95, alpha: 0.9)

// Top: what this is and who ported it.
let (t1, w1) = text("PRINCE OF PERSIA: WARRIOR WITHIN  \u{2022}  NINTENDO SWITCH", font: "AvenirNext-Medium", size: 19, color: soft, kern: 3)
draw(t1, x: (CGFloat(W) - w1) / 2, baseline: 70)
let (t2, w2) = text("PORTED BY", font: "AvenirNext-DemiBold", size: 30, color: purple, kern: 9)
draw(t2, x: (CGFloat(W) - w2) / 2, baseline: 140, glow: glowP)

// Bottom: the YouTube plug, with a red play badge.
let (t3, w3) = text("FIND ME ON YOUTUBE", font: "AvenirNext-DemiBold", size: 24, color: soft, kern: 4)
let (t4, w4) = text("@barelyagamer1", font: "AvenirNext-Bold", size: 34, color: white, kern: 1)
let badgeW: CGFloat = 50, badgeH: CGFloat = 35, gap: CGFloat = 16
let rowW = badgeW + gap + w4
let rowX = (CGFloat(W) - rowW) / 2
draw(t3, x: (CGFloat(W) - w3) / 2, baseline: 620)
let by: CGFloat = 637
ctx.saveGState()
ctx.setShadow(offset: .zero, blur: 10, color: CGColor(srgbRed: 0, green: 0, blue: 0, alpha: 0.6))
ctx.setFillColor(CGColor(srgbRed: 1, green: 0, blue: 0, alpha: 1))
ctx.addPath(CGPath(roundedRect: CGRect(x: rowX, y: by, width: badgeW, height: badgeH), cornerWidth: 10, cornerHeight: 10, transform: nil))
ctx.fillPath()
ctx.restoreGState()
ctx.setFillColor(white)
ctx.move(to: CGPoint(x: rowX + 19, y: by + 9)); ctx.addLine(to: CGPoint(x: rowX + 34, y: by + 17.5)); ctx.addLine(to: CGPoint(x: rowX + 19, y: by + 26)); ctx.closePath(); ctx.fillPath()
draw(t4, x: rowX + badgeW + gap, baseline: by + 29, glow: glowP)

// Small credit line.
let (t5, w5) = text("reWW \u{2014} based on the reWW recompilation by FulGerNet", font: "AvenirNext-Regular", size: 15, color: CGColor(srgbRed: 0.7, green: 0.66, blue: 0.8, alpha: 1), kern: 1)
draw(t5, x: (CGFloat(W) - w5) / 2, baseline: 702)

let img = ctx.makeImage()!
let dst = CGImageDestinationCreateWithURL(URL(fileURLWithPath: a[2]) as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(dst, img, nil); CGImageDestinationFinalize(dst)
// Raw RGB, top row first (the bitmap memory is already top-down).
let p = ctx.data!.assumingMemoryBound(to: UInt8.self)
var rgb = [UInt8](repeating: 0, count: W * H * 3)
for i in 0..<(W * H) { rgb[i*3] = p[i*4]; rgb[i*3+1] = p[i*4+1]; rgb[i*3+2] = p[i*4+2] }
try! Data(rgb).write(to: URL(fileURLWithPath: a[3]))
