// EasyGUI-core.dll CDP 客户端实现
// 链路: HTTP GET /json 找 webSocketDebuggerUrl -> WS 握手 ->
//       Runtime.evaluate(expression) -> 解析回包 value
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "cdp_client.h"
#include "uia_engine.h"

#pragma comment(lib, "ws2_32.lib")

static const char* CDP_HOST = "127.0.0.1";
static const char* CDP_PORT = "9222";
#define CDP_RECV_TIMEOUT_MS 120000  // Desmos 重算大量表达式时主线程可忙数十秒

// ---------------- 基础 socket 工具 ----------------
static SOCKET CdpConnect(const char* port) {
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return INVALID_SOCKET;
    addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(CDP_HOST, port, &hints, &res) != 0 || !res) return INVALID_SOCKET;
    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) { freeaddrinfo(res); return INVALID_SOCKET; }
    if (connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
        freeaddrinfo(res); closesocket(s); return INVALID_SOCKET;
    }
    freeaddrinfo(res);
    DWORD tv = CDP_RECV_TIMEOUT_MS;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));
    return s;
}

static bool SendAll(SOCKET s, const char* p, int len) {
    int done = 0;
    while (done < len) {
        int n = send(s, p + done, len - done, 0);
        if (n <= 0) return false;
        done += n;
    }
    return true;
}

// 收满 len 字节
static bool RecvAll(SOCKET s, char* p, int len) {
    int got = 0;
    while (got < len) {
        int n = recv(s, p + got, len - got, 0);
        if (n <= 0) return false;
        got += n;
    }
    return true;
}

// 读 HTTP 响应（整块 recv 循环；recv 微小块会触发超时异常行为，禁用）
static bool RecvHttpHeader(SOCKET s, std::string& hdr) {
    char buf[4096];
    int n = recv(s, buf, sizeof(buf), 0);
    if (n <= 0) return false;
    hdr.assign(buf, n);
    return true;
}

// ---------------- base64（握手 key 用） ----------------
static std::string B64Encode(const unsigned char* data, size_t len) {
    static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = data[i] << 16 | (i + 1 < len ? data[i + 1] << 8 : 0) | (i + 2 < len ? data[i + 2] : 0);
        out += tbl[(v >> 18) & 63];
        out += tbl[(v >> 12) & 63];
        out += (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        out += (i + 2 < len) ? tbl[v & 63] : '=';
    }
    return out;
}

// ---------------- JSON 小工具 ----------------
// 在 s 中查找 key 对应的 JSON 字符串值（返回反转义后的 UTF-8）
static bool JsonGetString(const std::string& s, const char* key, std::string& val) {
    std::string pat = std::string("\"") + key + "\":";
    size_t p = s.find(pat);
    if (p == std::string::npos) return false;
    p += pat.size();
    while (p < s.size() && s[p] == ' ') p++;
    if (p >= s.size() || s[p] != '"') return false;
    p++;
    val.clear();
    while (p < s.size()) {
        char c = s[p];
        if (c == '\\') {
            p++;
            if (p >= s.size()) break;
            char e = s[p];
            switch (e) {
            case '"': val += '"'; break;
            case '\\': val += '\\'; break;
            case '/': val += '/'; break;
            case 'n': val += '\n'; break;
            case 't': val += '\t'; break;
            case 'r': val += '\r'; break;
            case 'b': val += '\b'; break;
            case 'f': val += '\f'; break;
            case 'u': {
                if (p + 4 < s.size()) {
                    wchar_t w = (wchar_t)strtol(s.substr(p + 1, 4).c_str(), NULL, 16);
                    val += EgWideToUtf8(&w, 1);
                    p += 4;
                }
                break;
            }
            }
            p++;
        }
        else if (c == '"') return true;
        else { val += c; p++; }
    }
    return false;
}

static std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) { char b[8]; snprintf(b, 8, "\\u%04x", c); out += b; }
            else out += (char)c;
        }
    }
    return out;
}

// ---------------- 目标发现：GET /json ----------------
struct CdpTarget { std::string url; std::string wsUrl; };

