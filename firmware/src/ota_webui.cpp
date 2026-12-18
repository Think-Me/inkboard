#include "ota_webui.h"

#if defined(OTA_WEBUI)

#include <WiFi.h>
#include <WebServer.h>
#include <esp_ota_ops.h>
#include "ota.h"
#include "storage.h"
#include "config.h"
#if defined(INK_GATEWAY)
#include "gateway/diagnostics.h"
#include <esp_system.h>
#endif

// Independent STA web server on 8080 so the existing captive portal (80) is untouched.
static WebServer otaServer(8080);
static bool otaWebRunning = false;
static bool otaFinishPending = false;
static unsigned long otaFinishAt = 0;
#if defined(INK_GATEWAY)
static unsigned long otaRestartAt = 0;
#endif

// Upload state (reported by /ota_status).
static volatile size_t otaGot = 0;
static volatile size_t otaTotal = 0;
static const char* otaState = "idle";  // idle / uploading / flashing / success / failed

static const char OTA_PAGE[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title> firmware OTA</title>
<style>body{font-family:system-ui,sans-serif;margin:2rem;max-width:560px;color:#222}
h1{font-size:1.3rem}.card{border:1px solid #ddd;border-radius:8px;padding:1rem;margin-top:1rem}
input[type=file]{width:100%}button{padding:.6rem 1.2rem;font-size:1rem;border:0;border-radius:6px;background:#06c;color:#fff;cursor:pointer}
button:disabled{background:#999}.bar{height:12px;background:#eee;border-radius:6px;overflow:hidden;margin-top:.6rem}
.bar>i{display:block;height:100%;width:0;background:#06c;transition:width .2s}.muted{color:#777;font-size:.85rem}
.warn{background:#fff6e0;border:1px solid #f0c060;padding:.6rem;border-radius:6px;font-size:.85rem}</style></head>
<body><h1>墨水屏升级与设置</h1>
<div class="warn">升级时请勿断电。短按板子按键唤醒后本页保持可用约 10 分钟；网关模式下插 USB 常电、始终可访问。</div>
<div class="card">
  <p>选择 <b>firmware.bin</b>（约 1.2MB）：</p>
  <input type="file" id="f" accept=".bin,application/octet-stream">
  <p><button id="b" onclick="upload()">上传并升级</button></p>
  <div class="bar"><i id="bar"></i></div>
  <p class="muted" id="msg">状态：空闲</p>
</div>
<div class="card">
  <h2 style="font-size:1rem;margin:0 0 .5rem">服务器地址</h2>
  <p class="muted" style="margin:.2rem 0 .5rem">设备 IP：<span id="ip">-</span></p>
  <input type="text" id="srv" style="width:100%;padding:.5rem;box-sizing:border-box" placeholder="https://ink.example.com">
  <p><button id="sb" onclick="saveServer()">保存服务器地址</button></p>
  <p class="muted" id="smsg"></p>
</div>
<div class="card" id="wakeCard" style="display:none">
  <h2 style="font-size:1rem;margin:0 0 .5rem">按键唤醒</h2>
  <p class="muted" style="margin:.2rem 0 .6rem">短按按键（GPIO3→GND）默认会联网刷新屏幕，然后保持本页可用 10 分钟。勾选后唤醒只开本页、不刷新屏幕。</p>
  <p><label><input type="checkbox" id="wnr" onchange="setWnr()"> 唤醒时不刷新屏幕</label></p>
  <p class="muted" id="wmsg"></p>
</div>
<div class="card" id="gwCard" style="display:none">
  <h2 style="font-size:1rem;margin:0 0 .5rem">蓝牙网关模式</h2>
  <p class="muted" style="margin:.2rem 0 .6rem">开启后 7.5 寸主屏和两块蓝牙价签都通过 MQTT 收图，需新版服务端和 USB 常电。关闭后恢复普通 Wi-Fi 显示模式。</p>
  <p><label><input type="checkbox" id="gwOn" onchange="setGw()"> 启用网关模式</label></p>
  <p class="muted" id="gwMsg"></p>
</div>
<details class="card" id="diag" style="display:none">
  <summary style="cursor:pointer"><b>网关串口日志 · 7.5 寸诊断</b></summary>
  <p class="muted">保留最近 24 条关键事件，重启清空。时间从开机算起。请在 InkBoard 点「立即显示」，查看 lcd 是否从 0 走到 200。刷屏期间网页可能短暂停顿。</p>
  <button id="pauseLog">暂停</button> <button id="copyLog">复制日志</button> <a href="/logs" target="_blank" rel="noopener">纯文本</a>
  <p id="logState" class="muted" role="status"></p>
  <pre id="logText" style="white-space:pre-wrap;overflow-wrap:anywhere;background:#f3f5f7;padding:.6rem;font-size:.8rem;line-height:1.5"></pre>
</details>
<script>
const diag=document.getElementById('diag'), logText=document.getElementById('logText'), logState=document.getElementById('logState');
let paused=false, reading=false;
async function readLog(){
  if(!diag.open || document.hidden || paused || reading || document.getElementById('b').disabled)return;
  reading=true;
  const ctl=new AbortController(), timeout=setTimeout(()=>ctl.abort(),6500);
  try{
    const r=await fetch('/logs',{cache:'no-store',signal:ctl.signal});
    if(!r.ok)throw Error();
    const data=await r.text();
    if(!paused){logText.textContent=data;logState.textContent='每 3 秒更新 · '+new Date().toLocaleTimeString()}
  }catch(e){if(!paused)logState.textContent='暂未收到响应，保留上次日志，稍后重试。'}
  finally{clearTimeout(timeout);reading=false}
}
diag.ontoggle=readLog;
setInterval(readLog,3000);
document.getElementById('pauseLog').onclick=function(){
  paused=!paused;this.textContent=paused?'继续':'暂停';
  logState.textContent=paused?'已暂停':'正在更新…';readLog();
};
document.getElementById('copyLog').onclick=async function(){
  if(!logText.textContent)return;
  try{
    if(navigator.clipboard)await navigator.clipboard.writeText(logText.textContent);
    else{
      const sel=window.getSelection();sel.selectAllChildren(logText);
      if(!document.execCommand('copy'))throw Error();
      sel.removeAllRanges();
    }
    logState.textContent='已复制日志';
  }catch(e){logState.textContent='请打开「纯文本」手动复制。'}
};
function loadWnr(){
  fetch('/wake_cfg').then(function(r){if(!r.ok)throw 0;return r.json()}).then(function(d){
    document.getElementById('wakeCard').style.display='block';
    document.getElementById('wnr').checked=!!d.no_refresh;
    document.getElementById('wmsg').textContent=d.no_refresh?'当前：唤醒不刷屏':'当前：唤醒会刷新屏幕';
  }).catch(function(){});
}
function setWnr(){
  var v=document.getElementById('wnr').checked?'1':'0';
  fetch('/wake_cfg',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'no_refresh='+v})
    .then(function(r){return r.json()}).then(function(d){
      document.getElementById('wmsg').textContent=d.ok?(v==='1'?'已保存：唤醒不刷屏':'已保存：唤醒会刷新屏幕'):'保存失败';
    }).catch(function(){document.getElementById('wmsg').textContent='请求出错'});
}
loadWnr();
function loadGw(){
  fetch('/gw_mode').then(function(r){if(!r.ok)throw 0;return r.json()}).then(function(d){
    document.getElementById('gwCard').style.display='block';
    diag.style.display='block';
    document.getElementById('gwOn').checked=!!d.on;
    document.getElementById('gwMsg').textContent=d.on?'当前：网关模式（常驻）':'当前：普通显示模式';
  }).catch(function(){});
}
function setGw(){
  var on=document.getElementById('gwOn').checked?'1':'0';
  var m=document.getElementById('gwMsg');m.textContent='保存中…';
  fetch('/gw_mode',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'on='+on})
    .then(function(r){return r.json()}).then(function(d){
      if(d.ok){m.textContent='已保存，设备即将重启…'}else{m.textContent='保存失败'}
    }).catch(function(){m.textContent='请求出错'});
}
loadGw();
function loadServer(){
  fetch('/server').then(function(r){return r.json()}).then(function(d){
    document.getElementById('srv').value=d.server||'';
    document.getElementById('ip').textContent=d.ip||location.hostname;
  }).catch(function(){});
}
function saveServer(){
  var v=document.getElementById('srv').value.trim();
  var m=document.getElementById('smsg');
  if(!/^https?:\/\/[^\/\s]+/.test(v)){m.textContent='请填写以 http:// 或 https:// 开头的地址';return}
  var b=document.getElementById('sb');b.disabled=true;
  fetch('/server',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'server='+encodeURIComponent(v)})
    .then(function(r){return r.json()}).then(function(d){
      b.disabled=false;
      if(d.ok){m.textContent='已保存，下次刷新生效';document.getElementById('srv').value=d.server||v}
      else{m.textContent='保存失败：'+(d.msg||'')}
    }).catch(function(){b.disabled=false;m.textContent='请求出错'});
}
loadServer();
function setMsg(s){document.getElementById('msg').textContent='状态：'+s}
function upload(){
  const f=document.getElementById('f').files[0];
  if(!f){alert('请先选择 bin 文件');return}
  const b=document.getElementById('b');b.disabled=true;setMsg('上传中…');
  const xhr=new XMLHttpRequest();
  xhr.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);document.getElementById('bar').style.width=p+'%';setMsg('上传中 '+p+'%')}};
  xhr.onload=()=>{b.disabled=false;if(xhr.status==200){setMsg('已提交，设备正在写入并重启…');poll()}else{setMsg('失败：HTTP '+xhr.status+' '+xhr.responseText)}};
  xhr.onerror=()=>{b.disabled=false;setMsg('上传出错')};
  const fd=new FormData();fd.append('firmware',f,f.name);
  xhr.open('POST','/ota');xhr.send(fd);
}
function poll(){
  const t=setInterval(async()=>{try{
    const d=await (await fetch('/ota_status')).json();
    if(d.state==='uploading'){setMsg('设备接收中 '+d.pct+'%')}
    else if(d.state==='flashing'||d.state==='success'){setMsg('写入完成，即将重启');clearInterval(t)}
    else if(d.state==='failed'){setMsg('失败：'+d.err);clearInterval(t)}
    else if(d.state==='idle'){clearInterval(t)}
  }catch(e){}},1000);
}
(async()=>{try{const d=await(await fetch('/ota_status')).json();if(d.state==='uploading'){setMsg('设备接收中');poll()}}catch(e){}})();
</script></body></html>)rawliteral";

