/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_softap_prov.h"
#include "bk_port_os.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if BK_OF_TARGET_ARMINO
#include <components/event.h>
#include <components/log.h>
#include <components/netif.h>
#include <lwip/sockets.h>
#include <modules/wifi.h>
#include <os/os.h>
#include <unistd.h>
#endif

#define TAG "softap_prov"

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static void url_decode(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    if (dst_cap == 0U) {
        return;
    }
    size_t di = 0U;
    for (size_t i = 0U; i < src_len && di + 1U < dst_cap; i++) {
        char c = src[i];
        if (c == '+') {
            dst[di++] = ' ';
        } else if (c == '%' && i + 2U < src_len) {
            int hi = hex_val(src[i + 1U]);
            int lo = hex_val(src[i + 2U]);
            if (hi >= 0 && lo >= 0) {
                dst[di++] = (char)((hi << 4) | lo);
                i += 2U;
            } else {
                dst[di++] = c;
            }
        } else {
            dst[di++] = c;
        }
    }
    dst[di] = '\0';
}

bk_err_t bk_softap_prov_parse_form(const char *body,
                                   size_t len,
                                   char *out_ssid,
                                   size_t ssid_cap,
                                   char *out_psk,
                                   size_t psk_cap)
{
    if (body == NULL || out_ssid == NULL || ssid_cap == 0U || out_psk == NULL || psk_cap == 0U) {
        return BK_ERR_INVALID_ARG;
    }
    out_ssid[0] = '\0';
    out_psk[0] = '\0';

    size_t pos = 0U;
    while (pos < len) {
        const char *amp = (const char *)memchr(body + pos, '&', len - pos);
        size_t pair_len = amp ? (size_t)(amp - (body + pos)) : (len - pos);
        const char *eq = (const char *)memchr(body + pos, '=', pair_len);
        if (eq != NULL) {
            size_t klen = (size_t)(eq - (body + pos));
            const char *val = eq + 1;
            size_t vlen = pair_len - klen - 1U;
            if (klen == 4U && memcmp(body + pos, "ssid", 4U) == 0) {
                url_decode(val, vlen, out_ssid, ssid_cap);
            } else if ((klen == 3U && memcmp(body + pos, "psk", 3U) == 0) ||
                       (klen == 8U && memcmp(body + pos, "password", 8U) == 0)) {
                url_decode(val, vlen, out_psk, psk_cap);
            }
        }
        pos += pair_len + (amp ? 1U : 0U);
    }

    return (out_ssid[0] != '\0') ? BK_OK : BK_ERR_INVALID_ARG;
}

#if BK_OF_TARGET_ARMINO

static volatile bool s_running = false;
static volatile bool s_stop_req = false;
static int s_listen_fd = -1;
static bk_softap_prov_config_t s_cfg;
static char s_ap_ip[20] = "192.168.4.1";