static bool HttpGetJson(const std::string& path, std::string& body) {
    SOCKET s = CdpConnect(CDP_PORT);
    if (s == INVALID_SOCKET) { EgLog("cdp http: connect failed err=%lu", WSAGetLastError()); return false; }
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1:9222\r\nConnection: close\r\n\r\n";
    {
        char hex[80] = "";
        for (int i = 0; i < 24 && i < (int)req.size(); i++) snprintf(hex + i * 3, 4, "%02X ", (unsigned char)req[i]);
        EgLog("cdp http: req_len=%u fd=%llu hex=%s", (unsigned)req.size(), (unsigned long long)s, hex);
    }
    int sent = SendAll(s, req.c_str(), (int)req.size()) ? req.size() : -1;
    EgLog("cdp http: sent=%d", sent);
    if (sent < 0) { EgLog("cdp http: send failed err=%d", WSAGetLastError()); closesocket(s); return false; }
    std::string all, hdr;
    {
        char t[8192];
        int tn;
        while ((tn = recv(s, t, sizeof(t), 0)) > 0) all.append(t, tn);
        EgLog("cdp http: total=%d err=%d", (int)all.size(), WSAGetLastError());
    }
    closesocket(s);
    size_t p = all.find("\r\n\r\n");
    if (p == std::string::npos) return false;
    body = all.substr(p + 4);
    return !body.empty();
}

// 解析 /json 列表，收集 type=page 的目标（对象间无嵌套，按 {} 切分）
static bool ParseTargets(const std::string& json, std::vector<CdpTarget>& out) {
    int depth = 0;
    size_t objStart = std::string::npos;
    for (size_t i = 0; i < json.size(); i++) {
        char c = json[i];
        if (c == '{') {
            if (depth == 0) objStart = i;
            depth++;
        }
        else if (c == '}') {
            if (depth > 0) {
                depth--;
                if (depth == 0 && objStart != std::string::npos) {
                    std::string obj = json.substr(objStart, i - objStart + 1);
                    std::string type, url, ws;
                    JsonGetString(obj, "type", type);
                    JsonGetString(obj, "url", url);
                    JsonGetString(obj, "webSocketDebuggerUrl", ws);
                    if (type == "page" && !ws.empty() && url.rfind("devtools:", 0) != 0)
                        out.push_back({ url, ws });
                    objStart = std::string::npos;
                }
            }
        }
    }
    return !out.empty();
}

// ---------------- WebSocket 帧收发 ----------------
static void WsMask(char* p, int len, unsigned mask) {
    unsigned char m[4] = { (unsigned char)(mask >> 24), (unsigned char)(mask >> 16),
                           (unsigned char)(mask >> 8), (unsigned char)mask };
    for (int i = 0; i < len; i++) p[i] ^= m[i & 3];
}

// 发送 FIN+TEXT 帧（client 帧必须 masked）
static bool WsSendText(SOCKET s, const std::string& payload) {
    std::string frame;
    frame.push_back((char)0x81); // FIN + opcode text
    size_t len = payload.size();
    unsigned mask = 0;
    LARGE_INTEGER li; QueryPerformanceCounter(&li);
    mask = (unsigned)(li.LowPart ^ li.HighPart ^ (unsigned)(len << 7)) | 1u;
    if (len < 126) {
        frame.push_back((char)(0x80 | len));
    }
    else if (len < 65536) {
        frame.push_back((char)(0x80 | 126));
        frame.push_back((char)(len >> 8));
        frame.push_back((char)(len & 0xFF));
    }
    else {
        frame.push_back((char)(0x80 | 127));
        unsigned long long v = len;
        for (int i = 7; i >= 0; i--) frame.push_back((char)((v >> (8 * i)) & 0xFF));
    }
    unsigned char mb[4] = { (unsigned char)(mask >> 24), (unsigned char)(mask >> 16),
                            (unsigned char)(mask >> 8), (unsigned char)mask };
    frame.append((const char*)mb, 4);
    frame.append(payload);
    WsMask(&frame[frame.size() - len], (int)len, mask);
    return SendAll(s, frame.data(), (int)frame.size());
}

