#define UNICODE
#define _UNICODE
#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#include <cmath>

#include "PluginInterface.h"

namespace {

struct QuotaBucket {
    bool valid = false;
    double remaining_fraction = 0.0; // 0.0 ~ 1.0
    std::wstring reset_local_str;    // e.g. L"12-11 02:06"
    std::wstring countdown_str;      // e.g. L"1小时46分"
};

struct UsageSnapshot {
    bool has_data = false;
    bool fetching = false;
    std::wstring status_msg = L"正在获取额度...";
    std::wstring last_update_str = L"--:--:--";
    QuotaBucket gemini_5h;
    QuotaBucket gemini_weekly;
    QuotaBucket thirdp_5h;
    QuotaBucket thirdp_weekly;
};

// Parse ISO-8601 UTC string "YYYY-MM-DDTHH:MM:SSZ" into local time & countdown
void ParseIsoUtcTime(const std::string& iso, std::wstring& out_local, std::wstring& out_countdown) {
    out_local.clear();
    out_countdown.clear();
    if (iso.size() < 19) return;

    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    if (sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &yr, &mo, &dy, &hr, &mn, &sc) != 6) {
        return;
    }

    SYSTEMTIME st_utc{};
    st_utc.wYear = static_cast<WORD>(yr);
    st_utc.wMonth = static_cast<WORD>(mo);
    st_utc.wDay = static_cast<WORD>(dy);
    st_utc.wHour = static_cast<WORD>(hr);
    st_utc.wMinute = static_cast<WORD>(mn);
    st_utc.wSecond = static_cast<WORD>(sc);

    SYSTEMTIME st_local{};
    if (SystemTimeToTzSpecificLocalTime(nullptr, &st_utc, &st_local)) {
        wchar_t buf[32]{};
        swprintf_s(buf, L"%02d-%02d %02d:%02d", st_local.wMonth, st_local.wDay, st_local.wHour, st_local.wMinute);
        out_local = buf;
    }

    FILETIME ft_target{}, ft_now{};
    if (SystemTimeToFileTime(&st_utc, &ft_target)) {
        GetSystemTimeAsFileTime(&ft_now);
        ULARGE_INTEGER u_target{}, u_now{};
        u_target.LowPart = ft_target.dwLowDateTime;
        u_target.HighPart = ft_target.dwHighDateTime;
        u_now.LowPart = ft_now.dwLowDateTime;
        u_now.HighPart = ft_now.dwHighDateTime;

        if (u_target.QuadPart > u_now.QuadPart) {
            unsigned long long diff_sec = (u_target.QuadPart - u_now.QuadPart) / 10000000ULL;
            unsigned long long days = diff_sec / 86400ULL;
            unsigned long long hours = (diff_sec % 86400ULL) / 3600ULL;
            unsigned long long mins = (diff_sec % 3600ULL) / 60ULL;
            wchar_t cbuf[64]{};
            if (days > 0) {
                swprintf_s(cbuf, L"%llu天%llu小时", days, hours);
            } else if (hours > 0) {
                swprintf_s(cbuf, L"%llu小时%llu分", hours, mins);
            } else {
                swprintf_s(cbuf, L"%llu分钟", mins);
            }
            out_countdown = cbuf;
        } else {
            out_countdown = L"即将重置";
        }
    }
}

