/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_video_push.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if BK_OF_TARGET_ARMINO
#include <components/log.h>
#include <lwip/sockets.h>
#include <os/os.h>
#include <unistd.h>
#define PUSH_CLOSE_SOCK(fd) closesocket(fd)
#define PUSH_LOGI(fmt, ...) BK_LOGI("push_srv", fmt "\r\n", ##__VA_ARGS__)
#define PUSH_LOGW(fmt, ...) BK_LOGW("push_srv", fmt "\r\n", ##__VA_ARGS__)
#define PUSH_LOGE(fmt, ...) BK_LOGE("push_srv", fmt "\r\n", ##__VA_ARGS__)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#define PUSH_CLOSE_SOCK(fd) close(fd)
#define PUSH_LOGI(fmt, ...) ((void)0)
#define PUSH_LOGW(fmt, ...) ((void)0)
#define PUSH_LOGE(fmt, ...) ((void)0)
#endif

/* shortcut: 局域网内 HTTP 明文传输，token 可能被同网段抓包，后续视需要加 HTTPS 或一次性配对码，P4 前处理 */

#define PUSH_HDR_MAX_BYTES         1024U
#define PUSH_RAW_BUF_SIZE          (PUSH_HDR_MAX_BYTES + BK_PUSH_REQ_MAX_BYTES + 1U)
#define PUSH_SOCK_TIMEOUT_SEC      2
#define PUSH_AUTH_MAX_FAILS        5U
#define PUSH_AUTH_COOLDOWN_MS      30000U
#define PUSH_PLAY_MIN_INTERVAL_MS  1000U
#define PUSH_HTTP_THREAD_STACK     8192U

struct bk_push_server {
    bk_port_mutex_t lock;
    bk_port_thread_t thread;
    volatile bool running;
    volatile bool stop_req;
    int listen_fd;

    char device_name[BK_PUSH_DEVICE_NAME_MAX_LEN + 1U];
    char device_ip[40];
    char version[24];
    char token[BK_PUSH_TOKEN_LEN + 1U];
    uint16_t cfg_port;
    uint16_t bound_port;
    bool bind_ephemeral;

    uint32_t next_session;
    uint32_t auth_fail_count;
    uint64_t auth_cooldown_until_ms;
    uint64_t last_play_ms;

    bk_push_status_t status;

    bk_push_cmd_t cmd_q[BK_PUSH_CMD_QUEUE_CAP];
    size_t cmd_head;
    size_t cmd_tail;
    size_t cmd_count;

    char *req_buf;
    bk_push_urgent_cmd_cb_t on_urgent_cmd;
    void *user_ctx;
};

