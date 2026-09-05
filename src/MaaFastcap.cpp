// MaaFastcap.cpp -- low-latency ControllerUnit DLL for MAA
//
// Replacement for MaaAdbControlUnit.dll that streams JPEG frames from
// DroidCast (HTTP on the phone, forwarded via `adb forward tcp:53516 ...`)
// and injects taps / swipes through minitouch over a TCP socket forwarded
// from the phone's localabstract:minitouch.
//
// vtable layout MUST match the MaaFramework ControlUnitAPI exactly — see
// src/MaaCore/Controller/MaaFwControlUnitInterface.h in the MAA source.
// Build target: x64, C++17, MSVC, links opencv_world4_maa (for cv::Mat only).

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"  // bundled in externals/

#include <opencv2/core/mat.hpp>  // resolved via -I externals/opencv/include/

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

// RCDATA resources embedded by resources.rc (DroidCast APK + minitouch).
#define IDR_DROIDCAST_APK 101
#define IDR_MINITOUCH_BIN 102

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "Ws2_32.lib")

// ============================================================================
// 1. Interface declarations — MUST stay byte-for-byte identical to MAA's
//    src/MaaCore/Controller/MaaFwControlUnitInterface.h.
// ============================================================================
namespace asst
{
class MaaFwControlUnitAPI
{
public:
    virtual ~MaaFwControlUnitAPI() = default;

    virtual bool connect() = 0;
    virtual bool connected() const = 0;

    virtual bool request_uuid(std::string& uuid) = 0;
    virtual uint64_t get_features() const = 0;

    virtual bool start_app(const std::string& intent) = 0;
    virtual bool stop_app(const std::string& intent) = 0;

    virtual bool screencap(cv::Mat& image) = 0;

    virtual bool click(int x, int y) = 0;
    virtual bool swipe(int x1, int y1, int x2, int y2, int duration) = 0;

    virtual bool touch_down(int contact, int x, int y, int pressure) = 0;
    virtual bool touch_move(int contact, int x, int y, int pressure) = 0;
    virtual bool touch_up(int contact) = 0;

    virtual bool click_key(int key) = 0;
    virtual bool input_text(const std::string& text) = 0;

    virtual bool key_down(int key) = 0;
    virtual bool key_up(int key) = 0;

    virtual bool inactive() = 0;

    virtual void* get_info() const = 0;
};

class MaaFwAdbControlUnitAPI : public MaaFwControlUnitAPI
{
public:
    virtual ~MaaFwAdbControlUnitAPI() = default;

    virtual bool find_device(std::vector<std::string>& devices) = 0;
    virtual bool shell(
        const std::string& cmd,
        std::string& output,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(20000)) = 0;
};
} // namespace asst

// ============================================================================
// 2. Constants & tunables.
// ============================================================================
namespace
{
constexpr int kDisplayW = 1080;     // matches wm size override on user's device
constexpr int kDisplayH = 1920;
constexpr int kDroidCastPort = 53516;
constexpr int kMinitouchLocalPort = 17173;
constexpr int kDroidCastConnectTimeoutMs = 3000;
constexpr int kMinitouchConnectTimeoutMs = 3000;
constexpr int kJpegHttpTimeoutMs = 6000;

// Path where we stage DroidCast.apk and minitouch on the device. Survives
// across reconnects until reboot.
constexpr auto kDroidCastApkRemote = "/data/local/tmp/MaaFastcap-DroidCast.apk";
constexpr auto kMinitouchRemote   = "/data/local/tmp/MaaFastcap-minitouch";

// ============================================================================
// 3. Plumbing: spawn adb.exe, socket helpers, time.
// ============================================================================
struct SpawnResult
{
    int exit_code = -1;
    std::string out;
};

bool spawn_capture(const std::string& cmd, SpawnResult& res, DWORD timeout_ms = 60000)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si = { sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = wr;
    si.hStdError  = wr;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi = {};
    std::vector<char> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back('\0');
    BOOL ok = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return false;
    }

