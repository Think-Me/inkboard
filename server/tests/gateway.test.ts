import { test } from "node:test";
import assert from "node:assert/strict";
import { Hono } from "hono";
import { createApp } from "../src/app.js";
import { getDevice, normalizeMac, openDb, rawSetting, registerDevice, setDeviceOwner, touchDevice } from "../src/db.js";
import { createUser } from "../src/data/users.js";
import { getSettings, saveSettings } from "../src/data/devices.js";
import { runAs, currentUser, currentDevice } from "../src/scope.js";
import { gatewayApiRoutes } from "../src/gateway/api.js";
import { initGatewayDb, lastFrame, tagMac, tagWithSize, upsertGateway, upsertTagDevice } from "../src/gateway/db.js";
import { PRESET_TEMPLATES } from "../src/gateway/presets.js";
import { resolveCanvas, galleryWeather } from "../src/gateway/templateData.js";
import { renderCanvas, renderCanvasObj, renderCanvasPng } from "../src/gateway/canvas.js";
import { dither2bpp } from "../src/gateway/image.js";
import { buildImageCommands } from "../src/gateway/mqtt.js";
import { tagScheduler, nextTagSend } from "../src/gateway/scheduler.js";
import { legacy213, sendTagImage } from "../src/gateway/wire.js";
import { faceForFont } from "../src/gateway/fonts.js";
import { calibration213 } from "../src/gateway/calibration.js";
import { pushCalibration213, pushTagFrame } from "../src/gateway/push.js";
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

test("one tag stays a single device when it moves between gateways", () => {
  const db = openDb(":memory:");
  createUser(db, "tester", "test-password");
  initGatewayDb(db);
  const tag = { name: "Movable", mac: "d2:6a:22:71:28:a4", w: 400, h: 300 };
  upsertGateway(db, "gw001", "", [tag]);
  upsertGateway(db, "gw002", "", [tag]);
  const at001 = upsertTagDevice(db, "gw001", tag);
  const at002 = upsertTagDevice(db, "gw002", tag);
  assert.equal(at001, at002);
  assert.equal(at002, tagMac(tag.mac));
  assert.equal(getDevice(db, at002)?.gateway_id, "gw002");
  assert.equal((db.prepare("SELECT COUNT(*) AS n FROM device").get() as { n: number }).n, 1);
  upsertTagDevice(db, "gw001", tag);
  assert.equal(getDevice(db, at002)?.gateway_id, "gw001");
  assert.equal((db.prepare("SELECT COUNT(*) AS n FROM device").get() as { n: number }).n, 1);
  db.close();
});