static const char k_portal_html[] =
    "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no'>"
    "<title>设备 Wi-Fi 配网</title>"
    "<style>"
    "*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}"
    "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,'PingFang SC','Microsoft YaHei',sans-serif;"
    "background:#f3f5f9;color:#0f172a;margin:0;padding:16px}"
    ".card{max-width:430px;margin:8px auto;background:#fff;border-radius:20px;padding:22px 18px;"
    "box-shadow:0 8px 28px rgba(15,23,42,.08)}"
    ".hdr{text-align:center;margin-bottom:18px}"
    ".ico{width:52px;height:52px;margin:0 auto 10px;border-radius:16px;"
    "background:linear-gradient(135deg,#2563eb,#3b82f6);display:flex;align-items:center;justify-content:center;"
    "box-shadow:0 6px 16px rgba(37,99,235,.25)}"
    ".hdr h1{font-size:20px;font-weight:700;margin:0 0 4px;color:#0f172a}"
    ".hdr p{font-size:12px;color:#64748b;margin:0}"
    ".pill{display:inline-block;margin-top:6px;padding:3px 10px;border-radius:99px;"
    "background:#eff6ff;color:#1d4ed8;font-size:11px;font-weight:600}"
    ".sec-hdr{display:flex;justify-content:space-between;align-items:center;margin:14px 0 8px}"
    ".sec-hdr span{font-size:13px;font-weight:600;color:#334155}"
    ".ref{background:#f1f5f9;color:#334155;border:0;border-radius:8px;padding:6px 11px;"
    "font-size:12px;font-weight:600;cursor:pointer;display:flex;align-items:center;gap:5px}"
    ".ref:disabled{opacity:.6}"
    ".list{border:1px solid #e2e8f0;border-radius:14px;max-height:248px;overflow-y:auto;background:#fff}"
    ".ap{display:flex;justify-content:space-between;align-items:center;min-height:48px;padding:10px 14px;"
    "border-bottom:1px solid #f1f5f9;cursor:pointer;transition:background .15s}"
    ".ap:last-child{border-bottom:0}.ap:active{background:#f8fafc}"
    ".ap.sel{background:#eff6ff;box-shadow:inset 3px 0 0 #2563eb}"
    ".ap-l{display:flex;align-items:center;gap:8px;min-width:0;flex:1}"
    ".ap-n{font-size:15px;font-weight:500;color:#0f172a;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
    ".ap.sel .ap-n{color:#1d4ed8;font-weight:600}"
    ".ap-r{display:flex;align-items:center;gap:8px;flex-shrink:0;margin-left:8px}"
    ".chk{color:#2563eb;font-weight:700;font-size:15px}"
    ".empty{padding:26px 14px;text-align:center;color:#64748b;font-size:13px}"
    ".sp{width:14px;height:14px;border:2px solid #cbd5e1;border-top-color:#2563eb;"
    "border-radius:50%;display:inline-block;animation:rot .8s linear infinite;vertical-align:middle}"
    "@keyframes rot{to{transform:rotate(360deg)}}"
    ".lnk{display:block;text-align:center;margin:10px 0 4px;font-size:13px;color:#2563eb;"
    "background:none;border:0;width:100%;cursor:pointer;padding:6px}"
    ".panel{margin-top:12px;padding:14px;border-radius:14px;background:#f8fafc;border:1px solid #e2e8f0}"
    ".lbl{display:block;font-size:12px;font-weight:600;color:#475569;margin:0 0 6px}"
    ".inp-wrap{position:relative}"
    "input{width:100%;height:44px;padding:0 12px;border:1px solid #cbd5e1;border-radius:10px;"
    "font-size:15px;background:#fff;outline:none}"
    "input:focus{border-color:#2563eb;box-shadow:0 0 0 3px rgba(37,99,235,.14)}"
    ".eye{position:absolute;right:8px;top:50%;transform:translateY(-50%);background:none;border:0;"
    "color:#64748b;font-size:13px;padding:6px 8px;cursor:pointer}"
    ".btn{width:100%;height:46px;margin-top:14px;border:0;border-radius:12px;font-size:16px;"
    "font-weight:600;cursor:pointer;background:#2563eb;color:#fff;transition:opacity .15s}"
    ".btn:disabled{background:#cbd5e1;color:#64748b;cursor:not-allowed}"
    ".msg{margin-top:10px;font-size:13px;text-align:center;min-height:18px;color:#dc2626}"
    ".hide{display:none}"
    ".ok-box{text-align:center;padding:18px 8px}"
    ".ok-ico{width:56px;height:56px;margin:0 auto 12px;border-radius:50%;background:#dcfce7;"
    "color:#16a34a;font-size:28px;line-height:56px;font-weight:700}"
    ".ok-box h2{font-size:19px;margin:0 0 8px;color:#0f172a}"
    ".ok-box p{font-size:13px;color:#475569;line-height:1.6;margin:0}"
    "</style></head><body><div class='card'>"
    "<div id='main'>"
    "<div class='hdr'>"
    "<div class='ico'><svg width='26' height='26' viewBox='0 0 24 24' fill='none' stroke='#fff' stroke-width='2.2' stroke-linecap='round'>"
    "<path d='M5 12.55a11 11 0 0 1 14.08 0'/><path d='M1.42 9a16 16 0 0 1 21.16 0'/>"
    "<path d='M8.53 16.11a6 6 0 0 1 6.95 0'/><circle cx='12' cy='20' r='1' fill='#fff'/></svg></div>"
    "<h1>连接 Wi-Fi</h1><p>点选附近网络，为设备配置上网</p>"
    "<span class='pill'>仅支持 2.4 GHz Wi-Fi</span></div>"
    "<div class='sec-hdr'><span>附近可用 Wi-Fi</span>"
    "<button type='button' id='ref' class='ref' onclick='scan()'>重新扫描</button></div>"
    "<div id='list' class='list'><div class='empty'><span class='sp'></span> 正在扫描附近网络...</div></div>"
    "<button type='button' class='lnk' onclick='toggleManual()'>找不到网络？手动输入名称</button>"
    "<form id='f' class='panel hide' onsubmit='return doSubmit(event)'>"
    "<div id='ssid_box' class='hide' style='margin-bottom:10px'>"
    "<label class='lbl'>Wi-Fi 名称 (SSID)</label>"
    "<input id='ssid' autocomplete='off' placeholder='输入 2.4 GHz Wi-Fi 名称' oninput='syncBtn()'></div>"
    "<div id='sel_lbl' class='lbl' style='color:#1d4ed8;font-size:13px;margin-bottom:8px'></div>"
    "<div id='psk_box'><label class='lbl'>Wi-Fi 密码</label>"
    "<div class='inp-wrap'><input id='psk' type='password' style='padding-right:52px' placeholder='请输入密码'>"
    "<button type='button' class='eye' onclick='toggleEye()'>显示</button></div></div>"
    "<button id='sub' class='btn' type='submit' disabled>连接 Wi-Fi</button>"
    "</form><div id='msg' class='msg'></div></div>"
    "<div id='done' class='ok-box hide'><div class='ok-ico'>✓</div>"
    "<h2>正在连接 Wi-Fi</h2><p id='done_p'></p></div>"
    "</div><script>"
    "var cur=null,manual=false;"
    "function g(id){return document.getElementById(id);}"
    "function esc(s){return (s||'').replace(/[&<>\"']/g,function(c){return{'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',\"'\":'&#39;'}[c];});}"
    "function bars(r){var lv=r>=-55?4:(r>=-67?3:(r>=-78?2:1));var h='<svg width=\"18\" height=\"14\" viewBox=\"0 0 18 14\">';"
    "for(var i=0;i<4;i++){var bh=4+i*3;var col=i<lv?'#2563eb':'#cbd5e1';"
    "h+='<rect x=\"'+(i*4.5)+'\" y=\"'+(14-bh)+'\" width=\"3\" height=\"'+bh+'\" rx=\"1\" fill=\"'+col+'\"/>';}return h+'</svg>';}"
    "function syncBtn(){var s=g('ssid').value.trim();g('sub').disabled=!s;"
    "g('sub').textContent=(cur&&!cur.auth&&!manual)?'直接连接':'连接 Wi-Fi';}"
    "function toggleEye(){var p=g('psk');p.type=p.type==='password'?'text':'password';}"
    "function toggleManual(){manual=!manual;g('f').classList.remove('hide');"
    "g('ssid_box').classList.toggle('hide',!manual);g('psk_box').classList.remove('hide');"
    "if(manual){cur=null;g('sel_lbl').textContent='';g('ssid').focus();renderSel();}"
    "syncBtn();}"
    "function renderSel(){var els=g('list').querySelectorAll('.ap');"
    "for(var i=0;i<els.length;i++){var on=cur&&els[i].getAttribute('data-s')===cur.ssid;"
    "els[i].classList.toggle('sel',!!on);els[i].querySelector('.chk').textContent=on?'✓':'';}}"
    "function pick(s,auth){manual=false;cur={ssid:s,auth:auth};g('ssid').value=s;"
    "g('f').classList.remove('hide');g('ssid_box').classList.add('hide');"
    "g('sel_lbl').textContent='已选择：'+s+(auth?'':' (开放网络)');"
    "g('psk_box').classList.toggle('hide',!auth);if(auth){g('psk').value='';g('psk').focus();}"
    "renderSel();syncBtn();g('msg').textContent='';}"
    "function scan(){var b=g('ref'),l=g('list');b.disabled=true;b.innerHTML='<span class=\"sp\"></span> 扫描中';"
    "l.innerHTML='<div class=\"empty\"><span class=\"sp\"></span> 正在扫描附近 2.4 GHz Wi-Fi...</div>';"
    "fetch('/scan').then(function(r){return r.json();}).then(function(a){"
    "b.disabled=false;b.textContent='重新扫描';"
    "if(!a||!a.length){l.innerHTML='<div class=\"empty\">未发现 2.4 GHz Wi-Fi，请点击下方手动输入</div>';return;}"
    "var h='';a.forEach(function(it){var s=it.ssid||'';var lk=it.auth?'🔒':'';"
    "h+='<div class=\"ap\" data-s=\"'+esc(s)+'\" data-a=\"'+(it.auth?1:0)+'\"><div class=\"ap-l\">'"
    "+'<span class=\"ap-n\">'+esc(s)+'</span></div><div class=\"ap-r\"><span style=\"font-size:12px\">'+lk+'</span>'"
    "+bars(it.rssi)+'<span class=\"chk\"></span></div></div>';});"
    "l.innerHTML=h;var els=l.querySelectorAll('.ap');"
    "for(var i=0;i<els.length;i++){els[i].onclick=function(){pick(this.getAttribute('data-s'),this.getAttribute('data-a')==='1');};}"
    "renderSel();}).catch(function(){b.disabled=false;b.textContent='重新扫描';"
    "l.innerHTML='<div class=\"empty\" style=\"color:#dc2626\">扫描失败，请点右上角重试</div>';});}"
    "function doSubmit(ev){ev.preventDefault();var s=g('ssid').value.trim(),p=g('psk').value;"
    "if(!s)return false;g('sub').disabled=true;g('sub').textContent='正在下发配置...';g('msg').textContent='';"
    "var body='ssid='+encodeURIComponent(s)+'&password='+encodeURIComponent(p);"
    "fetch('/configure',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:body})"
    ".then(function(r){if(!r.ok)throw 0;g('main').classList.add('hide');g('done').classList.remove('hide');"
    "g('done_p').textContent='设备正在连接「'+s+'」，请关闭此页面并在设备屏幕查看连接状态。';})"
    ".catch(function(){g('sub').disabled=false;syncBtn();g('msg').textContent='提交失败，请确认仍连接设备热点后重试';});"
    "return false;}"
    "window.onload=scan;"
    "</script></body></html>";