    // Read with timeout.
    std::string out;
    auto deadline = GetTickCount64() + timeout_ms;
    char chunk[4096];
    while (true) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;
        if (avail > 0) {
            DWORD got = 0;
            if (!ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
            out.append(chunk, got);
            deadline = GetTickCount64() + timeout_ms;
            continue;
        }
        if (GetTickCount64() > deadline) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
            return false;
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            // Drain anything left.
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD got = 0;
                if (!ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
                out.append(chunk, got);
            }
            break;
        }
        Sleep(5);
    }

    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    res.exit_code = (int)ec;
    res.out = std::move(out);
    return true;
}

std::string quote_arg(const std::string& a)
{
    if (a.find(' ') == std::string::npos) return a;
    std::string out = "\"";
    for (char c : a) {
        if (c == '"') out += "\\\"";
        else out += c;
    }
    out += "\"";
    return out;
}

class WsaInit
{
public:
    WsaInit()
    {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) initialized = false;
        else initialized = true;
    }
    ~WsaInit() { if (initialized) WSACleanup(); }
    bool ok() const { return initialized; }
    bool initialized;
};

// Lazily initialized — DLL has no DllMain.
WsaInit& wsa()
{
    static WsaInit s;
    return s;
}

SOCKET connect_tcp(const char* host, int port, int timeout_ms)
{
    if (!wsa().ok()) return INVALID_SOCKET;
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* ai = nullptr;
    if (getaddrinfo(host, std::to_string(port).c_str(), &hints, &ai) != 0 || !ai)
        return INVALID_SOCKET;

    SOCKET s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == INVALID_SOCKET) { freeaddrinfo(ai); return INVALID_SOCKET; }

    // Non-blocking connect with timeout.
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    int rc = ::connect(s, ai->ai_addr, (int)ai->ai_addrlen);
    if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set wfds; FD_ZERO(&wfds); FD_SET(s, &wfds);
        timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        rc = select(0, nullptr, &wfds, nullptr, &tv);
        if (rc <= 0) { closesocket(s); freeaddrinfo(ai); return INVALID_SOCKET; }
    } else if (rc == SOCKET_ERROR) {
        closesocket(s); freeaddrinfo(ai); return INVALID_SOCKET;
    }
    nb = 0; ioctlsocket(s, FIONBIO, &nb);
    freeaddrinfo(ai);
    return s;
}

int recv_until(SOCKET s, std::string& buf, const std::string& marker, int timeout_ms)
{
    auto deadline = GetTickCount64() + timeout_ms;
    char chunk[1024];
    while (true) {
        size_t pos = buf.find(marker);
        if (pos != std::string::npos) return (int)(pos + marker.size());
        if (GetTickCount64() > deadline) return -1;
        fd_set rfds; FD_ZERO(&rfds); FD_SET(s, &rfds);
        timeval tv = { 0, 50000 };
        if (select(0, &rfds, nullptr, nullptr, &tv) <= 0) continue;
        int n = ::recv(s, chunk, sizeof(chunk), 0);
        if (n <= 0) return -1;
        buf.append(chunk, n);
    }
}