// 接收一帧；返回 opcode，payload 输出。自动响应 ping（内部递归一次）
static int WsRecvFrame(SOCKET s, std::string& payload) {
    char hdr[2];
    if (!RecvAll(s, hdr, 2)) return -1;
    int opcode = hdr[0] & 0x0F;
    bool masked = (hdr[1] & 0x80) != 0;
    unsigned long long len = hdr[1] & 0x7F;
    if (len == 126) {
        char e[2];
        if (!RecvAll(s, e, 2)) return -1;
        len = ((unsigned char)e[0] << 8) | (unsigned char)e[1];
    }
    else if (len == 127) {
        char e[8];
        if (!RecvAll(s, e, 8)) return -1;
        len = 0;
        for (int i = 0; i < 8; i++) len = (len << 8) | (unsigned char)e[i];
    }
    unsigned char mask[4] = { 0 };
    if (masked && !RecvAll(s, (char*)mask, 4)) return -1;
    payload.clear();
    payload.resize((size_t)len);
    if (len > 0 && !RecvAll(s, &payload[0], (int)len)) return -1;
    if (masked) {
        for (size_t i = 0; i < payload.size(); i++) payload[i] ^= mask[i & 3];
    }
    // ping -> 回 pong 后继续读下一帧
    if (opcode == 0x9) {
        std::string pong; pong.push_back((char)0x8A); pong.push_back((char)0x80);
        pong.append("\0\0\0\0", 4);
        SendAll(s, pong.data(), (int)pong.size());
        return WsRecvFrame(s, payload);
    }
    return opcode;
}

// ---------------- 核心：WS 请求-响应 ----------------
static bool CdpRoundTrip(const std::string& wsUrl, const std::string& payload, std::string& resp, std::string& err) {
    // wsUrl 形如 ws://127.0.0.1:9222/devtools/page/<id>
    std::string path = "/";
    {
        size_t p = wsUrl.find("://");
        if (p == std::string::npos) { err = "bad ws url"; return false; }
        size_t slash = wsUrl.find('/', p + 3);
        if (slash != std::string::npos) path = wsUrl.substr(slash);
    }
    SOCKET s = CdpConnect(CDP_PORT);
    if (s == INVALID_SOCKET) { err = "无法连接 127.0.0.1:9222（浏览器需带 --remote-debugging-port=9222 启动）"; return false; }

    // 握手
    unsigned char keyraw[16];
    LARGE_INTEGER li; QueryPerformanceCounter(&li);
    srand((unsigned)(li.LowPart ^ GetCurrentProcessId()));
    for (int i = 0; i < 16; i++) keyraw[i] = (unsigned char)(rand() & 0xFF);
    std::string key = B64Encode(keyraw, 16);
    std::string hs = "GET " + path + " HTTP/1.1\r\n"
                     "Host: 127.0.0.1:9222\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: " + key + "\r\n"
                     "Sec-WebSocket-Version: 13\r\n\r\n";
    if (!SendAll(s, hs.c_str(), (int)hs.size())) { closesocket(s); err = "ws handshake send failed"; return false; }
    std::string hdr;
    if (!RecvHttpHeader(s, hdr) || hdr.find("101") == std::string::npos) {
        closesocket(s); err = "ws handshake failed: " + hdr.substr(0, 120); return false;
    }

    if (!WsSendText(s, payload)) { closesocket(s); err = "ws send failed"; return false; }

    // 收响应：等包含 "id":1 的文本帧（处理 continuation 分片）
    resp.clear();
    for (int guard = 0; guard < 4096; guard++) {
        std::string fr;
        int op = WsRecvFrame(s, fr);
        if (op == 0x8) { closesocket(s); err = "ws closed by peer"; return false; }
        if (op < 0) { closesocket(s); err = "ws recv timeout/error"; return false; }
        if (op == 0x1 || op == 0x0) {
            resp += fr;
            if (resp.find("\"id\":1") != std::string::npos) break;
        }
    }
    closesocket(s);
    if (resp.empty()) { err = "no ws response"; return false; }
    return true;
}

