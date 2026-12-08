// 为 7.5" (800x480, UC8179) 生成预览图，存到 ../pic75/
// 用法: npx tsx scripts/render-75.ts
import { existsSync, mkdirSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { openDb } from "../src/db.js";
import { runAs } from "../src/scope.js";
import { setPlace } from "../src/data/weather.js";
import { setModeConfig } from "../src/data/modeConfig.js";
import { addMessage } from "../src/data/messages.js";
import { PANELS } from "../src/panels.js";
import { SCREENS, prepareScreen, renderScreen } from "../src/frames.js";
import { previewPng } from "../src/render/pack.js";
import { DEV_ONLY } from "../src/admin/common.js";

const out = join(import.meta.dirname, "..", "..", "pic75");
mkdirSync(out, { recursive: true });
const now = new Date(2026, 9, 9, 10, 15);
const at = (d: number, h: number, m = 0) => new Date(2026, 9, d, h, m);

const db = openDb(":memory:");
db.prepare("INSERT INTO user (id, name, pass, admin, created_at) VALUES (1, 'demo', '', 1, '2026-01-01T00:00:00Z')").run();
await runAs(1, async () => {
  setPlace(db, { name: "北京", lat: 39.9, lon: 116.4, timezone: "Asia/Shanghai" });
  addMessage(db, "爸爸", "周六去爬山，记得把运动鞋找出来。", at(8, 20, 5));
  addMessage(db, "妈妈", "晚上加班，冰箱里有饺子，热一下再吃。作业写完早点睡！", at(9, 8, 30));
  setModeConfig(db, "agenda", SCREENS.agenda.config!, { local: "2026-10-09 16:00-17:00 家长会 @学校\n2026-10-09 牙医复诊 @口腔医院\n2026-10-10 09:00 爬山 @香山\n2026-10-12 19:30 钢琴课\n每周一 07:50 升旗仪式" });

  const panel = PANELS.bwr75;
  for (const id of Object.keys(SCREENS).filter((k) => !DEV_ONLY.has(k))) {
    const ctx = await prepareScreen(db, id, now, { advance: "1" });
    const file = join(out, `${id}-75.png`);
    writeFileSync(file, previewPng(renderScreen(panel, { ...ctx, now, batteryV: 4.05 }, id), panel));
    console.log(`${id.padEnd(14)} ${SCREENS[id].name}`);
  }
});