bool send_all(SOCKET s, const char* data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int n = ::send(s, data + sent, (int)(len - sent), 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

// ============================================================================
// 4. The unit implementation.
// ============================================================================
class FastcapUnit final : public asst::MaaFwAdbControlUnitAPI
{
public:
    FastcapUnit(std::string adb, std::string serial)
        : m_adb(std::move(adb)), m_serial(std::move(serial))
    {
    }

    ~FastcapUnit() override { teardown(); }

    // ---- lifecycle -------------------------------------------------------

    bool connect() override
    {
        if (!wsa().ok()) return false;
        if (!push_droidcast_apk())      return false;
        if (!start_droidcast_service()) return false;
        if (!push_minitouch_binary())   return false;
        if (!start_minitouch_service()) return false;
        if (!request_uuid(m_uuid))      return false;
        m_connected = true;
        return true;
    }

    bool connected() const override { return m_connected; }

    bool request_uuid(std::string& uuid) override
    {
        // Use `adb get-serialno` if available, fall back to a stable hash.
        SpawnResult r;
        if (!adb_call({"get-serialno"}, r, 5000) || r.out.empty()) {
            m_uuid = "fastcap-local";
        } else {
            // strip trailing whitespace
            while (!r.out.empty() && (r.out.back() == '\n' || r.out.back() == '\r' || r.out.back() == ' '))
                r.out.pop_back();
            m_uuid = r.out;
        }
        uuid = m_uuid;
        return true;
    }

    uint64_t get_features() const override { return 0; }

    bool start_app(const std::string& intent) override
    {
        std::string out;
        return adb_shell("am start -n " + intent, out);
    }

    bool stop_app(const std::string& intent) override
    {
        std::string out;
        return adb_shell("am force-stop " + intent, out);
    }

    // ---- screencap via DroidCast ----------------------------------------

    bool screencap(cv::Mat& image) override
    {
        SOCKET sock = connect_tcp("127.0.0.1", kDroidCastPort, kDroidCastConnectTimeoutMs);
        if (sock == INVALID_SOCKET) return false;

        const std::string req =
            "GET /screenshot?format=jpeg&width=" + std::to_string(kDisplayW) +
            "&height=" + std::to_string(kDisplayH) +
            " HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n";

        if (!send_all(sock, req.data(), req.size())) {
            closesocket(sock); return false;
        }

        // Read all of response (small, ~1.5 MB max).
        std::string raw;
        raw.reserve(2 * 1024 * 1024);
        char chunk[16 * 1024];
        auto deadline = GetTickCount64() + kJpegHttpTimeoutMs;
        while (true) {
            fd_set rfds; FD_ZERO(&rfds); FD_SET(sock, &rfds);
            timeval tv = { 0, 50000 };
            int sr = select(0, &rfds, nullptr, nullptr, &tv);
            if (sr <= 0) {
                if (GetTickCount64() > deadline) break;
                continue;
            }
            int n = ::recv(sock, chunk, sizeof(chunk), 0);
            if (n <= 0) break;
            raw.append(chunk, n);
            deadline = GetTickCount64() + kJpegHttpTimeoutMs;
        }
        closesocket(sock);
        if (raw.empty()) return false;

        // Split header / body at \r\n\r\n.
        size_t hdr_end = raw.find("\r\n\r\n");
        if (hdr_end == std::string::npos) return false;
        size_t body_off = hdr_end + 4;
        const unsigned char* body = reinterpret_cast<const unsigned char*>(raw.data() + body_off);
        size_t body_len = raw.size() - body_off;

        int w = 0, h = 0, ch = 0;
        // stbi_load_from_memory returns RGB (channels=3).
        unsigned char* rgb = stbi_load_from_memory(body, (int)body_len, &w, &h, &ch, 3);
        if (!rgb) return false;

        // Fill cv::Mat as BGR (OpenCV default). stb gives RGB.
        image.create(h, w, CV_8UC3);
        uint8_t* dst = image.ptr<uint8_t>();
        const size_t npix = (size_t)w * (size_t)h;
        for (size_t i = 0; i < npix; ++i) {
            uint8_t r = rgb[i*3 + 0];
            uint8_t g = rgb[i*3 + 1];
            uint8_t b = rgb[i*3 + 2];
            dst[i*3 + 0] = b;
            dst[i*3 + 1] = g;
            dst[i*3 + 2] = r;
        }
        stbi_image_free(rgb);
        return !image.empty();
    }

    // ---- touch via minitouch --------------------------------------------

    bool click(int x, int y) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (!ensure_minitouch_sock()) return false;
        std::ostringstream c;
        c << "d 0 " << x << ' ' << y << " 50\nc\nu 0\n";
        return send_all((SOCKET)m_minitouch_sock, c.str().data(), c.str().size());
    }

    bool swipe(int x1, int y1, int x2, int y2, int duration) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (!ensure_minitouch_sock()) return false;
        std::ostringstream c;
        c << "d 0 " << x1 << ' ' << y1 << " 50\n";
        send_all((SOCKET)m_minitouch_sock, c.str().data(), c.str().size());
        c.str(""); c.clear();

        int steps = std::max(5, duration / 8);
        for (int i = 1; i <= steps; ++i) {
            double t = (double)i / steps;
            int x = (int)(x1 + (x2 - x1) * t + 0.5);
            int y = (int)(y1 + (y2 - y1) * t + 0.5);
            c << "m 0 " << x << ' ' << y << " 50\n";
        }
        c << "c\nu 0\n";
        return send_all((SOCKET)m_minitouch_sock, c.str().data(), c.str().size());
    }

    bool touch_down(int contact, int x, int y, int pressure) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (!ensure_minitouch_sock()) return false;
        std::ostringstream c;
        c << "d " << contact << ' ' << x << ' ' << y << ' ' << pressure << '\n';
        c << "c\n";
        return send_all((SOCKET)m_minitouch_sock, c.str().data(), c.str().size());
    }
    bool touch_move(int contact, int x, int y, int pressure) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (!ensure_minitouch_sock()) return false;
        std::ostringstream c;
        c << "m " << contact << ' ' << x << ' ' << y << ' ' << pressure << '\n';
        c << "c\n";
        return send_all((SOCKET)m_minitouch_sock, c.str().data(), c.str().size());
    }
    bool touch_up(int contact) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (!ensure_minitouch_sock()) return false;
        std::ostringstream c;
        c << "u " << contact << "\nc\n";
        return send_all((SOCKET)m_minitouch_sock, c.str().data(), c.str().size());
    }

    // ---- keyboard / text ------------------------------------------------

    bool click_key(int key) override
    {
        std::string out;
        return adb_shell("input keyevent " + std::to_string(key), out);
    }
    bool input_text(const std::string& text) override
    {
        // Replace spaces with %s for `input text`.
        std::string esc = text;
        for (char& c : esc) if (c == ' ') c = '%';
        std::string out;
        return adb_shell("input text " + quote_arg(esc), out);
    }
    bool key_down(int /*key*/) override { return true; }
    bool key_up(int /*key*/) override   { return true; }

    bool inactive() override { return true; }
    void* get_info() const override { return nullptr; }

    bool find_device(std::vector<std::string>& devices) override
    {
        SpawnResult r;
        if (!adb_call({"devices"}, r, 4000)) return false;
        std::istringstream iss(r.out);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.empty() || line[0] == '*' || line.find("List of devices") != std::string::npos)
                continue;
            // "<serial>\t<state>"
            auto tab = line.find('\t');
            if (tab != std::string::npos) {
                devices.push_back(line.substr(0, tab));
            }
        }
        return !devices.empty();
    }

    bool shell(const std::string& cmd, std::string& output,
               std::chrono::milliseconds timeout) override
    {
        return adb_shell(cmd, output, (DWORD)timeout.count());
    }