static bool CdpEvaluate(const std::string& wsUrl, const std::string& code, std::string& out) {
    std::string payload = "{\"id\":1,\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\""
                          + JsonEscape(code) + "\",\"returnByValue\":true,\"userGesture\":true}}";
    std::string resp, err;
    if (!CdpRoundTrip(wsUrl, payload, resp, err)) { out = err; return false; }

    // 解析：优先 exceptionDetails
    if (resp.find("exceptionDetails") != std::string::npos) {
        std::string text, desc;
        if (JsonGetString(resp, "text", text)) {
            JsonGetString(resp, "description", desc);
            out = "[JS异常] " + text + (desc.empty() ? "" : (": " + desc.substr(0, 800)));
            return false;
        }
    }
    // 提取 result.value（字符串/数字/布尔），失败则原样返回
    size_t rv = resp.find("\"result\":");
    std::string val;
    if (rv != std::string::npos && JsonGetString(resp.substr(rv), "value", val)) {
        out = val;
        return true;
    }
    // value 是非字符串（数字/对象等）时 JsonGetString 会失败——截取原始回包
    size_t vp = resp.find("\"value\":");
    if (vp != std::string::npos) {
        std::string v = resp.substr(vp + 8, 800);
        // 去掉尾部其余字段
        size_t tail = v.find(",\"sessionId\"");
        if (tail != std::string::npos) v = v.substr(0, tail);
        out = "[value] " + v;
        return true;
    }
    out = "[raw] " + resp.substr(0, 800);
    return true;
}

// ---------------- base64 解码（截图落盘用） ----------------
static bool B64Decode(const std::string& in, std::vector<unsigned char>& out) {
    static int tbl[256];
    static bool init = false;
    if (!init) {
        const char* ch = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 256; i++) tbl[i] = -1;
        for (int i = 0; i < 64; i++) tbl[(unsigned char)ch[i]] = i;
        init = true;
    }
    out.clear();
    out.reserve(in.size() / 4 * 3);
    unsigned v = 0;
    int bits = 0;
    for (unsigned char c : in) {
        if (c == '=' || c == '\n' || c == '\r') continue;
        int d = tbl[c];
        if (d < 0) return false;
        v = (v << 6) | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((unsigned char)((v >> bits) & 0xFF));
        }
    }
    return !out.empty();
}

// ---------------- 对外接口 ----------------
static bool PickTarget(const std::string& urlMatch, CdpTarget& t, std::string& err) {
    std::string body;
    if (!HttpGetJson("/json", body)) {
        err = "CDP 端口不可达：请用 msedge --remote-debugging-port=9222 重启浏览器";
        return false;
    }
    std::vector<CdpTarget> targets;
    if (!ParseTargets(body, targets)) {
        err = "CDP 未发现任何 page 目标";
        return false;
    }
    if (!urlMatch.empty() && urlMatch != "~") {
        for (auto& x : targets) {
            if (x.url.find(urlMatch) != std::string::npos) { t = x; return true; }
        }
        err = "未找到 URL 包含 \"" + urlMatch + "\" 的标签页（共 " + std::to_string(targets.size()) + " 个）";
        return false;
    }
    t = targets[0];
    return true;
}

bool EgCmdCdp(const std::string& urlMatch, const std::string& code, std::string& out) {
    if (code.empty()) { out = "用法: cdp [url匹配子串] \"js代码\""; return false; }
    CdpTarget t;
    std::string err;
    if (!PickTarget(urlMatch, t, err)) { out = err; return false; }
    EgLog("cdp target=%s code_len=%u", t.url.c_str(), (unsigned)code.size());
    bool ok = CdpEvaluate(t.wsUrl, code, out);
    EgLog("cdp ok=%d out=%.120s", ok ? 1 : 0, out.c_str());
    return ok;
}

