// The gateway canvas's four pixel fonts, mapped onto inkboard's BDF font pipeline.
// The Go server renders these TTFs at any size and snaps to the font's native size
// multiples; inkboard's BDF fonts are bitmaps, so the same "snap to integer multiples"
// is done with `scaleFont` (native 12px, WenQuanYi 16px).
import { fileURLToPath } from "node:url";
import { loadBdf, scaleFont, type BitmapFont } from "../render/bdf.js";

const dir = fileURLToPath(new URL("../../assets/fonts/", import.meta.url));

/** Native pixel size of each font (from the Go server's fontNativePx). */
const NATIVE_PX: Record<string, number> = { zpix: 12, muzai: 12, fusion: 12, wenquanyi: 16 };

const base: Record<string, BitmapFont> = {
  zpix: loadBdf(dir + "gateway-zpix-12px.bdf.gz"),
  muzai: loadBdf(dir + "gateway-muzai-12px.bdf.gz"),
  fusion: loadBdf(dir + "fusion-pixel-12px-proportional-zh_hans.subset.bdf"),
  wenquanyi: loadBdf(dir + "wqy-bitmapsong-16px.subset.bdf"),
};

/** The font IDs the canvas editor may use (returned by /api/fonts). */
export const GATEWAY_FONT_IDS = ["zpix", "muzai", "wenquanyi", "fusion"] as const;

/** Snaps a requested pixel size to the font's native size multiples (BDF = integer only). */
export function snapFontPx(id: string, sizePx: number): number {
  const n = NATIVE_PX[id];
  if (!n) return sizePx;
  let m = Math.round(sizePx / n);
  if (m < 1) m = 1;
  return m * n;
}

/** The bitmap font for `id` at `sizePx`, snapped to native multiples (scaled on demand). */
export function faceForFont(id: string, sizePx: number): BitmapFont {
  let px = sizePx;
  if (px < 4) px = 12;
  if (px > 300) px = 300;
  px = snapFontPx(id, px);
  const font = base[id] ?? base["fusion"]!;
  const k = Math.max(1, Math.round(px / (NATIVE_PX[id] ?? 12)));
  return k === 1 ? font : scaleFont(font, k);
}