static String otaStatusJson() {
    String pct = "0";
    if (otaTotal > 0) pct = String((otaGot * 100) / otaTotal);
    String json = "{\"state\":\"" + String(otaState) + "\",\"got\":" + String(otaGot) +
                  ",\"total\":" + String(otaTotal) + ",\"pct\":" + pct + "}";
    return json;
}

static bool otaValidUrl(const String &url) {
    if (url.length() == 0 || url.length() > 200) return false;
    return url.startsWith("http://") || url.startsWith("https://");
}

static String otaJsonEscape(const String &s) {
    String out;
    for (unsigned int i = 0; i < s.length(); i++) {
        char c = s.charAt(i);
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

void startOtaWebUI() {
    if (otaWebRunning) return;
    otaServer.on("/", HTTP_GET, []() { otaServer.send_P(200, PSTR("text/html"), OTA_PAGE); });
    otaServer.on("/info", HTTP_GET, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        otaServer.sendHeader("Cache-Control", "no-store");
        String json = "{\"build\":\"" + String(FW_BUILD) + "\",\"ip\":\"" +
                      WiFi.localIP().toString() + "\",\"heap\":" + String(ESP.getFreeHeap()) +
                      ",\"ota_state\":\"" + String(otaState) + "\"}";
        otaServer.send(200, "application/json", json);
    });
    otaServer.on("/server", HTTP_GET, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        String json = "{\"server\":\"" + otaJsonEscape(cfgServer) + "\",\"ip\":\"" +
                      otaJsonEscape(WiFi.localIP().toString()) + "\"}";
        otaServer.send(200, "application/json", json);
    });
    otaServer.on("/server", HTTP_POST, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        String url = otaServer.arg("server");
        url.trim();
        if (!otaValidUrl(url)) {
            otaServer.send(200, "application/json",
                           "{\"ok\":false,\"msg\":\"服务器地址必须以 http:// 或 https:// 开头\"}");
            return;
        }
        while (url.endsWith("/")) url = url.substring(0, url.length() - 1);
        saveServerUrl(url);
        Serial.printf("[OTA-WEB] Server URL saved: %s\n", url.c_str());
        otaServer.send(200, "application/json",
                       "{\"ok\":true,\"server\":\"" + otaJsonEscape(url) + "\"}");
    });
    otaServer.on("/wake_cfg", HTTP_GET, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        otaServer.send(200, "application/json",
                       String("{\"no_refresh\":") + (cfgBtnNoRefresh ? "true" : "false") + "}");
    });
    otaServer.on("/wake_cfg", HTTP_POST, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        bool noRefresh = otaServer.arg("no_refresh") == "1";
        saveBtnNoRefresh(noRefresh);
        Serial.printf("[OTA-WEB] Button wake no-refresh: %s\n", noRefresh ? "ON" : "OFF");
        otaServer.send(200, "application/json",
                       String("{\"ok\":true,\"no_refresh\":") + (noRefresh ? "true" : "false") + "}");
    });
    otaServer.on("/ota_status", HTTP_GET, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        otaServer.send(200, "application/json", otaStatusJson());
    });
