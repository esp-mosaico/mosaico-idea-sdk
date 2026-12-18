/* Owns: the embedded, dependency-free SoftAP provisioning responses.
 * Tested by: board_source_contracts, provisioning_portal_asset (the page). */
#include "board_prov_portal.h"

#include <stdint.h>

/* Generated from assets/provisioning/portal.html during the firmware build. */
extern const uint8_t g_board_prov_portal_gzip[];
extern const size_t g_board_prov_portal_gzip_size;

static const char s_connecting_html[] =
    "<!doctype html>\n"
    "<html lang='zh-CN'>\n"
    "<head>\n"
    "<meta charset='utf-8'>\n"
    "<meta name='viewport' content='width=device-width,initial-scale=1,viewport-fit=cover'>\n"
    "<meta name='color-scheme' content='dark'>\n"
    "<title>Mosaico 正在设置</title>\n"
    "<style>\n"
    "*{box-sizing:border-box}body{min-height:100vh;margin:0;display:grid;place-items:center;padding:24px;"
    "background:radial-gradient(circle at 72% 0,rgba(232,191,98,.14),transparent 38%),#050706;color:#fff;"
    "font-family:ui-rounded,'SF Pro Rounded','PingFang SC',sans-serif}"
    "main{width:min(100%,370px);padding:30px 25px;border:1px solid #2b392f;border-radius:22px;"
    "background:linear-gradient(150deg,#121a14,#080d0a);box-shadow:0 28px 80px #000;text-align:center}"
    ".steps{display:flex;align-items:center;justify-content:center;gap:8px;margin-bottom:22px;color:#78847c;font-size:10px}"
    ".steps b{color:#e5bd62}.steps i{width:28px;height:1px;background:#4d4328}"
    ".spinner{width:58px;height:58px;margin:0 auto 20px;border:2px solid #36443b;border-top-color:#e5bd62;"
    "border-radius:50%;animation:spin .85s linear infinite}h1{margin:0;font-size:22px}"
    "p{margin:10px 0 0;color:#9aa79f;font-size:13px;line-height:1.65}"
    ".note{margin-top:18px;padding-top:16px;border-top:1px solid #1e2a23;color:#d7bd80;font-size:11px}"
    "@keyframes spin{to{transform:rotate(360deg)}}"
    "@media(prefers-reduced-motion:reduce){.spinner{animation-duration:2s}}\n"
    "</style>\n"
    "</head>\n"
    "<body><main><div class='spinner'></div><h1 id='title'>正在验证 Wi-Fi</h1>"
    "<p id='note'>请保持手机与热点连接。</p></main>"
    "<script>if(!/^zh/i.test(navigator.language)){document.documentElement.lang='en';"
    "document.getElementById('title').textContent='Checking Wi-Fi';"
    "document.getElementById('note').textContent='Keep this phone connected.';}"
    "(function(){function lower(value){return String(value===undefined||value===null?'':value).toLowerCase()}"
    "function poll(){var request=new XMLHttpRequest(),settled=false;function retry(){if(settled)return;settled=true;setTimeout(poll,900)}"
    "request.open('GET','/api/setup/status',true);request.timeout=3500;request.onreadystatechange=function(){"
    "if(request.readyState!==4||settled)return;if(request.status>=200&&request.status<300){try{var data=JSON.parse(request.responseText);"
    "var network=data&&data.network||{},portal=data&&data.portal||{};var networkState=lower(network.state),portalState=lower(portal.state);"
    "var online=network.online===true||networkState==='online';var failed=portalState==='failed'||networkState==='failed'||"
    "networkState==='failure'||networkState==='error'||networkState==='timeout';if(online||failed){settled=true;"
    "window.location.replace('/');return}}catch(error){}}retry()};request.onerror=retry;request.ontimeout=retry;"
    "try{request.send(null)}catch(error){retry()}}setTimeout(poll,450)}());</script></body>\n"
    "</html>\n";

const char *board_prov_portal_html(void)
{
    return (const char *)g_board_prov_portal_gzip;
}

size_t board_prov_portal_html_size(void)
{
    return g_board_prov_portal_gzip_size;
}

const char *board_prov_portal_content_encoding(void)
{
    return "gzip";
}

const char *board_prov_connecting_html(void)
{
    return s_connecting_html;
}
