// 网关: the Ai-M61 gateways and the BLE tags connected through them. Purely a device
// list now — the tags are logical devices (see gateway/db.ts upsertTagDevice), so clicking
// one goes to the shared /devices/<mac> page. The canvas designer lives in 自由排版.
import type { Hono } from "hono";
import { html } from "hono/html";
import type { Db } from "../db.js";
import { listGateways, tagMac, deleteGateway } from "../gateway/db.js";
import { page } from "./layout.js";

export function gatewayRoutes(app: Hono, db: Db): void {
  app.get("/gateway", (c) => {
    const gateways = listGateways(db);
    const cards = gateways.map((g) => html`<section class="card">
      <div class="spread"><h2 style="margin:0">${g.id}</h2>
        <span class="pill ${g.online ? "ok" : ""}">${g.online ? "在线" : "离线"}</span></div>
      <p class="muted small" style="margin:8px 0 12px">${g.devices.length} 块价签 · 心跳 ${g.heartbeatSec || 5}s</p>
      ${g.devices.length
        ? g.devices.map((d) => html`<a href="/devices/${tagMac(g.id, d.mac)}" class="card" style="display:block;margin-bottom:6px;padding:10px 12px;text-decoration:none">
            <span style="font-weight:500">🖥 ${d.name}</span>${d.w && d.h ? html`<span class="muted"> · ${d.w}×${d.h}</span>` : ""}
            <span class="muted" style="float:right">打开 →</span></a>`)
        : html`<p class="muted small">暂无价签</p>`}
      ${g.online ? ""
        : html`<form method="post" action="/admin/gateway/${g.id}/delete" onsubmit="return confirm('删除网关 ${g.id} 和它下面的价签？其他网关仍在连接的价签不受影响。')">
            <button class="link">删除网关</button></form>`}
    </section>`);
    return c.html(page(c, {
      title: "网关", nav: "gateway",
      body: html`<div class="head"><div><h1>网关</h1>
        <p class="sub">Ai-M61 网关及它们连接的 BLE 价签。网关通过 MQTT 接入，未配置 <code>MQTT_BROKER</code> 时这里为空。</p></div></div>
        ${gateways.length
          ? html`<div class="grid">${cards}</div>`
          : html`<div class="card empty">暂无网关。设置 <code>MQTT_BROKER</code> 后，网关会自动出现在这里并同步它的价签。</div>`}`,
    }));
  });

  app.post("/admin/gateway/:id/delete", (c) => {
    deleteGateway(db, c.req.param("id"));
    return c.redirect("/gateway");
  });
}