static const char k_push_portal_html[] =
    "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no'>"
    "<title>视频投屏</title>"
    "<style>"
    "*{box-sizing:border-box}"
    "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI','PingFang SC','Microsoft YaHei',sans-serif;"
    "background:#f0f2f5;color:#1f2937;margin:0;padding:16px}"
    ".card{max-width:440px;margin:10px auto;background:#fff;border-radius:16px;padding:20px;"
    "box-shadow:0 6px 24px rgba(15,23,42,.08)}"
    ".hdr{display:flex;justify-content:space-between;align-items:center;margin-bottom:14px}"
    ".hdr h1{font-size:18px;margin:0;color:#0f172a}"
    ".dot{font-size:12px;color:#64748b;display:flex;align-items:center;gap:6px}"
    ".dot i{width:8px;height:8px;border-radius:50%;background:#94a3b8;display:inline-block}"
    ".dot.on i{background:#16a34a}.dot.off i{background:#dc2626}"
    "textarea{width:100%;height:96px;padding:11px 12px;border:1px solid #cbd5e1;border-radius:10px;"
    "font-size:14px;resize:none;outline:none}"
    "textarea:focus{border-color:#2563eb;box-shadow:0 0 0 3px rgba(37,99,235,.15)}"
    ".hint{font-size:12px;color:#64748b;margin:6px 0 0}"
    ".btn{width:100%;padding:12px;margin-top:12px;border:0;border-radius:10px;font-size:15px;"
    "font-weight:600;cursor:pointer;background:#2563eb;color:#fff}"
    ".btn:disabled{background:#93c5fd}"
    ".btn-sec{background:#f1f5f9;color:#334155;font-size:14px;padding:10px;margin-top:0}"
    ".btn-dng{background:#fee2e2;color:#b91c1c}"
    ".msg{margin-top:10px;font-size:13px;min-height:18px;color:#2563eb;word-break:break-all}"
    ".msg.err{color:#dc2626}"
    ".box{margin-top:16px;padding:14px;border-radius:12px;background:#f8fafc;border:1px solid #e2e8f0}"
    ".st{font-size:13px;color:#475569;margin-bottom:6px}"
    ".tt{font-size:15px;font-weight:600;color:#0f172a;margin-bottom:8px;word-break:break-all}"
    ".bar{height:6px;background:#e2e8f0;border-radius:99px;overflow:hidden;margin:8px 0}"
    ".bar span{display:block;height:100%;background:#2563eb;width:0;transition:width .3s}"
    ".tm{display:flex;justify-content:space-between;font-size:12px;color:#64748b;margin-bottom:10px}"
    ".grid{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-top:8px}"
    ".hide{display:none}"
    "</style></head><body><div class='card'>"
    "<div class='hdr'><h1 id='dn'>视频投屏</h1><div id='st' class='dot'><i></i><span id='stx'>连接中</span></div></div>"
    "<textarea id='tx' placeholder='长按粘贴 MP4 直链，点下方按钮投屏'></textarea>"
    "<div class='hint'>支持：MP4 直链（http/https 链接，路径以 .mp4 结尾）</div>"
    "<button id='go' class='btn' onclick='doPlay()'>投屏到设备</button>"
    "<div id='msg' class='msg'></div>"
    "<div id='ctl' class='box hide'>"
    "<div id='ps' class='st'></div><div id='pt' class='tt'></div>"
    "<div class='bar'><span id='pb'></span></div>"
    "<div class='tm'><span id='p0'>00:00</span><span id='p1'>00:00</span></div>"
    "<div class='grid'>"
    "<button class='btn btn-sec' onclick='ctl(\"seek\",-10000)'>-10秒</button>"
    "<button class='btn btn-sec' onclick='ctl(\"pause\",0)'>暂停</button>"
    "<button class='btn btn-sec' onclick='ctl(\"resume\",0)'>继续</button>"
    "<button class='btn btn-sec' onclick='ctl(\"seek\",10000)'>+10秒</button>"
    "<button class='btn btn-sec' onclick='ctl(\"vol\",-10)'>音量-</button>"
    "<button class='btn btn-sec' onclick='ctl(\"vol\",10)'>音量+</button>"
    "</div>"
    "<button class='btn btn-dng' onclick='ctl(\"stop\",0)'>停止播放</button>"
    "</div></div><script>"
    "var T='';(function(){var m=location.search.match(/[?&]t=([^&]+)/);"
    "if(m){T=decodeURIComponent(m[1]);try{localStorage.setItem('bk_push_t',T);}catch(e){}}"
    "else{try{T=localStorage.getItem('bk_push_t')||'';}catch(e){}}})();"
    "var EM={NO_URL:'没有在文本里找到链接，请重新复制',UNSUPPORTED_SITE:'仅支持 MP4 直链（http/https，路径以 .mp4 结尾）',"
    "CODEC_UNSUPPORTED:'该视频编码设备暂不支持，请换一个',LINK_EXPIRED:'链接已过期，正在重新获取',"
    "NET_WEAK:'网络信号较弱，缓冲中',TLS_TIME:'设备正在校准时间，请稍候',BUSY:'设备忙，请稍后再试'};"
    "var SM={NO_WIFI:'未配网',CONNECTING:'连接Wi-Fi中',READY:'待机就绪',RESOLVING:'正在获取视频...',BUFFERING:'缓冲中...',"
    "PLAYING:'播放中',REBUFFER:'网络缓冲中...',ERROR:'播放出错'};"
    "function g(id){return document.getElementById(id);}"
    "function setMsg(s,err){var e=g('msg');e.textContent=s||'';e.className='msg'+(err?' err':'');}"
    "function fmt(ms){var s=Math.floor((ms||0)/1000),m=Math.floor(s/60);s%=60;"
    "return (m<10?'0':'')+m+':'+(s<10?'0':'')+s;}"
    "function extUrl(t){var m=(t||'').match(/https?:\\/\\/[^\\s<>\"'\\u0080-\\uffff]+/i);return m?m[0]:'';}"
    "function okHost(u){try{var a=document.createElement('a');a.href=u;"
    "var p=(a.pathname||'').toLowerCase();"
    "return p.endsWith('.mp4');}"
    "catch(e){return false;}}"
    "function api(p,opt){opt=opt||{};opt.headers=opt.headers||{};opt.headers['X-Token']=T;"
    "return fetch(p,opt).then(function(r){return r.json().catch(function(){return {};}).then(function(d){return {s:r.status,d:d};});});}"
    "function doPlay(){var raw=g('tx').value.trim();var u=extUrl(raw);"
    "if(!u){setMsg(EM.NO_URL,1);return;}if(!okHost(u)){setMsg(EM.UNSUPPORTED_SITE,1);return;}"
    "g('go').disabled=true;setMsg('正在推送到设备...',0);"
    "api('/api/play',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({text:raw})})"
    ".then(function(r){g('go').disabled=false;"
    "if(r.s===202){setMsg('已推送，设备准备中...',0);poll();}"
    "else if(r.s===401){setMsg('配对码已失效，请重新扫码',1);}"
    "else{setMsg(EM[r.d.err]||('推送失败 ('+r.s+')'),1);}"
    "}).catch(function(){g('go').disabled=false;setMsg('无法连接设备，请确认在同一 Wi-Fi',1);});}"
    "function ctl(a,v){api('/api/ctl',{method:'POST',headers:{'Content-Type':'application/json'},"
    "body:JSON.stringify({act:a,v:v})}).then(function(r){if(r.s!==200)setMsg('当前状态无法操作',1);else poll();});}"
    "function poll(){api('/api/status').then(function(r){"
    "if(r.s===401){g('st').className='dot off';g('stx').textContent='请重新扫码';return;}"
    "if(r.s!==200)return;var d=r.d;g('st').className='dot on';g('stx').textContent=SM[d.state]||d.state;"
    "var act=(d.state==='RESOLVING'||d.state==='BUFFERING'||d.state==='PLAYING'||d.state==='REBUFFER');"
    "g('ctl').className=act?'box':'box hide';"
    "if(act){g('ps').textContent=(SM[d.state]||d.state)+(d.buf_pct?' ('+d.buf_pct+'%)':'');"
    "g('pt').textContent=d.title||'视频播放中';"
    "var pct=d.dur_ms>0?Math.min(100,Math.round(d.pos_ms*100/d.dur_ms)):(d.buf_pct||0);"
    "g('pb').style.width=pct+'%';g('p0').textContent=fmt(d.pos_ms);g('p1').textContent=fmt(d.dur_ms);}"
    "if(d.err){setMsg(EM[d.err]||d.err,1);}"
    "}).catch(function(){g('st').className='dot off';g('stx').textContent='设备不在线';});}"
    "api('/api/info').then(function(r){if(r.s===200&&r.d.name)g('dn').textContent=r.d.name;}).catch(function(){});"
    "poll();setInterval(poll,1000);"
    "</script></body></html>";

size_t bk_push_portal_html_size(void)
{
    return sizeof(k_push_portal_html) - 1U;
}

const char *bk_push_state_to_str(bk_push_state_t state)
{
    switch (state) {
    case BK_PUSH_STATE_NO_WIFI:    return "NO_WIFI";
    case BK_PUSH_STATE_CONNECTING: return "CONNECTING";
    case BK_PUSH_STATE_READY:      return "READY";
    case BK_PUSH_STATE_RESOLVING:  return "RESOLVING";
    case BK_PUSH_STATE_BUFFERING:  return "BUFFERING";
    case BK_PUSH_STATE_PLAYING:    return "PLAYING";
    case BK_PUSH_STATE_REBUFFER:   return "REBUFFER";
    case BK_PUSH_STATE_ERROR:      return "ERROR";
    default:                       return "ERROR";
    }
}

const char *bk_push_ctl_act_to_str(bk_push_ctl_act_t act)
{
    switch (act) {
    case BK_PUSH_CTL_PAUSE:  return "pause";
    case BK_PUSH_CTL_RESUME: return "resume";
    case BK_PUSH_CTL_SEEK:   return "seek";
    case BK_PUSH_CTL_VOL:    return "vol";
    case BK_PUSH_CTL_STOP:   return "stop";
    default:                 return "unknown";
    }
}

