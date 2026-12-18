import { test } from "node:test";
import assert from "node:assert/strict";
import { createDecipheriv, createHmac } from "node:crypto";
import { createApp } from "../src/app.js";
import { getDevice, openDb, registerDevice, setDeviceOwner, unbindDevice } from "../src/db.js";
import { createUser } from "../src/data/users.js";
import { getSettings, saveSettings } from "../src/data/devices.js";
import { lastFrame } from "../src/gateway/db.js";
import { requestDisplay } from "../src/gateway/push.js";
import { panelGateway, panelPresence, tickPanels, type PanelSend } from "../src/gateway/panel75.js";
import { nextTagSend } from "../src/gateway/scheduler.js";

const hmac = (key: string | Buffer, text: string) => createHmac("sha256",key).update(text).digest();
const gw = "test75", boot = "0123456789abcdef01234567";

function setup() {
  const db = openDb(":memory:");
  const user = createUser(db,"owner","test-password");
  const app = createApp(db, { testUser: true });
  const { mac, key } = registerDevice(db, "AA:00:00:75:00:01");
  setDeviceOwner(db,mac,user.id);
  const device = () => getDevice(db,mac)!;
  const s = getSettings(db,device());
  saveSettings(db,mac,{ ...s, playlist: [{ mode:"datecard" },{ mode:"calendar" }],
    schedule: { dayStartHour:0, dayEndHour:24, dayMinutes:10, nightMinutes:0 } });
  const id = hmac(key,"inkboard/75/id").toString("hex").slice(0,24);
  const session = hmac(key,"inkboard/75/v1|" + gw + "|" + boot);
  const presence = (seq: number, req = 1) => {
    const data = [id,boot,seq,req,3870,-54].join(".");
    return data + "." + hmac(session,data).toString("hex");
  };
  const tick = (send: PanelSend, now: number) =>
    tickPanels(db,send,(d,t) => nextTagSend(d,getSettings(db,d).schedule,t),new Date(now));
  return { db, mac, key, app, device, session, presence, tick };
}

test("7.5 MQTT: authenticated presence reuses the Wi-Fi device and HTTP render detaches it", async () => {
  const { db, app, mac, device, key, presence } = setup();
  const msg = presence(1);
  assert.ok(!msg.includes(key) && !msg.includes(mac));
  assert.equal(panelPresence(db,"another",msg),false);
  assert.equal(panelPresence(db,gw,msg.replace("3870","3880")),false);
  assert.equal(panelPresence(db,gw,msg),true);
  assert.equal(panelPresence(db,gw,msg),false);
  assert.equal(device().gateway_id,null);
  assert.equal(device().panel,"bwr75");
  assert.equal(panelGateway(db,mac),gw);
  assert.match(await (await app.request("/devices/"+mac)).text(),/MQTT 主屏/);
  const r = await app.request("/api/render?mac="+mac+"&w=800&h=480&colors=3&bpp=2",
    { headers: { "X-Device-Token":key } });
  assert.equal(r.status,200);
  assert.equal((await r.arrayBuffer()).byteLength,96000);
  assert.equal(panelGateway(db,mac),undefined);
  db.close();
});

test("7.5 MQTT: 200 authenticated chunks reproduce the native preview and respect ten-minute scheduling", async () => {
  const { db, mac, device, session, presence, tick } = setup();
  const start = Date.now();
  const frames: Buffer[] = [];
  const send: PanelSend = async (gateway,packets,valid) => {
    assert.equal(gateway,gw);
    const parts: Buffer[] = [];
    for (const { command, proof } of packets) {
      assert.ok(valid());
      const { id,i,data } = command;
      assert.equal(i,parts.length);
      assert.equal(proof,hmac(session,"ack|"+id+"|"+i).toString("hex"));
      const iv = Buffer.alloc(16);
      Buffer.from(id,"hex").copy(iv);
      iv.writeUInt32BE(i,12);
      const sealed = Buffer.from(data,"base64");
      const cipher = createDecipheriv("aes-256-gcm", session,iv);
      cipher.setAuthTag(sealed.subarray(-16));
      const part = Buffer.concat([cipher.update(sealed.subarray(0,-16)),cipher.final()]);
      assert.equal(part.length,i ? 480 : 5);
      parts.push(part);
    }
    assert.equal(parts.length,201);
    frames.push(Buffer.concat(parts.slice(1)));
    return true;
  };
  assert.ok(panelPresence(db,gw,presence(1),start));
  await Promise.all([tick(send,start),tick(send,start)]);
  assert.equal(frames.length,1);
  assert.ok(frames[0].equals(lastFrame(db,mac)!.frame));
  assert.equal(device().requests,1);
  assert.ok(panelPresence(db,gw,presence(2),start+599000));
  await tick(send,start+599000);
  assert.equal(frames.length,1);
  await tick(send,start+600000);
  assert.equal(frames.length,2);
  assert.ok(frames[1].equals(lastFrame(db,mac)!.frame));
  assert.notDeepEqual(frames[0],frames[1]);
  db.close();
});

test("7.5 MQTT: failed transfers retain pins, a newer immediate request survives an in-flight frame",async()=>{
  const { db, mac, device, presence, tick } = setup();
  const t = Date.now();
  saveSettings(db,mac,{...getSettings(db,device()),pin:{mode:"todo",once:true}});
  panelPresence(db,gw,presence(1),t);
  assert.match(await requestDisplay(db,device()),/MQTT/);
  await tick(async()=>false,t);
  assert.equal(device().refresh_request,1);
  assert.ok(getSettings(db,device()).pin?.once);
  assert.equal(lastFrame(db,mac),undefined);
  panelPresence(db,gw,presence(2),t+16000);
  await tick(async()=>{ await requestDisplay(db,device()); return true; },t+16000);
  assert.equal(device().refresh_request,2);
  assert.equal(getSettings(db,device()).pin,undefined);
  assert.equal(device().last_mode,"todo");
  panelPresence(db,gw,presence(3),t+17000);
  await tick(async()=>true,t+17000);
  assert.equal(device().refresh_request,0);
  assert.equal(panelGateway(db,mac,t+94000),undefined);
  db.close();
});

test("7.5 MQTT: unchanged scheduled frames skip flash writes and unbinding purges the cached image", async () => {
  const { db, mac, device, presence, tick } = setup();
  const start = Date.now();
  saveSettings(db,mac,{ ...getSettings(db,device()), playlist:[{mode:"todo"}] });
  let transfers = 0;
  const send = async () => { ++transfers; return true; };
  panelPresence(db,gw,presence(1),start);
  await tick(send,start);
  const sent = device().tag_sent_at;
  panelPresence(db,gw,presence(2),start+600000);
  await tick(send,start+600000);
  await tick(send,start+601000);
  assert.equal(transfers,1);
  assert.equal(device().tag_sent_at,sent);
  assert.equal(device().requests,2);
  await requestDisplay(db,device());
  await tick(send,start+602000);
  assert.equal(transfers,2);
  assert.ok(lastFrame(db,mac));
  unbindDevice(db,mac);
  assert.equal(lastFrame(db,mac),undefined);
  assert.equal(device().last_mode,null);
  db.close();
});
