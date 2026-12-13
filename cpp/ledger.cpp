// ledger.cpp - zero-dependency C++ implementation of the Ledger journal lookup.
//
// Part of Basalt-Ledger-KV-CPP-RTX40.
// Port of `recall/restore.py` from bishikira/Basalt-Ledger-KV (Apache-2.0);
// see NOTICE for attribution. This file is Apache-2.0 as well.
//
// Design goals: no third-party libraries, mmap instead of read (page cache is
// shared, RSS stays small), static CRT, tiny binary.
//
// Commands:
//   ledger stats    <journal>
//   ledger key      <journal> <key> [first|last|all]
//   ledger line     <journal> <n>
//   ledger question <journal> <text>
//   ledger verify   <journal>
//   ledger dump     <journal>
//   ledger ask      <journal> <question> [host:port] [max_tokens]
//   ledger bench    <journal> <cases.json> [host:port] [limit]   (readback arm)
//   ledger benchfull <journal> <cases.json> [host:port] [limit]  (full-KV arm)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <io.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <algorithm>

#pragma comment(lib, "ws2_32.lib")

// ---------------------------------------------------------------------------
// SHA-256 (small, no dependencies)
// ---------------------------------------------------------------------------
struct Sha256 {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint64_t len = 0;
    unsigned char buf[64];
    size_t bufLen = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void block(const unsigned char* p) {
        static const uint32_t K[64] = {
            0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
            0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
            0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
            0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
            0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
            0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
            0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
            0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i-15], 7) ^ rotr(w[i-15], 18) ^ (w[i-15] >> 3);
            uint32_t s1 = rotr(w[i-2], 17) ^ rotr(w[i-2], 19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e,6) ^ rotr(e,11) ^ rotr(e,25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a,2) ^ rotr(a,13) ^ rotr(a,22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }

    void update(const void* data, size_t n) {
        const unsigned char* p = (const unsigned char*)data;
        len += n;
        if (bufLen) {
            size_t take = std::min(n, 64 - bufLen);
            memcpy(buf + bufLen, p, take);
            bufLen += take; p += take; n -= take;
            if (bufLen == 64) { block(buf); bufLen = 0; }
        }
        while (n >= 64) { block(p); p += 64; n -= 64; }
        if (n) { memcpy(buf, p, n); bufLen = n; }
    }

    std::string hex() {
        uint64_t bits = len * 8;
        unsigned char pad = 0x80;
        update(&pad, 1);
        unsigned char zero = 0;
        while (bufLen != 56) update(&zero, 1);
        unsigned char lenbe[8];
        for (int i = 0; i < 8; ++i) lenbe[i] = (unsigned char)(bits >> (56 - 8*i));
        update(lenbe, 8);
        static const char* d = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (int i = 0; i < 8; ++i)
            for (int s = 28; s >= 0; s -= 4) out.push_back(d[(h[i] >> s) & 0xf]);
        return out;
    }
};

// ---------------------------------------------------------------------------
// Identifier scanner: same semantics as the reference regex
//   (?<![A-Za-z0-9_-])[A-Za-z][A-Za-z0-9_]*(?:-[A-Za-z0-9_]+){2,}(?![A-Za-z0-9_-])
// ---------------------------------------------------------------------------
static inline bool isAlpha(unsigned char c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; }
static inline bool isWord(unsigned char c) {
    return isAlpha(c) || (c >= '0' && c <= '9') || c == '_';
}
static inline bool isBoundary(unsigned char c) { return isWord(c) || c == '-'; }

static void findIdents(const char* s, size_t n, std::vector<std::pair<uint32_t, uint32_t>>& out) {
    out.clear();
    size_t i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (!isAlpha(c) || (i > 0 && isBoundary((unsigned char)s[i-1]))) { ++i; continue; }
        size_t j = i + 1;
        while (j < n && isWord((unsigned char)s[j])) ++j;
        size_t k = j;
        int segments = 0;
        while (k < n && s[k] == '-') {
            size_t m = k + 1;
            while (m < n && isWord((unsigned char)s[m])) ++m;
            if (m == k + 1) break;
            ++segments;
            k = m;
        }
        bool endOk = (k >= n) || !isBoundary((unsigned char)s[k]);
        if (segments >= 2 && endOk) { out.emplace_back((uint32_t)i, (uint32_t)k); i = k; }
        else ++i;
    }
}