static bool ascii_strncasecmp_eq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0U; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool ascii_strcasecmp_eq(const char *a, const char *b)
{
    size_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
        i++;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static bool str_ends_with_ci(const char *s, size_t slen, const char *suffix)
{
    size_t suflen = strlen(suffix);
    if (slen < suflen) {
        return false;
    }
    return ascii_strncasecmp_eq(s + (slen - suflen), suffix, suflen);
}

static bool const_time_eq(const char *a, const char *b, size_t len)
{
    unsigned char diff = 0U;
    for (size_t i = 0U; i < len; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0U;
}

static void generate_random_token(char out[BK_PUSH_TOKEN_LEN + 1U])
{
    static const char k_alphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghjkmnpqrstuvwxyz";
    const size_t alpha_len = sizeof(k_alphabet) - 1U;
    uint8_t rnd[BK_PUSH_TOKEN_LEN];
    if (bk_port_get_random(rnd, sizeof(rnd)) != BK_OK) {
        uint64_t t = bk_port_get_time_ms();
        for (size_t i = 0U; i < BK_PUSH_TOKEN_LEN; i++) {
            t = t * 6364136223846793005ULL + 1442695040888963407ULL;
            rnd[i] = (uint8_t)(t >> 32U);
        }
    }
    for (size_t i = 0U; i < BK_PUSH_TOKEN_LEN; i++) {
        out[i] = k_alphabet[rnd[i] % alpha_len];
    }
    out[BK_PUSH_TOKEN_LEN] = '\0';
}

static bool is_url_stop_char(unsigned char c)
{
    if (c <= 0x20U || c >= 0x7FU) {
        return true;
    }
    return (c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\' || c == ']' || c == ')');
}

static bool is_trailing_punct(char c)
{
    return (c == '.' || c == ',' || c == ';' || c == '!' || c == '?' ||
            c == ')' || c == ']' || c == '}');
}

bk_err_t bk_push_extract_url(const char *text, char *out_url, size_t out_cap)
{
    if (text == NULL || out_url == NULL || out_cap < 16U) {
        return BK_ERR_INVALID_ARG;
    }
    out_url[0] = '\0';

    const char *p = text;
    const char *start = NULL;
    while (*p != '\0') {
        if ((ascii_strncasecmp_eq(p, "http://", 7U)) ||
            (ascii_strncasecmp_eq(p, "https://", 8U))) {
            start = p;
            break;
        }
        p++;
    }
    if (start == NULL) {
        return BK_ERR_NOT_FOUND;
    }

    size_t len = 0U;
    while (start[len] != '\0' && !is_url_stop_char((unsigned char)start[len])) {
        len++;
        if (len > BK_PUSH_URL_MAX_LEN) {
            return BK_ERR_PAYLOAD_TOO_LARGE;
        }
    }

    while (len > 0U && is_trailing_punct(start[len - 1U])) {
        len--;
    }

    size_t scheme_len = ascii_strncasecmp_eq(start, "https://", 8U) ? 8U : 7U;
    if (len <= scheme_len) {
        return BK_ERR_NOT_FOUND;
    }
    if (len >= out_cap) {
        return BK_ERR_PAYLOAD_TOO_LARGE;
    }

    memcpy(out_url, start, len);
    out_url[len] = '\0';
    return BK_OK;
}

bk_err_t bk_push_validate_url(const char *url, const char *device_ip)
{
    if (url == NULL || url[0] == '\0') {
        return BK_ERR_INVALID_ARG;
    }
    size_t len = strlen(url);
    if (len > BK_PUSH_URL_MAX_LEN) {
        return BK_ERR_PAYLOAD_TOO_LARGE;
    }

    for (size_t i = 0U; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c < 0x20U || c == 0x7FU || c == ' ') {
            return BK_ERR_INVALID_ARG;
        }
    }

    size_t scheme_len = 0U;
    if (ascii_strncasecmp_eq(url, "https://", 8U)) {
        scheme_len = 8U;
    } else if (ascii_strncasecmp_eq(url, "http://", 7U)) {
        scheme_len = 7U;
    } else {
        return BK_ERR_INVALID_ARG;
    }

    const char *auth_start = url + scheme_len;
    const char *path_start = auth_start;
    while (*path_start != '\0' && *path_start != '/' && *path_start != '?' && *path_start != '#') {
        path_start++;
    }
    size_t auth_len = (size_t)(path_start - auth_start);
    if (auth_len == 0U || auth_len >= 256U) {
        return BK_ERR_INVALID_ARG;
    }

    /* Strip optional userinfo@ */
    const char *host_start = auth_start;
    const char *at = (const char *)memchr(auth_start, '@', auth_len);
    if (at != NULL) {
        host_start = at + 1;
    }
    const char *host_end = path_start;
    if (host_start < host_end && *host_start == '[') {
        /* Reject IPv6 literals for P0 */
        return BK_ERR_NOT_SUPPORTED;
    }
    const char *colon = (const char *)memchr(host_start, ':', (size_t)(host_end - host_start));
    if (colon != NULL) {
        host_end = colon;
    }
    size_t host_len = (size_t)(host_end - host_start);
    if (host_len == 0U || host_len >= 256U) {
        return BK_ERR_INVALID_ARG;
    }

    char host[256];
    for (size_t i = 0U; i < host_len; i++) {
        host[i] = (char)tolower((unsigned char)host_start[i]);
    }
    host[host_len] = '\0';

    /* Anti-loopback: reject localhost, 127.x, 0.0.0.0, and device's own IP */
    if (strcmp(host, "localhost") == 0 ||
        strncmp(host, "127.", 4U) == 0 ||
        strcmp(host, "0.0.0.0") == 0) {
        return BK_ERR_NOT_SUPPORTED;
    }
    if (device_ip != NULL && device_ip[0] != '\0' && ascii_strcasecmp_eq(host, device_ip)) {
        return BK_ERR_NOT_SUPPORTED;
    }

    /* Only direct MP4 URLs are accepted (path before query/fragment ends with .mp4) */
    if (*path_start == '/') {
        const char *path_end = path_start;
        while (*path_end != '\0' && *path_end != '?' && *path_end != '#') {
            path_end++;
        }
        size_t path_len = (size_t)(path_end - path_start);
        if (str_ends_with_ci(path_start, path_len, ".mp4")) {
            return BK_OK;
        }
    }

    return BK_ERR_NOT_SUPPORTED;
}