static void send_all_bytes(int fd, const char *buf, size_t len)
{
    size_t sent = 0U;
    while (sent < len) {
        int n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) {
            break;
        }
        sent += (size_t)n;
    }
}

static void send_http_resp(int fd, const char *status, const char *ctype, const char *body)
{
    char hdr[256];
    size_t blen = (body != NULL) ? strlen(body) : 0U;
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                        status, ctype, (unsigned)blen);
    if (hlen > 0 && (size_t)hlen < sizeof(hdr)) {
        send_all_bytes(fd, hdr, (size_t)hlen);
    }
    if (blen > 0U) {
        send_all_bytes(fd, body, blen);
    }
}

static beken_semaphore_t s_scan_sem = NULL;
static volatile bool s_scan_waiting = false;

static bk_err_t scan_done_event_cb(void *arg, event_module_t mod, int evt_id, void *evt_data)
{
    (void)arg;
    (void)mod;
    (void)evt_id;
    (void)evt_data;
    if (s_scan_waiting && s_scan_sem != NULL) {
        (void)rtos_set_semaphore(&s_scan_sem);
    }
    return BK_OK;
}

typedef struct {
    char ssid[33];
    int rssi;
    int auth;
} prov_ap_item_t;

static void handle_scan_route(int fd)
{
    bool sem_ok = (s_scan_sem != NULL) || (rtos_init_semaphore(&s_scan_sem, 1) == BK_OK);
    if (sem_ok) {
        /* Drain any stale signal before starting scan. */
        (void)rtos_get_semaphore(&s_scan_sem, 0);
        s_scan_waiting = true;
        (void)bk_event_register_cb(EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE,
                                   scan_done_event_cb, NULL);
    }

    bk_err_t start_err = bk_wifi_scan_start(NULL);
    if (start_err == BK_OK) {
        if (sem_ok) {
            (void)rtos_get_semaphore(&s_scan_sem, 4500);
        } else {
            for (int i = 0; i < 260 && !s_stop_req; ++i) {
                rtos_delay_milliseconds(10);
            }
        }
    }

    if (sem_ok) {
        s_scan_waiting = false;
        (void)bk_event_unregister_cb(EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, scan_done_event_cb);
    }
    if (s_stop_req) {
        return;
    }

    wifi_scan_result_t sr;
    memset(&sr, 0, sizeof(sr));
    (void)bk_wifi_scan_get_result(&sr);

    /* Deduplicate by SSID (keep strongest RSSI) and sort descending by RSSI */
    prov_ap_item_t items[24];
    int n_items = 0;
    for (int i = 0; i < sr.ap_num; i++) {
        if (sr.aps[i].ssid[0] == '\0') {
            continue;
        }
        int existing = -1;
        for (int j = 0; j < n_items; j++) {
            if (strcmp(items[j].ssid, sr.aps[i].ssid) == 0) {
                existing = j;
                break;
            }
        }
        int auth = (sr.aps[i].security != 0) ? 1 : 0;
        if (existing >= 0) {
            if (sr.aps[i].rssi > items[existing].rssi) {
                items[existing].rssi = sr.aps[i].rssi;
                items[existing].auth = auth;
            }
        } else if (n_items < 24) {
            snprintf(items[n_items].ssid, sizeof(items[n_items].ssid), "%s", sr.aps[i].ssid);
            items[n_items].rssi = sr.aps[i].rssi;
            items[n_items].auth = auth;
            n_items++;
        } else {
            int worst = 0;
            for (int j = 1; j < n_items; j++) {
                if (items[j].rssi < items[worst].rssi) {
                    worst = j;
                }
            }
            if (sr.aps[i].rssi > items[worst].rssi) {
                snprintf(items[worst].ssid, sizeof(items[worst].ssid), "%s", sr.aps[i].ssid);
                items[worst].rssi = sr.aps[i].rssi;
                items[worst].auth = auth;
            }
        }
    }
    bk_wifi_scan_free_result(&sr);

    for (int i = 0; i < n_items; i++) {
        for (int j = i + 1; j < n_items; j++) {
            if (items[j].rssi > items[i].rssi) {
                prov_ap_item_t tmp = items[i];
                items[i] = items[j];
                items[j] = tmp;
            }
        }
    }

    const size_t json_cap = 2560U;
    char *json = (char *)malloc(json_cap);
    if (json == NULL) {
        send_http_resp(fd, "200 OK", "application/json", "[]");
        return;
    }
    size_t pos = 0U;
    json[pos++] = '[';
    int count = 0;
    for (int i = 0; i < n_items && count < 20; i++) {
        char esc_ssid[68];
        size_t ei = 0U;
        for (size_t si = 0U; items[i].ssid[si] != '\0' && ei + 2U < sizeof(esc_ssid); si++) {
            unsigned char ch = (unsigned char)items[i].ssid[si];
            if (ch < 0x20U) {
                continue;
            }
            if (ch == '"' || ch == '\\') {
                esc_ssid[ei++] = '\\';
            }
            esc_ssid[ei++] = (char)ch;
        }
        esc_ssid[ei] = '\0';

        /* Reserve at least 2 bytes for trailing "]\0". */
        size_t remain = (pos + 2U < json_cap) ? (json_cap - pos - 2U) : 0U;
        if (remain == 0U) {
            break;
        }
        int written = snprintf(json + pos, remain + 1U,
                               "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%d}",
                               (count > 0) ? "," : "",
                               esc_ssid, items[i].rssi, items[i].auth);
        if (written <= 0 || (size_t)written > remain) {
            break;
        }
        pos += (size_t)written;
        count++;
    }
    json[pos++] = ']';
    json[pos] = '\0';
    BK_LOGI(TAG, "scan returned %d unique APs (raw=%d)\r\n", count, sr.ap_num);
    send_http_resp(fd, "200 OK", "application/json", json);
    free(json);
}