// ---------------------------------------------------------------------------
// Archive: mmap + line offsets + inverted index (string_view into the map)
// ---------------------------------------------------------------------------
struct Archive {
    HANDLE hFile = INVALID_HANDLE_VALUE;
    HANDLE hMap = nullptr;
    const char* base = nullptr;
    size_t size = 0;
    std::vector<uint32_t> offs;   // line start offsets, sentinel = size
    std::unordered_map<std::string_view, std::vector<uint32_t>> hits;

    bool open(const std::wstring& path) {
        hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER li;
        if (!GetFileSizeEx(hFile, &li)) return false;
        size = (size_t)li.QuadPart;
        hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!hMap) return false;
        base = (const char*)MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
        if (!base) return false;

        offs.reserve(size / 40 + 16);
        hits.reserve(1 << 16);
        std::vector<std::pair<uint32_t, uint32_t>> spans;
        size_t start = 0;
        uint32_t idx = 0;
        while (start < size) {
            const char* nl = (const char*)memchr(base + start, '\n', size - start);
            size_t end = nl ? (size_t)(nl - base) + 1 : size;
            offs.push_back((uint32_t)start);
            findIdents(base + start, end - start, spans);
            for (auto& sp : spans)
                hits[std::string_view(base + start + sp.first, sp.second - sp.first)].push_back(idx);
            ++idx;
            start = end;
        }
        offs.push_back((uint32_t)size);
        return true;
    }

    ~Archive() {
        if (base) UnmapViewOfFile(base);
        if (hMap) CloseHandle(hMap);
        if (hFile != INVALID_HANDLE_VALUE) CloseHandle(hFile);
    }

    uint32_t lineCount() const { return (uint32_t)offs.size() - 1; }

    std::string_view line(uint32_t i) const {
        uint32_t s = offs[i], e = offs[i + 1];
        return std::string_view(base + s, e - s);
    }

    // join last hit per key, in question order
    bool evidence(const std::string& question, std::string& out) const {
        std::vector<std::pair<uint32_t, uint32_t>> spans;
        findIdents(question.data(), question.size(), spans);
        if (spans.empty()) return false;
        out.clear();
        for (size_t n = 0; n < spans.size(); ++n) {
            std::string_view key(question.data() + spans[n].first, spans[n].second - spans[n].first);
            auto it = hits.find(key);
            if (it == hits.end()) return false;
            uint32_t li = it->second.back();
            std::string_view l = line(li);
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.remove_suffix(1);
            if (n) out.push_back('\n');
            out.append(l.data(), l.size());
        }
        return true;
    }
};

static bool readAll(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize((size_t)n);
    size_t got = fread(&out[0], 1, (size_t)n, f);
    fclose(f);
    return got == (size_t)n;
}

// ---------------------------------------------------------------------------
// Minimal JSON (only what cases.json needs): numbers, strings, arrays, objects
// ---------------------------------------------------------------------------
struct JValue {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    double num = 0;
    bool b = false;
    std::string str;
    std::vector<JValue> arr;
    std::vector<std::pair<std::string, JValue>> obj;

    const JValue* get(const char* k) const {
        for (auto& kv : obj) if (kv.first == k) return &kv.second;
        return nullptr;
    }
};

struct JsonParser {
    const char* p;
    const char* end;
    bool ok = true;