static bool json_escape(const char *src, char *dst, size_t cap)
{
    if (dst == NULL || cap == 0U) {
        return false;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return true;
    }
    size_t j = 0U;
    for (size_t i = 0U; src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (j + 2U >= cap) {
                break;
            }
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c < 0x20U) {
            if (j + 6U >= cap) {
                break;
            }
            int n = snprintf(dst + j, cap - j, "\\u%04x", (unsigned int)c);
            if (n > 0) {
                j += (size_t)n;
            }
        } else {
            if (j + 1U >= cap) {
                break;
            }
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
    return true;
}

static int hex_digit(char c)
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

static const char *json_locate_value(const char *json, size_t json_len, const char *key)
{
    size_t klen = strlen(key);
    size_t i = 0U;
    while (i < json_len) {
        if (json[i] != '"') {
            i++;
            continue;
        }
        size_t start = i + 1U;
        size_t cur = start;
        while (cur < json_len && json[cur] != '"') {
            if (json[cur] == '\\' && cur + 1U < json_len) {
                cur += 2U;
            } else {
                cur++;
            }
        }
        if (cur >= json_len) {
            return NULL;
        }
        size_t found_len = cur - start;
        size_t after = cur + 1U;
        while (after < json_len && isspace((unsigned char)json[after])) {
            after++;
        }
        if (after < json_len && json[after] == ':') {
            after++;
            while (after < json_len && isspace((unsigned char)json[after])) {
                after++;
            }
            if (found_len == klen && memcmp(json + start, key, klen) == 0) {
                return json + after;
            }
        }
        i = cur + 1U;
    }
    return NULL;
}

static bool json_extract_string(const char *json, size_t json_len, const char *key,
                                char *out, size_t out_cap)
{
    if (json == NULL || key == NULL || out == NULL || out_cap == 0U) {
        return false;
    }
    const char *val = json_locate_value(json, json_len, key);
    if (val == NULL || (size_t)(val - json) >= json_len || *val != '"') {
        return false;
    }
    const char *end = json + json_len;
    const char *p = val + 1;
    size_t di = 0U;

    while (p < end && *p != '"') {
        if (*p == '\\') {
            p++;
            if (p >= end) {
                return false;
            }
            char ch = *p++;
            if (ch == 'u') {
                if (p + 4 > end) {
                    return false;
                }
                int h0 = hex_digit(p[0]);
                int h1 = hex_digit(p[1]);
                int h2 = hex_digit(p[2]);
                int h3 = hex_digit(p[3]);
                if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
                    return false;
                }
                unsigned int cp = (unsigned int)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                p += 4;
                if (cp < 0x80U) {
                    if (di + 1U >= out_cap) {
                        return false;
                    }
                    out[di++] = (char)cp;
                } else if (cp < 0x800U) {
                    if (di + 2U >= out_cap) {
                        return false;
                    }
                    out[di++] = (char)(0xC0U | (cp >> 6U));
                    out[di++] = (char)(0x80U | (cp & 0x3FU));
                } else {
                    if (di + 3U >= out_cap) {
                        return false;
                    }
                    out[di++] = (char)(0xE0U | (cp >> 12U));
                    out[di++] = (char)(0x80U | ((cp >> 6U) & 0x3FU));
                    out[di++] = (char)(0x80U | (cp & 0x3FU));
                }
            } else {
                char decoded = ch;
                if (ch == 'n') {
                    decoded = '\n';
                } else if (ch == 'r') {
                    decoded = '\r';
                } else if (ch == 't') {
                    decoded = '\t';
                } else if (ch == 'b') {
                    decoded = '\b';
                } else if (ch == 'f') {
                    decoded = '\f';
                }
                if (di + 1U >= out_cap) {
                    return false;
                }
                out[di++] = decoded;
            }
        } else {
            if (di + 1U >= out_cap) {
                return false;
            }
            out[di++] = *p++;
        }
    }

    if (p >= end || *p != '"') {
        return false;
    }
    out[di] = '\0';
    return true;
}

static bool json_extract_int32(const char *json, size_t json_len, const char *key, int32_t *out_val)
{
    if (json == NULL || key == NULL || out_val == NULL) {
        return false;
    }
    const char *val = json_locate_value(json, json_len, key);
    if (val == NULL || (size_t)(val - json) >= json_len) {
        return false;
    }
    const char *end = json + json_len;
    if (*val != '-' && !isdigit((unsigned char)*val)) {
        return false;
    }
    char num_buf[24];
    size_t ni = 0U;
    size_t ndigits = 0U;
    const char *p = val;
    if (p < end && *p == '-') {
        num_buf[ni++] = *p++;
    }
    while (p < end && isdigit((unsigned char)*p)) {
        if (ni + 1U >= sizeof(num_buf)) {
            return false; /* overlong number */
        }
        num_buf[ni++] = *p++;
        ndigits++;
    }
    if (ndigits == 0U) {
        return false;
    }
    if (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' &&
        *p != '\n' && *p != '\r') {
        return false; /* trailing garbage after number */
    }
    num_buf[ni] = '\0';
    char *endptr = NULL;
    long long v = strtoll(num_buf, &endptr, 10);
    if (endptr == num_buf || *endptr != '\0') {
        return false;
    }
    if (v < (long long)INT32_MIN || v > (long long)INT32_MAX) {
        return false; /* out of int32 range */
    }
    *out_val = (int32_t)v;
    return true;
}

static bool send_all(int fd, const char *buf, size_t len)
{
    size_t sent = 0U;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) {
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static void send_http_response(int fd, const char *status, const char *ctype,
                               const char *body, size_t body_len)
{
    char hdr[256];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %u\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        status, ctype, (unsigned)body_len);
    if (hlen > 0 && (size_t)hlen < sizeof(hdr)) {
        if (!send_all(fd, hdr, (size_t)hlen)) {
            return;
        }
    }
    if (body != NULL && body_len > 0U) {
        (void)send_all(fd, body, body_len);
    }
}

static void send_json(int fd, const char *status, const char *json)
{
    send_http_response(fd, status, "application/json; charset=utf-8",
                       json, (json != NULL) ? strlen(json) : 0U);
}

static bool get_http_header(const char *hdr_block, size_t hdr_len,
                            const char *name, char *out, size_t out_cap)
{
    size_t nlen = strlen(name);
    const char *p = hdr_block;
    const char *end = hdr_block + hdr_len;

    /* Skip request line */
    const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
    if (nl == NULL) {
        return false;
    }
    p = nl + 1;

    while (p < end) {
        const char *line_end = (const char *)memchr(p, '\n', (size_t)(end - p));
        if (line_end == NULL) {
            line_end = end;
        }
        size_t line_len = (size_t)(line_end - p);
        if (line_len > 0U && p[line_len - 1U] == '\r') {
            line_len--;
        }
        if (line_len == 0U) {
            break;
        }
        if (line_len > nlen && p[nlen] == ':' && ascii_strncasecmp_eq(p, name, nlen)) {
            const char *v = p + nlen + 1;
            const char *vend = p + line_len;
            while (v < vend && (*v == ' ' || *v == '\t')) {
                v++;
            }
            while (vend > v && (vend[-1] == ' ' || vend[-1] == '\t')) {
                vend--;
            }
            size_t vlen = (size_t)(vend - v);
            if (vlen >= out_cap) {
                vlen = out_cap - 1U;
            }
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            return true;
        }
        p = (line_end < end) ? (line_end + 1) : end;
    }
    return false;
}

static bool check_origin_matches_host(const char *hdr_block, size_t hdr_len)
{
    char origin[160] = {0};
    if (!get_http_header(hdr_block, hdr_len, "Origin", origin, sizeof(origin))) {
        return true; /* Non-browser or same-origin GET without Origin header */
    }
    char host[128] = {0};
    if (!get_http_header(hdr_block, hdr_len, "Host", host, sizeof(host))) {
        return false;
    }
    const char *ohost = origin;
    if (ascii_strncasecmp_eq(ohost, "http://", 7U)) {
        ohost += 7;
    } else if (ascii_strncasecmp_eq(ohost, "https://", 8U)) {
        ohost += 8;
    } else {
        return false;
    }
    const char *slash = strchr(ohost, '/');
    size_t olen = (slash != NULL) ? (size_t)(slash - ohost) : strlen(ohost);
    return (olen == strlen(host)) && ascii_strncasecmp_eq(ohost, host, olen);
}

