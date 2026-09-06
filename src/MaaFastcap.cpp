// MaaFastcap.cpp -- low-latency ControllerUnit DLL for MAA
//
// Replacement for MaaAdbControlUnit.dll that pulls JPEG frames from DroidCast
// (HTTP server on the phone, reached through `adb forward tcp:53516 tcp:53516`)
// and injects taps / swipes via the stock `adb shell input` path (no root,
// no extra on-device binary required).
//
// vtable layout MUST match the MaaFramework ControlUnitAPI exactly — see
// src/MaaCore/Controller/MaaFwControlUnitInterface.h in the MAA source.
// Build target: x64, C++17, MSVC, links opencv_world4_maa (for cv::Mat only).

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"  // bundled in externals/

#include <opencv2/core/mat.hpp>     // cv::Mat only — we hand-roll resize/swap.

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

// RCDATA resource embedded by resources.rc (DroidCast APK).
#define IDR_DROIDCAST_APK 101

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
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
constexpr int kDroidCastPort = 53516;
// Keep connect short: when the channel is dead MAA polls screencap in a loop,
// and a 3s connect timeout x2 attempts turned each poll into a 6s stall.
constexpr int kDroidCastConnectTimeoutMs = 1000;
constexpr int kJpegHttpTimeoutMs = 8000;

// Anti-fling swipe pacing (see swipe()): step the drag in small device-pixel
// increments inside ONE adb shell so the release velocity stays ~0. Plain
// `input swipe` lifts off at full speed and scrollable lists keep flinging to
// the far end, which makes MAA overshoot when it tries to stop mid-list.
constexpr int kSwipeStepPx = 36;       // max device px per MOVE step
constexpr int kSwipeStepDelayMs = 10;  // min sleep between steps
constexpr int kSwipeDwellMs = 45;      // hold before UP to kill inertia
constexpr int kSwipeFallbackMinMs = 300; // `input swipe` duration floor (old Androids)

// Horizontal page-flip handling for shell-input backends, mirroring MAA's
// ADB touch recipe (the only upstream task that needs it is the roguelike
// squad list, `Roguelike@SquadSlowlySwipeToTheRight`, specialParams=[200,1,3,0]
// where index 1 == extra_swipe=true — see ProcessTask.cpp special_params).
//
// MAA's GUI TouchModeTip says it verbatim:
//   "ADB Input 的滑动容易拖飞，为此滑动速度会设置得非常慢，且滑动距离
//    与其他模式不同… MaaFwAdb 不支持额外滑动，依赖额外滑动防止拖飞的
//    页面在该模式下会拖飞。额外滑动是主滑动结束后沿垂直方向追加一小段
//    的｢刹车｣滑动（轨迹类似拐 90° 的 L 形），用于抵消列表惯性。"
//
// Upstream implements this as:
//  1) ControlScaleProxy::swipe(Rect,..) for ControllerType::Adb shortens the
//     horizontal travel: rand_p2.x = rand_p1.x - int(x_dist * 0.8)
//     ("同样的参数 ADB 总是划过头，糊点屎进来",
//      adbSwipeXDistanceMultiplier defaults to 0.8). MaaFwAdb maps to
//     ControllerType::MaaFwAdb, so this shrink never reaches us.
//  2) AdbController::swipe then appends an "extra" braking swipe from the
//     endpoint straight up the -y axis (x2,y2) -> (x2, y2 - 100) to kill the
//     fling before the finger lifts ("adb有bug…额外做一个短程滑动，把之前的
//     停下来"). MaaFwAdbController::swipe discards extra_swipe entirely.
//
// We reproduce BOTH on our side, but only for horizontal page flips
// (|dx| dominant and large) so vertical scrolling / precise drags keep their
// exact 1:1 travel like upstream's Point-based swipes.
constexpr double kAdbSwipeXDistanceMultiplier = 0.8;
constexpr int kExtraSwipeDistPx = 100; // upstream adb_extra_swipe_dist / minitouch_extra_swipe_dist (scaled-space px)

// Screencap self-heal: rate-limit channel repairs so we don't hammer the
// phone while it is genuinely unreachable.
constexpr long long kRepairMinIntervalMs = 10000;

