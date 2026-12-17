import { test } from "node:test";
import assert from "node:assert/strict";
import { Hono } from "hono";
import { createApp } from "../src/app.js";
import { getDevice, openDb, rawSetting, registerDevice, setDeviceOwner } from "../src/db.js";
import { createUser } from "../src/data/users.js";
import { getSettings, saveSettings } from "../src/data/devices.js";
import { runAs } from "../src/scope.js";
import { gatewayApiRoutes } from "../src/gateway/api.js";
import { initGatewayDb, lastFrame, tagWithSize, upsertGateway, upsertTagDevice } from "../src/gateway/db.js";
import { PRESET_TEMPLATES } from "../src/gateway/presets.js";
import { resolveCanvas } from "../src/gateway/templateData.js";
import { renderCanvas, renderCanvasObj, renderCanvasPng } from "../src/gateway/canvas.js";
import { dither2bpp } from "../src/gateway/image.js";
import { buildImageCommands } from "../src/gateway/mqtt.js";
import { pushTagFrame } from "../src/gateway/push.js";
import { decodePng } from "../src/render/png.js";
import { unpack2bpp } from "../src/render/pack.js";
import { PANELS } from "../src/panels.js";
import { toNative } from "../src/render/orient.js";

const fixed = new Date(2026, 11, 17, 15, 42);
const preset = (id: string) => PRESET_TEMPLATES.find(p => p.id === id)!.canvas;

test("InkTag catalog: all 42 previews, orientations, 2bpp pixels and MQTT chunks agree", () => {
  assert.equal(new Set(PRESET_TEMPLATES.map(p => p.id)).size, 42);
  for (const [model, landscape, portrait] of [["ZKC21B", 9, 6], ["ZKC42B", 15, 12]] as const) {
    const entries = PRESET_TEMPLATES.filter(p => p.model === model);
    assert.equal(entries.filter(p => p.width > p.height).length, landscape);
    assert.equal(entries.filter(p => p.width < p.height).length, portrait);
    const panel = model === "ZKC21B" ? PANELS.tag213 : PANELS.bwry42;
    for (const p of entries) {
      assert.ok(p.canvas.items.every(it => it.x >= 0 && it.y >= 0 &&
        it.x + (it.w || 0) <= p.width && it.y + (it.h || 0) <= p.height), p.id);
      const c = resolveCanvas(p.canvas, fixed);
      const png = decodePng(renderCanvasPng(c));
      assert.deepEqual([png.width,png.height], [p.width,p.height], p.id);
      const data = renderCanvas(c);
      assert.equal(data.length, model === "ZKC21B" ? 7625 : 30000, p.id);
      const cv = renderCanvasObj(c);
      assert.ok(cv.px.includes(0) || cv.px.includes(3), p.id);
      const native = toNative(cv, p.width > p.height ? "landscape" : "portrait");
      assert.deepEqual(unpack2bpp(data, panel).px, native.px, p.id);
      const cmds = buildImageCommands("AB:12", data, "canvas");
      assert.ok(cmds.every(cmd => cmd.dev === "AB:12"));
      assert.equal(cmds[0].total, data.length);
      assert.equal(cmds.at(-1)?.cmd, "img_e");
      assert.deepEqual(Buffer.concat(cmds.slice(1,-1).map(cmd => Buffer.from(String(cmd.data),"base64"))), Buffer.from(data));
    }
  }
});

test("dynamic calendar, clock and weather fields refresh without mutating the design", () => {
  const clock = preset("clock-native-2.13");
  const json = JSON.stringify(clock);
  assert.match(JSON.stringify(resolveCanvas(clock, fixed)), /15:42/);
  assert.match(JSON.stringify(resolveCanvas(clock, fixed)), /冬月初九/);
  assert.equal(JSON.stringify(clock), json);
  const days = resolveCanvas(preset("calendar-native-4.2"), new Date(2024,1,29)).items.find(it => it.calendar)!;
  assert.equal(days.today,29);
  assert.ok(days.cells?.flat().includes("29"));
  assert.ok(!days.cells?.flat().includes("30"));
  const c = resolveCanvas(preset("weather-paper-4.2"), fixed, {
    place: { name: "上海", lat: 31, lon: 121, timezone: "Asia/Shanghai" }, fetchedAt: fixed.toISOString(),
    current: { code: 1, temp: -4, humidity: 60, feels: -7, isDay: true, windKmh: 15, windDir: 90 },
    hourly: [2,5,-8].map(temp => ({ time: "", temp, pop: 0, code: 0 })), daily: [],
  });
  assert.match(JSON.stringify(c), /上海/);
  assert.match(JSON.stringify(c), /-4℃/);
  assert.equal(c.items.find(it => it.trend)?.points?.length, 3);
});

test("250px rows share a byte: odd rows use the flat pixel offset", () => {
  const rgb = new Uint8Array(250 * 122 * 3);
  for (let i = 0; i < 250 * 122; i++) rgb.fill([0,255,170,85][i % 4], i * 3, i * 3 + 3);
  assert.ok(dither2bpp({ width: 250, height: 122, rgb }).every(b => b === 0x1b));
});

function setup() {
  const db = openDb(":memory:");
  const admin = createUser(db, "tester", "test-password");
  initGatewayDb(db);
  const tags = [{ name: "A", mac: "ab:12", w: 250, h: 122 }, { name: "B", mac: "bc:34", w: 400, h: 300 }];
  upsertGateway(db, "g1", "", tags);
  const [a,b] = tags.map(t => upsertTagDevice(db, "g1", t));
  const app = new Hono();
  app.use("*", (_, next) => runAs(admin.id, next));
  let online = true;
  gatewayApiRoutes(app, db, async () => online);
  const post = (dev: string, body: unknown, action = "canvas") => app.request("/api/gateways/g1/" + action + "?dev=" + dev,
    { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) });
  return { db, admin, a, b, post, offline: () => { online = false; } };
}