static int recv_http_request(int fd, char *buf, size_t cap)
{
    if (buf == NULL || cap < 2U) {
        return -1;
    }
    size_t got = 0U;
    size_t expected_total = 0U;
    bool have_hdr = false;
    while (got + 1U < cap) {
        int n = recv(fd, buf + got, cap - 1U - got, 0);
        if (n <= 0) {
            break;
        }
        got += (size_t)n;
        buf[got] = '\0';
        if (!have_hdr) {
            const char *sep = strstr(buf, "\r\n\r\n");
            if (sep != NULL) {
                have_hdr = true;
                size_t hdr_len = (size_t)(sep - buf) + 4U;
                size_t clen = 0U;
                for (const char *p = buf; p < sep; ) {
                    const char *eol = strstr(p, "\r\n");
                    if (eol == NULL || eol > sep) {
                        break;
                    }
                    if ((size_t)(eol - p) > 15U &&
                        strncasecmp(p, "Content-Length:", 15) == 0) {
                        const char *v = p + 15;
                        while (v < eol && (*v == ' ' || *v == '\t')) {
                            v++;
                        }
                        unsigned long parsed = strtoul(v, NULL, 10);
                        if (parsed < cap) {
                            clen = (size_t)parsed;
                        } else {
                            clen = cap - 1U;
                        }
                        break;
                    }
                    p = eol + 2;
                }
                expected_total = hdr_len + clen;
                if (expected_total >= cap) {
                    expected_total = cap - 1U;
                }
            }
        }
        if (have_hdr && got >= expected_total) {
            break;
        }
    }
    buf[got] = '\0';
    return (int)got;
}