#if defined(INK_GATEWAY)
    otaServer.on("/logs", HTTP_GET, []() {
        otaServer.sendHeader("Cache-Control", "no-store");
        otaServer.sendHeader("X-Content-Type-Options", "nosniff");
        otaServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
        char header[192];
        snprintf(header, sizeof(header), "build=%s gateway=%s uptime=%lus reset=%d\nheap=%u max=%u min=%u\n",
                 FW_BUILD, cfgGatewayMode ? "on" : "off", millis()/1000UL, (int)esp_reset_reason(),
                 (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(), (unsigned)ESP.getMinFreeHeap());
        otaServer.send(200, "text/plain; charset=utf-8", header);
        gwLogSummary(header, sizeof(header));
        otaServer.sendContent(header, strlen(header));
        otaServer.sendContent("\n", 1);
        const uint32_t end = gwLogEnd();
        for (uint32_t i = end > GW_LINES ? end - GW_LINES : 0; i < end; i++) {
            char row[GW_LINE];
            if (!gwLogRead(i, row)) continue;
            size_t len = strlen(row);
            row[len] = '\n';
            otaServer.sendContent(row, len + 1);
        }
        otaServer.sendContent("", 0);
    });
    otaServer.on("/gw_mode", HTTP_GET, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        otaServer.send(200, "application/json",
                       String("{\"on\":") + (cfgGatewayMode ? "true" : "false") + "}");
    });
    otaServer.on("/gw_mode", HTTP_POST, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        bool on = otaServer.arg("on") == "1";
        saveGatewayMode(on);
        otaServer.send(200, "application/json",
                       String("{\"ok\":true,\"on\":") + (on ? "true" : "false") + "}");
        otaRestartAt = millis() + 1500;
        Serial.printf("[OTA-WEB] Gateway mode %s, restarting...\n", on ? "ON" : "OFF");
    });
