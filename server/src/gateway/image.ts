// Image decoding and dithering for the gateway canvas, ported from image.go / canvas.go.
// Two dithers: the uploaded-image path (Floyd–Steinberg to the 4 grey levels) and the
// canvas image item (hybrid / bayer / quantize / none). Inks: 0=black 1=white 2=yellow 3=red.
import { decodePng, type RgbImage } from "../render/png.js";
import { Canvas } from "../render/canvas.js";
import { Ink } from "../panels.js";
import jpeg from "jpeg-js";

/** Decodes a base64 (optionally data:-prefixed) PNG or JPEG into an RGB image. */
export function decodeImageData(data: string): RgbImage | undefined {
  let s = data;
  if (s.startsWith("data:")) {
    const i = s.indexOf(",");
    if (i < 0) return undefined;
    s = s.slice(i + 1);
  }
  const raw = Buffer.from(s, "base64");
  if (raw.length >= 8 && raw.readUInt32BE(0) === 0x89504e47) return decodePng(new Uint8Array(raw));
  if (raw.length >= 2 && raw[0] === 0xff && raw[1] === 0xd8) {
    const j = jpeg.decode(raw, { useTArray: true, formatAsRGBA: true }) as { width: number; height: number; data: Uint8Array };
    const rgb = new Uint8Array(j.width * j.height * 3);
    for (let i = 0; i < j.width * j.height; i++) {
      rgb[i * 3] = j.data[i * 4];
      rgb[i * 3 + 1] = j.data[i * 4 + 1];
      rgb[i * 3 + 2] = j.data[i * 4 + 2];
    }
    return { width: j.width, height: j.height, rgb };
  }
  return undefined;
}

/** Nearest-neighbour resize to w x h. */
export function resizeNearest(src: RgbImage, w: number, h: number): RgbImage {
  const rgb = new Uint8Array(w * h * 3);
  if (src.width === 0 || src.height === 0) return { width: w, height: h, rgb };
  for (let y = 0; y < h; y++) {
    const sy = Math.floor(y * src.height / h);
    for (let x = 0; x < w; x++) {
      const sx = Math.floor(x * src.width / w);
      const o = (y * w + x) * 3, so = (sy * src.width + sx) * 3;
      rgb[o] = src.rgb[so]; rgb[o + 1] = src.rgb[so + 1]; rgb[o + 2] = src.rgb[so + 2];
    }
  }
  return { width: w, height: h, rgb };
}

/** Floyd–Steinberg to the 4 grey levels, packed 2bpp (4 px/byte, MSB first), as image.go. */
export function dither2bpp(img: RgbImage): Uint8Array {
  const w = img.width, h = img.height;
  const gray = new Float64Array(w * h);
  for (let i = 0; i < w * h; i++) {
    gray[i] = 0.299 * img.rgb[i * 3] + 0.587 * img.rgb[i * 3 + 1] + 0.114 * img.rgb[i * 3 + 2];
  }
  const levels = [0, 85, 170, 255];
  const colors = [0, 3, 2, 1]; // black / red / yellow / white (hardware 2bpp codes)
  const out = new Uint8Array((w * h + 3) / 4);
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const idx = y * w + x;
      const old = gray[idx];
      let li = 0;
      for (let i = 1; i < 4; i++) if (Math.abs(levels[i] - old) < Math.abs(levels[li] - old)) li = i;
      const val = colors[li];
      out[idx >> 2] |= val << (6 - (idx & 3) * 2);
      const err = old - levels[li];
      if (x + 1 < w) gray[idx + 1] += err * 7 / 16;
      if (y + 1 < h) {
        if (x > 0) gray[idx + w - 1] += err * 3 / 16;
        gray[idx + w] += err * 5 / 16;
        if (x + 1 < w) gray[idx + w + 1] += err * 1 / 16;
      }
    }
  }
  return out;
}

/** Uploaded-image path: decode → nearest resize → Floyd–Steinberg → packed 2bpp. */
export function processImage(buf: Uint8Array, w: number, h: number): Uint8Array | undefined {
  const src = decodeImageData(Buffer.from(buf).toString("base64"));
  if (!src) return undefined;
  return dither2bpp(resizeNearest(src, w, h));
}

const PAL = [[0, 0, 0], [255, 255, 255], [255, 255, 0], [255, 0, 0]]; // black/white/yellow/red

function nearestInk(r: number, g: number, b: number): Ink {
  let best = 0, bd = Infinity;
  for (let i = 0; i < 4; i++) {
    const dr = r - PAL[i][0], dg = g - PAL[i][1], db = b - PAL[i][2];
    const d = dr * dr + dg * dg + db * db;
    if (d < bd) { bd = d; best = i; }
  }
  return best as Ink;
}

/** Draws an image item (already given w x h) dithered onto the canvas, as canvas.go. */
export function ditherImageToCanvas(c: Canvas, src: RgbImage, x0: number, y0: number, w: number, h: number, algo: string, bg: Ink, fit?: string): void {
  const sw = src.width, sh = src.height;
  if (sw === 0 || sh === 0) return;
  const scale = fit === "cover" ? Math.max(w / sw, h / sh) : Math.min(w / sw, h / sh);
  const crop = fit === "cover" || fit === "contain";
  const sample = (x: number, y: number): [number, number, number] => {
    const sx = Math.min(sw - 1, Math.max(0, Math.floor(crop ? (x + .5 - w/2) / scale + sw/2 : x * sw / w)));
    const sy = Math.min(sh - 1, Math.max(0, Math.floor(crop ? (y + .5 - h/2) / scale + sh/2 : y * sh / h)));
    const o = (sy * sw + sx) * 3;
    return [src.rgb[o], src.rgb[o + 1], src.rgb[o + 2]];
  };
  const grayOf = (r: number, g: number, b: number) => 0.299 * r + 0.587 * g + 0.114 * b;
  // grey-level mapping (black < red < yellow < white, by luminance) — the Go switch.
  const level = (v: number): Ink => (v < 64 ? Ink.Black : v < 128 ? Ink.Red : v < 192 ? Ink.Yellow : Ink.White);
  c.rect(x0, y0, x0 + w, y0 + h, bg);
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      if (fit === "contain" && (Math.abs(x + .5 - w/2) > sw*scale/2 || Math.abs(y + .5 - h/2) > sh*scale/2)) continue;
      const [r, g, b] = sample(x, y);
      let ink: Ink;
      if (algo === "hybrid") {
        const sat = Math.max(r, g, b) - Math.min(r, g, b);
        ink = sat > 40 ? nearestInk(r, g, b) : level(grayOf(r, g, b));
      } else if (algo === "quantize") {
        ink = nearestInk(r, g, b);
      } else {
        // "bayer" and "none" both fall through to the same 4-level mapping in the Go code.
        ink = level(grayOf(r, g, b));
      }
      c.set(x0 + x, y0 + y, ink);
    }
  }
}