private:
    // ---- adb plumbing ---------------------------------------------------

    bool adb_call(std::initializer_list<const char*> args, SpawnResult& r, DWORD timeout_ms)
    {
        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        for (auto a : args) cmd << ' ' << quote_arg(a);
        return spawn_capture(cmd.str(), r, timeout_ms);
    }

    bool adb_shell(const std::string& remote_cmd, std::string& out, DWORD timeout_ms = 20000)
    {
        std::ostringstream full;
        full << quote_arg(m_adb);
        if (!m_serial.empty()) full << " -s " << m_serial;
        full << " shell " << quote_arg(remote_cmd);
        SpawnResult r;
        if (!spawn_capture(full.str(), r, timeout_ms)) return false;
        out = std::move(r.out);
        return r.exit_code == 0;
    }

    // Convenience overload for fire-and-forget shell commands whose output we
    // don't need (e.g. pkill / chmod).
    bool adb_shell(const std::string& remote_cmd)
    {
        std::string discard;
        return adb_shell(remote_cmd, discard);
    }

    // Stage one of our embedded RCDATA resources (DroidCast APK, minitouch)
    // onto the device by writing it to a temp file and `adb push`ing it.
    bool push_resource(int resid, const std::string& remote)
    {
        HRSRC hr = FindResourceW(nullptr, MAKEINTRESOURCEW(resid), RT_RCDATA);
        if (!hr) {
            OutputDebugStringA("[MaaFastcap] RCDATA resource not found\n");
            return false;
        }
        HGLOBAL hg = LoadResource(nullptr, hr);
        if (!hg) return false;
        const uint8_t* data = static_cast<const uint8_t*>(LockResource(hg));
        DWORD size = SizeofResource(nullptr, hr);
        if (!data || size == 0) return false;
        return push_embedded(data, size, remote);
    }

    bool push_embedded(const uint8_t* data, size_t size, const std::string& remote)
    {
        wchar_t tmpdir[MAX_PATH] = { 0 };
        if (!GetTempPathW(MAX_PATH, tmpdir)) return false;
        std::wstring base = tmpdir;
        // Local filename mirrors the remote (last path component), with a
        // unique prefix to avoid collisions across multiple instances.
        auto slash = remote.find_last_of('/');
        std::string leaf = slash == std::string::npos ? remote : remote.substr(slash + 1);
        for (char c : leaf) if (c == '/' || c == '\\') c = '_';
        wchar_t tmp_path[MAX_PATH] = { 0 };
        GetTempFileNameW(base.c_str(), L"mfc", 0, tmp_path);
        std::wstring local_w = tmp_path;
        // Overwrite the empty GetTempFileNameW-created file with our content.
        HANDLE hf = CreateFileW(local_w.c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE) return false;
        DWORD wrote = 0;
        BOOL ok = WriteFile(hf, data, (DWORD)size, &wrote, nullptr);
        CloseHandle(hf);
        if (!ok || wrote != size) { DeleteFileW(local_w.c_str()); return false; }

        // Convert wide path to UTF-8 for adb.
        char utf8[MAX_PATH * 3] = { 0 };
        WideCharToMultiByte(CP_UTF8, 0, local_w.c_str(), -1, utf8, sizeof(utf8), nullptr, nullptr);

        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        cmd << " push \"" << utf8 << "\" " << remote;
        SpawnResult r;
        bool pushed = spawn_capture(cmd.str(), r, 30000) && r.exit_code == 0;
        DeleteFileW(local_w.c_str());
        return pushed;
    }

    bool adb_forward(const std::string& local, const std::string& remote)
    {
        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        cmd << " forward " << local << ' ' << remote;
        SpawnResult r;
        return spawn_capture(cmd.str(), r, 4000) && r.exit_code == 0;
    }

    // ---- DroidCast helpers ---------------------------------------------

    bool push_droidcast_apk()
    {
        // Kill any prior instance.
        adb_shell("pkill -f com.rayworks.droidcast.Main");
        return push_resource(IDR_DROIDCAST_APK, kDroidCastApkRemote);
    }

    bool start_droidcast_service()
    {
        std::string out;
        // Background-start via setsid + nohup; redirect I/O so the shell session can exit.
        std::string cmd =
            std::string("setsid sh -c 'CLASSPATH=") + kDroidCastApkRemote +
            " nohup app_process /system/bin com.rayworks.droidcast.Main "
            "> /data/local/tmp/MaaFastcap-droidcast.log 2>&1 < /dev/null &'";
        if (!adb_shell(cmd, out, 6000)) return false;
        Sleep(2500); // Give app_process time to bind 53516.
        return adb_forward("tcp:" + std::to_string(kDroidCastPort), "tcp:" + std::to_string(kDroidCastPort));
    }

    // ---- minitouch helpers ---------------------------------------------

    bool push_minitouch_binary()
    {
        adb_shell("pkill -f MaaFastcap-minitouch");
        if (!push_resource(IDR_MINITOUCH_BIN, kMinitouchRemote)) return false;
        adb_shell("chmod 755 " + std::string(kMinitouchRemote));
        return true;
    }

    bool start_minitouch_service()
    {
        std::string out;
        std::string cmd = std::string("setsid sh -c 'nohup ") + kMinitouchRemote +
                          " -d 0 > /data/local/tmp/MaaFastcap-minitouch.log 2>&1 < /dev/null &'";
        if (!adb_shell(cmd, out, 6000)) return false;
        Sleep(1200);
        // Forward a localhost TCP port to the minitouch abstract socket.
        return adb_forward("tcp:" + std::to_string(kMinitouchLocalPort), "localabstract:minitouch");
    }

    bool ensure_minitouch_sock()
    {
        if (m_minitouch_sock != INVALID_SOCKET) {
            // Send a no-op "c\n" to verify the link.
            static const char probe[] = "c\n";
            if (send_all(m_minitouch_sock, probe, sizeof(probe) - 1)) return true;
            closesocket(m_minitouch_sock);
            m_minitouch_sock = INVALID_SOCKET;
        }
        SOCKET s = connect_tcp("127.0.0.1", kMinitouchLocalPort, kMinitouchConnectTimeoutMs);
        if (s == INVALID_SOCKET) return false;
        // Probe banner: minitouch may send "$ <pid>\n" first.
        std::string banner;
        recv_until(s, banner, "\n", 500);
        // Version negotiation.
        std::string v = "v 1\n";
        send_all(s, v.data(), v.size());
        std::string ver;
        if (recv_until(s, ver, "\n", 1500) < 0) { closesocket(s); return false; }
        // Declare display size.
        std::string d = "d " + std::to_string(kDisplayW) + " " +
                        std::to_string(kDisplayH) + " 0\n";
        send_all(s, d.data(), d.size());
        m_minitouch_sock = s;
        return true;
    }

    void teardown()
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (m_minitouch_sock != INVALID_SOCKET) {
            closesocket(m_minitouch_sock);
            m_minitouch_sock = INVALID_SOCKET;
        }
    }

    std::string m_adb;
    std::string m_serial;
    std::string m_uuid;
    bool m_connected = false;
    SOCKET m_minitouch_sock = INVALID_SOCKET;
    std::mutex m_touch_mu;
};

} // namespace (anonymous)

