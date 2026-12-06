// Perlucid-cli 局域网远控协议（CLI / daemon 共享）
// 架构（知情同意设计：被控端全程可见，绿光 + 结束控制按钮，不隐藏任何敏感行为）：
//   控制端 CLI --TCP--> 被控端 perlucid_remote.exe（网络面：认证/分类/审计/转发）
//              --命名管道(协议一行不改)--> perlucid_engine.exe（执行面：UIA/鼠标/绿光）
// wire 协议（所有消息帧 = [4字节小端长度][payload]）：
//   1) S→C 帧文本 "PERLUCID1 <salthex> <noncehex>"
//   2) C→S 帧文本 64 hex 字符 T = SHA256(H字节 || nonce字节)，其中 H = SHA256(utf8密码 || salt字节)
//      （auth.dat 存 salt+H，不存明文；nonce 防重放）
//   3) C→S 帧文本 "auto"（观察/操控，引擎命令逐条分类审计）或 "shell"（命令行，需 daemon 开启 --shell）
//   4) S→C 帧文本 "OK" / "ERR <原因>"
//   5) auto 会话循环: C→S 帧二进制 EgRequest → S→C 帧 [1字节ok][utf8文本]
//      shell 会话循环: C→S 帧utf8命令 → 同上
// 命令分类（只读 observe / 操控 control / 未知拒绝）由 daemon 逐条判定并写审计日志
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <cstdint>
#include <string>
#include <vector>

#define EG_REMOTE_TCP_PORT_DEFAULT 3779  // 远控 TCP 监听（默认仅 127.0.0.1，--lan 绑 0.0.0.0）
#define EG_REMOTE_UDP_PORT         3778  // UDP 发现 beacon
#define EG_REMOTE_BANNER           "PERLUCID1"

// ---- SHA-256（wincrypt，advapi32）----
inline bool EgSha256(const BYTE* data, size_t len, BYTE out[32]) {
    HCRYPTPROV hProv = 0;
    HCRYPTHASH hHash = 0;
    bool ok = false;
    if (CryptAcquireContextW(&hProv, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
        if (CryptCreateHash(hProv, CALG_SHA_256, 0, 0, &hHash)) {
            if (CryptHashData(hHash, data, (DWORD)len, 0)) {
                DWORD sz = 32;
                ok = CryptGetHashParam(hHash, HP_HASHVAL, out, &sz, 0) && sz == 32;
            }
            CryptDestroyHash(hHash);
        }
        CryptReleaseContext(hProv, 0);
    }
    return ok;
}
inline bool EgSha256(const std::string& s, BYTE out[32]) { return EgSha256((const BYTE*)s.data(), s.size(), out); }

inline std::string EgHexEncode(const BYTE* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s(n * 2, '0');
    for (size_t i = 0; i < n; i++) { s[i * 2] = d[p[i] >> 4]; s[i * 2 + 1] = d[p[i] & 15]; }
    return s;
}
inline bool EgHexDecode(const std::string& hex, std::vector<BYTE>& out) {
    if (hex.size() % 2) return false;
    out.clear(); out.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = hex[i] <= '9' ? hex[i] - '0' : (hex[i] | 32) - 'a' + 10;
        int lo = hex[i + 1] <= '9' ? hex[i + 1] - '0' : (hex[i + 1] | 32) - 'a' + 10;
        if (hi < 0 || hi > 15 || lo < 0 || lo > 15) return false;
        out.push_back((BYTE)(hi * 16 + lo));
    }
    return true;
}

// ---- 帧收发（4字节小端长度 + payload）----
inline bool EgFrameSend(SOCKET s, const void* data, uint32_t len) {
    BYTE hdr[4] = { (BYTE)len, (BYTE)(len >> 8), (BYTE)(len >> 16), (BYTE)(len >> 24) };
    uint32_t done = 0;
    // 小端直接写
    hdr[0] = (BYTE)(len & 0xFF); hdr[1] = (BYTE)((len >> 8) & 0xFF);
    hdr[2] = (BYTE)((len >> 16) & 0xFF); hdr[3] = (BYTE)((len >> 24) & 0xFF);
    if (send(s, (const char*)hdr, 4, 0) != 4) return false;
    const char* p = (const char*)data;
    while (done < len) {
        int n = send(s, p + done, (int)(len - done), 0);
        if (n <= 0) return false;
        done += (uint32_t)n;
    }
    return true;
}
inline bool EgFrameSendText(SOCKET s, const std::string& text) { return EgFrameSend(s, text.data(), (uint32_t)text.size()); }
// recv 一帧；maxLen 防恶意大帧（0 = 默认 1MB）
inline bool EgFrameRecv(SOCKET s, std::vector<char>& buf, uint32_t maxLen = 0) {
    if (!maxLen) maxLen = 1u << 20;
    BYTE hdr[4];
    uint32_t got = 0;
    while (got < 4) {
        int n = recv(s, (char*)hdr + got, 4 - (int)got, 0);
        if (n <= 0) return false;
        got += (uint32_t)n;
    }
    uint32_t len = hdr[0] | (hdr[1] << 8) | (hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
    if (len > maxLen) return false;
    buf.resize(len);
    got = 0;
    while (got < len) {
        int n = recv(s, len ? buf.data() + got : NULL, (int)(len - got), 0);
        if (n <= 0) return false;
        got += (uint32_t)n;
    }
    return true;
}

// ---- 命令分类：0=observe(只读) 1=control(操控) -1=未知(拒绝) ----
inline int EgRemoteClassify(const char* cmd) {
    static const char* const observe[] = {
        "ping", "windows", "children", "snap", "images", "getimg", "gettext", "tree", "find",
        "waitfor", "modlist", "cdptabs", "cdptext", "cdpfind", "cdpshot", NULL };
    static const char* const control[] = {
        "activate", "front", "click", "drag", "dragat", "clickat", "setval", "send", "sendpost",
        "move", "scroll", "js", "cdp", "cdpf", "cdpclick", "cdpdrag", "cdptype", "cdpactivate",
        "winmove", "winresize", "winmin", "winrestore", "modexec", "telluser", "stop", "restart", NULL };
    for (int i = 0; observe[i]; i++) if (strcmp(cmd, observe[i]) == 0) return 0;
    for (int i = 0; control[i]; i++) if (strcmp(cmd, control[i]) == 0) return 1;
    return -1;
}
inline const char* EgRemoteClassName(int cls) { return cls == 0 ? "observe" : (cls == 1 ? "control" : "unknown"); }

// ---- 审计日志（追加一行，带本地时间）----
inline void EgRemoteAudit(const wchar_t* logPath, const std::string& line) {
    HANDLE f = CreateFileW(logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st; GetLocalTime(&st);
    char ts[64];
    _snprintf(ts, 63, "%04u-%02u-%02u %02u:%02u:%02u ", st.wYear, st.wMonth, st.wDay,
              st.wHour, st.wMinute, st.wSecond);
    std::string full = ts + line + "\r\n";
    DWORD wr = 0;
    WriteFile(f, full.data(), (DWORD)full.size(), &wr, NULL);
    CloseHandle(f);
}