    void ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p; }

    static void putUtf8(std::string& o, uint32_t cp) {
        if (cp < 0x80) o.push_back((char)cp);
        else if (cp < 0x800) { o.push_back((char)(0xC0 | (cp >> 6))); o.push_back((char)(0x80 | (cp & 0x3F))); }
        else if (cp < 0x10000) {
            o.push_back((char)(0xE0 | (cp >> 12)));
            o.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            o.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            o.push_back((char)(0xF0 | (cp >> 18)));
            o.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            o.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            o.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }

    std::string string() {
        std::string o;
        ++p;  // opening quote
        while (p < end && *p != '"') {
            char c = *p++;
            if (c != '\\') { o.push_back(c); continue; }
            if (p >= end) { ok = false; return o; }
            char e = *p++;
            switch (e) {
                case 'n': o.push_back('\n'); break;
                case 't': o.push_back('\t'); break;
                case 'r': o.push_back('\r'); break;
                case 'b': o.push_back('\b'); break;
                case 'f': o.push_back('\f'); break;
                case '/': o.push_back('/'); break;
                case '"': o.push_back('"'); break;
                case '\\': o.push_back('\\'); break;
                case 'u': {
                    if (p + 4 > end) { ok = false; return o; }
                    char hex[5] = {p[0], p[1], p[2], p[3], 0};
                    uint32_t cp = (uint32_t)strtoul(hex, nullptr, 16);
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= end && p[0] == '\\' && p[1] == 'u') {
                        char hex2[5] = {p[2], p[3], p[4], p[5], 0};
                        uint32_t lo = (uint32_t)strtoul(hex2, nullptr, 16);
                        p += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    putUtf8(o, cp);
                    break;
                }
                default: o.push_back(e);
            }
        }
        if (p < end) ++p;  // closing quote
        return o;
    }

    JValue value() {
        JValue v;
        ws();
        if (p >= end) { ok = false; return v; }
        char c = *p;
        if (c == '{') {
            v.type = JValue::Obj;
            ++p; ws();
            if (p < end && *p == '}') { ++p; return v; }
            for (;;) {
                ws();
                if (p >= end || *p != '"') { ok = false; return v; }
                std::string k = string();
                ws();
                if (p >= end || *p != ':') { ok = false; return v; }
                ++p;
                v.obj.emplace_back(k, value());
                ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; break; }
                ok = false; return v;
            }
        } else if (c == '[') {
            v.type = JValue::Arr;
            ++p; ws();
            if (p < end && *p == ']') { ++p; return v; }
            for (;;) {
                v.arr.push_back(value());
                ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; break; }
                ok = false; return v;
            }
        } else if (c == '"') {
            v.type = JValue::Str;
            v.str = string();
        } else if (c == 't' && end - p >= 4 && !memcmp(p, "true", 4)) {
            v.type = JValue::Bool; v.b = true; p += 4;
        } else if (c == 'f' && end - p >= 5 && !memcmp(p, "false", 5)) {
            v.type = JValue::Bool; v.b = false; p += 5;
        } else if (c == 'n' && end - p >= 4 && !memcmp(p, "null", 4)) {
            p += 4;
        } else {
            char* e2 = nullptr;
            v.type = JValue::Num;
            v.num = strtod(p, &e2);
            if (e2 == p) ok = false;
            p = e2;
        }
        return v;
    }
};

static bool parseJson(const std::string& s, JValue& out) {
    JsonParser jp{s.c_str(), s.c_str() + s.size()};
    out = jp.value();
    return jp.ok;
}

// ---------------------------------------------------------------------------
// Prompt constants (exactly the text the reference tokenizer rendered)
// ---------------------------------------------------------------------------
static const char* HEAD_TEXT =
    "<|im_start|>system\nReasoning effort is set to off.<|im_end|>\n"
    "<|im_start|>system\nUse the supplied agent log. For one identifier, reply only with the "
    "seven-digit code belonging to that exact identifier. For a list, return the codes in the "
    "requested order separated by spaces, with nothing else.<|im_end|>\n"
    "<|im_start|>user\nTool journal follows.\n";

// The 68 token IDs that HEAD_TEXT renders to under the pinned tokenizer.
// Kept as IDs so the prompt can be assembled without merging tokens across the
// head/body boundary (plain text concatenation loses one token at the seam).
static const int HEAD_IDS[] = {
    248045,8678,198,24342,286,4879,369,716,310,974,13,248046,198,248045,8678,198,9947,279,
    16713,8057,1433,13,1690,799,12448,11,9559,1132,440,279,7840,46730,1970,30996,310,421,4581,
    12448,13,1690,264,1103,11,460,279,13513,303,279,10897,1906,18101,539,12258,11,440,4161,745,
    13,248046,198,248045,846,198,7494,8064,10695,13,198};
static const size_t HEAD_IDS_N = sizeof(HEAD_IDS) / sizeof(HEAD_IDS[0]);
static const char* LOOKUP = "\n\nLookup request\n";
static const char* ANSWER_TAIL = "\n\nAnswer only:";
static const char* END_MARK = "<|im_end|>\n<|im_start|>assistant\n<think></think>";