static void softap_http_task(void *arg)
{
    (void)arg;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(80);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        BK_LOGE(TAG, "socket() failed\r\n");
        s_running = false;
        rtos_delete_thread(NULL);
        return;
    }

    int opt = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(lfd, 4) != 0) {
        BK_LOGE(TAG, "bind/listen failed\r\n");
        close(lfd);
        s_running = false;
        rtos_delete_thread(NULL);
        return;
    }
    __atomic_store_n(&s_listen_fd, lfd, __ATOMIC_RELEASE);

    char req[1536];
    while (!s_stop_req) {
        int cur_lfd = __atomic_load_n(&s_listen_fd, __ATOMIC_ACQUIRE);
        if (cur_lfd < 0) {
            break;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(cur_lfd, &rfds);
        struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
        int sel = select(cur_lfd + 1, &rfds, NULL, NULL, &tv);
        if (sel <= 0 || !FD_ISSET(cur_lfd, &rfds)) {
            continue;
        }

        int cfd = accept(cur_lfd, NULL, NULL);
        if (cfd < 0) {
            continue;
        }
        struct timeval ctv = {.tv_sec = 2, .tv_usec = 0};
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof(ctv));
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &ctv, sizeof(ctv));

        int n = recv_http_request(cfd, req, sizeof(req));
        if (n > 0) {
            req[n] = '\0';
            if (strncmp(req, "GET / ", 6) == 0 || strncmp(req, "GET /index.html", 15) == 0) {
                send_http_resp(cfd, "200 OK", "text/html; charset=utf-8", k_portal_html);
            } else if (strncmp(req, "GET /scan", 9) == 0) {
                handle_scan_route(cfd);
            } else if (strncmp(req, "POST /configure", 15) == 0) {
                const char *body = strstr(req, "\r\n\r\n");
                char ssid[33] = {0};
                char psk[65] = {0};
                if (body != NULL &&
                    bk_softap_prov_parse_form(body + 4, (size_t)(n - (int)(body + 4 - req)),
                                              ssid, sizeof(ssid), psk, sizeof(psk)) == BK_OK) {
                    send_http_resp(cfd, "200 OK", "text/html; charset=utf-8",
                                   "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
                                   "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                                   "<title>配网成功</title><style>body{font-family:sans-serif;background:#f0f2f5;"
                                   "display:flex;justify-content:center;align-items:center;min-height:100vh;margin:0}"
                                   ".box{background:#fff;padding:28px 24px;border-radius:16px;text-align:center;"
                                   "box-shadow:0 6px 24px rgba(15,23,42,.08);max-width:340px}"
                                   "h2{color:#16a34a;margin:0 0 8px}p{color:#475569;font-size:14px;margin:0}</style>"
                                   "</head><body><div class='box'><h2>配网信息已保存</h2>"
                                   "<p>设备正在连接 Wi-Fi，请关闭此页面并在设备屏幕查看连接状态。</p>"
                                   "</div></body></html>");
                    close(cfd);
                    if (s_cfg.net != NULL) {
                        (void)bk_net_complete_provisioning(s_cfg.net, ssid, psk);
                    }
                    s_stop_req = true;
                    if (s_cfg.on_configured != NULL) {
                        s_cfg.on_configured(ssid, psk, s_cfg.user_ctx);
                    }
                    break;
                } else {
                    send_http_resp(cfd, "400 Bad Request", "text/plain", "Invalid SSID");
                }
            } else {
                char redir[128];
                int rlen = snprintf(redir, sizeof(redir),
                                    "HTTP/1.1 302 Found\r\nLocation: http://%s/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                                    s_ap_ip);
                if (rlen > 0) {
                    (void)send(cfd, redir, (size_t)rlen, 0);
                }
            }
        }
        close(cfd);
    }

    int close_lfd = __atomic_exchange_n(&s_listen_fd, -1, __ATOMIC_ACQ_REL);
    if (close_lfd >= 0) {
        close(close_lfd);
    }
    (void)bk_wifi_ap_stop();
    s_running = false;
    rtos_delete_thread(NULL);
}