test("legacy per-gateway tag records collapse into one device on startup", () => {
  const db = openDb(":memory:");
  createUser(db, "tester", "test-password");
  const old1 = normalizeMac("tag:gw001:d2:6a:22:71:28:a4");
  const old2 = normalizeMac("tag:gw002:d2:6a:22:71:28:a4");
  db.exec("CREATE TABLE tag_frame (mac TEXT PRIMARY KEY REFERENCES device(mac) ON DELETE CASCADE, frame BLOB NOT NULL, portrait INTEGER NOT NULL DEFAULT 0)");
  for (const [mac, seen] of [[old1, "2026-12-18T10:00:00.000Z"], [old2, "2026-12-19T10:00:00.000Z"]] as const) {
    db.prepare("INSERT INTO device(mac, key, created_at, last_seen, gateway_id) VALUES (?, ?, ?, ?, ?)")
      .run(mac, "k-" + mac, seen, seen, mac.includes("GW001") ? "gw001" : "gw002");
  }
  db.prepare("INSERT INTO tag_frame(mac, frame, portrait) VALUES (?, ?, 0)").run(old2, new Uint8Array([1, 2, 3]));
  db.prepare("INSERT INTO setting(key, value) VALUES (?, ?)").run(`d:${old2}:mode:calendar`, "saved");

  initGatewayDb(db); // runs the one-time migration

  const canonical = tagMac("d2:6a:22:71:28:a4");
  assert.equal((db.prepare("SELECT COUNT(*) AS n FROM device").get() as { n: number }).n, 1);
  assert.ok(getDevice(db, canonical));
  assert.equal(getDevice(db, canonical)?.gateway_id, "gw002"); // most recently seen record wins
  assert.deepEqual(lastFrame(db, canonical)?.frame, new Uint8Array([1, 2, 3]));
  assert.equal(rawSetting(db, `d:${canonical}:mode:calendar`), "saved");
  assert.equal(rawSetting(db, `d:${old2}:mode:calendar`), undefined);
  db.close();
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

test("10 minute BLE schedule: both tags refresh, heartbeats and restarts do not advance delivery", async () => {
  const { db, a, b, admin, post } = setup();
  const start = new Date(2026, 11, 17, 12, 3, 0);
  const at = (seconds: number) => new Date(start.getTime()+seconds*1000);
  const frames = new Map<string,Uint8Array[]>();
  const send = async (gw: string, dev: string, data: Uint8Array) => {
    assert.equal(gw, "g1");
    assert.equal(currentUser(),admin.id);
    assert.equal(currentDevice(),dev==="ab:12"?a:b);
    frames.set(dev,[...frames.get(dev)??[],data]);
    return true;
  };
  for (const [mac,dev,size] of [[a,"ab:12","2.13"],[b,"bc:34","4.2"]]) {
    assert.equal((await post(dev,preset("clock-native-"+size))).status,200);
    const s = getSettings(db,getDevice(db,mac)!);
    saveSettings(db,mac,{...s,playlist:[{mode:"freeform"}],schedule:{...s.schedule,dayMinutes:10}});
    db.prepare("UPDATE device SET tag_sent_at=? WHERE mac=?").run(start.toISOString(),mac);
  }
  const tick=tagScheduler(db,send);
  const heartbeat = (sec:number) => {
    db.prepare("UPDATE gateway SET last_seen=?").run(at(sec).getTime()/1000);
    for(const mac of [a,b]) db.prepare("UPDATE device SET last_seen=? WHERE mac=?").run(at(sec).toISOString(),mac);
  };
  heartbeat(599);
  await tick(at(599));
  assert.equal(frames.size,0);
  await Promise.all([tick(at(600)),tick(at(600))]);
  assert.equal(frames.size,2);
  heartbeat(630);
  await tagScheduler(db,send)(at(630));
  assert.deepEqual([frames.get("ab:12")![0].length,frames.get("bc:34")![0].length],[7625,30000]);
  await tick(at(1200)); // stale gateway
  heartbeat(1200);
  await tagScheduler(db,async()=>false)(at(1200));
  for (const mac of [a,b]) assert.equal(getDevice(db,mac)!.tag_sent_at,at(600).toISOString());
  await tick(at(1201));
  for (const [dev,packets] of frames) {
    assert.equal(packets.length,2);
    assert.notDeepEqual(packets[0],packets[1]);
    const small = dev === "ab:12";
    const preview = renderCanvas(resolveCanvas(preset("clock-native-" + (small ? "2.13" : "4.2")), at(1201)));
    assert.deepEqual(lastFrame(db, small ? a : b)?.frame, preview);
    assert.deepEqual(packets[1], small ? legacy213(preview) : preview);
  }
  db.close();
});

test("disabled tag windows, 24-hour periods, and unconfigured tags do not get surprise pushes", () => {
  const base = {dayStartHour:7,dayEndHour:22,dayMinutes:10,nightMinutes:0};
  const stamp = (h:number,m:number) => new Date(2026,11,17,h,m);
  const d = {tag_sent_at:stamp(21,55).toISOString(),settings:"{}"};
  const morning = stamp(31,0);
  assert.deepEqual(nextTagSend(d,base,stamp(21,59)),morning);
  assert.deepEqual(nextTagSend(d,base,stamp(23,1)),morning);
  assert.deepEqual(nextTagSend(d,base,morning),morning);
  assert.equal(nextTagSend(d,{...base,dayMinutes:0},stamp(15,0)),undefined);
  assert.equal(nextTagSend({...d,settings:null},base,stamp(15,0)),undefined);
  assert.deepEqual(nextTagSend(d,{...base,nightMinutes:120},stamp(22,1)),stamp(23,55));
  assert.deepEqual(nextTagSend({...d,tag_sent_at:stamp(23,57).toISOString()},
    {...base,dayStartHour:0,dayEndHour:24},stamp(24,1)),stamp(24,7));
});

test("BLE overview and device page separate heartbeat, last publish and next send",async()=>{
  const {db,a}=setup();
  const app=createApp(db,{testUser:true,now:()=>fixed});
  const s=getSettings(db,getDevice(db,a)!);
  saveSettings(db,a,{...s,schedule:{...s.schedule,dayMinutes:10}});
  const earlier=new Date(fixed.getTime()-5*60_000);
  db.prepare("UPDATE device SET last_seen=?,tag_sent_at=? WHERE mac=?").run(fixed.toISOString(),earlier.toISOString(),a);
  for (const path of ["/","/devices/"+a]) {
    const html=await (await app.request(path)).text();
    assert.match(html,/上次下发 15:37/);
    assert.match(html,/最近心跳/);
    assert.match(html,/下次约 15:47/);
    assert.doesNotMatch(html,/上次刷新 刚刚/);
  }
  const res=await app.request("/admin/devices/"+a,{method:"POST",body:new URLSearchParams({
    mode:"freeform",dayStartHour:"7",dayEndHour:"22",dayMinutes:"10",nightMinutes:"0",tagPacking:"legacy"
  })});
  assert.equal(res.status,302);
  assert.equal(getSettings(db,getDevice(db,a)!).tagPacking,"legacy");
  db.close();
});

test("layout pickers mark unsupported modes per device without changing selected values", async () => {
  const { db, admin, a, b } = setup();
  const main = registerDevice(db, "EF:56");
  setDeviceOwner(db, main.mac, admin.id);
  touchDevice(db, main.mac, { panel: "bwr75", width: 800, height: 480, colors: 3 });
  const app = createApp(db, { testUser: true, now: () => fixed });
  saveSettings(db, a, { ...getSettings(db, getDevice(db, a)!), playlist: [{ mode: "timetable" }], pin: { mode: "poetry" } });
  const pickers = async (mac: string) => {
    const body = await (await app.request("/devices/" + mac)).text();
    return [...body.matchAll(/<select name="mode"[^>]*>([\s\S]*?)<\/select>/g)].map(m => m[1]);
  };
  const small = await pickers(a);
  assert.equal(small.length, 3); // temporary/immediate, saved playlist row, new row template
  assert.match(small[0], /value="poetry" selected>古诗词\(不支持\)/);
  assert.match(small[1], /value="timetable" selected>课程表\(不支持\)/);
  for (const options of small) {
    assert.match(options, /课程表\(不支持\)/);
    assert.doesNotMatch(options, /disabled/);
    const supported = [...options.matchAll(/<option value="(\w+)"[^>]*>([^<]*)<\/option>/g)]
      .filter(m => !m[2].endsWith("(不支持)")).map(m => m[1]).sort();
    assert.deepEqual(supported, ["calendar", "datecard", "freeform", "messages", "photo", "todo", "weather"]);
  }
  const large = await pickers(b);
  assert.ok(large.length >= 3);
  for (const options of large) assert.doesNotMatch(options, /\(不支持\)/);
  const board = await pickers(main.mac);
  assert.ok(board.length >= 3);
  for (const options of board) {
    assert.match(options, /自由排版\(不支持\)/);
    assert.match(options, />课程表<\/option>/);
  }
  const library = await (await app.request("/modes")).text();
  const card = library.split('id="timetable"')[1].split("</section>")[0];
  assert.equal(card.match(/A\(不支持\)/g)?.length, 2); // add and temporary display
  assert.doesNotMatch(card, /B\(不支持\)/);
  db.close();
});

test("ZKC21B defaults to B for new and previously automatic tags, retaining an explicit A", async () => {
  const { db, a, b } = setup();
  const app = createApp(db, { testUser: true, now: () => fixed });
  const page = async (mac: string) => (await app.request("/devices/" + mac)).text();
  assert.match(await page(a), /<option value="legacy" selected>B · 旧网关兼容/);
  assert.doesNotMatch(await page(b), /name="tagPacking"/);
  const s = getSettings(db, getDevice(db, a)!);
  saveSettings(db, a, { ...s, tagPacking: "auto" });
  assert.match(await page(a), /<option value="legacy" selected>B · 旧网关兼容/);
  saveSettings(db, a, { ...s, tagPacking: "standard" });
  assert.match(await page(a), /<option value="standard" selected>A · 标准排列/);
  db.close();
});

test("ZKC21B legacy decoder renders every pixel of weather and timetable; standard tags are unchanged",async()=>{
  const {db,a}=setup();
  const tag={name:"ZKC21B",mac:"ab:12",w:250,h:122};
  for(const name of ["weather-paper-2.13","schedule-week-2.13"]) {
    const c=resolveCanvas(preset(name),fixed,galleryWeather);
    const expected=renderCanvasObj(c),frame=renderCanvas(c);
    const corrected=legacy213(frame);
    let broken=0;
    for(let y=0;y<122;y++) for(let x=0;x<250;x++){
      const i=y*250+x;
      const oldRead=(bytes:Uint8Array)=>(bytes[i>>>2]>>>(6-2*(x&3)))&3;
      if(oldRead(frame)!==expected.px[i]) broken++;
      assert.equal(oldRead(corrected),expected.px[i]);
    }
    assert.ok(broken>100);
    for(const manual of [true,false]) for(const mode of [undefined,"auto","legacy","standard"] as const){
      const compat = mode !== "standard";
      upsertGateway(db,"g1","",[{...tag,manualSize:manual}]);
      saveSettings(db,a,{...getSettings(db,getDevice(db,a)!),tagPacking:mode});
      await sendTagImage(db,async(_g,_m,wire)=>{assert.deepEqual(wire,compat?corrected:frame);return true;},"g1",tag.mac,frame,"canvas");
    }
    assert.deepEqual(frame,renderCanvas(c));
  }
  const large=renderCanvas(preset("schedule-week-4.2"));
  assert.equal(legacy213(large),large);
  db.close();
});

test("ZKC21B timetable uses native 10px even for saved tables without a size", () => {
  assert.equal(faceForFont("fusion",10).pixelSize,10);
  assert.equal(faceForFont("fusion",12).pixelSize,12);
  assert.equal(faceForFont("wenquanyi",10).pixelSize,12);
  const c = preset("schedule-week-2.13");
  const table = c.items[0];
  assert.equal(table.size,10);
  const rendered = (size?: number) => renderCanvas({...c,items:[{...table,size}]});
  assert.deepEqual(rendered(),renderCanvas(c));
  assert.notDeepEqual(rendered(12),rendered(10));
  const large = preset("schedule-week-4.2");
  assert.deepEqual(renderCanvas(large),renderCanvas({...large,items:large.items.map(it =>
    it.type === "table" ? {...it,size:10} : it)}));
});

test("small weather fields fit at native 10px before discarding text", () => {
  const c = preset("weather-paper-2.13");
  const field = c.items.find(it => it.text === "{{wind}}")!;
  const draw = (size: number, w: number) => renderCanvas({...c,items:[{
    ...field,x:0,text:"东北风转西北风",size,w,
  }]});
  assert.deepEqual(draw(12,80),draw(10,120));
  assert.notDeepEqual(draw(12,120),draw(10,120));
});

test("calibration sends the two wire formats side by side without changing the playlist", async () => {
  const { db, a, b } = setup();
  const { preview, wire } = calibration213();
  const reference = unpack2bpp(preview,PANELS.tag213);
  const errors = [0,0];
  for (let y=0;y<122;y++) for (let x=0;x<250;x++) {
    const i = y*250+x;
    const standard = (wire[i>>>2] >>> (6-2*(i&3))) & 3;
    const legacy = (wire[i>>>2] >>> (6-2*(x&3))) & 3;
    assert.equal(x<125 ? standard : legacy,reference.px[i]);
    if ((x<125 ? legacy : standard) !== reference.px[i]) errors[Number(x>=125)]++;
  }
  assert.ok(errors.every(n => n>100));
  assert.equal(await pushCalibration213(db,getDevice(db,b)!,async()=>assert.fail()),false);
  const s = getSettings(db,getDevice(db,a)!);
  saveSettings(db,a,{...s,tagPacking:"legacy",pin:{ mode:"todo",once:true }});
  const d = getDevice(db,a)!;
  assert.equal(await pushCalibration213(db,d,async()=>false),false);
  assert.equal(lastFrame(db,a),undefined);
  assert.ok(await pushCalibration213(db,d,async(g,mac,bytes)=>{
    assert.equal(g,"g1");
    assert.equal(mac,"ab:12");
    assert.deepEqual(bytes,wire);
    return true;
  }));
  assert.deepEqual(lastFrame(db,a)?.frame,preview);
  assert.equal(getDevice(db,a)?.settings,d.settings);
  db.close();
});
