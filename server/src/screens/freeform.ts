// 自由排版: the canvas the user designed in the 自由排版 menu, stored per device as
// `mode:freeform` (the canvas JSON). Rendered with the gateway canvas engine (13 widgets).
import { Canvas } from "../render/canvas.js";
import { type Panel, Ink } from "../panels.js";
import { renderCanvasObj } from "../gateway/canvas.js";
import { type Canvas as CanvasDef } from "../gateway/types.js";
import { refFonts, print, width } from "../render/reftext.js";
import { getSetting } from "../db.js";
import type { Screen } from "./screen.js";
import type { ScreenContext } from "./testPattern.js";

function renderFreeform(panel: Panel, ctx: ScreenContext): Canvas {
  const c = ctx.data as CanvasDef | undefined;
  if (!c || !(c.items?.length)) {
    const cv = new Canvas(panel.width, panel.height, Ink.White);
    const { wqy12 } = refFonts();
    const msg = "在「自由排版」里设计";
    const f = panel.width < 400 ? refFonts().wqy9 : wqy12;
    print(cv, f, msg, Math.round((panel.width - width(f, msg)) / 2), Math.round(panel.height / 2) - 6, Ink.Black);
    return cv;
  }
  // draw at the device's own size, whatever size it was designed at
  return renderCanvasObj({ ...c, width: panel.width, height: panel.height }, panel);
}

export const freeformMode: Screen = {
  name: "自由排版",
  description: "自由拖拽控件排版（在「自由排版」菜单里设计）。",
  render: renderFreeform,
  portrait: true,
  prepare: async (db) => {
    const v = getSetting(db, "mode:freeform", "");
    try { return { data: v ? JSON.parse(v) as CanvasDef : undefined }; }
    catch { return { data: undefined }; }
  },
};
