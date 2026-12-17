// Built-in canvas presets ported from InkTag's /create templates (solar2ain.github.io/ink-tag).
// The upstream gallery generates 411 entries = 12 base templates x 13 panel sizes; the two
// sizes relevant here are zkc21b (250x122) and zkc42b (400x300). Photo templates only exist
// at >=400x300 upstream, so they are 4.2" only. Each preset is an ordinary designer canvas
// (see types.ts), so it can be edited, previewed and pushed by the existing pipeline.
import { type Canvas, type CanvasItem } from "./types.js";

export type PresetSize = "2.13" | "4.2";

export interface Preset {
  id: string;
  name: string;
  size: PresetSize;
  width: number;
  height: number;
  canvas: Canvas;
}

const SZ = { "2.13": { w: 250, h: 122 }, "4.2": { w: 400, h: 300 } } as const;

const text = (x: number, y: number, t: string, size: number, color = 0, extra: Partial<CanvasItem> = {}): CanvasItem =>
  ({ type: "text", x, y, text: t, size, color, font: "fusion", ...extra });
const rect = (x: number, y: number, w: number, h: number, color = 0): CanvasItem =>
  ({ type: "rect", x, y, w, h, color });
const divider = (x: number, y: number, w: number): CanvasItem => ({ type: "divider", x, y, w, color: 0 });
const qr = (x: number, y: number, side: number, data: string): CanvasItem =>
  ({ type: "qrcode", x, y, w: side, h: side, data });
const todo = (x: number, y: number, w: number, rows: string[], size = 12): CanvasItem =>
  ({ type: "todo", x, y, w, size, color: 0, font: "fusion", cells: rows.map((r) => [r]), checks: rows.map(() => false) });
const table = (x: number, y: number, w: number, h: number, cells: string[][]): CanvasItem =>
  ({ type: "table", x, y, w, h, cells, color: 0, font: "fusion" });
const image = (x: number, y: number, w: number, h: number): CanvasItem =>
  ({ type: "image", x, y, w, h, dither: "hybrid" });

type Builder = (w: number, h: number, s: PresetSize) => CanvasItem[];

