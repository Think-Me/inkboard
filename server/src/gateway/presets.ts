// InkTag WebUI catalog (solar2ain/ink-tag, 0eee0a6). These are InkBoard
// canvas layouts, in logical pixels. Never resize a saved document on load.
import type { Canvas, CanvasItem } from "./types.js";

export type PresetSize = "2.13" | "4.2";
export interface Preset {
  id: string;
  name: string;
  size: PresetSize;
  model: "ZKC21B" | "ZKC42B";
  width: number;
  height: number;
  canvas: Canvas;
}

const names = {
  "schedule-week": "一周课表", "todo-today": "今日待办", "todo-focus": "专注清单",
  "business-minimal": "极简名片", "wifi-guest": "访客 Wi-Fi",
  "photo-caption": "图片与题注", "photo-diptych": "双图故事", "photo-grid": "四格相册",
  "photo-diagonal": "斜切双拼", "photo-rounded-grid": "圆角四拼", "photo-circles": "圆形双拼",
  "calendar-native": "预置日历", "clock-native": "预置时钟",
  "weather-paper": "报纸天气站", "weather-date-card": "日期牌",
};
type Kind = keyof typeof names;

function layout(kind: Kind, w: number, h: number): CanvasItem[] {
  const small = Math.max(w, h) === 250, portrait = w < h;
  const m = small ? 5 : 14, inner = w - 2 * m, bottom = h - (small ? 18 : 20);
  const items: CanvasItem[] = [];
  const text = (x: number, y: number, width: number, value: string, size = 12, color = 0, align = "left") =>
    items.push({ type: "text", x, y, w: width, size, text: value, color, align, font: "fusion" });
  const center = (y: number, value: string, size = 12, color = 0) => text(m, y, inner, value, size, color, "center");
  const line = (y: number, x = m, width = inner) => items.push({ type: "divider", x, y, w: width, color: 0 });
  const heading = (value: string) => { text(m, m, inner, value, small ? 12 : 24, 3); line(small ? 23 : 48); };
  const photo = (x: number, y: number, width: number, height: number, shape?: CanvasItem["shape"]) =>
    items.push({ type: "image", x, y, w: width, h: height, fit: "cover", shape, dither: "hybrid", color: 1 });

  if (kind === "schedule-week") {
    if (!small) heading("一周课表");
    const y = small ? m : 58;
    const rows = [
      ["节", "周一", "周二", "周三", "周四", "周五"],
      ["1", "语文", "数学", "英语", "数学", "语文"], ["2", "数学", "语文", "数学", "语文", "英语"],
      ["3", "英语", "体育", "美术", "英语", "科学"], ["4", "科学", "音乐", "语文", "体育", "数学"],
      ["5", "体育", "英语", "科学", "音乐", "班会"], ["6", "阅读", "自习", "体育", "阅读", "美术"],
    ];
    items.push({ type: "table", x: m, y, w: inner, h: bottom - y, cells: rows, header: true,
      ...(small ? { font: "fusion", size: 10 } : {}) });
  } else if (kind.startsWith("todo-")) {
    const focus = kind === "todo-focus", compact = small && !focus;
    if (!compact) heading(focus ? "今日专注" : "今日待办");
    if (!small && !focus) text(w - 150, 22, 135, "{{shortDate}}  {{weekday}}", 12, 0, "right");
    const y = compact ? m : small ? 28 : 60;
    const rows = focus ? ["完成要事", "阅读片刻", "散步放松"] : ["整理今日计划", "确认会议时间", "完成项目文档", "下班前回复邮件", "晚饭后散步"];
    const width = focus && !portrait ? Math.floor(inner * .56) : inner;
    const height = focus && portrait ? Math.floor((bottom - y) * .54) : bottom - y;
    items.push({ type: "todo", x: m, y, w: width, h: height, size: small ? 12 : 24,
      cells: rows.map(r => [r]), checks: rows.map((_, i) => !focus && i === 0) });
    if (focus) {
      const x = portrait ? m : m + width + 4, top = portrait ? y + height + 6 : y;
      text(x, top, w - m - x, "随手记", small ? 12 : 24, 3);
      const gap = small ? 22 : 40;
      for (let yy = top + gap; yy < bottom; yy += gap) line(yy, x, w - m - x);
    }
  } else if (kind === "business-minimal" || kind === "wifi-guest") {
    const wifi = kind === "wifi-guest";
    const side = small ? (portrait ? 98 : 96) : 172;
    const x = portrait ? Math.floor((w - side) / 2) : w - m - side;
    const y = portrait ? bottom - side : Math.floor((bottom - side) / 2);
    const width = portrait ? inner : x - m - 4;
    const lines = wifi ? ["访客 Wi-Fi", "INKTAG-STUDIO", "扫码连接"] : ["LIN MO  林默", "产品设计", "inktag.dev", "hello@inktag.dev"];
    const gap = Math.floor((portrait ? y - m : bottom - m) / lines.length);
    lines.forEach((s, i) => text(m, m + i * gap + Math.max(0, Math.floor((gap - (small ? 12 : 24)) / 2)), width, s,
      !small && (i === 0 || wifi) ? 24 : 12, i === 0 || i === 2 ? 3 : 0, portrait ? "center" : "left"));
    items.push({ type: "qrcode", x, y, w: side, h: side, data: wifi ? "WIFI:T:WPA;S:INKTAG-STUDIO;P:inktag1234;;" : "https://inktag.dev" });
  } else if (kind.startsWith("photo-")) {
    if (kind === "photo-caption") {
      photo(m, m, inner, bottom - 54 - m);
      text(m, bottom - 47, inner, "A QUIET AFTERNOON", 24);
      text(m, bottom - 15, inner, "2026.09  /  SHANGHAI", 12, 3);
    } else {
      const grid = kind.includes("grid"), diagonal = kind === "photo-diagonal";
      heading(grid ? "生活切片" : "两段时光");
      const top = 58, avail = bottom - top;
      if (grid) {
        const a = Math.floor((inner - 8) / 2), b = Math.floor((avail - 8) / 2);
        for (let i = 0; i < 4; i++) photo(m + (i % 2) * (a + 8), top + (i >> 1) * (b + 8), a, b, kind.includes("rounded") ? "rounded" : undefined);
      } else if (diagonal) {
        photo(m, top, inner, avail, "diagonal-left");
        photo(m, top, inner, avail, "diagonal-right");
      } else {
        const a = portrait ? inner : Math.floor((inner - 8) / 2), b = (portrait ? Math.floor((avail - 8) / 2) : avail) - 20;
        for (let i = 0; i < 2; i++) {
          const x = m + (portrait ? 0 : i * (a + 8)), y = top + (portrait ? i * (b + 28) : 0);
          const side = Math.min(a, b);
          if (kind === "photo-circles") photo(x + Math.floor((a - side) / 2), y + Math.floor((b - side) / 2), side, side, "ellipse");
          else photo(x, y, a, b);
          text(x, y + b + 4, a, i ? "02 / EVENING" : "01 / MORNING", 12, 0, "center");
        }
      }
    }
  } else if (kind === "calendar-native") {
    const y = small ? 20 : 54;
    center(m, "{{month}}   {{lunar}}", small ? 12 : 24, 3);
    items.push({ type: "table", x: m, y, w: inner, h: h - y - 3, calendar: true, header: true });
  } else if (kind === "clock-native") {
    center(m, "{{date}}   {{weekday}}", small ? 12 : 24);
    center(small ? 19 : 74, "{{time}}", small ? 60 : 108, 3);
    line(small ? 88 : 215);
    center(small ? 98 : 232, "{{lunar}}", small ? 12 : 24);
  } else if (kind === "weather-date-card") {
    const stack = portrait, width = stack ? inner : Math.floor(inner * .43);
    text(m, m, width, "{{month}}", small ? 12 : 24, 0, "center");
    text(m, small ? 23 : 55, width, "{{day}}", small ? 48 : 108, 3, "center");
    text(m, small ? 80 : 185, width, "{{weekday}}", small ? 12 : 24, 0, "center");
    const x = stack ? m : m + width, a = stack ? inner : inner - width;
    const top = stack ? (small ? 115 : 230) : (small ? 7 : 42);
    const gap = small ? 24 : 39;
    ["{{lunar}}", "{{city}}  {{sky}}", "{{temp}}", "{{range}}"].forEach((v,i) =>
      text(x, top + i * gap, a, v, i === 2 ? (small ? 24 : 36) : small ? 12 : 24, i === 2 ? 3 : 0, "center"));
  } else {
    const icon = (x: number, y: number, side: number) => items.push({ type: "weatherIcon", x, y, w: side, h: side });
    if (small) {
      text(m, m, portrait ? inner : 95, "{{date}}", 12, 3);
      text(m, 22, inner, "{{weekday}}");
      text(m, 22, inner, "{{lunar}}", 12, 3, "right");
      line(40);
      if (portrait) {
        center(48, "{{temp}}", 36);
        icon(39, 91, 44);
        center(144, "{{city}}", 12, 3);
        center(164, "{{sky}}");
        center(188, "湿度 {{humidity}}");
        center(210, "{{wind}}");
      } else {
        text(105, m, 140, "{{city}}", 12, 3, "right");
        text(m, 50, 106, "{{temp}}", 36);
        icon(113, 49, 48);
        text(165, 48, 80, "{{sky}}", 12, 3);
        text(165, 68, 80, "湿度 {{humidity}}");
        text(165, 88, 80, "{{wind}}");
      }
    } else {
      text(m, m, inner, "{{city}}", 12, 3);
      text(m, m, inner, "{{date}}  {{weekday}}  {{lunar}}", 12, 0, "right");
      line(36);
      icon(m, 46, 64);
      text(91, 42, portrait ? 190 : 152, "{{temp}}", 48);
      text(91, 103, 150, "{{sky}}", 12, 3);
      if (!portrait) text(255, 55, 130, "{{forecast}}");
      text(m, 130, 90, "{{feels}}");
      center(130, "湿度 {{humidity}}");
      text(m, 130, inner, "{{wind}}", 12, 0, "right");
      line(152);
      text(m, 162, 110, "24小时气温", 12, 3);
      text(m, 162, inner, "{{range}}", 12, 0, "right");
      items.push({ type: "stroke", trend: true, x: m, y: 185, w: inner, h: portrait ? 115 : 91, thickness: 2, color: 0 });
      if (portrait) { line(316); text(m, 326, inner, "{{forecast}}", 12, 0, "center"); }
    }
  }
  return items;
}

export const PRESET_TEMPLATES: Preset[] = [];
for (const size of ["2.13", "4.2"] as const) {
  const small = size === "2.13";
  for (const kind of Object.keys(names) as Kind[]) {
    if (small && kind.startsWith("photo-")) continue;
    for (const portrait of [false, true]) {
      if (portrait && (kind.endsWith("-native") || kind === "schedule-week")) continue;
      const width = portrait ? (small ? 122 : 300) : (small ? 250 : 400);
      const height = portrait ? (small ? 250 : 400) : (small ? 122 : 300);
      PRESET_TEMPLATES.push({
        id: kind + "-" + size + (portrait ? "-portrait" : ""), name: names[kind], size,
        model: small ? "ZKC21B" : "ZKC42B", width, height,
        canvas: { width, height, background: 1, items: layout(kind, width, height) },
      });
    }
  }
}