static std::string jsonEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 64);
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
                else o.push_back((char)c);
        }
    }
    return o;
}

static void utf8Append(std::string& o, uint32_t cp) {
    if (cp < 0x80) o.push_back((char)cp);
    else if (cp < 0x800) { o.push_back((char)(0xC0 | (cp >> 6))); o.push_back((char)(0x80 | (cp & 0x3F))); }
    else if (cp < 0x10000) {
        o.push_back((char)(0xE0 | (cp >> 12)));
        o.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        o.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        o.push_back((char)(0xF0 | (cp >> 18)));
        o.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        o.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        o.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

// extract the integer array of the first "tokens" key
static bool jsonTokens(const std::string& body, std::vector<int>& out) {
    const std::string key = "\"tokens\":[";
    size_t p = body.find(key);
    if (p == std::string::npos) return false;
    p += key.size();
    out.clear();
    while (p < body.size()) {
        while (p < body.size() && (body[p] == ' ' || body[p] == ',')) ++p;
        if (p >= body.size() || body[p] == ']') return true;
        char* end = nullptr;
        long v = strtol(body.c_str() + p, &end, 10);
        if (end == body.c_str() + p) return false;
        out.push_back((int)v);
        p = (size_t)(end - body.c_str());
    }
    return false;
}

// extract the string value of the first "content" key
static bool jsonContent(const std::string& body, std::string& out) {
    const std::string key = "\"content\":\"";
    size_t p = body.find(key);
    if (p == std::string::npos) return false;
    p += key.size();
    out.clear();
    while (p < body.size()) {
        char c = body[p++];
        if (c == '"') return true;
        if (c != '\\') { out.push_back(c); continue; }
        if (p >= body.size()) return false;
        char e = body[p++];
        switch (e) {
            case 'n': out.push_back('\n'); break;
            case 't': out.push_back('\t'); break;
            case 'r': out.push_back('\r'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case '/': out.push_back('/'); break;
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case 'u': {
                if (p + 4 > body.size()) return false;
                uint32_t cp = (uint32_t)strtoul(body.substr(p, 4).c_str(), nullptr, 16);
                p += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= body.size() && body[p] == '\\' && body[p+1] == 'u') {
                    uint32_t lo = (uint32_t)strtoul(body.substr(p + 2, 4).c_str(), nullptr, 16);
                    p += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8Append(out, cp);
                break;
            }
            default: out.push_back(e);
        }
    }
    return false;
}

static bool httpPost(const char* host, int port, const char* path,
                     const std::string& body, std::string& reply, std::string& err) {
    WSADATA wsa;
    static bool started = false;
    if (!started) { if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { err = "wsa"; return false; } started = true; }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { err = "socket"; return false; }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) { closesocket(s); err = "addr"; return false; }
    if (connect(s, (sockaddr*)&addr, sizeof addr) != 0) { closesocket(s); err = "connect"; return false; }

    std::string req;
    req.reserve(body.size() + 256);
    req += "POST "; req += path; req += " HTTP/1.1\r\nHost: ";
    req += host; req += ":"; req += std::to_string(port);
    req += "\r\nContent-Type: application/json\r\nContent-Length: ";
    req += std::to_string(body.size());
    req += "\r\nConnection: close\r\n\r\n";
    req += body;

    const char* p = req.data();
    size_t left = req.size();
    while (left) {
        int n = send(s, p, (int)left, 0);
        if (n <= 0) { closesocket(s); err = "send"; return false; }
        p += n; left -= (size_t)n;
    }

    reply.clear();
    char buf[65536];
    for (;;) {
        int n = recv(s, buf, (int)sizeof buf, 0);
        if (n <= 0) break;
        reply.append(buf, (size_t)n);
    }
    closesocket(s);
    return !reply.empty();
}

// ---------------------------------------------------------------------------
// One readback question: retrieve -> tokenize body -> exact token array -> completion
// ---------------------------------------------------------------------------
static bool solveOne(Archive& ar, const std::string& question, const char* host, int port,
                     int maxTokens, std::string& content, std::string& err,
                     double& tokMs, double& decMs) {
    std::string ev;
    if (!ar.evidence(question, ev)) { err = "cannot resolve question"; return false; }

    std::string bodyText;
    bodyText.reserve(1024 + ev.size());
    bodyText += LOOKUP;
    bodyText += question;
    bodyText += "\n\nLatest matching records in request order:\n";
    bodyText += ev;
    bodyText += ANSWER_TAIL;
    bodyText += END_MARK;

    std::string tokReq = "{\"content\":\"" + jsonEscape(bodyText) + "\",\"add_special\":false}";
    std::string reply;
    LARGE_INTEGER f, t0, t1, t2;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    if (!httpPost(host, port, "/tokenize", tokReq, reply, err)) return false;
    std::vector<int> bodyIds;
    if (!jsonTokens(reply, bodyIds)) { err = "no tokens in reply"; return false; }

    std::string payload = "{\"prompt\":[";
    payload.reserve(16 * (HEAD_IDS_N + bodyIds.size()) + 128);
    char num[16];
    for (size_t i = 0; i < HEAD_IDS_N; ++i) {
        if (i) payload.push_back(',');
        int n = snprintf(num, sizeof num, "%d", HEAD_IDS[i]);
        payload.append(num, (size_t)n);
    }
    for (int id : bodyIds) {
        payload.push_back(',');
        int n = snprintf(num, sizeof num, "%d", id);
        payload.append(num, (size_t)n);
    }
    payload += "],\"n_predict\":" + std::to_string(maxTokens) +
               ",\"temperature\":0,\"top_k\":1,\"cache_prompt\":false,\"stream\":false}";

    QueryPerformanceCounter(&t1);
    if (!httpPost(host, port, "/completion", payload, reply, err)) return false;
    QueryPerformanceCounter(&t2);
    if (!jsonContent(reply, content)) { err = "no content in reply"; return false; }
    tokMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    decMs = (double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)f.QuadPart;
    return true;
}

// 7-digit codes with [A-Za-z0-9] boundaries (mirrors the reference regex)
static std::vector<std::string> findCodes(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = i;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
        if (j - i == 7) {
            bool preOk = (i == 0) || !isalnum((unsigned char)s[i - 1]);
            bool postOk = (j >= s.size()) || !isalnum((unsigned char)s[j]);
            if (preOk && postOk) { out.push_back(s.substr(i, 7)); i = j; continue; }
        }
        i = (j > i) ? j : i + 1;
    }
    return out;
}

static std::string trimWs(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) ++a;
    while (b > a && isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

static std::vector<std::string> splitWs(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isspace((unsigned char)s[i])) ++i;
        size_t j = i;
        while (j < s.size() && !isspace((unsigned char)s[j])) ++j;
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------
static void usage() {
    fputs("usage:\n"
          "  ledger stats    <journal>\n"
          "  ledger key      <journal> <key> [first|last|all]\n"
          "  ledger line     <journal> <n>\n"
          "  ledger question <journal> <text>\n"
          "  ledger verify   <journal>\n"
          "  ledger dump     <journal>\n"
          "  ledger ask      <journal> <question> [host:port] [max_tokens]\n", stderr);
}

static std::wstring widen(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w((size_t)(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

int main(int argc, char** argv) {
    // binary stdout: no CRLF translation, so output is byte-identical to the
    // reference implementation on any platform
    _setmode(_fileno(stdout), _O_BINARY);
    if (argc < 3) { usage(); return 2; }
    std::string cmd = argv[1];
    Archive ar;
    if (!ar.open(widen(argv[2]))) { fprintf(stderr, "error: cannot open journal\n"); return 1; }

    if (cmd == "stats") {
        Sha256 sha;
        sha.update(ar.base, ar.size);
        printf("sha256=%s\nlines=%u\nkeys=%zu\nbytes=%zu\n",
               sha.hex().c_str(), ar.lineCount(), ar.hits.size(), ar.size);
        return 0;
    }
    if (cmd == "verify") {
        Sha256 whole, rebuilt;
        whole.update(ar.base, ar.size);
        for (uint32_t i = 0; i < ar.lineCount(); ++i) {
            std::string_view l = ar.line(i);
            rebuilt.update(l.data(), l.size());
        }
        std::string a = whole.hex(), b = rebuilt.hex();
        if (a != b) { fprintf(stderr, "error: reconstructed journal differs\n"); return 1; }
        printf("JOURNAL VERIFIED  sha256=%s  lines=%u  keys=%zu\n", a.c_str(), ar.lineCount(), ar.hits.size());
        return 0;
    }
    if (cmd == "key") {
        if (argc < 4) { usage(); return 2; }
        auto it = ar.hits.find(std::string_view(argv[3]));
        if (it == ar.hits.end()) { fprintf(stderr, "error: unknown key: %s\n", argv[3]); return 1; }
        std::string mode = argc > 4 ? argv[4] : "last";
        if (mode == "first") { std::string_view l = ar.line(it->second.front()); fwrite(l.data(), 1, l.size(), stdout); }
        else if (mode == "all") {
            for (uint32_t i : it->second) { std::string_view l = ar.line(i); fwrite(l.data(), 1, l.size(), stdout); }
        } else { std::string_view l = ar.line(it->second.back()); fwrite(l.data(), 1, l.size(), stdout); }
        return 0;
    }
    if (cmd == "line") {
        if (argc < 4) { usage(); return 2; }
        long n = atol(argv[3]);
        if (n < 1 || (uint32_t)n > ar.lineCount()) { fprintf(stderr, "error: line out of range\n"); return 1; }
        std::string_view l = ar.line((uint32_t)n - 1);
        fwrite(l.data(), 1, l.size(), stdout);
        return 0;
    }
    if (cmd == "question") {
        if (argc < 4) { usage(); return 2; }
        std::string ev;
        if (!ar.evidence(argv[3], ev)) { fprintf(stderr, "error: cannot resolve question\n"); return 1; }
        fwrite(ev.data(), 1, ev.size(), stdout);
        fputc('\n', stdout);
        return 0;
    }
    if (cmd == "dump") {
        std::vector<std::string_view> keys;
        keys.reserve(ar.hits.size());
        for (auto& kv : ar.hits) keys.push_back(kv.first);
        std::sort(keys.begin(), keys.end());
        for (auto k : keys) {
            auto& v = ar.hits.find(k)->second;
            fwrite(k.data(), 1, k.size(), stdout);
            printf("\t%zu\t%u\n", v.size(), v.back());
        }
        return 0;
    }
    if (cmd == "ask") {
        if (argc < 4) { usage(); return 2; }
        const char* hostport = argc > 4 ? argv[4] : "127.0.0.1:11440";
        int maxTokens = argc > 5 ? atoi(argv[5]) : 48;
        std::string host(hostport);
        int port = 80;
        size_t colon = host.rfind(':');
        if (colon != std::string::npos) { port = atoi(host.c_str() + colon + 1); host.resize(colon); }

        std::string content, err;
        double tokMs = 0, decMs = 0;
        if (!solveOne(ar, argv[3], host.c_str(), port, maxTokens, content, err, tokMs, decMs)) {
            fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        fputs(content.c_str(), stdout);
        fputc('\n', stdout);
        fprintf(stderr, "tokenize_ms=%.1f decode_ms=%.1f\n", tokMs, decMs);
        return 0;
    }

    if (cmd == "bench") {
        // bench <journal> <cases.json> [host:port] [limit]
        if (argc < 4) { usage(); return 2; }
        std::string casesText;
        if (!readAll(widen(argv[3]), casesText)) { fprintf(stderr, "error: cannot read cases\n"); return 1; }
        JValue root;
        if (!parseJson(casesText, root)) { fprintf(stderr, "error: bad cases json\n"); return 1; }
        const JValue* rows = root.get("rows");
        if (!rows || rows->type != JValue::Arr) { fprintf(stderr, "error: no rows in cases\n"); return 1; }

        const char* hostport = argc > 4 ? argv[4] : "127.0.0.1:11440";
        int limit = argc > 5 ? atoi(argv[5]) : 0;
        std::string host(hostport);
        int port = 80;
        size_t colon = host.rfind(':');
        if (colon != std::string::npos) { port = atoi(host.c_str() + colon + 1); host.resize(colon); }

        int okTotal = 0, nTotal = 0, okSingle = 0, nSingle = 0, okFour = 0, nFour = 0;
        std::vector<double> ms;
        int idx = 0;
        for (auto& row : rows->arr) {
            if (limit > 0 && idx >= limit) break;
            ++idx;
            const JValue* q = row.get("question");
            const JValue* tg = row.get("targets");
            if (!q || !tg || tg->type != JValue::Arr) continue;
            std::vector<std::string> values;
            for (auto& t : tg->arr) { const JValue* v = t.get("value"); if (v) values.push_back(v->str); }
            if (values.empty()) continue;

            std::string content, err;
            double tokMs = 0, decMs = 0;
            if (!solveOne(ar, q->str, host.c_str(), port, 48, content, err, tokMs, decMs)) {
                fprintf(stderr, "[%03d] ERROR %s\n", idx, err.c_str());
                continue;
            }
            auto found = findCodes(content);
            bool single = values.size() == 1;
            bool ok, em;
            if (single) {
                ok = found.size() == 1 && found[0] == values[0];
                em = trimWs(content) == values[0];
            } else {
                ok = found == values;
                em = splitWs(content) == values;
            }
            ms.push_back(tokMs + decMs);
            ++nTotal; if (ok) ++okTotal;
            if (single) { ++nSingle; if (ok) ++okSingle; } else { ++nFour; if (ok) ++okFour; }
            const JValue* id = row.get("id");
            fprintf(stderr, "[%03d] %-14s %-6s ok=%d em=%d %.0fms\n",
                    idx, id ? id->str.c_str() : "?", single ? "single" : "four",
                    ok ? 1 : 0, em ? 1 : 0, tokMs + decMs);
        }
        std::sort(ms.begin(), ms.end());
        double med = ms.empty() ? 0.0 : ms[ms.size() / 2];
        printf("{\"single\":{\"ok\":%d,\"n\":%d},\"four\":{\"ok\":%d,\"n\":%d},"
               "\"total\":{\"ok\":%d,\"n\":%d},\"median_ms\":%.1f}\n",
               okSingle, nSingle, okFour, nFour, okTotal, nTotal, med);
        return 0;
    }
    if (cmd == "benchfull") {
        // benchfull <journal> <cases.json> [host:port] [limit]
        // Full-KV arm: put the whole journal in the prompt, reuse it via cache_prompt.
        if (argc < 4) { usage(); return 2; }
        std::string casesText;
        if (!readAll(widen(argv[3]), casesText)) { fprintf(stderr, "error: cannot read cases\n"); return 1; }
        JValue root;
        if (!parseJson(casesText, root)) { fprintf(stderr, "error: bad cases json\n"); return 1; }
        const JValue* rows = root.get("rows");
        if (!rows || rows->type != JValue::Arr) { fprintf(stderr, "error: no rows in cases\n"); return 1; }

        const char* hostport = argc > 4 ? argv[4] : "127.0.0.1:11440";
        int limit = argc > 5 ? atoi(argv[5]) : 0;
        std::string host(hostport);
        int port = 80;
        size_t colon = host.rfind(':');
        if (colon != std::string::npos) { port = atoi(host.c_str() + colon + 1); host.resize(colon); }

        // journal text without the trailing newline (same as the reference prefix)
        std::string journal(ar.base, ar.size);
        while (!journal.empty() && (journal.back() == '\n' || journal.back() == '\r')) journal.pop_back();

        std::string err, reply;
        LARGE_INTEGER f, t0, t1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);

        std::vector<int> base;
        base.insert(base.end(), HEAD_IDS, HEAD_IDS + HEAD_IDS_N);
        {
            std::string req = "{\"content\":\"" + jsonEscape(journal) + "\",\"add_special\":false}";
            if (!httpPost(host.c_str(), port, "/tokenize", req, reply, err)) {
                fprintf(stderr, "error: tokenize journal: %s\n", err.c_str());
                return 1;
            }
            std::vector<int> jids;
            if (!jsonTokens(reply, jids)) { fprintf(stderr, "error: no tokens for journal\n"); return 1; }
            base.insert(base.end(), jids.begin(), jids.end());
        }
        QueryPerformanceCounter(&t1);
        fprintf(stderr, "prefix_tokens=%zu tokenize_ms=%.1f\n", base.size(),
                (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart);

        // prime once, so later questions reuse the prefix from the prompt cache
        {
            std::string payload = "{\"prompt\":[";
            char num[16];
            for (size_t i = 0; i < base.size(); ++i) {
                if (i) payload.push_back(',');
                int n = snprintf(num, sizeof num, "%d", base[i]);
                payload.append(num, (size_t)n);
            }
            payload += "],\"n_predict\":1,\"temperature\":0,\"top_k\":1,\"cache_prompt\":true,\"stream\":false}";
            LARGE_INTEGER a, b;
            QueryPerformanceCounter(&a);
            if (!httpPost(host.c_str(), port, "/completion", payload, reply, err)) {
                fprintf(stderr, "error: prime: %s\n", err.c_str());
                return 1;
            }
            QueryPerformanceCounter(&b);
            fprintf(stderr, "prefill_ms=%.0f\n", (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart);
        }

        int okTotal = 0, nTotal = 0, okSingle = 0, nSingle = 0, okFour = 0, nFour = 0;
        std::vector<double> ms;
        int idx = 0;
        for (auto& row : rows->arr) {
            if (limit > 0 && idx >= limit) break;
            ++idx;
            const JValue* q = row.get("question");
            const JValue* tg = row.get("targets");
            if (!q || !tg || tg->type != JValue::Arr) continue;
            std::vector<std::string> values;
            for (auto& t : tg->arr) { const JValue* v = t.get("value"); if (v) values.push_back(v->str); }
            if (values.empty()) continue;

            std::string suffixText = std::string(LOOKUP) + q->str + END_MARK;
            std::string req = "{\"content\":\"" + jsonEscape(suffixText) + "\",\"add_special\":false}";
            std::vector<int> sids;
            if (!httpPost(host.c_str(), port, "/tokenize", req, reply, err) || !jsonTokens(reply, sids)) {
                fprintf(stderr, "[%03d] tokenize suffix failed\n", idx);
                continue;
            }
            std::string payload = "{\"prompt\":[";
            char num[16];
            size_t i = 0;
            for (; i < base.size(); ++i) {
                if (i) payload.push_back(',');
                int n = snprintf(num, sizeof num, "%d", base[i]);
                payload.append(num, (size_t)n);
            }
            for (int id : sids) {
                if (i++) payload.push_back(',');
                int n = snprintf(num, sizeof num, "%d", id);
                payload.append(num, (size_t)n);
            }
            payload += "],\"n_predict\":48,\"temperature\":0,\"top_k\":1,\"cache_prompt\":true,\"stream\":false}";

            LARGE_INTEGER a, b;
            QueryPerformanceCounter(&a);
            if (!httpPost(host.c_str(), port, "/completion", payload, reply, err)) {
                fprintf(stderr, "[%03d] completion failed: %s\n", idx, err.c_str());
                continue;
            }
            QueryPerformanceCounter(&b);
            double ms_ = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;

            std::string content;
            if (!jsonContent(reply, content)) continue;
            auto found = findCodes(content);
            bool single = values.size() == 1;
            bool ok, em;
            if (single) { ok = found.size() == 1 && found[0] == values[0]; em = trimWs(content) == values[0]; }
            else { ok = found == values; em = splitWs(content) == values; }
            ms.push_back(ms_);
            ++nTotal; if (ok) ++okTotal;
            if (single) { ++nSingle; if (ok) ++okSingle; } else { ++nFour; if (ok) ++okFour; }
            const JValue* id = row.get("id");
            fprintf(stderr, "[%03d] %-14s %-6s ok=%d em=%d %.0fms\n",
                    idx, id ? id->str.c_str() : "?", single ? "single" : "four", ok ? 1 : 0, em ? 1 : 0, ms_);
        }
        std::sort(ms.begin(), ms.end());
        double med = ms.empty() ? 0.0 : ms[ms.size() / 2];
        printf("{\"single\":{\"ok\":%d,\"n\":%d},\"four\":{\"ok\":%d,\"n\":%d},"
               "\"total\":{\"ok\":%d,\"n\":%d},\"median_ms\":%.1f}\n",
               okSingle, nSingle, okFour, nFour, okTotal, nTotal, med);
        return 0;
    }
    usage();
    return 2;
}