static bool enqueue_cmd_locked(struct bk_push_server *srv, const bk_push_cmd_t *cmd)
{
    if (srv->cmd_count >= BK_PUSH_CMD_QUEUE_CAP) {
        /* Drop oldest to keep latest user intent responsive */
        srv->cmd_head = (srv->cmd_head + 1U) % BK_PUSH_CMD_QUEUE_CAP;
        srv->cmd_count--;
    }
    srv->cmd_q[srv->cmd_tail] = *cmd;
    srv->cmd_tail = (srv->cmd_tail + 1U) % BK_PUSH_CMD_QUEUE_CAP;
    srv->cmd_count++;
    return true;
}

static void enqueue_ctl_locked(struct bk_push_server *srv,
                               uint32_t session,
                               bk_push_ctl_act_t act,
                               int32_t val)
{
    if (srv->cmd_count >= BK_PUSH_CMD_QUEUE_CAP) {
        srv->cmd_head = (srv->cmd_head + 1U) % BK_PUSH_CMD_QUEUE_CAP;
        srv->cmd_count--;
    }
    bk_push_cmd_t *dst = &srv->cmd_q[srv->cmd_tail];
    memset(dst, 0, sizeof(*dst));
    dst->type = BK_PUSH_CMD_CTL;
    dst->session = session;
    dst->ctl_act = act;
    dst->ctl_value = val;
    srv->cmd_tail = (srv->cmd_tail + 1U) % BK_PUSH_CMD_QUEUE_CAP;
    srv->cmd_count++;
}

static int check_token_and_cooldown(struct bk_push_server *srv, const char *hdr_block, size_t hdr_len)
{
    uint64_t now = bk_port_get_time_ms();
    char tok[64] = {0};
    bool has_tok = get_http_header(hdr_block, hdr_len, "X-Token", tok, sizeof(tok));

    if (bk_port_mutex_lock(srv->lock, 1000U) != BK_OK) {
        return 503;
    }
    if (srv->auth_cooldown_until_ms > 0U && now < srv->auth_cooldown_until_ms) {
        (void)bk_port_mutex_unlock(srv->lock);
        return 429;
    }
    bool ok = has_tok &&
              strlen(tok) == BK_PUSH_TOKEN_LEN &&
              const_time_eq(tok, srv->token, BK_PUSH_TOKEN_LEN);
    if (ok) {
        srv->auth_fail_count = 0U;
        srv->auth_cooldown_until_ms = 0U;
        (void)bk_port_mutex_unlock(srv->lock);
        return 200;
    }
    srv->auth_fail_count++;
    if (srv->auth_fail_count >= PUSH_AUTH_MAX_FAILS) {
        srv->auth_fail_count = 0U;
        srv->auth_cooldown_until_ms = now + PUSH_AUTH_COOLDOWN_MS;
        (void)bk_port_mutex_unlock(srv->lock);
        return 429;
    }
    (void)bk_port_mutex_unlock(srv->lock);
    return 401;
}

static bool is_json_content_type(const char *hdr_block, size_t hdr_len)
{
    char ctype[128] = {0};
    if (!get_http_header(hdr_block, hdr_len, "Content-Type", ctype, sizeof(ctype))) {
        return false;
    }
    return ascii_strncasecmp_eq(ctype, "application/json", 16U);
}

static void handle_api_info(struct bk_push_server *srv, int fd)
{
    char name_esc[80];
    char ver_esc[48];
    bk_push_state_t st;

    if (bk_port_mutex_lock(srv->lock, 1000U) != BK_OK) {
        send_json(fd, "503 Service Unavailable", "{\"err\":\"BUSY\"}");
        return;
    }
    json_escape(srv->device_name, name_esc, sizeof(name_esc));
    json_escape(srv->version, ver_esc, sizeof(ver_esc));
    st = srv->status.state;
    (void)bk_port_mutex_unlock(srv->lock);

    char resp[320];
    snprintf(resp, sizeof(resp),
             "{\"name\":\"%s\",\"state\":\"%s\",\"ver\":\"%s\","
             "\"ok_hosts\":[\"*.mp4\"]}",
             name_esc, bk_push_state_to_str(st), ver_esc);
    send_json(fd, "200 OK", resp);
}

static void handle_api_status(struct bk_push_server *srv, int fd)
{
    bk_push_status_t snap;
    if (bk_port_mutex_lock(srv->lock, 1000U) != BK_OK) {
        send_json(fd, "503 Service Unavailable", "{\"err\":\"BUSY\"}");
        return;
    }
    snap = srv->status;
    (void)bk_port_mutex_unlock(srv->lock);

    char title_esc[BK_PUSH_TITLE_MAX_LEN * 2U + 4U];
    char err_esc[BK_PUSH_ERR_CODE_MAX_LEN * 2U + 4U];
    json_escape(snap.title, title_esc, sizeof(title_esc));

    char resp[512];
    if (snap.err[0] != '\0') {
        json_escape(snap.err, err_esc, sizeof(err_esc));
        snprintf(resp, sizeof(resp),
                 "{\"session\":%u,\"state\":\"%s\",\"title\":\"%s\","
                 "\"pos_ms\":%u,\"dur_ms\":%u,\"buf_pct\":%u,\"err\":\"%s\"}",
                 (unsigned)snap.session, bk_push_state_to_str(snap.state),
                 title_esc, (unsigned)snap.pos_ms, (unsigned)snap.dur_ms,
                 (unsigned)snap.buf_pct, err_esc);
    } else {
        snprintf(resp, sizeof(resp),
                 "{\"session\":%u,\"state\":\"%s\",\"title\":\"%s\","
                 "\"pos_ms\":%u,\"dur_ms\":%u,\"buf_pct\":%u,\"err\":null}",
                 (unsigned)snap.session, bk_push_state_to_str(snap.state),
                 title_esc, (unsigned)snap.pos_ms, (unsigned)snap.dur_ms,
                 (unsigned)snap.buf_pct);
    }
    send_json(fd, "200 OK", resp);
}

