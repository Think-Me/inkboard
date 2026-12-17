// 自由排版: the gateway's canvas designer (merged from the Go server), embedded same-origin
// at /freeform/app. Free-form layout is a separate menu from the template 布局 library.
import type { Hono } from "hono";
import { html } from "hono/html";
import type { Db } from "../db.js";
import { page } from "./layout.js";

export function freeformRoutes(app: Hono, db: Db): void {
  app.get("/freeform", (c) => {
    const preset = c.req.query("preset") ?? "";
    return c.html(page(c, {
      title: "自由排版", nav: "freeform",
      body: html`<div class="head"><div><h1>自由排版</h1>
        <p class="sub">为墨水屏自由拖拽控件排版。选择网关下的价签后设计并下发；下发需网关通过 MQTT 接入。</p></div></div>
        <iframe src="/freeform/app?preset=${encodeURIComponent(preset)}" title="自由排版画布设计器"
          style="width:100%;height:calc(100vh - 150px);border:0;display:block"></iframe>`,
    }));
  });
}