/** 12 base templates; photo kinds are 4.2" only (upstream skips them below 400x300). */
const BASE: { id: string; name: string; photo?: boolean; build: Builder }[] = [
  { id: "weather-date-card", name: "日期牌", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, 8, "18", big(0.3), 3, { bold: true }),
      text(w - 130, 16, "星期日", big(0.09)),
      text(w - 130, 40, "农历九月初九", big(0.06)),
      rect(12, big(0.42), w - 24, 2, 0),
      text(12, big(0.46), "宜昌 · 晴 22℃", big(0.07)),
      text(12, big(0.6), "今天 18℃ / 26℃", big(0.06)),
    ];
  } },
  { id: "weather-paper", name: "报纸天气站", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, 6, "天气", big(0.07), 3, { bold: true }),
      text(12, big(0.16), "22°", big(0.26), 0, { bold: true }),
      text(w - 150, big(0.22), "湿度 68%", big(0.07)),
      rect(12, big(0.5), w - 24, 2, 0),
      text(12, big(0.54), "24小时气温", big(0.06)),
      rect(12, big(0.64), w - 24, big(0.16), 2),
      text(12, big(0.84), "18℃    20℃    24℃    22℃", big(0.05)),
    ];
  } },
  { id: "calendar-native", name: "日历", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, 6, "2026 / 09", big(0.09), 3, { bold: true }),
      text(w - 70, 6, "25", big(0.14), 0, { bold: true }),
      text(12, big(0.18), "一  二  三  四  五  六  日", big(0.05)),
      table(12, big(0.24), w - 24, big(0.66), [
        ["1", "2", "3", "4", "5", "6", "7"],
        ["8", "9", "10", "11", "12", "13", "14"],
        ["15", "16", "17", "18", "19", "20", "21"],
        ["22", "23", "24", "25", "26", "27", "28"],
      ]),
    ];
  } },
  { id: "clock-native", name: "时钟", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, big(0.12), "14:28", big(0.3), 0, { bold: true, font: "zpix" }),
      text(12, big(0.56), "9月25日 星期五", big(0.08)),
      text(12, big(0.74), "24℃ 晴", big(0.07), 3),
    ];
  } },
  { id: "schedule-week", name: "一周课表", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, 6, "课程表", big(0.1), 3, { bold: true }),
      text(w - 96, 10, "三年二班", big(0.06)),
      table(12, big(0.16), w - 24, big(0.76), [
        ["时间", "周一", "周二", "周三"],
        ["08:00", "数学", "英语", "语文"],
        ["10:00", "物理", "化学", "数学"],
        ["14:00", "体育", "历史", "美术"],
      ]),
    ];
  } },
  { id: "todo-today", name: "今日待办", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, 6, "今日待办", big(0.11), 3, { bold: true }),
      divider(12, big(0.18), w - 24),
      todo(14, big(0.22), w - 28, ["固件测试", "项目评审", "回复邮件"], big(0.07)),
    ];
  } },
  { id: "todo-focus", name: "专注清单", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, 6, "今日专注", big(0.13), 0, { bold: true }),
      divider(12, big(0.27), w - 24),
      todo(14, big(0.32), w - 28, ["完成设计器", "测试墨水屏", "部署上线"], big(0.07)),
      text(12, h - big(0.14), "随手记：把重要的事放前面", big(0.05), 3),
    ];
  } },
  { id: "business-minimal", name: "极简名片", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    const side = big(0.42);
    return [
      text(12, 10, "LIN MO", big(0.16), 3, { bold: true }),
      text(12, big(0.22), "林 默", big(0.11), 3, { bold: true }),
      text(12, big(0.4), "产品设计 / PRODUCT DESIGN", big(0.055)),
      divider(12, big(0.56), big(1.15)),
      text(12, big(0.63), "inktag.dev", big(0.065), 3),
      text(12, big(0.78), "hello@inktag.dev", big(0.055)),
      qr(w - side - 12, big(0.26), side, "https://inktag.dev"),
    ];
  } },
  { id: "wifi-guest", name: "访客 Wi-Fi", build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    const side = big(0.46);
    return [
      text(12, 8, "GUEST WIFI", big(0.12), 3, { bold: true }),
      text(12, big(0.28), "INKTAG-STUDIO", big(0.09), 0, { bold: true }),
      text(12, big(0.48), "密码：welcome2026", big(0.06)),
      text(12, big(0.66), "扫码连接", big(0.07), 3),
      qr(w - side - 12, big(0.24), side, "WIFI:T:WPA;S:INKTAG-STUDIO;P:welcome2026;;"),
    ];
  } },
  { id: "photo-caption", name: "图片与题注", photo: true, build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    return [
      text(12, 6, "PHOTO", big(0.08), 3, { bold: true }),
      image(12, big(0.16), w - 24, big(0.62)),
      text(12, h - big(0.2), "A quiet afternoon", big(0.07)),
      text(w - 90, h - big(0.12), "2026.09", big(0.05), 3),
    ];
  } },
  { id: "photo-diptych", name: "双图故事", photo: true, build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    const iw = Math.round((w - 36) / 2);
    return [
      text(12, 6, "两段时光", big(0.08), 3, { bold: true }),
      image(12, big(0.18), iw, big(0.6)),
      image(24 + iw, big(0.18), iw, big(0.6)),
      text(12, h - big(0.16), "图片 1", big(0.055)),
      text(24 + iw, h - big(0.16), "图片 2", big(0.055)),
    ];
  } },
  { id: "photo-grid", name: "四格相册", photo: true, build: (w, h) => {
    const big = (s: number) => Math.round(Math.min(w, h) * s);
    const iw = Math.round((w - 36) / 2), ih = Math.round((h - big(0.3)) / 2);
    return [
      text(12, 6, "生活切片 · 四格相册", big(0.08), 3, { bold: true }),
      image(12, big(0.16), iw, ih),
      image(24 + iw, big(0.16), iw, ih),
      image(12, big(0.2) + ih, iw, ih),
      image(24 + iw, big(0.2) + ih, iw, ih),
    ];
  } },
];

function build(): Preset[] {
  const out: Preset[] = [];
  for (const b of BASE) {
    for (const size of ["2.13", "4.2"] as PresetSize[]) {
      if (b.photo && size === "2.13") continue; // photo templates are 4.2" only
      const { w, h } = SZ[size];
      out.push({
        id: `${b.id}-${size}`,
        name: b.name,
        size,
        width: w,
        height: h,
        canvas: { background: 1, width: w, height: h, items: b.build(w, h, size) },
      });
    }
  }
  return out;
}

export const PRESET_TEMPLATES: Preset[] = build();