static void handle_api_play(struct bk_push_server *srv, int fd, const char *body, size_t body_len)
{
    char *raw_text = (char *)malloc(BK_PUSH_REQ_MAX_BYTES + 1U);
    if (raw_text == NULL) {
        send_json(fd, "500 Internal Server Error", "{\"err\":\"BUSY\"}");
        return;
    }

    if (!json_extract_string(body, body_len, "text", raw_text, BK_PUSH_REQ_MAX_BYTES + 1U)) {
        free(raw_text);
        send_json(fd, "400 Bad Request", "{\"err\":\"NO_URL\"}");
        return;
    }

    bk_push_cmd_t *cmd = (bk_push_cmd_t *)bk_port_calloc(
        1U, sizeof(*cmd), BK_MEM_CAP_DEFAULT, "push_cmd");
    if (cmd == NULL) {
        free(raw_text);
        send_json(fd, "500 Internal Server Error", "{\"err\":\"BUSY\"}");
        return;
    }
    bk_err_t err = bk_push_extract_url(raw_text, cmd->url, sizeof(cmd->url));
    free(raw_text);
    if (err == BK_ERR_PAYLOAD_TOO_LARGE) {
        bk_port_free(cmd);
        send_json(fd, "413 Payload Too Large", "{\"err\":\"NO_URL\"}");
        return;
    }
    if (err != BK_OK) {
        bk_port_free(cmd);
        send_json(fd, "400 Bad Request", "{\"err\":\"NO_URL\"}");
        return;
    }

    char dev_ip[40] = {0};
    uint64_t now = bk_port_get_time_ms();
    if (bk_port_mutex_lock(srv->lock, 1000U) != BK_OK) {
        bk_port_free(cmd);
        send_json(fd, "503 Service Unavailable", "{\"err\":\"BUSY\"}");
        return;
    }
    snprintf(dev_ip, sizeof(dev_ip), "%s", srv->device_ip);
    if (srv->last_play_ms > 0U && (now - srv->last_play_ms) < PUSH_PLAY_MIN_INTERVAL_MS) {
        (void)bk_port_mutex_unlock(srv->lock);
        bk_port_free(cmd);
        send_json(fd, "429 Too Many Requests", "{\"err\":\"BUSY\"}");
        return;
    }
    bk_push_urgent_cmd_cb_t urgent_cb = srv->on_urgent_cmd;
    void *urgent_ctx = srv->user_ctx;
    (void)bk_port_mutex_unlock(srv->lock);

    if (bk_push_validate_url(cmd->url, dev_ip) != BK_OK) {
        bk_port_free(cmd);
        send_json(fd, "415 Unsupported Media Type", "{\"err\":\"UNSUPPORTED_SITE\"}");
        return;
    }

    /* Notify urgent abort BEFORE enqueueing PLAY so consumer cannot reset abort before callback runs */
    if (urgent_cb != NULL) {
        urgent_cb(BK_PUSH_CMD_PLAY, (bk_push_ctl_act_t)0, urgent_ctx);
    }

    if (bk_port_mutex_lock(srv->lock, 1000U) != BK_OK) {
        bk_port_free(cmd);
        send_json(fd, "503 Service Unavailable", "{\"err\":\"BUSY\"}");
        return;
    }
    srv->last_play_ms = now;
    srv->next_session++;
    cmd->type = BK_PUSH_CMD_PLAY;
    cmd->session = srv->next_session;
    (void)enqueue_cmd_locked(srv, cmd);
    srv->status.session = cmd->session;
    srv->status.state = BK_PUSH_STATE_RESOLVING;
    srv->status.pos_ms = 0U;
    srv->status.dur_ms = 0U;
    srv->status.buf_pct = 0U;
    srv->status.err[0] = '\0';
    uint32_t sess_id = cmd->session;
    (void)bk_port_mutex_unlock(srv->lock);
    bk_port_free(cmd);

    char resp[64];
    snprintf(resp, sizeof(resp), "{\"session\":%u}", (unsigned)sess_id);
    send_json(fd, "202 Accepted", resp);
}

static void handle_api_ctl(struct bk_push_server *srv, int fd, const char *body, size_t body_len)
{
    char act_str[24] = {0};
    if (!json_extract_string(body, body_len, "act", act_str, sizeof(act_str))) {
        send_json(fd, "400 Bad Request", "{\"err\":\"INVALID_ACT\"}");
        return;
    }

    bk_push_ctl_act_t act = (bk_push_ctl_act_t)0;
    if (strcmp(act_str, "pause") == 0) {
        act = BK_PUSH_CTL_PAUSE;
    } else if (strcmp(act_str, "resume") == 0) {
        act = BK_PUSH_CTL_RESUME;
    } else if (strcmp(act_str, "seek") == 0) {
        act = BK_PUSH_CTL_SEEK;
    } else if (strcmp(act_str, "vol") == 0) {
        act = BK_PUSH_CTL_VOL;
    } else if (strcmp(act_str, "stop") == 0) {
        act = BK_PUSH_CTL_STOP;
    } else {
        send_json(fd, "400 Bad Request", "{\"err\":\"INVALID_ACT\"}");
        return;
    }

    int32_t val = 0;
    (void)json_extract_int32(body, body_len, "v", &val);

    if (bk_port_mutex_lock(srv->lock, 1000U) != BK_OK) {
        send_json(fd, "503 Service Unavailable", "{\"err\":\"BUSY\"}");
        return;
    }
    bk_push_state_t st = srv->status.state;
    uint32_t target_session = srv->status.session;
    bool allowed = (act == BK_PUSH_CTL_VOL) ||
                   (st == BK_PUSH_STATE_RESOLVING || st == BK_PUSH_STATE_BUFFERING ||
                    st == BK_PUSH_STATE_PLAYING || st == BK_PUSH_STATE_REBUFFER);
    if (!allowed) {
        (void)bk_port_mutex_unlock(srv->lock);
        send_json(fd, "409 Conflict", "{\"err\":\"INVALID_STATE\"}");
        return;
    }
    bk_push_urgent_cmd_cb_t urgent_cb = (act == BK_PUSH_CTL_STOP) ? srv->on_urgent_cmd : NULL;
    void *urgent_ctx = srv->user_ctx;
    if (urgent_cb == NULL) {
        enqueue_ctl_locked(srv, target_session, act, val);
        (void)bk_port_mutex_unlock(srv->lock);
        send_json(fd, "200 OK", "{}");
        return;
    }
    (void)bk_port_mutex_unlock(srv->lock);

    /* Invoke external urgent callback outside non-recursive srv->lock to prevent self-deadlock. */
    urgent_cb(BK_PUSH_CMD_CTL, act, urgent_ctx);

    if (bk_port_mutex_lock(srv->lock, 1000U) != BK_OK) {
        send_json(fd, "503 Service Unavailable", "{\"err\":\"BUSY\"}");
        return;
    }
    if (srv->status.session == target_session) {
        enqueue_ctl_locked(srv, target_session, act, val);
    }
    (void)bk_port_mutex_unlock(srv->lock);

    send_json(fd, "200 OK", "{}");
}

