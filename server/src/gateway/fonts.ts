// Use each bitmap at its designed size or an integer multiple. In particular,
// a 10px Fusion glyph has different strokes from the 12px design.
import { scaleFont, type BitmapFont } from "../render/bdf.js";
import { fonts } from "../render/fonts.js";

export const GATEWAY_FONT_IDS = ["wenquanyi", "fusion"] as const;

function nativeFace(id: string, px: number): BitmapFont {
  if (id === "wenquanyi") return fonts().wqy12;
  // Keep the existing 12px rendering for shared multiples (60px etc.)
  // and for old layouts that request a non-native size.
  return px <= 10 || (px % 10 === 0 && px % 12 !== 0) ? fonts().px10 : fonts().px12;
}

export function snapFontPx(id: string, sizePx: number): number {
  const n = nativeFace(id, sizePx).pixelSize;
  return Math.max(1, Math.round(sizePx / n)) * n;
}

export function faceForFont(id: string, sizePx: number): BitmapFont {
  const px = sizePx >= 4 ? Math.min(300, sizePx) : 12;
  const snapped = snapFontPx(id, px);
  const font = nativeFace(id, snapped);
  const k = snapped / font.pixelSize;
  return k === 1 ? font : scaleFont(font, k);
}
