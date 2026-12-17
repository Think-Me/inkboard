// The 250px row stride alone cannot tell us how a third-party gateway
// decodes odd rows. Send both encodings together, independent of tagPacking.
import { Canvas } from "../render/canvas.js";
import { pack2bpp } from "../render/pack.js";
import { Ink, PANELS } from "../panels.js";
import { faceForFont } from "./fonts.js";
import { legacy213 } from "./wire.js";

export function calibration213() {
  const panel = PANELS.tag213;
  const cv = new Canvas(panel.width, panel.height);
  const small = faceForFont("fusion", 10), normal = faceForFont("fusion", 12);
  for (const offset of [0, 124]) {
    const left = offset + 6, right = offset + 120;
    cv.frame(left, 5, right, 104, Ink.Black);
    cv.rect(left + 1, 6, right - 1, 26, Ink.Red);
    cv.textCentered(normal, offset ? "B 兼容" : "A 标准", left, right, 8, Ink.White);
    cv.textCentered(small, "10px 语文 数学", left, right, 30, Ink.Black);
    cv.textCentered(normal, "12px 晴 22℃", left, right, 49, Ink.Black);
    cv.rect(left, 70, right, 71, Ink.Black);
    for (let i = 0; i < 3; i++) {
      const x = left + i * 38;
      cv.rect(x, 70, x + 1, 104, Ink.Black);
      cv.textCentered(small, ["周一", "周二", "周三"][i], x, x + 38, 80, Ink.Black);
    }
  }
  const preview = pack2bpp(cv, panel);
  const wire = legacy213(preview);
  // Restore the left half from the standard image. The split lies in
  // whitespace, including the byte that straddles the middle of a row.
  for (let i = 0; i < wire.length; i++) {
    if ((i * 4) % panel.width < panel.width / 2) wire[i] = preview[i];
  }
  return { preview, wire };
}