bool EgCmdCdpFile(const std::string& filePath, const std::string& urlMatch, std::string& out) {
    if (filePath.empty() || filePath == "~") { out = "用法: cdpf \"js文件路径\" [url匹配子串]"; return false; }
    HANDLE f = CreateFileW(EgUtf8ToWide(filePath).c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { out = "无法打开文件: " + filePath; return false; }
    std::string code;
    char buf[65536];
    DWORD rd = 0;
    while (ReadFile(f, buf, sizeof(buf), &rd, NULL) && rd > 0) code.append(buf, rd);
    CloseHandle(f);
    // 去 UTF-8 BOM
    if (code.size() >= 3 && (unsigned char)code[0] == 0xEF && (unsigned char)code[1] == 0xBB && (unsigned char)code[2] == 0xBF)
        code.erase(0, 3);
    // 去注释行与空行（// 开头的行），减小 payload
    std::string cleaned;
    size_t pos = 0;
    while (pos < code.size()) {
        size_t eol = code.find('\n', pos);
        if (eol == std::string::npos) eol = code.size();
        std::string line = code.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t first = line.find_first_not_of(" \t");
        if (line.empty() || first == std::string::npos) continue;
        if (line[first] == '/' && first + 1 < line.size() && line[first + 1] == '/') continue;
        cleaned += line;
        cleaned += '\n';
    }
    if (cleaned.empty()) cleaned = code;
    while (!cleaned.empty() && (cleaned.back() == '\n' || cleaned.back() == '\r')) cleaned.pop_back();
    return EgCmdCdp(urlMatch, cleaned, out);
}

bool EgCmdCdpShot(const std::string& savePath, const std::string& urlMatch, std::string& out) {
    if (savePath.empty() || savePath == "~") { out = "用法: cdpshot \"保存路径.png\" [url匹配子串]"; return false; }
    CdpTarget t;
    std::string err;
    if (!PickTarget(urlMatch, t, err)) { out = err; return false; }
    std::string payload = "{\"id\":1,\"method\":\"Page.captureScreenshot\",\"params\":{\"format\":\"png\"}}";
    std::string resp;
    if (!CdpRoundTrip(t.wsUrl, payload, resp, err)) { out = err; return false; }
    std::string b64;
    if (!JsonGetString(resp, "data", b64)) { out = "截图响应无 data 字段: " + resp.substr(0, 200); return false; }
    std::vector<unsigned char> png;
    if (!B64Decode(b64, png)) { out = "base64 解码失败"; return false; }
    HANDLE f = CreateFileW(EgUtf8ToWide(savePath).c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { out = "无法写入文件: " + savePath; return false; }
    DWORD wr = 0;
    WriteFile(f, png.data(), (DWORD)png.size(), &wr, NULL);
    CloseHandle(f);
    out = "[OK] 已保存 " + std::to_string(png.size()) + " 字节 -> " + savePath;
    return true;
}

// ---------------- CLI 本地直调导出（CDP 属用户会话操作，不走 SYSTEM 服务网络） ----------------
static void CopyOut(const std::string& out, char* buf, int bufLen) {
    if (buf && bufLen > 0) {
        strncpy(buf, out.c_str(), bufLen - 1);
        buf[bufLen - 1] = '\0';
    }
}

extern "C" __declspec(dllexport) int __cdecl EgCdpCall(const char* urlMatch, const char* code, char* outBuf, int bufLen) {
    std::string out;
    bool ok = EgCmdCdp(urlMatch ? urlMatch : "", code ? code : "", out);
    CopyOut(out, outBuf, bufLen);
    return ok ? 1 : 0;
}

extern "C" __declspec(dllexport) int __cdecl EgCdpFileCall(const char* filePath, const char* urlMatch, char* outBuf, int bufLen) {
    std::string out;
    bool ok = EgCmdCdpFile(filePath ? filePath : "", urlMatch ? urlMatch : "", out);
    CopyOut(out, outBuf, bufLen);
    return ok ? 1 : 0;
}

extern "C" __declspec(dllexport) int __cdecl EgCdpShotCall(const char* savePath, const char* urlMatch, char* outBuf, int bufLen) {
    std::string out;
    bool ok = EgCmdCdpShot(savePath ? savePath : "", urlMatch ? urlMatch : "", out);
    CopyOut(out, outBuf, bufLen);
    return ok ? 1 : 0;
}