bk_err_t bk_softap_prov_start(const bk_softap_prov_config_t *cfg,
                              char *out_ap_ssid,
                              size_t out_ap_ssid_cap,
                              char *out_ap_ip,
                              size_t out_ap_ip_cap)
{
    if (s_running) {
        return BK_OK;
    }
    if (cfg != NULL) {
        s_cfg = *cfg;
    } else {
        memset(&s_cfg, 0, sizeof(s_cfg));
    }

    uint8_t mac[6] = {0};
    (void)bk_wifi_ap_get_mac(mac);
    const char *prefix = (s_cfg.ap_ssid_prefix && s_cfg.ap_ssid_prefix[0]) ? s_cfg.ap_ssid_prefix : "Xiaozhi";
    char ap_ssid[33];
    snprintf(ap_ssid, sizeof(ap_ssid), "%s-%02X%02X", prefix, mac[4], mac[5]);

    netif_ip4_config_t ip4 = {0};
    snprintf(ip4.ip, sizeof(ip4.ip), "192.168.4.1");
    snprintf(ip4.mask, sizeof(ip4.mask), "255.255.255.0");
    snprintf(ip4.gateway, sizeof(ip4.gateway), "192.168.4.1");
    snprintf(ip4.dns, sizeof(ip4.dns), "192.168.4.1");
    (void)bk_netif_set_ip4_config(NETIF_IF_AP, &ip4);

    wifi_ap_config_t ap_cfg = WIFI_DEFAULT_AP_CONFIG();
    snprintf(ap_cfg.ssid, sizeof(ap_cfg.ssid), "%s", ap_ssid);
    ap_cfg.password[0] = '\0';
    ap_cfg.security = WIFI_SECURITY_NONE;
    ap_cfg.max_con = 2;

    bk_err_t err = bk_wifi_ap_set_config(&ap_cfg);
    if (err != BK_OK) {
        return err;
    }
    err = bk_wifi_ap_start();
    if (err != BK_OK) {
        return err;
    }

    netif_ip4_config_t active_ip4 = {0};
    if (bk_netif_get_ip4_config(NETIF_IF_AP, &active_ip4) == BK_OK && active_ip4.ip[0] != '\0') {
        snprintf(s_ap_ip, sizeof(s_ap_ip), "%s", active_ip4.ip);
    } else {
        snprintf(s_ap_ip, sizeof(s_ap_ip), "192.168.4.1");
    }

    if (out_ap_ssid != NULL && out_ap_ssid_cap > 0U) {
        snprintf(out_ap_ssid, out_ap_ssid_cap, "%s", ap_ssid);
    }
    if (out_ap_ip != NULL && out_ap_ip_cap > 0U) {
        snprintf(out_ap_ip, out_ap_ip_cap, "%s", s_ap_ip);
    }

    s_stop_req = false;
    s_running = true;
    if (rtos_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY, "softap_http",
                           (beken_thread_function_t)softap_http_task, 8192, NULL) != BK_OK) {
        s_running = false;
        (void)bk_wifi_ap_stop();
        return BK_FAIL;
    }

    BK_LOGI(TAG, "SoftAP started: ssid=%s ip=%s\r\n", ap_ssid, s_ap_ip);
    return BK_OK;
}

