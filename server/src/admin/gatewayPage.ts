// 网关: embeds the standalone ink-gateway server's canvas designer (m61 project) in an
// iframe. The gateway server is a separate Go process; its URL is configured via GATEWAY_URL
// (default http://localhost:58080).
import type { Hono } from "hono";
import { html } from "hono/html";
import type { Db } from "../db.js";
import { page } from "./layout.js";

export function gatewayRoutes(app: Hono, db: Db): void {
  app.get("/gateway", (c) => {
    const url = (process.env.GATEWAY_URL ?? "http://localhost:58080").replace(/\/+$/, "");
    return c.html(page(c, {
      title: "网关", nav: "gateway",
      body: html`<div class="head"><div><h1>网关</h1>
        <p class="sub">墨水屏价签网关（Ai-M61）的画布设计器。地址：<code>${url}</code>，可用环境变量 <code>GATEWAY_URL</code> 修改。</p></div></div>
        <iframe src="${url}" title="网关画布设计器"
          style="width:100%;height:calc(100vh - 160px);border:1px solid var(--line);border-radius:12px;background:#fff"></iframe>`,
    }));
  });
}