#endif
    // Upload handler: stream chunks straight into the inactive OTA partition.
    // In this Arduino-ESP32 version on(uri,method,fn,ufn) both handlers are
    // void(void); upload state comes from otaServer.upload() (HTTPUpload&).
    otaServer.on("/ota", HTTP_POST,
        []() {
            // Final handler runs after all upload chunks. Reply FIRST so the browser sees
            // a success response; the actual ota_end + reboot happens in handleOtaWebUI()
            // a moment later (calling ESP.restart() here would drop the HTTP response and
            // make the page show "上传出错" even on a successful update).
            if (otaState == "uploading" && otaGot > 0) {
                otaState = "flashing";
                otaFinishPending = true;
                otaFinishAt = millis() + 200;
            } else if (otaState != "flashing") {
                otaState = "failed";
            }
            otaServer.send(200, "text/plain", String(otaState));
        },
        []() {
            HTTPUpload& up = otaServer.upload();
            if (up.status == UPLOAD_FILE_START) {
                otaGot = 0;
                otaTotal = up.totalSize;
                otaState = "idle";
                if (up.filename.length() == 0) return;
                Serial.printf("[OTA-WEB] Upload start (%s, ~%u bytes)\n", up.filename.c_str(), (unsigned)otaTotal);
                if (!otaWriteBegin(otaTotal > 0 ? otaTotal : 0)) {
                    otaState = "failed";
                    return;
                }
                otaState = "uploading";
            } else if (up.status == UPLOAD_FILE_WRITE) {
                if (otaState != "uploading") return;
                // First chunk starts with the ESP32 app-image magic 0xE9.
                if (otaGot == 0 && up.currentSize > 0 && up.buf[0] != 0xE9) {
                    Serial.println("[OTA-WEB] Bad firmware magic (not 0xE9)");
                    otaWriteAbort();
                    otaState = "failed";
                    return;
                }
                if (!otaWriteChunk(up.buf, up.currentSize)) {
                    otaState = "failed";
                    Serial.println("[OTA-WEB] write chunk failed");
                    return;
                }
                otaGot += up.currentSize;
            } else if (up.status == UPLOAD_FILE_END) {
                Serial.printf("[OTA-WEB] Last chunk, got=%u bytes\n", (unsigned)otaGot);
            } else if (up.status == UPLOAD_FILE_ABORTED) {
                otaWriteAbort();
                otaState = "failed";
                Serial.println("[OTA-WEB] Upload aborted");
            }
        });
    otaServer.begin();
    otaWebRunning = true;
    Serial.printf("[OTA-WEB] STA upload page at http://%s:8080/\n", WiFi.localIP().toString().c_str());
}

void handleOtaWebUI() {
    if (otaWebRunning) otaServer.handleClient();
    if (otaFinishPending && (long)(millis() - otaFinishAt) >= 0) {
        otaFinishPending = false;
        if (!otaWriteFinish()) {   // reboots on success (never returns)
            otaState = "failed";
            Serial.println("[OTA-WEB] finish failed");
        }
    }
#if defined(INK_GATEWAY)
    if (otaRestartAt != 0 && (long)(millis() - otaRestartAt) >= 0) {
        otaRestartAt = 0;
        Serial.println("[OTA-WEB] Restarting to apply gateway mode");
        Serial.flush();
        delay(100);
        ESP.restart();
    }
#endif
}

void stopOtaWebUI() {
    if (!otaWebRunning) return;
    otaServer.stop();
    otaWebRunning = false;
}

#endif  // OTA_WEBUI