void bk_softap_prov_stop(void)
{
    s_stop_req = true;
    if (s_scan_waiting && s_scan_sem != NULL) {
        (void)rtos_set_semaphore(&s_scan_sem);
    }
    int lfd = __atomic_load_n(&s_listen_fd, __ATOMIC_ACQUIRE);
    if (lfd >= 0) {
        (void)shutdown(lfd, SHUT_RDWR);
    }
    for (int i = 0; i < 250 && s_running; ++i) {
        rtos_delay_milliseconds(10);
    }
}

bool bk_softap_prov_is_running(void)
{
    return s_running;
}

#else

bk_err_t bk_softap_prov_start(const bk_softap_prov_config_t *cfg,
                              char *out_ap_ssid,
                              size_t out_ap_ssid_cap,
                              char *out_ap_ip,
                              size_t out_ap_ip_cap)
{
    (void)cfg;
    if (out_ap_ssid != NULL && out_ap_ssid_cap > 0U) {
        snprintf(out_ap_ssid, out_ap_ssid_cap, "Xiaozhi-0000");
    }
    if (out_ap_ip != NULL && out_ap_ip_cap > 0U) {
        snprintf(out_ap_ip, out_ap_ip_cap, "192.168.4.1");
    }
    return BK_OK;
}

void bk_softap_prov_stop(void)
{
}

bool bk_softap_prov_is_running(void)
{
    return false;
}

#endif