// ============================================================================
// 5. C exports (MaaFramework ControlUnit ABI).
//    NOTE: must stay OUTSIDE the anonymous namespace — functions there get
//    internal linkage and would not be visible to GetProcAddress.
// ============================================================================
extern "C" __declspec(dllexport) const char* MaaAdbControlUnitGetVersion()
{
    return "MaaFastcap-1.0.0";
}

extern "C" __declspec(dllexport) asst::MaaFwAdbControlUnitAPI* MaaAdbControlUnitCreate(
    const char* adb_path,
    const char* address,
    uint64_t /*screencap_method*/,
    uint64_t /*input_method*/,
    const char* /*config*/,
    const char* /*agent_binary_dir*/)
{
    return new FastcapUnit(
        adb_path ? std::string(adb_path) : std::string("adb"),
        address  ? std::string(address)  : std::string());
}

extern "C" __declspec(dllexport) void MaaAdbControlUnitDestroy(
    asst::MaaFwAdbControlUnitAPI* unit)
{
    delete unit;
}

// Standard MSVC entry point — no work to do.
BOOL APIENTRY DllMain(HMODULE /*h*/, DWORD r, LPVOID /*l*/)
{
    if (r == DLL_PROCESS_ATTACH || r == DLL_THREAD_ATTACH || r == DLL_THREAD_DETACH)
        return TRUE;
    return TRUE;
}