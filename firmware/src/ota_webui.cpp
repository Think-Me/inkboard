#include "ota_webui.h"

#if defined(OTA_WEBUI)

#include <WiFi.h>
#include <WebServer.h>
#include <esp_ota_ops.h>
#include "ota.h"

// Independent STA web server on 8080 so the existing captive portal (80) is untouched.
static WebServer otaServer(8080);
static bool otaWebRunning = false;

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
<body><h1>墨水屏固件升级 (OTA)</h1>
<div class="warn">升级时请勿断电。网关模式下设备插 USB 常电、始终可访问。</div>
<div class="card">
  <p>选择 <b>firmware.bin</b>（约 1.2MB）：</p>
  <input type="file" id="f" accept=".bin,application/octet-stream">
  <p><button id="b" onclick="upload()">上传并升级</button></p>
  <div class="bar"><i id="bar"></i></div>
  <p class="muted" id="msg">状态：空闲</p>
</div>
<script>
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

void startOtaWebUI() {
    if (otaWebRunning) return;
    otaServer.on("/", HTTP_GET, []() { otaServer.send(200, "text/html", OTA_PAGE); });
    otaServer.on("/ota_status", HTTP_GET, []() {
        otaServer.sendHeader("Access-Control-Allow-Origin", "*");
        otaServer.send(200, "application/json", otaStatusJson());
    });
    // Upload handler: stream chunks straight into the inactive OTA partition.
    // In this Arduino-ESP32 version on(uri,method,fn,ufn) both handlers are
    // void(void); upload state comes from otaServer.upload() (HTTPUpload&).
    otaServer.on("/ota", HTTP_POST,
        []() {
            // Final handler runs after all upload chunks.
            if (otaState == "uploading" && otaGot > 0) {
                otaState = "flashing";
                otaWriteFinish();           // reboots on success (never returns)
                otaState = "failed";        // only reached on failure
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
}

void stopOtaWebUI() {
    if (!otaWebRunning) return;
    otaServer.stop();
    otaWebRunning = false;
}

#endif  // OTA_WEBUI