test("canvas sends are isolated per tag, reject bad targets and retain the last sent frame on failure", async () => {
  const { db, a, b, post, offline } = setup();
  const small = preset("todo-focus-2.13-portrait"), large = preset("photo-grid-4.2");
  assert.equal((await post("ab:12",large)).status,422);
  assert.equal((await post("missing",small)).status,404);
  assert.equal((await post("ab:12",small)).status,200);
  assert.equal((await post("bc:34",large)).status,200);
  assert.equal(rawSetting(db, "mode:freeform"), undefined);
  assert.equal(rawSetting(db, "d:" + a + ":mode:freeform"),JSON.stringify(small));
  assert.equal(rawSetting(db, "d:" + b + ":mode:freeform"),JSON.stringify(large));
  const frame = lastFrame(db,a)!;
  assert.equal(frame.portrait, 1);
  assert.deepEqual(frame.frame, renderCanvas(small));
  offline();
  assert.equal((await post("ab:12",preset("todo-today-2.13"))).status,503);
  assert.deepEqual(lastFrame(db,a),frame);
  assert.equal(rawSetting(db, "d:" + a + ":mode:freeform"),JSON.stringify(small));
  db.close();
});

test("old gateway manual size persists until a real screen profile arrives", async () => {
  const { db, post, a } = setup();
  const tag = { name: "IKT_1", mac: "ab:12" };
  upsertGateway(db, "g1", "", [tag]);
  assert.equal((await post(tag.mac,{ model: "ZKC42B" },"model")).status,200);
  assert.equal(tagWithSize(db,"g1",tag).w,400);
  assert.equal(getDevice(db,a)?.panel,"bwry42");
  assert.equal(tagWithSize(db,"g1",{...tag,w:250,h:122}).w,250);
  db.close();
});

test("one-shot pin and playlist advance only after a successful BLE publish", async () => {
  const { db, admin, a } = setup();
  await runAs(admin.id, async () => {
    const settings = () => getSettings(db,getDevice(db,a)!);
    saveSettings(db,a,{...settings(),pin:{ mode:"todo", once:true },playlist:[{mode:"messages"},{mode:"photo"}]});
    assert.equal(await pushTagFrame(db,a,async()=>false), false);
    assert.equal(settings().pin?.once,true);
    assert.equal(getDevice(db,a)?.last_mode,null);
    for (const mode of ["todo","messages","photo"]) {
      assert.ok(await pushTagFrame(db,a,async(g,dev) => g==="g1" && dev==="ab:12"));
      assert.equal(getDevice(db,a)?.last_mode,mode);
      assert.equal(settings().pin,undefined);
    }
  });
  db.close();
});

test("7.5 inch HTTP live mode: state polls preserve the request until authorized render", async () => {
  const db = openDb(":memory:");
  const app = createApp(db, { testUser:true, now:()=>fixed });
  const d = registerDevice(db,"EF:56");
  setDeviceOwner(db,d.mac,1);
  saveSettings(db,d.mac,{...getSettings(db,d),live:true});
  const headers = {"X-Device-Token": d.key};
  const state = async () => (await app.request("/api/device/EF:56/state",{headers})).json();
  const msg = await app.request("/admin/devices/EF:56/pin",{method:"POST",body:new URLSearchParams({act:"now",mode:"calendar",for:"once"})});
  assert.equal(msg.status,302);
  const url = "/api/render?mac=EF:56&w=800&h=480&colors=3&bpp=2";
  assert.equal((await app.request(url)).status,401);
  for(let i=0;i<2;i++)assert.deepEqual(await state(),{runtime_mode:"active",pending_refresh:true,pending_mode:""});
  const frame=await app.request(url,{headers});
  assert.equal(frame.status,200);
  assert.equal(frame.headers.get("X-Mode-Id"),"CALENDAR");
  assert.equal((await frame.arrayBuffer()).byteLength,96000);
  assert.deepEqual(await state(),{runtime_mode:"active",pending_refresh:false,pending_mode:""});
  db.close();
});

test("photo slots preserve the other half of a diagonal and clip circular and rounded corners", () => {
  const solid = (color: number) => "data:image/png;base64," + Buffer.from(renderCanvasPng({
    width: 250, height: 122, background: color, items: [],
  })).toString("base64");
  const fill = (name: string) => {
    const design = structuredClone(preset("photo-" + name + "-4.2"));
    const slots = design.items.filter(it => it.type === "image");
    slots.forEach((it,i) => { it.data = solid(i === 0 ? 0 : 3); it.dither = "quantize"; });
    return { cv: renderCanvasObj(design), slot: slots[0] };
  };
  const { cv, slot } = fill("diagonal");
  assert.equal(cv.get(slot.x + 5, slot.y + 5),0);
  assert.equal(cv.get(slot.x + slot.w! - 5, slot.y + slot.h! - 5),3);
  for (const name of ["rounded-grid","circles"]) {
    const { cv, slot } = fill(name);
    assert.equal(cv.get(slot.x,slot.y),1);
    assert.equal(cv.get(slot.x + Math.floor(slot.w! / 2),slot.y + Math.floor(slot.h! / 2)),0);
  }
});