bool ExtractBucket(const std::string& json, const char* bucket_id, QuotaBucket& out) {
    out = QuotaBucket{};
    std::string needle = std::string("\"id\":\"") + bucket_id + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) {
        // Also allow space after colon just in case
        needle = std::string("\"id\": \"") + bucket_id + "\"";
        pos = json.find(needle);
        if (pos == std::string::npos) return false;
    }

    // Find bounding object '}' (no nested objects inside a bucket)
    size_t obj_end = json.find('}', pos);
    if (obj_end == std::string::npos) return false;
    std::string sub = json.substr(pos, obj_end - pos + 1);

    // remaining_fraction
    const char* rf_key = "\"remaining_fraction\":";
    size_t rf_pos = sub.find(rf_key);
    if (rf_pos == std::string::npos) return false;
    rf_pos += strlen(rf_key);
    while (rf_pos < sub.size() && (sub[rf_pos] == ' ' || sub[rf_pos] == '\t')) ++rf_pos;
    char* endptr = nullptr;
    double val = strtod(sub.c_str() + rf_pos, &endptr);
    if (endptr == sub.c_str() + rf_pos) return false;
    if (val < 0.0) val = 0.0;
    if (val > 1.0) val = 1.0;

    out.valid = true;
    out.remaining_fraction = val;

    // optional reset_time
    const char* rt_key = "\"reset_time\":\"";
    size_t rt_pos = sub.find(rt_key);
    if (rt_pos != std::string::npos) {
        rt_pos += strlen(rt_key);
        size_t rt_end = sub.find('"', rt_pos);
        if (rt_end != std::string::npos) {
            std::string iso = sub.substr(rt_pos, rt_end - rt_pos);
            ParseIsoUtcTime(iso, out.reset_local_str, out.countdown_str);
        }
    }
    return true;
}

std::wstring FindAgyExecutable() {
    wchar_t local_app[MAX_PATH]{};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        std::wstring candidate = std::wstring(local_app) + L"\\agy\\bin\\agy.exe";
        DWORD attr = GetFileAttributesW(candidate.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            return candidate;
        }
    }
    wchar_t found[MAX_PATH]{};
    if (SearchPathW(nullptr, L"agy.exe", nullptr, MAX_PATH, found, nullptr) > 0) {
        return std::wstring(found);
    }
    return L"";
}

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif

typedef HANDLE HPCON_T;
typedef HRESULT (WINAPI *PFN_CreatePseudoConsole)(COORD, HANDLE, HANDLE, DWORD, HPCON_T*);
typedef void (WINAPI *PFN_ClosePseudoConsole)(HPCON_T);

std::string StripAnsiAndControls(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == 0x1B) {
            if (i + 1 < raw.size() && raw[i + 1] == '[') {
                // CSI sequence: ESC [ ... final byte 0x40..0x7E
                i += 2;
                while (i < raw.size()) {
                    unsigned char fc = static_cast<unsigned char>(raw[i]);
                    if (fc >= 0x40 && fc <= 0x7E) break;
                    ++i;
                }
                continue;
            }
            if (i + 1 < raw.size() && raw[i + 1] == ']') {
                // OSC sequence: ESC ] ... BEL (0x07) or ST (ESC \)
                i += 2;
                while (i < raw.size()) {
                    if (raw[i] == '\x07') break;
                    if (raw[i] == '\x1B' && i + 1 < raw.size() && raw[i + 1] == '\\') {
                        ++i;
                        break;
                    }
                    ++i;
                }
                continue;
            }
            continue;
        }
        if (c == '\r' || c == '\n') continue;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