static bool read_full_http_request(int fd, char *buf, size_t buf_cap,
                                   size_t *out_hdr_len, const char **out_body,
                                   size_t *out_body_len, int *out_err_status)
{
    size_t total = 0U;
    size_t hdr_end = 0U;
    bool have_hdr = false;
    size_t content_len = 0U;
    uint64_t deadline = bk_port_get_time_ms() + (uint64_t)PUSH_SOCK_TIMEOUT_SEC * 1000ULL;

    *out_err_status = 400;

    while (bk_port_get_time_ms() <= deadline) {
        if (have_hdr && (total - hdr_end) >= content_len) {
            break;
        }
        if (total + 1U >= buf_cap) {
            *out_err_status = 413;
            return false;
        }

        ssize_t n = recv(fd, buf + total, buf_cap - 1U - total, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
        buf[total] = '\0';

        if (!have_hdr) {
            char *sep = strstr(buf, "\r\n\r\n");
            if (sep == NULL) {
                if (total > PUSH_HDR_MAX_BYTES) {
                    *out_err_status = 431;
                    return false;
                }
                continue;
            }
            have_hdr = true;
            hdr_end = (size_t)(sep - buf) + 4U;

            char cl_str[32] = {0};
            if (get_http_header(buf, hdr_end, "Content-Length", cl_str, sizeof(cl_str))) {
                char *ep = NULL;
                unsigned long cl = strtoul(cl_str, &ep, 10);
                if (ep == cl_str || *ep != '\0') {
                    *out_err_status = 400;
                    return false;
                }
                if (cl > BK_PUSH_REQ_MAX_BYTES) {
                    *out_err_status = 413;
                    return false;
                }
                content_len = (size_t)cl;
            }
        }
    }

    if (!have_hdr) {
        return false;
    }
    if ((total - hdr_end) < content_len) {
        *out_err_status = 408;
        return false;
    }

    *out_hdr_len = hdr_end;
    *out_body = buf + hdr_end;
    *out_body_len = content_len;
    return true;
}

static void handle_client(struct bk_push_server *srv, int cfd)
{
    struct timeval tv;
    tv.tv_sec = PUSH_SOCK_TIMEOUT_SEC;
    tv.tv_usec = 0;
    (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    size_t hdr_len = 0U;
    const char *body = NULL;
    size_t body_len = 0U;
    int err_status = 400;

    if (!read_full_http_request(cfd, srv->req_buf, PUSH_RAW_BUF_SIZE,
                                &hdr_len, &body, &body_len, &err_status)) {
        if (err_status == 413) {
            send_json(cfd, "413 Payload Too Large", "{\"err\":\"PAYLOAD_TOO_LARGE\"}");
        } else if (err_status == 408) {
            send_json(cfd, "408 Request Timeout", "{\"err\":\"TIMEOUT\"}");
        } else {
            send_json(cfd, "400 Bad Request", "{\"err\":\"BAD_REQUEST\"}");
        }
        return;
    }

    char method[12] = {0};
    char target[128] = {0};
    if (sscanf(srv->req_buf, "%11s %127s", method, target) != 2) {
        send_json(cfd, "400 Bad Request", "{\"err\":\"BAD_REQUEST\"}");
        return;
    }

    char path[128] = {0};
    const char *q = strchr(target, '?');
    size_t plen = (q != NULL) ? (size_t)(q - target) : strlen(target);
    if (plen >= sizeof(path)) {
        plen = sizeof(path) - 1U;
    }
    memcpy(path, target, plen);
    path[plen] = '\0';

    if (strcmp(method, "GET") == 0 && (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)) {
        send_http_response(cfd, "200 OK", "text/html; charset=utf-8",
                           k_push_portal_html, bk_push_portal_html_size());
        return;
    }

    if (strncmp(path, "/api/", 5U) != 0) {
        send_json(cfd, "404 Not Found", "{\"err\":\"NOT_FOUND\"}");
        return;
    }

    if (!check_origin_matches_host(srv->req_buf, hdr_len)) {
        send_json(cfd, "403 Forbidden", "{\"err\":\"FORBIDDEN_ORIGIN\"}");
        return;
    }

    int auth = check_token_and_cooldown(srv, srv->req_buf, hdr_len);
    if (auth == 429) {
        send_json(cfd, "429 Too Many Requests", "{\"err\":\"BUSY\"}");
        return;
    }
    if (auth != 200) {
        send_json(cfd, "401 Unauthorized", "{\"err\":\"UNAUTHORIZED\"}");
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/info") == 0) {
        handle_api_info(srv, cfd);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
        handle_api_status(srv, cfd);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/play") == 0) {
        if (!is_json_content_type(srv->req_buf, hdr_len)) {
            send_json(cfd, "415 Unsupported Media Type", "{\"err\":\"INVALID_CONTENT_TYPE\"}");
            return;
        }
        handle_api_play(srv, cfd, body, body_len);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/ctl") == 0) {
        if (!is_json_content_type(srv->req_buf, hdr_len)) {
            send_json(cfd, "415 Unsupported Media Type", "{\"err\":\"INVALID_CONTENT_TYPE\"}");
            return;
        }
        handle_api_ctl(srv, cfd, body, body_len);
    } else {
        send_json(cfd, "404 Not Found", "{\"err\":\"NOT_FOUND\"}");
    }
}

static void push_server_thread_fn(void *arg)
{
    struct bk_push_server *srv = (struct bk_push_server *)arg;

    while (!srv->stop_req) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv->listen_fd, &rfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000;
        int sel = select(srv->listen_fd + 1, &rfds, NULL, NULL, &tv);
        if (sel <= 0 || !FD_ISSET(srv->listen_fd, &rfds)) {
            continue;
        }

        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0) {
            continue;
        }
        handle_client(srv, cfd);
        PUSH_CLOSE_SOCK(cfd);
    }

    srv->running = false;
}

