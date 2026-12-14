// 网关: embeds the merged ink-gateway canvas designer (served same-origin at /gateway/app
// by gateway/api.ts) in an iframe. The Go server has been merged into this process.
import type { Hono } from "hono";
import { html } from "hono/html";
import type { Db } from "../db.js";
import { page } from "./layout.js";

export function gatewayRoutes(app: Hono, db: Db): void {
  app.get("/gateway", (c) => {
    return c.html(page(c, {
      title: "网关", nav: "gateway",
      body: html`<div class="head"><div><h1>网关</h1>
        <p class="sub">墨水屏价签网关（Ai-M61）的画布设计器。网关通过 MQTT 接入，未设置 <code>MQTT_BROKER</code> 时仅可设计、不能下发。</p></div></div>
        <iframe src="/gateway/app" title="网关画布设计器"
          style="width:100%;height:calc(100vh - 160px);border:1px solid var(--line);border-radius:12px;background:#fff"></iframe>`,
    }));
  });
}