// DroidCast resize semantics (verified on device): while the display is
// landscape, a *portrait-written* request (width=720&height=1280) comes back
// as a landscape 1280x720 frame — DroidCast maps the target onto the current
// surface rotation. 1280x720 equals MAA's WindowWidthDefault/HeightDefault:
// the smallest resolution ControlScaleProxy accepts AND the resolution MAA
// templates were authored for, so recognition needs no rescale. Measured
// ~94ms vs ~150ms for the native 2400x1080 capture at equal quality.
constexpr int kRequestW = 720;  // URL parameter (portrait write)
constexpr int kRequestH = 1280;
constexpr int kOutW = 1280;     // landscape frame we hand to MAA
constexpr int kOutH = 720;

// Path where we stage DroidCast.apk on the device. Survives reconnects
// until reboot.
constexpr auto kDroidCastApkRemote = "/data/local/tmp/MaaFastcap-DroidCast.apk";
constexpr auto kDroidCastLogRemote = "/data/local/tmp/MaaFastcap-droidcast.log";

// HMODULE of this DLL. FindResource must receive *our* module handle —
// nullptr would look in the caller (MAA.exe), which never finds our RCDATA.
// Resolved from the address of a free function in this translation unit.
HMODULE self_module()
{
    static HMODULE h = [] {
        HMODULE m = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&self_module), &m);
        return m;
    }();
    return h;
}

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
        if (!wsa().ok()) { diag("wsa init failed"); return false; }
        if (!ensure_attached())  { diag("device not attached"); return false; }
        if (!parse_wm_size_override()) { diag("no valid 16:9 wm size override; run `adb shell wm size 1080x1920` first"); return false; }
        read_sdk();
        if (!ensure_droidcast()) { diag("droidcast not ready");  return false; }
        if (!request_uuid(m_uuid)) return false;
        m_connected = true;
        diag("connect OK, serial=" + m_serial + " out=1280x720 scale=" +
             std::to_string((double)m_override_w / kOutW) + " sdk=" + std::to_string(m_sdk));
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
        // MAA's MaaFwAdbController passes only the *package name* here (e.g.
        // "com.hypergryph.arknights"), NOT a package/activity component.
        // `am start -n <bare-package>` throws "Bad component name" and always
        // fails — which made 开始唤醒's 打开客户端 step fail every time.
        // Resolve the launcher activity first when no '/' is present.
        const std::string pkg = intent;
        std::string out;

        if (pkg.find('/') != std::string::npos) {
            bool ok = adb_shell("am start -n " + pkg, out);
            if (!ok) diag("am start -n " + pkg + " failed: " + out);
            return ok;
        }

        std::string component;
        if (resolve_launcher(pkg, component)) {
            if (adb_shell("am start -n " + component, out)) return true;
            diag("am start -n " + component + " failed: " + out);
        }
        else {
            diag("resolve-activity found no launcher for " + pkg);
        }

        // Last resort: let the system pick the main activity.
        return adb_shell("monkey -p " + pkg + " -c android.intent.category.LAUNCHER 1", out);
    }

    // Resolve "com.pkg/com.pkg.MainActivity" for a bare package via
    // `cmd package resolve-activity --brief`. Output lines look like
    //   com.hypergryph.arknights/com.u8.sdk.U8UnityContext
    // (some ROMs prepend a "priority=..." header line, so take the LAST
    // non-empty token that contains '/').
    bool resolve_launcher(const std::string& pkg, std::string& component)
    {
        std::string out;
        if (!adb_shell("cmd package resolve-activity --brief -c android.intent.category.LAUNCHER " + pkg,
                       out, 8000)) {
            return false;
        }
        std::istringstream iss(out);
        std::string line, best;
        while (std::getline(iss, line)) {
            // trailing \r
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' '))
                line.pop_back();
            if (line.find('/') == std::string::npos) continue;
            best = line; // keep the last component line (brief prints one)
        }
        if (best.empty()) return false;
        if (best.rfind(pkg, 0) != 0) {
            // Relative activity form "pkg/.Act" is handled below; anything else
            // that isn't our package is suspicious.
            if (best[0] == '.') best = pkg + best;
            else return false;
        }
        component = best;
        return true;
    }

    bool stop_app(const std::string& intent) override
    {
        std::string out;
        return adb_shell("am force-stop " + intent, out);
    }

    // ---- screencap via DroidCast ----------------------------------------

    // One raw HTTP round-trip; returns the JPEG body (empty on failure).
    // Failures are logged so maa_fastcap.log explains WHY a screencap died
    // (v1.5 silently returned false and left no trace in the log).
    bool http_screenshot(std::string& body)
    {
        body.clear();
        SOCKET sock = connect_tcp("127.0.0.1", kDroidCastPort, kDroidCastConnectTimeoutMs);
        if (sock == INVALID_SOCKET) {
            diag("screencap: connect 127.0.0.1:" + std::to_string(kDroidCastPort) +
                 " failed (forward/droidcast down?)");
            return false;
        }

        // Ask DroidCast to downscale to 1280x720 *on the device* (portrait
        // write -> landscape 720p frame, see constants above). This cuts
        // encode time + bytes on the wire vs the native 2400x1080 frame.
        const std::string req =
            "GET /screenshot?format=jpeg&width=" + std::to_string(kRequestW) +
            "&height=" + std::to_string(kRequestH) +
            "&quality=85 HTTP/1.1\r\n"
            "Host: localhost\r\nConnection: close\r\n\r\n";

        if (!send_all(sock, req.data(), req.size())) {
            diag("screencap: send request failed");
            closesocket(sock);
            return false;
        }

        // Read all of response (a few MB max).
        std::string raw;
        raw.reserve(4 * 1024 * 1024);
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
        if (raw.empty()) {
            diag("screencap: no response from droidcast (hung?)");
            return false;
        }

        // Split header / body at \r\n\r\n.
        size_t hdr_end = raw.find("\r\n\r\n");
        if (hdr_end == std::string::npos) {
            diag("screencap: malformed http response");
            return false;
        }
        body = raw.substr(hdr_end + 4);
        // A valid JPEG always starts with FFD8.
        if (body.size() < 4 || (uint8_t)body[0] != 0xFF || (uint8_t)body[1] != 0xD8) {
            diag("screencap: response is not a jpeg (size=" + std::to_string(body.size()) + ")");
            return false;
        }
        return true;
    }

    // Decode JPEG body into image. Returns false when the frame itself is
    // unusable (bad jpeg / portrait orientation) — these are NOT channel
    // failures and must not trigger a repair.
    bool decode_screenshot(const std::string& body, cv::Mat& image)
    {
        int w = 0, h = 0, ch = 0;
        unsigned char* rgb = stbi_load_from_memory(
            reinterpret_cast<const unsigned char*>(body.data()), (int)body.size(), &w, &h, &ch, 3);
        if (!rgb) return false;

        // MAA (ControlScaleProxy) only accepts 16:9 *landscape* frames, and
        // the smallest one it takes is 1280x720 (WindowWidthDefault/Height).
        // DroidCast already downscales on the device when asked (see the URL
        // above); this block is a safety net for the rare case DroidCast
        // ignores the params and returns the native frame (e.g. 2400x1080):
        // squash it back into 1280x720 here. A portrait frame (h > w) means
        // the device/game is not in landscape; the official channel fails
        // there too (screencap returns 9:16 and ControlScaleProxy rejects
        // it), so refuse with a hint instead of handing MAA a 9:16 image.
        if (h > w) {
            diag("portrait frame " + std::to_string(w) + "x" + std::to_string(h) +
                 "; hold the device landscape / enter an in-game landscape screen (MAA needs 16:9)");
            stbi_image_free(rgb);
            return false;
        }
        const int target_w = kOutW;   // 1280
        const int target_h = kOutH;   // 720

        image.create(target_h, target_w, CV_8UC3);
        uint8_t* dst = image.ptr<uint8_t>();

        if (target_w == w && target_h == h) {
            // Same size — just swap R<->B per pixel.
            const size_t npix = (size_t)w * (size_t)h;
            for (size_t i = 0; i < npix; ++i) {
                uint8_t r = rgb[i*3 + 0];
                uint8_t g = rgb[i*3 + 1];
                uint8_t b = rgb[i*3 + 2];
                dst[i*3 + 0] = b;
                dst[i*3 + 1] = g;
                dst[i*3 + 2] = r;
            }
        }
        else {
            // Pre-compute source-pixel maps so the inner loop is a single
            // dependent load + 3 byte writes.
            std::vector<int> row_map(target_h);
            std::vector<int> col_map(target_w);
            for (int y = 0; y < target_h; ++y) row_map[y] = (int)((long long)y * h / target_h);
            for (int x = 0; x < target_w; ++x) col_map[x] = (int)((long long)x * w / target_w);

            for (int y = 0; y < target_h; ++y) {
                const uint8_t* src_row = rgb + (size_t)row_map[y] * w * 3;
                uint8_t* dst_row = dst + (size_t)y * target_w * 3;
                for (int x = 0; x < target_w; ++x) {
                    const uint8_t* s = src_row + (size_t)col_map[x] * 3;
                    uint8_t* d = dst_row + (size_t)x * 3;
                    d[0] = s[2]; // B
                    d[1] = s[1]; // G
                    d[2] = s[0]; // R
                }
            }
        }

        stbi_image_free(rgb);
        return !image.empty();
    }

    // Rebuild the whole chain (adb attach -> DroidCast -> forward) after a
    // screencap failure, rate-limited. Caller retries once after this.
    void repair_channel()
    {
        std::lock_guard<std::mutex> lk(m_chan_mu);
        const auto now = GetTickCount64();
        if (now - m_last_repair_ms < kRepairMinIntervalMs) return;
        m_last_repair_ms = now;
        diag("repairing screenshot channel (droidcast/forward)");

        ensure_attached();
        // Kill stale DroidCast and drop a possibly zombie forward first.
        adb_shell("pkill -f com.rayworks.droidcast.Main");
        adb_forward_remove();
        if (ensure_droidcast()) {
            diag("channel repaired");
        }
        else {
            diag("channel repair FAILED (device offline?)");
        }
    }

    bool adb_forward_remove()
    {
        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        cmd << " forward --remove tcp:" << kDroidCastPort;
        SpawnResult r;
        return spawn_capture(cmd.str(), r, 3000) && r.exit_code == 0;
    }

    bool screencap(cv::Mat& image) override
    {
        std::string body;
        if (http_screenshot(body)) {
            return decode_screenshot(body, image);
        }
        // Channel-level failure: try to self-heal once, then one more shot.
        repair_channel();
        if (!http_screenshot(body)) return false;
        return decode_screenshot(body, image);
    }

    // ---- touch via `adb shell input` ------------------------------------
    //
    // Coordinate spaces: MAA's ControlScaleProxy converts task coordinates
    // into *our screencap Mat pixel space* (1280x720) before calling us, and
    // the device's logical resolution is the wm-size override (1920x1080
    // landscape after `wm size 1080x1920`). So every point handed to
    // `adb shell input` must be scaled up by override/720p. The override
    // ratio is 16:9 so a single uniform factor would do, but we scale each
    // axis from its own pair to stay exact.
    int dev_x(int x) const
    {
        return m_override_w ? (int)((long long)x * m_override_w / kOutW) : x;
    }
    int dev_y(int y) const
    {
        return m_override_h ? (int)((long long)y * m_override_h / kOutH) : y;
    }

    bool click(int x, int y) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        std::string out;
        return adb_shell("input tap " + std::to_string(dev_x(x)) + " " + std::to_string(dev_y(y)), out);
    }

    bool swipe(int x1, int y1, int x2, int y2, int duration) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        const int X1 = dev_x(x1), Y1 = dev_y(y1);
        int X2 = dev_x(x2);
        const int Y2 = dev_y(y2);

        // Horizontal page-flip heuristics: dx dominant (>2x dy) and at least
        // ~2/5 of the device width. Upstream only ever enables extra_swipe on
        // the squad-list flip (dx=-1160, dy=0), so gating on shape keeps the
        // L-brake away from vertical list scrolls and precise drags.
        const long long dx = (long long)X2 - X1;
        const long long dy = (long long)Y2 - Y1;
        const long long dev_w = m_override_w ? m_override_w : kOutW;
        const bool page_flip = std::llabs(dx) > 2 * std::llabs(dy) &&
                               std::llabs(dx) >= dev_w * 2 / 5;

        if (page_flip) {
            // (1) upstream 0.8 shrink of the horizontal travel — keep the next
            // page's leading item fully on screen instead of half off the edge.
            X2 = X1 + (int)(dx * kAdbSwipeXDistanceMultiplier);
        }

        const long long dist = std::max(std::llabs((long long)X2 - X1),
                                        std::llabs((long long)Y2 - Y1));
        if (dist == 0) {
            // Zero-length swipe == tap at the target point.
            std::string out;
            return adb_shell("input tap " + std::to_string(X2) + " " + std::to_string(Y2), out);
        }
        const int dur = duration > 0 ? duration : std::max(250, (int)(dist / 2));

        std::string out;
        if (android_ge(31)) {
            // Precise drag: DOWN -> small MOVE steps -> dwell -> UP, all in ONE
            // adb shell so per-step latency is on-device only. Ending with a
            // dwell (not a fast lift) keeps release velocity ~0, so lists stop
            // where MAA aimed instead of flinging to the far end.
            std::ostringstream script;
            script << "input motionevent DOWN " << X1 << ' ' << Y1;
            const int steps = (int)std::clamp<long long>(dist / kSwipeStepPx + 1, 2, 48);
            const int step_delay = std::max(kSwipeStepDelayMs, dur / steps);
            for (int i = 1; i <= steps; ++i) {
                int sx = X1 + (int)(((long long)(X2 - X1) * i) / steps);
                int sy = Y1 + (int)(((long long)(Y2 - Y1) * i) / steps);
                script << "; sleep " << (step_delay / 1000.0);
                script << "; input motionevent MOVE " << sx << ' ' << sy;
            }
            script << "; sleep " << (kSwipeDwellMs / 1000.0);
            if (page_flip) {
                // (2) upstream extra braking swipe: straight up the -y axis
                // from the main endpoint (L-shape) so the last horizontal
                // velocity is zero and the list cannot keep flinging past the
                // page. End the UP on the brake endpoint like upstream does.
                const int brake_dist = (int)((long long)kExtraSwipeDistPx * m_override_h / kOutH);
                const int BY = std::max(0, Y2 - brake_dist);
                script << "; input motionevent MOVE " << X2 << ' ' << BY;
                script << "; sleep 0.012";
                script << "; input motionevent UP " << X2 << ' ' << BY;
            }
            else {
                script << "; input motionevent UP " << X2 << ' ' << Y2;
            }
            return adb_shell(script.str(), out);
        }

        // Old Android without motionevent: single `input swipe`, but enforce a
        // duration floor so the gesture doesn't turn into an uncontrollable fling.
        int fallback_dur = std::max(dur, kSwipeFallbackMinMs);
        std::string cmd = "input swipe " + std::to_string(X1) + ' ' + std::to_string(Y1) +
                          ' ' + std::to_string(X2) + ' ' + std::to_string(Y2) + ' ' +
                          std::to_string(fallback_dur);
        if (page_flip) {
            // Mirror AdbController::swipe: issue the brake as a second command.
            const int brake_dist = (int)((long long)kExtraSwipeDistPx * m_override_h / kOutH);
            const int BY = std::max(0, Y2 - brake_dist);
            cmd += " && input swipe " + std::to_string(X2) + ' ' + std::to_string(Y2) +
                   ' ' + std::to_string(X2) + ' ' + std::to_string(BY) + " 120";
        }
        return adb_shell(cmd, out);
    }

    // Multi-touch gestures (used by MAA's precise-input path). `input
    // motionevent` takes DOWN/MOVE/UP with explicit coordinates, so we track
    // the latest point per contact to synthesize UP.
    bool touch_down(int contact, int x, int y, int /*pressure*/) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        m_contact_pos[contact] = { dev_x(x), dev_y(y) };
        std::string out;
        return adb_shell("input motionevent DOWN " + std::to_string(dev_x(x)) + " " + std::to_string(dev_y(y)), out);
    }
    bool touch_move(int contact, int x, int y, int /*pressure*/) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        m_contact_pos[contact] = { dev_x(x), dev_y(y) };
        std::string out;
        return adb_shell("input motionevent MOVE " + std::to_string(dev_x(x)) + " " + std::to_string(dev_y(y)), out);
    }
    bool touch_up(int contact) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        auto it = m_contact_pos.find(contact);
        if (it == m_contact_pos.end()) return true; // nothing down -> nothing to do
        std::string out;
        bool ok = adb_shell("input motionevent UP " + std::to_string(it->second.first) + " " +
                                std::to_string(it->second.second),
                            out);
        m_contact_pos.erase(it);
        return ok;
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
        // Plain `adb devices` — no -s filter here, this runs before the unit
        // is attached.
        SpawnResult r;
        std::ostringstream cmd;
        cmd << quote_arg(m_adb) << " devices";
        if (!spawn_capture(cmd.str(), r, 4000)) return false;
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

    bool read_sdk()
    {
        std::string out;
        if (!adb_shell("getprop ro.build.version.sdk", out, 4000)) return false;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
            out.pop_back();
        m_sdk = std::atoi(out.c_str());
        return m_sdk > 0;
    }

    bool android_ge(int sdk) const { return m_sdk >= sdk; }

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

    // Stage our embedded RCDATA resource (DroidCast APK) onto the device by
    // writing it to a temp file and `adb push`ing it.
    bool push_resource(int resid, const std::string& remote)
    {
        // CRITICAL: FindResource with a null hModule looks in the *caller's*
        // module (MAA.exe) — our RCDATA lives in this DLL. Pass our own
        // HMODULE (see self_module() above).
        HMODULE hSelf = self_module();
        if (!hSelf) {
            OutputDebugStringA("[MaaFastcap] self_module() failed\n");
            return false;
        }
        HRSRC hr = FindResourceA(hSelf, MAKEINTRESOURCEA(resid), RT_RCDATA);
        if (!hr) {
            OutputDebugStringA("[MaaFastcap] RCDATA resource not found\n");
            return false;
        }
        HGLOBAL hg = LoadResource(hSelf, hr);
        if (!hg) return false;
        const uint8_t* data = static_cast<const uint8_t*>(LockResource(hg));
        DWORD size = SizeofResource(hSelf, hr);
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

    // ---- lifecycle helpers ----------------------------------------------

    void diag(const std::string& msg)
    {
        // Best-effort local log next to MAA.exe (maa_fastcap.log). Never fatal.
        FILE* f = nullptr;
        if (fopen_s(&f, "maa_fastcap.log", "a") == 0) {
            fprintf(f, "[%llu] %s\n", (unsigned long long)GetTickCount64(), msg.c_str());
            fclose(f);
        }
    }

    // `adb connect` if this is a host:port wireless device that is not yet in
    // `adb devices`. MAA does NOT pre-connect for ControlUnit plugins — the
    // official unit does this internally. Without it every `-s <serial>`
    // command below fails instantly (~90ms connect failures in MAA logs).
    bool ensure_attached()
    {
        if (m_serial.find(':') == std::string::npos) {
            return true; // plain USB serial: assumed attached
        }
        // List devices WITHOUT -s: a not-yet-attached serial makes a
        // filtered `devices` invocation error out.
        SpawnResult r;
        std::ostringstream cmd;
        cmd << quote_arg(m_adb) << " devices";
        if (!spawn_capture(cmd.str(), r, 4000)) { diag("adb devices spawn failed"); return false; }
        if (r.out.find(m_serial) != std::string::npos) return true;

        cmd.str(""); cmd.clear();
        cmd << quote_arg(m_adb) << " connect " << quote_arg(m_serial);
        SpawnResult c;
        if (!spawn_capture(cmd.str(), c, 8000)) { diag("adb connect spawn failed"); return false; }
        diag("adb connect rc=" + std::to_string(c.exit_code) + " out=" + c.out);
        return c.exit_code == 0 && c.out.find("connected") != std::string::npos;
    }

    bool tcp_probe(int port, int timeout_ms)
    {
        SOCKET s = connect_tcp("127.0.0.1", port, timeout_ms);
        if (s == INVALID_SOCKET) return false;
        closesocket(s);
        return true;
    }

    // Make sure the DroidCast HTTP service is up and forwarded. Fast path:
    // if the local port already answers, do nothing (keeps the existing
    // MediaProjection session alive across MAA reconnects).
    bool ensure_droidcast()
    {
        if (tcp_probe(kDroidCastPort, 300)) return true;

        // Kill any stale instance, stage the APK, (re)start, forward, wait.
        adb_shell("pkill -f com.rayworks.droidcast.Main");
        if (!push_resource(IDR_DROIDCAST_APK, kDroidCastApkRemote)) {
            diag("push droidcast apk failed");
            return false;
        }
        std::string out;
        std::string cmd = std::string("setsid sh -c 'CLASSPATH=") + kDroidCastApkRemote +
            " nohup app_process /system/bin com.rayworks.droidcast.Main " +
            "> " + kDroidCastLogRemote + " 2>&1 < /dev/null &'";
        if (!adb_shell(cmd, out, 6000)) {
            diag("start droidcast failed: " + out);
            return false;
        }
        if (!adb_forward("tcp:" + std::to_string(kDroidCastPort),
                         "tcp:" + std::to_string(kDroidCastPort))) {
            diag("adb forward droidcast failed");
            return false;
        }
        // app_process needs a moment to bind 53516.
        for (int i = 0; i < 24; ++i) {
            if (tcp_probe(kDroidCastPort, 300)) return true;
            Sleep(250);
        }
        diag("droidcast never answered on tcp:" + std::to_string(kDroidCastPort));
        return false;
    }

    // Read `adb shell wm size` and extract an "Override size: WxH" line. The
    // override sets the logical-natural display dimensions that MAA's docs
    // (device/android.html#更改分辨率) ask users to apply for non-16:9 phones.
    // Returns true and populates m_override_w/h on success; rejects anything
    // whose aspect ratio isn't ~16:9 with the same tolerance as MAA's
    // ControlScaleProxy (|w/h - 16/9| > 1e-7).
    bool parse_wm_size_override()
    {
        std::string out;
        if (!adb_shell("wm size", out, 3000)) {
            diag("`adb shell wm size` failed");
            return false;
        }
        int w = 0, h = 0;
        const std::string marker = "Override size: ";
        size_t pos = out.find(marker);
        if (pos == std::string::npos) {
            diag("no Override size in `wm size`; run `adb shell wm size 1080x1920`");
            return false;
        }
        if (std::sscanf(out.c_str() + pos + marker.size(), "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) {
            diag("malformed Override size in `wm size`");
            return false;
        }
        // Match ControlScaleProxy: the effective (landscape) ratio must equal
        // 1280/720 within 1e-7. `adb shell wm size WxH` is written in the
        // device's natural (portrait) orientation, so the docs' canonical
        // command is `wm size 1080x1920` — a 9:16 portrait write that becomes
        // 16:9 once the landscape game occupies the display. Accept either
        // write direction and normalise to (wide, tall).
        constexpr double kAllowedRatio = 1280.0 / 720.0;
        int wide = std::max(w, h);
        int tall = std::min(w, h);
        double r = static_cast<double>(wide) / static_cast<double>(tall);
        if (std::fabs(r - kAllowedRatio) > 1e-7) {
            diag("override aspect ratio not 16:9; got " + std::to_string(w) + "x" + std::to_string(h));
            return false;
        }
        m_override_w = wide;
        m_override_h = tall;
        diag("wm size override: " + std::to_string(w) + "x" + std::to_string(h));
        return true;
    }

    void teardown() {}

    std::string m_adb;
    std::string m_serial;
    std::string m_uuid;
    bool m_connected = false;
    // Logical-natural display size set by `adb shell wm size <W>x<H>` (e.g. 1080x1920).
    // MAA's ControlScaleProxy rejects any screencap whose aspect ratio is not 16:9,
    // and the official docs (device/android.html#更改分辨率) instruct users to override
    // wm size for non-16:9 phones. DroidCast's MediaProjection captures the real display
    // (physical, after SurfaceFlinger stretch), so we cache the override here at connect
    // time and non-uniform-resize every frame back into that logical geometry.
    int m_override_w = 0;
    int m_override_h = 0;
    int m_sdk = 0;   // ro.build.version.sdk; read at connect (swipe path)
    std::mutex m_touch_mu;
    std::mutex m_chan_mu;
    long long m_last_repair_ms = 0;
    // contact -> last (x, y) for synthesizing `input motionevent UP x y`.
    std::map<int, std::pair<int, int>> m_contact_pos;
};

} // namespace (anonymous)

// ============================================================================
// 5. C exports (MaaFramework ControlUnit ABI).
//    NOTE: must stay OUTSIDE the anonymous namespace — functions there get
//    internal linkage and would not be visible to GetProcAddress.
// ============================================================================
extern "C" __declspec(dllexport) const char* MaaAdbControlUnitGetVersion()
{
    return "MaaFastcap-1.6.2";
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