bk_err_t bk_push_server_create(const bk_push_server_config_t *cfg,
                               bk_push_server_handle_t *out_server)
{
    if (out_server == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    *out_server = NULL;

    struct bk_push_server *srv = (struct bk_push_server *)calloc(1U, sizeof(*srv));
    if (srv == NULL) {
        return BK_ERR_NO_MEM;
    }

    srv->req_buf = (char *)malloc(PUSH_RAW_BUF_SIZE);
    if (srv->req_buf == NULL) {
        free(srv);
        return BK_ERR_NO_MEM;
    }

    if (bk_port_mutex_create(false, &srv->lock) != BK_OK) {
        free(srv->req_buf);
        free(srv);
        return BK_ERR_NO_MEM;
    }

    srv->listen_fd = -1;
    const char *dname = (cfg != NULL && cfg->device_name != NULL && cfg->device_name[0] != '\0')
                            ? cfg->device_name
                            : "BK7259";
    const char *ver = (cfg != NULL && cfg->version != NULL && cfg->version[0] != '\0')
                          ? cfg->version
                          : "0.1.0";
    snprintf(srv->device_name, sizeof(srv->device_name), "%s", dname);
    snprintf(srv->version, sizeof(srv->version), "%s", ver);
    if (cfg != NULL && cfg->device_ip != NULL) {
        snprintf(srv->device_ip, sizeof(srv->device_ip), "%s", cfg->device_ip);
    }

    if (cfg != NULL && cfg->token != NULL && strlen(cfg->token) == BK_PUSH_TOKEN_LEN) {
        memcpy(srv->token, cfg->token, BK_PUSH_TOKEN_LEN + 1U);
    } else {
        generate_random_token(srv->token);
    }

    if (cfg != NULL) {
        srv->bind_ephemeral = cfg->bind_ephemeral_port;
        srv->cfg_port = (cfg->port != 0U || cfg->bind_ephemeral_port)
                            ? cfg->port
                            : BK_PUSH_DEFAULT_PORT;
        srv->on_urgent_cmd = cfg->on_urgent_cmd;
        srv->user_ctx = cfg->user_ctx;
    } else {
        srv->cfg_port = BK_PUSH_DEFAULT_PORT;
    }

    srv->status.state = BK_PUSH_STATE_READY;
    *out_server = srv;
    return BK_OK;
}

void bk_push_server_destroy(bk_push_server_handle_t server)
{
    if (server == NULL) {
        return;
    }
    bk_push_server_stop(server);
    if (server->lock != NULL) {
        bk_port_mutex_destroy(server->lock);
    }
    free(server->req_buf);
    free(server);
}

bk_err_t bk_push_server_start(bk_push_server_handle_t server)
{
    if (server == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (server->running) {
        return BK_OK;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        PUSH_LOGE("socket() failed");
        return BK_ERR_IO;
    }

    int opt = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(server->cfg_port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 3) != 0) {
        PUSH_LOGE("bind/listen port %u failed", (unsigned)server->cfg_port);
        PUSH_CLOSE_SOCK(fd);
        return BK_ERR_IO;
    }

    struct sockaddr_in bound;
    socklen_t blen = (socklen_t)sizeof(bound);
    if (getsockname(fd, (struct sockaddr *)&bound, &blen) == 0) {
        server->bound_port = ntohs(bound.sin_port);
    } else {
        server->bound_port = server->cfg_port;
    }

    server->listen_fd = fd;
    server->stop_req = false;
    server->running = true;

    if (bk_port_thread_create("push_http", PUSH_HTTP_THREAD_STACK,
                              push_server_thread_fn, server, &server->thread) != BK_OK) {
        server->running = false;
        PUSH_CLOSE_SOCK(server->listen_fd);
        server->listen_fd = -1;
        return BK_ERR_NO_MEM;
    }

    PUSH_LOGI("started on port %u", (unsigned)server->bound_port);
    return BK_OK;
}

void bk_push_server_stop(bk_push_server_handle_t server)
{
    if (server == NULL) {
        return;
    }
    if (server->thread != NULL) {
        server->stop_req = true;
        (void)bk_port_thread_join(server->thread);
        server->thread = NULL;
    }
    if (server->listen_fd >= 0) {
        PUSH_CLOSE_SOCK(server->listen_fd);
        server->listen_fd = -1;
    }
    server->running = false;
}

bool bk_push_server_is_running(bk_push_server_handle_t server)
{
    return (server != NULL) && server->running;
}

uint16_t bk_push_server_get_port(bk_push_server_handle_t server)
{
    return (server != NULL) ? server->bound_port : 0U;
}

bk_err_t bk_push_server_get_token(bk_push_server_handle_t server, char *out_token, size_t cap)
{
    if (server == NULL || out_token == NULL || cap <= BK_PUSH_TOKEN_LEN) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(server->lock, 1000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    memcpy(out_token, server->token, BK_PUSH_TOKEN_LEN + 1U);
    (void)bk_port_mutex_unlock(server->lock);
    return BK_OK;
}

bk_err_t bk_push_server_reset_token(bk_push_server_handle_t server, char *out_token, size_t cap)
{
    if (server == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(server->lock, 1000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    generate_random_token(server->token);
    server->auth_fail_count = 0U;
    server->auth_cooldown_until_ms = 0U;
    if (out_token != NULL && cap > BK_PUSH_TOKEN_LEN) {
        memcpy(out_token, server->token, BK_PUSH_TOKEN_LEN + 1U);
    }
    (void)bk_port_mutex_unlock(server->lock);
    return BK_OK;
}

bk_err_t bk_push_server_set_device_ip(bk_push_server_handle_t server, const char *ip_str)
{
    if (server == NULL || ip_str == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(server->lock, 1000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    snprintf(server->device_ip, sizeof(server->device_ip), "%s", ip_str);
    (void)bk_port_mutex_unlock(server->lock);
    return BK_OK;
}

bk_err_t bk_push_server_format_qr_url(bk_push_server_handle_t server, char *out_url, size_t cap)
{
    if (server == NULL || out_url == NULL || cap < 32U) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(server->lock, 1000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (server->device_ip[0] == '\0') {
        (void)bk_port_mutex_unlock(server->lock);
        return BK_ERR_INVALID_STATE;
    }
    uint16_t port = (server->bound_port != 0U) ? server->bound_port : server->cfg_port;
    int n = snprintf(out_url, cap, "http://%s:%u/?t=%s",
                     server->device_ip, (unsigned)port, server->token);
    (void)bk_port_mutex_unlock(server->lock);
    if (n < 0 || (size_t)n >= cap) {
        return BK_ERR_PAYLOAD_TOO_LARGE;
    }
    return BK_OK;
}

bk_err_t bk_push_server_set_status(bk_push_server_handle_t server, const bk_push_status_t *status)
{
    if (server == NULL || status == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(server->lock, 1000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    server->status = *status;
    server->status.title[BK_PUSH_TITLE_MAX_LEN] = '\0';
    server->status.err[BK_PUSH_ERR_CODE_MAX_LEN] = '\0';
    (void)bk_port_mutex_unlock(server->lock);
    return BK_OK;
}

bk_err_t bk_push_server_get_status(bk_push_server_handle_t server, bk_push_status_t *out_status)
{
    if (server == NULL || out_status == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(server->lock, 1000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    *out_status = server->status;
    (void)bk_port_mutex_unlock(server->lock);
    return BK_OK;
}

bk_err_t bk_push_server_poll_cmd(bk_push_server_handle_t server, bk_push_cmd_t *out_cmd)
{
    if (server == NULL || out_cmd == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(server->lock, 1000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (server->cmd_count == 0U) {
        (void)bk_port_mutex_unlock(server->lock);
        return BK_ERR_NOT_FOUND;
    }
    *out_cmd = server->cmd_q[server->cmd_head];
    server->cmd_head = (server->cmd_head + 1U) % BK_PUSH_CMD_QUEUE_CAP;
    server->cmd_count--;
    (void)bk_port_mutex_unlock(server->lock);
    return BK_OK;
}