bool RunAgyUsageJson(std::string& stdout_data, std::wstring& err_msg) {
    stdout_data.clear();
    std::wstring agy_path = FindAgyExecutable();
    if (agy_path.empty()) {
        err_msg = L"未找到 agy.exe (请安装 Antigravity CLI)";
        return false;
    }

    std::wstring cmd = L"\"" + agy_path + L"\" usage --json";
    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');

    // Prefer ConPTY (Windows 10 1809+): gives agy.exe and any child console processes
    // (such as MCP node.exe servers) an invisible pseudo-console so Windows Terminal / conhost
    // never flashes a visible window on the user's desktop.
    HMODULE hK32 = GetModuleHandleW(L"kernel32.dll");
    auto pCreatePC = hK32 ? reinterpret_cast<PFN_CreatePseudoConsole>(GetProcAddress(hK32, "CreatePseudoConsole")) : nullptr;
    auto pClosePC = hK32 ? reinterpret_cast<PFN_ClosePseudoConsole>(GetProcAddress(hK32, "ClosePseudoConsole")) : nullptr;

    if (pCreatePC && pClosePC) {
        HANDLE hPipeInRead = nullptr, hPipeInWrite = nullptr;
        HANDLE hPipeOutRead = nullptr, hPipeOutWrite = nullptr;
        if (CreatePipe(&hPipeInRead, &hPipeInWrite, nullptr, 0) &&
            CreatePipe(&hPipeOutRead, &hPipeOutWrite, nullptr, 0)) {

            COORD size{ 240, 40 };
            HPCON_T hPC = nullptr;
            if (SUCCEEDED(pCreatePC(size, hPipeInRead, hPipeOutWrite, 0, &hPC)) && hPC) {
                CloseHandle(hPipeInRead);
                CloseHandle(hPipeOutWrite);

                SIZE_T attrSize = 0;
                InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
                std::vector<BYTE> attrBuf(attrSize);
                auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
                if (InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize) &&
                    UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                              hPC, sizeof(HPCON_T), nullptr, nullptr)) {

                    wchar_t desk_name[] = L"AgyUsageHiddenDesk";
                    HDESK hDesk = CreateDesktopW(
                        desk_name, nullptr, nullptr, 0,
                        DESKTOP_CREATEWINDOW | DESKTOP_WRITEOBJECTS | DESKTOP_READOBJECTS | DESKTOP_SWITCHDESKTOP | GENERIC_ALL,
                        nullptr
                    );

                    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
                    if (hJob) {
                        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
                        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
                    }

                    STARTUPINFOEXW si{};
                    si.StartupInfo.cb = sizeof(STARTUPINFOEXW);
                    si.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
                    si.StartupInfo.wShowWindow = SW_HIDE;
                    if (hDesk) si.StartupInfo.lpDesktop = desk_name;
                    si.lpAttributeList = attrList;

                    PROCESS_INFORMATION pi{};
                    BOOL ok = CreateProcessW(
                        nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                        EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi
                    );

                    if (!ok) {
                        if (hJob) CloseHandle(hJob);
                        if (hDesk) CloseDesktop(hDesk);
                        DeleteProcThreadAttributeList(attrList);
                        pClosePC(hPC);
                        CloseHandle(hPipeInWrite);
                        CloseHandle(hPipeOutRead);
                        err_msg = L"启动 agy.exe 失败";
                        return false;
                    }

                    if (hJob) AssignProcessToJobObject(hJob, pi.hProcess);

                    std::string raw_out;
                    char buf[4096];
                    DWORD avail = 0, bytes_read = 0;
                    DWORD start_tick = GetTickCount();
                    for (;;) {
                        while (PeekNamedPipe(hPipeOutRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                            if (ReadFile(hPipeOutRead, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
                                raw_out.append(buf, bytes_read);
                            } else {
                                break;
                            }
                        }
                        if (WaitForSingleObject(pi.hProcess, 40) == WAIT_OBJECT_0) {
                            Sleep(80);
                            while (PeekNamedPipe(hPipeOutRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                                if (ReadFile(hPipeOutRead, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
                                    raw_out.append(buf, bytes_read);
                                } else {
                                    break;
                                }
                            }
                            break;
                        }
                        if (GetTickCount() - start_tick > 15000) {
                            TerminateProcess(pi.hProcess, 1);
                            if (hJob) CloseHandle(hJob);
                            DeleteProcThreadAttributeList(attrList);
                            pClosePC(hPC);
                            CloseHandle(hPipeInWrite);
                            CloseHandle(hPipeOutRead);
                            CloseHandle(pi.hProcess);
                            CloseHandle(pi.hThread);
                            if (hDesk) CloseDesktop(hDesk);
                            err_msg = L"查询超时 (>15s)";
                            return false;
                        }
                    }

                    DWORD exit_code = 1;
                    GetExitCodeProcess(pi.hProcess, &exit_code);
                    if (hJob) CloseHandle(hJob);
                    DeleteProcThreadAttributeList(attrList);
                    pClosePC(hPC);
                    CloseHandle(hPipeInWrite);
                    CloseHandle(hPipeOutRead);
                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                    if (hDesk) CloseDesktop(hDesk);

                    stdout_data = StripAnsiAndControls(raw_out);
                    if (exit_code != 0) {
                        err_msg = L"agy 返回错误码";
                        return false;
                    }
                    return true;
                }
                DeleteProcThreadAttributeList(attrList);
                pClosePC(hPC);
                CloseHandle(hPipeInWrite);
                CloseHandle(hPipeOutRead);
            } else {
                CloseHandle(hPipeInRead);
                CloseHandle(hPipeInWrite);
                CloseHandle(hPipeOutRead);
                CloseHandle(hPipeOutWrite);
            }
        } else {
            if (hPipeInRead) CloseHandle(hPipeInRead);
            if (hPipeInWrite) CloseHandle(hPipeInWrite);
            if (hPipeOutRead) CloseHandle(hPipeOutRead);
            if (hPipeOutWrite) CloseHandle(hPipeOutWrite);
        }
    }

    // Fallback for older Windows without ConPTY
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hReadPipe = nullptr, hWritePipe = nullptr;
    if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
        err_msg = L"创建管道失败";
        return false;
    }
    SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWritePipe;
    si.hStdError = hWritePipe;

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(
        nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi
    );
    CloseHandle(hWritePipe);

    if (!ok) {
        CloseHandle(hReadPipe);
        err_msg = L"启动 agy.exe 失败";
        return false;
    }

    DWORD start_tick = GetTickCount();
    char buf[4096];
    DWORD avail = 0, bytes_read = 0;
    for (;;) {
        if (PeekNamedPipe(hReadPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            if (ReadFile(hReadPipe, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
                stdout_data.append(buf, bytes_read);
                continue;
            }
        }
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
            while (ReadFile(hReadPipe, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
                stdout_data.append(buf, bytes_read);
            }
            break;
        }
        if (GetTickCount() - start_tick > 15000) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(hReadPipe);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            err_msg = L"查询超时 (>15s)";
            return false;
        }
    }

    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(hReadPipe);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (exit_code != 0) {
        err_msg = L"agy 返回错误码";
        return false;
    }
    return true;
}

class AgyPlugin;

class AgyItem : public IPluginItem {
public:
    enum Kind {
        ITEM_GEMINI_5H = 0,
        ITEM_GEMINI_WEEKLY = 1,
        ITEM_3P_5H = 2,
        ITEM_3P_WEEKLY = 3
    };

    AgyItem(AgyPlugin* parent, Kind kind) : m_parent(parent), m_kind(kind) {}

    const wchar_t* GetItemName() const override {
        switch (m_kind) {
            case ITEM_GEMINI_5H:     return L"Antigravity Gemini 5h 额度";
            case ITEM_GEMINI_WEEKLY: return L"Antigravity Gemini 本周额度";
            case ITEM_3P_5H:         return L"Antigravity Claude/GPT 5h 额度";
            case ITEM_3P_WEEKLY:     return L"Antigravity Claude/GPT 本周额度";
        }
        return L"";
    }

    const wchar_t* GetItemId() const override {
        switch (m_kind) {
            case ITEM_GEMINI_5H:     return L"AgyUsage_Gemini_5h";
            case ITEM_GEMINI_WEEKLY: return L"AgyUsage_Gemini_Weekly";
            case ITEM_3P_5H:         return L"AgyUsage_3P_5h";
            case ITEM_3P_WEEKLY:     return L"AgyUsage_3P_Weekly";
        }
        return L"";
    }

    const wchar_t* GetItemLableText() const override {
        switch (m_kind) {
            case ITEM_GEMINI_5H:     return L"AGY 5h: ";
            case ITEM_GEMINI_WEEKLY: return L"AGY 周: ";
            case ITEM_3P_5H:         return L"3P 5h: ";
            case ITEM_3P_WEEKLY:     return L"3P 周: ";
        }
        return L"";
    }

    const wchar_t* GetItemValueText() const override {
        return m_value_text.c_str();
    }

    const wchar_t* GetItemValueSampleText() const override {
        return L"100%";
    }

    int IsDrawResourceUsageGraph() const override {
        return 1;
    }

    float GetResourceUsageGraphValue() const override {
        return m_graph_value;
    }

    int OnMouseEvent(MouseEventType type, int x, int y, void* hWnd, int flag) override;

    void UpdateDisplay(const UsageSnapshot& snap) {
        const QuotaBucket* b = nullptr;
        switch (m_kind) {
            case ITEM_GEMINI_5H:     b = &snap.gemini_5h; break;
            case ITEM_GEMINI_WEEKLY: b = &snap.gemini_weekly; break;
            case ITEM_3P_5H:         b = &snap.thirdp_5h; break;
            case ITEM_3P_WEEKLY:     b = &snap.thirdp_weekly; break;
        }
        if (b && b->valid) {
            int pct = static_cast<int>(std::round(b->remaining_fraction * 100.0));
            wchar_t buf[16]{};
            swprintf_s(buf, L"%d%%", pct);
            m_value_text = buf;
            m_graph_value = static_cast<float>(b->remaining_fraction);
        } else if (!snap.has_data && snap.fetching) {
            m_value_text = L"...";
            m_graph_value = 0.0f;
        } else {
            m_value_text = L"--";
            m_graph_value = 0.0f;
        }
    }

private:
    AgyPlugin* m_parent;
    Kind m_kind;
    std::wstring m_value_text = L"...";
    float m_graph_value = 0.0f;
};

class AgyPlugin : public ITMPlugin {
public:
    AgyPlugin()
        : m_items{
            AgyItem(this, AgyItem::ITEM_GEMINI_5H),
            AgyItem(this, AgyItem::ITEM_GEMINI_WEEKLY),
            AgyItem(this, AgyItem::ITEM_3P_5H),
            AgyItem(this, AgyItem::ITEM_3P_WEEKLY)
        }
    {
        InitializeCriticalSection(&m_cs);
        m_snapshot.fetching = true;
        m_wake_event = CreateEventW(nullptr, FALSE, TRUE, nullptr); // signaled initially
        m_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_thread = CreateThread(nullptr, 0, WorkerProc, this, 0, nullptr);
    }

    ~AgyPlugin() {
        if (m_stop_event) SetEvent(m_stop_event);
        if (m_wake_event) SetEvent(m_wake_event);
        if (m_thread) {
            WaitForSingleObject(m_thread, 2000);
            CloseHandle(m_thread);
        }
        if (m_wake_event) CloseHandle(m_wake_event);
        if (m_stop_event) CloseHandle(m_stop_event);
        DeleteCriticalSection(&m_cs);
    }

    IPluginItem* GetItem(int index) override {
        if (index >= 0 && index < 4) return &m_items[index];
        return nullptr;
    }

    void DataRequired() override {
        UsageSnapshot local_snap;
        EnterCriticalSection(&m_cs);
        local_snap = m_snapshot;
        LeaveCriticalSection(&m_cs);

        for (int i = 0; i < 4; ++i) {
            m_items[i].UpdateDisplay(local_snap);
        }
        BuildTooltip(local_snap);
    }

    const wchar_t* GetInfo(PluginInfoIndex index) override {
        switch (index) {
            case TMI_NAME:        return L"Antigravity 额度监控";
            case TMI_DESCRIPTION: return L"通过官方 agy CLI 查询并显示 Google Antigravity (Gemini / Claude / GPT) 剩余额度。";
            case TMI_AUTHOR:      return L"Antigravity Assistant";
            case TMI_COPYRIGHT:   return L"MIT";
            case TMI_VERSION:     return L"1.0.4";
            case TMI_URL:         return L"https://antigravity.google";
            default:              return L"";
        }
    }

    const wchar_t* GetTooltipInfo() override {
        return m_tooltip.c_str();
    }

    int GetCommandCount() override {
        return 1;
    }

    const wchar_t* GetCommandName(int command_index) override {
        if (command_index == 0) return L"立即刷新 Antigravity 额度";
        return nullptr;
    }

    void OnPluginCommand(int command_index, void* hWnd, void* para) override {
        if (command_index == 0) {
            TriggerRefresh();
        }
    }

    void TriggerRefresh() {
        if (m_wake_event) SetEvent(m_wake_event);
    }

private:
    static DWORD WINAPI WorkerProc(LPVOID param) {
        auto* self = static_cast<AgyPlugin*>(param);
        HANDLE handles[2] = { self->m_stop_event, self->m_wake_event };
        const DWORD REFRESH_INTERVAL_MS = 900000; // 15 minutes

        for (;;) {
            DWORD w = WaitForMultipleObjects(2, handles, FALSE, REFRESH_INTERVAL_MS);
            if (w == WAIT_OBJECT_0) {
                break; // stop signaled
            }
            self->FetchOnce();
        }
        return 0;
    }

    void FetchOnce() {
        EnterCriticalSection(&m_cs);
        m_snapshot.fetching = true;
        LeaveCriticalSection(&m_cs);

        std::string raw_json;
        std::wstring err;
        bool ok = RunAgyUsageJson(raw_json, err);

        UsageSnapshot next;
        EnterCriticalSection(&m_cs);
        next = m_snapshot;
        LeaveCriticalSection(&m_cs);

        next.fetching = false;
        SYSTEMTIME lt{};
        GetLocalTime(&lt);
        wchar_t tbuf[16]{};
        swprintf_s(tbuf, L"%02d:%02d:%02d", lt.wHour, lt.wMinute, lt.wSecond);
        next.last_update_str = tbuf;

        if (ok) {
            bool b1 = ExtractBucket(raw_json, "gemini-5h", next.gemini_5h);
            bool b2 = ExtractBucket(raw_json, "gemini-weekly", next.gemini_weekly);
            ExtractBucket(raw_json, "3p-5h", next.thirdp_5h);
            ExtractBucket(raw_json, "3p-weekly", next.thirdp_weekly);
            if (b1 || b2) {
                next.has_data = true;
                next.status_msg = L"正常";
            } else {
                next.status_msg = L"未解析到额度字段（请确认 agy 已登录）";
            }
        } else {
            next.status_msg = err;
        }

        EnterCriticalSection(&m_cs);
        m_snapshot = next;
        LeaveCriticalSection(&m_cs);
    }

    void BuildTooltip(const UsageSnapshot& s) {
        std::wstring tip = L"Antigravity 额度监控\n";
        if (s.has_data) {
            auto append_line = [&](const wchar_t* label, const QuotaBucket& b) {
                if (!b.valid) return;
                wchar_t buf[160]{};
                if (!b.countdown_str.empty() && !b.reset_local_str.empty()) {
                    swprintf_s(buf, L"%s: %.1f%% (还剩 %s | 重置 %s)\n",
                               label, b.remaining_fraction * 100.0,
                               b.countdown_str.c_str(), b.reset_local_str.c_str());
                } else {
                    swprintf_s(buf, L"%s: %.1f%%\n", label, b.remaining_fraction * 100.0);
                }
                tip += buf;
            };
            append_line(L"Gemini 5h 剩余", s.gemini_5h);
            append_line(L"Gemini 周 剩余", s.gemini_weekly);
            append_line(L"Claude/GPT 5h", s.thirdp_5h);
            append_line(L"Claude/GPT 周", s.thirdp_weekly);
        } else {
            tip += L"状态: " + s.status_msg + L"\n";
        }
        tip += L"更新: " + s.last_update_str + L" (双击或右键立即刷新)";
        m_tooltip = tip;
    }

    AgyItem m_items[4];
    CRITICAL_SECTION m_cs{};
    HANDLE m_wake_event = nullptr;
    HANDLE m_stop_event = nullptr;
    HANDLE m_thread = nullptr;
    UsageSnapshot m_snapshot;
    std::wstring m_tooltip = L"Antigravity 额度监控\n正在获取...";
};

int AgyItem::OnMouseEvent(MouseEventType type, int x, int y, void* hWnd, int flag) {
    if (type == MT_DBCLICKED && m_parent) {
        m_parent->TriggerRefresh();
        return 1;
    }
    return 0;
}

} // namespace

extern "C" __declspec(dllexport) ITMPlugin* TMPluginGetInstance() {
    static AgyPlugin instance;
    return &instance;
}
