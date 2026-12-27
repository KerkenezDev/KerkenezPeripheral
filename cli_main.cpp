#include "peripheral_core.h"
#include "peripheral_ipc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <string>

#pragma comment(lib, "advapi32.lib")

// Exit codes harmonized with SUITE_CLI_CONTRACT.md v1
enum CliExitCode {
    EXIT_OK              = 0,
    EXIT_RUNTIME_ERROR   = 1,
    EXIT_INVALID_ARGS    = 2,
    EXIT_NOT_FOUND       = 3,
    EXIT_DAEMON_OFFLINE  = 4,
    EXIT_POLICY_DENIED   = 5,
    EXIT_TIMEOUT         = 6
};

struct GlobalOptions {
    bool json = false;
    bool speech = false;
    bool manifest = false;
    bool skill = false;
    bool version = false;
    bool help = false;
    bool fresh = false;
    bool mcp = false;
    bool hasDataDir = false;
    std::wstring dataDir;
    int maxSpeechChars = 450;

    // config set flags
    bool hasInterval = false;
    DWORD intervalMs = 0;
    std::string intervalLabel;
    bool hasAutoStart = false;
    bool autoStartVal = false;
    bool hasLowAlert = false;
    int lowAlertVal = 0;
    bool hasTheme = false;
    ThemeMode themeVal = THEME_SYSTEM;

    std::vector<std::string> positional;
};

static void SetupUtf8Console() {
    SetConsoleOutputCP(CP_UTF8);
}

static void WriteUtf8Out(const std::string& s) {
    fwrite(s.data(), 1, s.size(), stdout);
    fflush(stdout);
}

static void WriteUtf8Err(const std::string& s) {
    fwrite(s.data(), 1, s.size(), stderr);
    fflush(stderr);
}

static int EmitError(const GlobalOptions& opts, int exitCode, const char* code, const char* message, const char* speechClip) {
    if (opts.json || opts.speech) {
        char escMsg[1024];
        EscapeJsonStringA(message, escMsg, sizeof(escMsg));
        std::string err = "{\"ok\":false,\"code\":\"";
        err += code;
        err += "\",\"error\":\"";
        err += escMsg;
        err += "\"";
        if (opts.speech) {
            if (speechClip && speechClip[0] != '\0') {
                err += ",\"speech\":{\"segments\":[{\"clip\":\"";
                err += speechClip;
                err += "\",\"pause_ms\":0}]}";
            } else {
                err += ",\"speech\":{\"segments\":[{\"tts\":\"";
                err += escMsg;
                err += "\",\"pause_ms\":0}]}";
            }
        }
        err += "}\n";
        WriteUtf8Err(err);
    } else {
        fprintf(stderr, "Error [%s]: %s\n", code, message);
    }
    return exitCode;
}

static bool ParseIntervalArg(const char* val, DWORD* outMs, std::string* outLabel) {
    if (_stricmp(val, "1m") == 0 || strcmp(val, "60") == 0 || strcmp(val, "60000") == 0) {
        *outMs = 60000; *outLabel = "1m"; return true;
    }
    if (_stricmp(val, "2m") == 0 || strcmp(val, "120") == 0 || strcmp(val, "120000") == 0) {
        *outMs = 120000; *outLabel = "2m"; return true;
    }
    if (_stricmp(val, "5m") == 0 || strcmp(val, "300") == 0 || strcmp(val, "300000") == 0) {
        *outMs = 300000; *outLabel = "5m"; return true;
    }
    if (_stricmp(val, "10m") == 0 || strcmp(val, "600") == 0 || strcmp(val, "600000") == 0) {
        *outMs = 600000; *outLabel = "10m"; return true;
    }
    return false;
}

static bool ParseArgs(int argc, char* argv[], GlobalOptions* opts, std::string* outErr) {
    bool afterDashDash = false;
    for (int i = 1; i < argc; i++) {
        const char* arg = argv[i];
        if (afterDashDash) {
            opts->positional.push_back(arg);
            continue;
        }
        if (strcmp(arg, "--") == 0) {
            afterDashDash = true;
            continue;
        }
        if (strcmp(arg, "--json") == 0) { opts->json = true; continue; }
        if (strcmp(arg, "--speech") == 0) { opts->speech = true; continue; }
        if (strcmp(arg, "--manifest") == 0) { opts->manifest = true; continue; }
        if (strcmp(arg, "--skill") == 0) { opts->skill = true; continue; }
        if (strcmp(arg, "--version") == 0 || strcmp(arg, "-v") == 0) { opts->version = true; continue; }
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) { opts->help = true; continue; }
        if (strcmp(arg, "--fresh") == 0) { opts->fresh = true; continue; }
        if (strcmp(arg, "--mcp") == 0) { opts->mcp = true; continue; }

        if (strcmp(arg, "--data-dir") == 0) {
            if (i + 1 >= argc) { *outErr = "Missing value for --data-dir."; return false; }
            opts->hasDataDir = true;
            opts->dataDir = Utf8ToWide(argv[++i]);
            continue;
        }
        if (strcmp(arg, "--max-speech-chars") == 0) {
            if (i + 1 >= argc) { *outErr = "Missing value for --max-speech-chars."; return false; }
            int v = atoi(argv[++i]);
            if (v < 40 || v > 4000) { *outErr = "--max-speech-chars must be between 40 and 4000."; return false; }
            opts->maxSpeechChars = v;
            continue;
        }
        if (strcmp(arg, "--interval") == 0) {
            if (i + 1 >= argc) { *outErr = "Missing value for --interval."; return false; }
            if (!ParseIntervalArg(argv[++i], &opts->intervalMs, &opts->intervalLabel)) {
                *outErr = "Invalid --interval value. Use 1m, 2m, 5m, or 10m.";
                return false;
            }
            opts->hasInterval = true;
            continue;
        }
        if (strcmp(arg, "--autostart") == 0) {
            if (i + 1 >= argc) { *outErr = "Missing value for --autostart."; return false; }
            const char* v = argv[++i];
            if (_stricmp(v, "on") == 0 || _stricmp(v, "true") == 0 || strcmp(v, "1") == 0) {
                opts->hasAutoStart = true;
                opts->autoStartVal = true;
            } else if (_stricmp(v, "off") == 0 || _stricmp(v, "false") == 0 || strcmp(v, "0") == 0) {
                opts->hasAutoStart = true;
                opts->autoStartVal = false;
            } else {
                *outErr = "Invalid --autostart value. Use on or off.";
                return false;
            }
            continue;
        }
        if (strcmp(arg, "--low-alert") == 0) {
            if (i + 1 >= argc) { *outErr = "Missing value for --low-alert."; return false; }
            char* endp = NULL;
            long v = strtol(argv[++i], &endp, 10);
            if (!endp || *endp != '\0' || v < MIN_LOW_ALERT_PCT || v > MAX_LOW_ALERT_PCT) {
                *outErr = "--low-alert must be an integer between 5 and 50.";
                return false;
            }
            opts->hasLowAlert = true;
            opts->lowAlertVal = (int)v;
            continue;
        }
        if (strcmp(arg, "--theme") == 0) {
            if (i + 1 >= argc) { *outErr = "Missing value for --theme."; return false; }
            const char* v = argv[++i];
            if (_stricmp(v, "system") == 0) opts->themeVal = THEME_SYSTEM;
            else if (_stricmp(v, "dark") == 0) opts->themeVal = THEME_DARK;
            else if (_stricmp(v, "light") == 0) opts->themeVal = THEME_LIGHT;
            else {
                *outErr = "Invalid --theme value. Use system, dark, or light.";
                return false;
            }
            opts->hasTheme = true;
            continue;
        }

        if (arg[0] == '-' && arg[1] != '\0') {
            *outErr = std::string("Unknown option: ") + arg;
            return false;
        }

        opts->positional.push_back(arg);
    }
    return true;
}

static void PrintGlobalHelp() {
    WriteUtf8Out(
        "kperipheral " APP_VERSION_A " — KerkenezPeripheral Companion CLI\n"
        "\n"
        "Usage:\n"
        "  kperipheral <command> [options]\n"
        "\n"
        "Read Commands:\n"
        "  status [--fresh]                  Show all peripheral statuses and daemon info\n"
        "  battery [target] [--fresh]        Query battery (mouse|headset|keyboard|controller|all|<name>)\n"
        "  devices                           Enumerate connected supported HID/BLE peripherals\n"
        "  config get                        Show refresh interval, autostart, and low-alert threshold\n"
        "\n"
        "Mutating Commands (impact: low):\n"
        "  refresh                           Trigger immediate HID/BLE poll\n"
        "  config set [options]              Update settings (--interval, --autostart, --low-alert)\n"
        "  daemon <start|stop|restart|status> Manage KerkenezPeripheral tray daemon\n"
        "\n"
        "Global Flags:\n"
        "  --json                            Emit snake_case JSON on stdout (errors on stderr)\n"
        "  --speech                          Emit kvoice segment queue (embedded when used with --json)\n"
        "  --manifest                        Emit declarative plugin.json (schema_version: 1)\n"
        "  --skill                           Print bundled agent SKILL.md guide\n"
        "  --data-dir <dir>                  Override config/state directory\n"
        "  --max-speech-chars <n>            Max spoken TTS text length (default: 450)\n"
        "  -v, --version                     Show version\n"
        "  -h, --help                        Show help\n"
    );
}

static void PrintCommandHelp(const std::string& cmd) {
    if (cmd == "status") {
        WriteUtf8Out("Usage: kperipheral status [--fresh] [--json] [--speech] [--data-dir <dir>]\n");
    } else if (cmd == "battery") {
        WriteUtf8Out("Usage: kperipheral battery [mouse|headset|keyboard|controller|all|<query>] [--fresh] [--json] [--speech]\n");
    } else if (cmd == "devices") {
        WriteUtf8Out("Usage: kperipheral devices [--json] [--speech]\n");
    } else if (cmd == "refresh") {
        WriteUtf8Out("Usage: kperipheral refresh [--json] [--speech] [--data-dir <dir>]\n");
    } else if (cmd == "config") {
        WriteUtf8Out(
            "Usage:\n"
            "  kperipheral config get [--json] [--speech]\n"
            "  kperipheral config set [--interval 1m|2m|5m|10m] [--autostart on|off] [--low-alert <5..50>] [--json]\n"
        );
    } else if (cmd == "daemon") {
        WriteUtf8Out("Usage: kperipheral daemon <start|stop|restart|status> [--json]\n");
    } else {
        PrintGlobalHelp();
    }
}

static void PrintSkill() {
    WriteUtf8Out(
        "---\n"
        "name: kperipheral\n"
        "description: Query wireless peripheral battery levels, charging state, and manage KerkenezPeripheral from the CLI.\n"
        "---\n"
        "\n"
        "# Kerkenez Peripheral (`kperipheral`)\n"
        "\n"
        "Console companion CLI for **KerkenezPeripheral** (multi-vendor wireless mouse, headset, keyboard, and controller battery monitor).\n"
        "\n"
        "## Agent Rules\n"
        "1. Always pass `--json` (and `--speech` when driving `kvoice`).\n"
        "2. Check exit codes: `0` ok, `1` runtime/IO, `2` invalid args, `3` not found, `4` daemon offline/unavailable, `6` timeout.\n"
        "3. Omit `--mcp`; this CLI is manifest-driven (`kperipheral --manifest`).\n"
        "\n"
        "## Commands\n"
        "- `kperipheral status [--fresh] --json`\n"
        "- `kperipheral battery [mouse|headset|keyboard|controller|all|<name>] [--fresh] --json --speech`\n"
        "- `kperipheral devices --json`\n"
        "- `kperipheral refresh --json --speech`\n"
        "- `kperipheral config get --json`\n"
        "- `kperipheral config set [--interval 1m|2m|5m|10m] [--autostart on|off] [--low-alert <5..50>] --json`\n"
        "- `kperipheral daemon <start|stop|restart|status> --json`\n"
    );
}

static void AddUniqueHotword(std::vector<std::string>* list, const std::string& phrase) {
    if (phrase.empty()) return;
    for (size_t i = 0; i < list->size(); i++) {
        if (_stricmp((*list)[i].c_str(), phrase.c_str()) == 0) return;
    }
    list->push_back(phrase);
}

static int PrintManifest() {
    AppConfig cfg = { DEFAULT_REFRESH_INTERVAL_MS, DEFAULT_LOW_ALERT_PCT };
    PeripheralDevice devs[MAX_TRACKED_DEVICES];
    int devCount = 0;
    StateSnapshotMeta meta = {0};

    if (!LoadStateSnapshot(&cfg, devs, &devCount, MAX_TRACKED_DEVICES, &meta)) {
        LoadConfigAndDevices(&cfg, devs, &devCount, MAX_TRACKED_DEVICES);
    }

    std::vector<std::string> dynamicWords;
    for (int i = 0; i < devCount && dynamicWords.size() < 30; i++) {
        std::string defName = WideToUtf8(devs[i].defaultName);
        std::string custName = WideToUtf8(devs[i].customName);
        if (!custName.empty() && dynamicWords.size() < 30) AddUniqueHotword(&dynamicWords, custName);
        if (!defName.empty() && dynamicWords.size() < 30) AddUniqueHotword(&dynamicWords, defName);
    }

    std::string out =
        "{\n"
        "  \"schema_version\": 1,\n"
        "  \"plugin_id\": \"kperipheral\",\n"
        "  \"display_name\": \"Kerkenez Peripheral\",\n"
        "  \"binary\": \"%LOCALAPPDATA%\\\\Programs\\\\Kerkenez\\\\bin\\\\kperipheral.exe\",\n"
        "  \"hotwords\": [\n"
        "    { \"phrase\": \"kperipheral\", \"boost\": 2.0 },\n"
        "    { \"phrase\": \"Kerkenez Peripheral\", \"boost\": 1.8 },\n"
        "    { \"phrase\": \"mouse battery\", \"boost\": 1.8 },\n"
        "    { \"phrase\": \"headset battery\", \"boost\": 1.8 },\n"
        "    { \"phrase\": \"peripheral battery\", \"boost\": 1.7 },\n"
        "    { \"phrase\": \"DeathAdder\", \"boost\": 1.5 },\n"
        "    { \"phrase\": \"BlackShark\", \"boost\": 1.5 }";

    for (size_t i = 0; i < dynamicWords.size(); i++) {
        char esc[512];
        EscapeJsonStringA(dynamicWords[i].c_str(), esc, sizeof(esc));
        out += ",\n    { \"phrase\": \"";
        out += esc;
        out += "\", \"boost\": 1.4 }";
    }

    out +=
        "\n  ],\n"
        "  \"voicepack\": {\n"
        "    \"version\": 1,\n"
        "    \"clips\": {\n"
        "      \"checking_devices\": \"Checking your peripherals.\",\n"
        "      \"no_devices\": \"No wireless peripherals detected.\",\n"
        "      \"mouse_sleep\": \"Your mouse is asleep.\",\n"
        "      \"headset_sleep\": \"Your headset is asleep.\",\n"
        "      \"refreshed\": \"Peripheral battery status refreshed.\",\n"
        "      \"low_warning\": \"You should plug it in soon.\"\n"
        "    }\n"
        "  },\n"
        "  \"commands\": [\n"
        "    {\n"
        "      \"id\": \"kperipheral.battery\",\n"
        "      \"description\": \"Check battery percentage and charging status of wireless peripherals.\",\n"
        "      \"safety\": \"read\",\n"
        "      \"impact\": \"none\",\n"
        "      \"aliases\": [\"mouse battery\", \"headset battery\", \"check peripheral battery\", \"battery level\"],\n"
        "      \"args_schema\": {\n"
        "        \"target\": { \"type\": \"string\", \"default\": \"all\", \"optional\": true },\n"
        "        \"fresh\": { \"type\": \"boolean\", \"default\": false, \"optional\": true }\n"
        "      },\n"
        "      \"cli_template\": [\"battery\", \"{target}\", \"--speech\", \"--json\"]\n"
        "    },\n"
        "    {\n"
        "      \"id\": \"kperipheral.status\",\n"
        "      \"description\": \"Get full connection, battery, and charging status for all tracked peripherals.\",\n"
        "      \"safety\": \"read\",\n"
        "      \"impact\": \"none\",\n"
        "      \"aliases\": [\"peripheral status\", \"connected devices\", \"which peripherals are awake\"],\n"
        "      \"args_schema\": {\n"
        "        \"fresh\": { \"type\": \"boolean\", \"default\": false, \"optional\": true }\n"
        "      },\n"
        "      \"cli_template\": [\"status\", \"--speech\", \"--json\"]\n"
        "    },\n"
        "    {\n"
        "      \"id\": \"kperipheral.refresh\",\n"
        "      \"description\": \"Trigger an immediate wireless peripheral battery poll.\",\n"
        "      \"safety\": \"mutating\",\n"
        "      \"impact\": \"low\",\n"
        "      \"aliases\": [\"refresh battery\", \"update peripheral battery\", \"repoll devices\"],\n"
        "      \"args_schema\": {},\n"
        "      \"cli_template\": [\"refresh\", \"--speech\", \"--json\"]\n"
        "    },\n"
        "    {\n"
        "      \"id\": \"kperipheral.config_interval\",\n"
        "      \"description\": \"Change the background battery polling interval.\",\n"
        "      \"safety\": \"mutating\",\n"
        "      \"impact\": \"low\",\n"
        "      \"aliases\": [\"set battery refresh interval\", \"change polling interval\"],\n"
        "      \"args_schema\": {\n"
        "        \"interval\": { \"type\": \"string\", \"enum\": [\"1m\", \"2m\", \"5m\", \"10m\"], \"required\": true }\n"
        "      },\n"
        "      \"cli_template\": [\"config\", \"set\", \"--interval\", \"{interval}\", \"--json\"]\n"
        "    }\n"
        "  ]\n"
        "}\n";

    WriteUtf8Out(out);
    return EXIT_OK;
}

static bool ParseDaemonPidFromPing(const std::string& resp, DWORD* outPid) {
    *outPid = 0;
    const char* p = strstr(resp.c_str(), "\"pid\"");
    if (!p) return false;
    p = strchr(p, ':');
    if (!p) return false;
    long pid = strtol(p + 1, NULL, 10);
    if (pid > 0) {
        *outPid = (DWORD)pid;
        return true;
    }
    return false;
}

static bool LocateDaemonExecutable(WCHAR* outPath, DWORD maxLen) {
    WCHAR regPath[MAX_PATH] = {0};
    if (ReadRegisteredAppPath(regPath, MAX_PATH) &&
        GetFileAttributesW(regPath) != INVALID_FILE_ATTRIBUTES) {
        wcsncpy_s(outPath, maxLen, regPath, _TRUNCATE);
        return true;
    }

    WCHAR selfPath[MAX_PATH] = {0};
    if (GetModuleFileNameW(NULL, selfPath, MAX_PATH) > 0) {
        WCHAR dir[MAX_PATH];
        wcscpy_s(dir, MAX_PATH, selfPath);
        WCHAR* lastSlash = wcsrchr(dir, L'\\');
        if (lastSlash) {
            *lastSlash = L'\0';
            WCHAR candidate[MAX_PATH];
            swprintf_s(candidate, MAX_PATH, L"%s\\KerkenezPeripheral.exe", dir);
            if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
                wcsncpy_s(outPath, maxLen, candidate, _TRUNCATE);
                return true;
            }
            // Parent directory (e.g. bin\ -> app root)
            WCHAR* parentSlash = wcsrchr(dir, L'\\');
            if (parentSlash) {
                *parentSlash = L'\0';
                swprintf_s(candidate, MAX_PATH, L"%s\\KerkenezPeripheral.exe", dir);
                if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
                    wcsncpy_s(outPath, maxLen, candidate, _TRUNCATE);
                    return true;
                }
            }
        }
    }

    WCHAR localApp[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH) > 0) {
        WCHAR cand1[MAX_PATH], cand2[MAX_PATH];
        swprintf_s(cand1, MAX_PATH, L"%s\\Programs\\Kerkenez\\KerkenezPeripheral.exe", localApp);
        if (GetFileAttributesW(cand1) != INVALID_FILE_ATTRIBUTES) {
            wcsncpy_s(outPath, maxLen, cand1, _TRUNCATE);
            return true;
        }
        swprintf_s(cand2, MAX_PATH, L"%s\\Programs\\KerkenezPeripheral\\KerkenezPeripheral.exe", localApp);
        if (GetFileAttributesW(cand2) != INVALID_FILE_ATTRIBUTES) {
            wcsncpy_s(outPath, maxLen, cand2, _TRUNCATE);
            return true;
        }
    }
    return false;
}

static bool FetchStateEx(
    const GlobalOptions& opts,
    bool forceFresh,
    AppConfig* outCfg,
    PeripheralDevice* outDevs,
    int* outDevCount,
    StateSnapshotMeta* outMeta,
    std::string* outSource,
    bool* outIpcTimedOut
) {
    *outIpcTimedOut = false;
    outCfg->refreshIntervalMs = DEFAULT_REFRESH_INTERVAL_MS;
    outCfg->lowAlertPct = DEFAULT_LOW_ALERT_PCT;
    *outDevCount = 0;
    memset(outMeta, 0, sizeof(StateSnapshotMeta));

    if (!opts.hasDataDir) {
        std::string ipcResp;
        IpcResult res = SendIpcCommand(forceFresh ? "REFRESH" : "STATUS", &ipcResp, forceFresh ? 12000 : 3000);
        if (res == IPC_TIMEOUT) {
            *outIpcTimedOut = true;
            return false;
        }
        if (res == IPC_OK && ipcResp.find("\"ok\":true") != std::string::npos) {
            if (ParseStateJson(ipcResp.c_str(), ipcResp.size(), outCfg, outDevs, outDevCount, MAX_TRACKED_DEVICES, outMeta)) {
                outMeta->daemonRunning = true;
                *outSource = "ipc";
                return true;
            }
        }
    }

    if (!forceFresh) {
        if (LoadStateSnapshot(outCfg, outDevs, outDevCount, MAX_TRACKED_DEVICES, outMeta)) {
            outMeta->daemonRunning = false;
            *outSource = "state_file";
            return true;
        }
    }

    // Direct one-shot HID/BLE poll fallback
    LoadConfigAndDevices(outCfg, outDevs, outDevCount, MAX_TRACKED_DEVICES);
    PollAllPeripherals(outDevs, outDevCount, MAX_TRACKED_DEVICES);
    LoadBatteryStats(outDevs, *outDevCount);
    FormatUtcIso8601Now(outMeta->updatedAtUtc, sizeof(outMeta->updatedAtUtc));
    outMeta->daemonPid = 0;
    outMeta->daemonRunning = false;
    SaveDevicesOnly(outDevs, *outDevCount);
    SaveStateSnapshot(outCfg, outDevs, *outDevCount, 0, outMeta->updatedAtUtc);
    *outSource = "direct_hid";
    return true;
}

static bool FormatAwakeDurationA(DWORD sec, char* out, size_t maxLen) {
    if (!out || maxLen == 0) return false;
    out[0] = '\0';
    if (sec < 60u) return false;
    if (sec < 3600u) {
        sprintf_s(out, maxLen, "%lum", (unsigned long)(sec / 60u));
    } else if (sec < 86400u) {
        sprintf_s(out, maxLen, "%luh", (unsigned long)(sec / 3600u));
    } else {
        unsigned long days = (unsigned long)(sec / 86400u);
        unsigned long hrs = (unsigned long)((sec % 86400u) / 3600u);
        if (hrs > 0) sprintf_s(out, maxLen, "%lud %luh", days, hrs);
        else sprintf_s(out, maxLen, "%lud", days);
    }
    return true;
}

static bool FormatEstimatedRemainingA(int minutes, char* out, size_t maxLen, bool spoken) {
    if (!out || maxLen == 0 || minutes < 0) return false;
    if (minutes >= 1440) {
        int days = (minutes + 720) / 1440;
        if (days < 1) days = 1;
        if (spoken) sprintf_s(out, maxLen, days == 1 ? "About 1 day remaining." : "About %d days remaining.", days);
        else if (days == 1) strcpy_s(out, maxLen, "~1 day");
        else sprintf_s(out, maxLen, "~%d days", days);
        return true;
    }
    if (minutes >= 60) {
        int hrs = (minutes + 30) / 60;
        if (hrs >= 24) {
            strcpy_s(out, maxLen, spoken ? "About 1 day remaining." : "~1 day");
            return true;
        }
        if (spoken) sprintf_s(out, maxLen, hrs <= 1 ? "About 1 hour remaining." : "About %d hours remaining.", hrs);
        else if (hrs <= 1) strcpy_s(out, maxLen, "~1 hr");
        else sprintf_s(out, maxLen, "~%d hrs", hrs);
        return true;
    }
    int rounded = ((minutes + 2) / 5) * 5;
    if (rounded < 5) rounded = 5;
    if (rounded >= 60) {
        strcpy_s(out, maxLen, spoken ? "About 1 hour remaining." : "~1 hr");
        return true;
    }
    if (spoken) sprintf_s(out, maxLen, "About %d minutes remaining.", rounded);
    else sprintf_s(out, maxLen, "~%d min", rounded);
    return true;
}

static std::string BuildSpeechJson(
    const PeripheralDevice* devs,
    int count,
    const AppConfig& cfg,
    int maxChars,
    const char* prefixClip,
    const char* fillerClip,
    bool includeAllEvenIgnored
) {
    std::string segs = "[";
    bool firstSeg = true;
    auto addClip = [&](const char* clip, int pauseMs) {
        if (!firstSeg) segs += ",";
        firstSeg = false;
        char b[160];
        sprintf_s(b, sizeof(b), "{\"clip\":\"%s\",\"pause_ms\":%d}", clip, pauseMs);
        segs += b;
    };
    auto addTts = [&](const std::string& text, int pauseMs) {
        if (text.empty()) return;
        std::string clipped = text;
        if ((int)clipped.size() > maxChars) {
            clipped.resize(maxChars);
            if (clipped.size() > 3) {
                clipped[clipped.size() - 3] = '.';
                clipped[clipped.size() - 2] = '.';
                clipped[clipped.size() - 1] = '.';
            }
        }
        char esc[2048];
        EscapeJsonStringA(clipped.c_str(), esc, sizeof(esc));
        if (!firstSeg) segs += ",";
        firstSeg = false;
        segs += "{\"tts\":\"";
        segs += esc;
        segs += "\",\"pause_ms\":";
        char pbuf[16];
        sprintf_s(pbuf, sizeof(pbuf), "%d", pauseMs);
        segs += pbuf;
        segs += "}";
    };

    if (prefixClip && prefixClip[0] != '\0') {
        addClip(prefixClip, 80);
    }

    std::vector<const PeripheralDevice*> reported;
    for (int i = 0; i < count; i++) {
        if (!includeAllEvenIgnored && (devs[i].isIgnored || devs[i].isHidden)) continue;
        if (!devs[i].isConnected && !includeAllEvenIgnored) continue;
        reported.push_back(&devs[i]);
    }

    if (reported.empty()) {
        addClip("kperipheral:no_devices", 0);
    } else {
        bool anyLow = false;
        std::string ttsParts;

        for (size_t i = 0; i < reported.size(); i++) {
            const PeripheralDevice* d = reported[i];
            std::string name = WideToUtf8(GetDeviceDisplayName(d));

            if (!d->isConnected) {
                if (!ttsParts.empty()) ttsParts += " ";
                ttsParts += name + " is disconnected.";
                continue;
            }

            if (d->isCached || d->currentBattery < 0) {
                if (!ttsParts.empty()) {
                    addTts(ttsParts, 80);
                    ttsParts.clear();
                }
                if (d->type == DEVICE_TYPE_MOUSE && reported.size() == 1) {
                    addClip("kperipheral:mouse_sleep", 60);
                } else if (d->type == DEVICE_TYPE_HEADSET && reported.size() == 1) {
                    addClip("kperipheral:headset_sleep", 60);
                }
                if (d->currentBattery >= 0) {
                    char buf[256];
                    sprintf_s(buf, sizeof(buf), "%s is asleep, last seen at %d percent.", name.c_str(), d->currentBattery);
                    ttsParts += buf;
                } else {
                    ttsParts += name + " is asleep.";
                }
                continue;
            }

            char buf[256];
            if (d->chargingState == CHARGING_CHARGING) {
                sprintf_s(buf, sizeof(buf), "%s is at %d percent and charging.", name.c_str(), d->currentBattery);
            } else {
                sprintf_s(buf, sizeof(buf), "%s is at %d percent.", name.c_str(), d->currentBattery);
            }
            if (!ttsParts.empty()) ttsParts += " ";
            ttsParts += buf;

            if (reported.size() == 1 && d->isConnected && d->chargingState != CHARGING_CHARGING && d->estimatedRemainingMinutes >= 0) {
                char estSpoken[64];
                if (FormatEstimatedRemainingA(d->estimatedRemainingMinutes, estSpoken, sizeof(estSpoken), true)) {
                    ttsParts += " ";
                    ttsParts += estSpoken;
                }
            }

            if (!d->isIgnored && d->chargingState != CHARGING_CHARGING && d->currentBattery <= cfg.lowAlertPct) {
                anyLow = true;
            }
        }

        if (!ttsParts.empty()) {
            addTts(ttsParts, anyLow ? 80 : 0);
        }
        if (anyLow) {
            addClip("kperipheral:low_warning", 0);
        }
    }

    segs += "]";

    std::string speech = "{";
    if (fillerClip && fillerClip[0] != '\0') {
        speech += "\"filler\":\"";
        speech += fillerClip;
        speech += "\",";
    }
    speech += "\"segments\":";
    speech += segs;
    speech += "}";
    return speech;
}

static bool ContainsCaseInsensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    std::wstring hw = Utf8ToWide(haystack.c_str());
    std::wstring nw = Utf8ToWide(needle.c_str());
    if (hw.empty() || nw.empty()) return false;
    _wcslwr_s(&hw[0], hw.size() + 1);
    _wcslwr_s(&nw[0], nw.size() + 1);
    return wcsstr(hw.c_str(), nw.c_str()) != NULL;
}

static void PrintDevicesHuman(const PeripheralDevice* devs, int count, const char* source, const char* updatedAt, bool daemonRunning) {
    if (source && updatedAt) {
        printf("Source: %s | Daemon: %s | Updated: %s\n",
            source, daemonRunning ? "running" : "offline", updatedAt[0] ? updatedAt : "never");
    }
    if (count == 0) {
        printf("No wireless peripherals detected.\n");
        return;
    }
    for (int i = 0; i < count; i++) {
        std::string name = WideToUtf8(GetDeviceDisplayName(&devs[i]));
        char extra[96] = {0};
        if (!devs[i].isIgnored && devs[i].isConnected && devs[i].chargingState != CHARGING_CHARGING) {
            char awakeA[32] = {0}, estA[32] = {0};
            bool hasAwake = (!devs[i].isCached && devs[i].currentBattery >= 0 &&
                             FormatAwakeDurationA(devs[i].awakeSeconds, awakeA, sizeof(awakeA)));
            bool hasEst = FormatEstimatedRemainingA(devs[i].estimatedRemainingMinutes, estA, sizeof(estA), false);
            if (hasAwake && hasEst) sprintf_s(extra, sizeof(extra), "  awake %s  est %s", awakeA, estA);
            else if (hasAwake) sprintf_s(extra, sizeof(extra), "  awake %s", awakeA);
            else if (hasEst) sprintf_s(extra, sizeof(extra), "  est %s", estA);
        }
        if (devs[i].currentBattery >= 0) {
            printf("  - %-28s  %3d%%  [%-11s]  [%-12s]%s%s\n",
                name.c_str(),
                devs[i].currentBattery,
                GetChargingString(devs[i].chargingState),
                GetDeviceStateString(&devs[i]),
                devs[i].isIgnored ? " (ignored)" : "",
                extra);
        } else {
            printf("  - %-28s   --%%  [%-11s]  [%-12s]%s%s\n",
                name.c_str(),
                GetChargingString(devs[i].chargingState),
                GetDeviceStateString(&devs[i]),
                devs[i].isIgnored ? " (ignored)" : "",
                extra);
        }
    }
}

static int HandleStatusOrRefresh(const GlobalOptions& opts, bool isRefresh) {
    AppConfig cfg;
    PeripheralDevice devs[MAX_TRACKED_DEVICES];
    int devCount = 0;
    StateSnapshotMeta meta;
    std::string source;
    bool timedOut = false;

    FetchStateEx(opts, isRefresh || opts.fresh, &cfg, devs, &devCount, &meta, &source, &timedOut);
    if (timedOut) {
        return EmitError(opts, EXIT_TIMEOUT, "TIMEOUT", "Daemon refresh timed out.", NULL);
    }

    if (opts.json) {
        std::string json = BuildStateJson(
            &cfg, devs, devCount, meta.daemonPid, meta.updatedAtUtc,
            true, isRefresh ? "refresh" : "status", source.c_str(), meta.daemonRunning
        );
        if (opts.speech) {
            std::string speech = BuildSpeechJson(
                devs, devCount, cfg, opts.maxSpeechChars,
                isRefresh ? "kperipheral:refreshed" : NULL,
                isRefresh ? NULL : "kperipheral:checking_devices",
                false
            );
            // Insert before final '}'
            json.pop_back();
            json += ",\"speech\":";
            json += speech;
            json += "}";
        }
        json.push_back('\n');
        WriteUtf8Out(json);
    } else if (opts.speech) {
        std::string speech = BuildSpeechJson(
            devs, devCount, cfg, opts.maxSpeechChars,
            isRefresh ? "kperipheral:refreshed" : NULL,
            isRefresh ? NULL : "kperipheral:checking_devices",
            false
        );
        speech.push_back('\n');
        WriteUtf8Out(speech);
    } else {
        if (isRefresh) printf("Peripheral battery status refreshed.\n");
        PrintDevicesHuman(devs, devCount, source.c_str(), meta.updatedAtUtc, meta.daemonRunning);
    }
    return EXIT_OK;
}

static int HandleBattery(const GlobalOptions& opts) {
    std::string target = (opts.positional.size() >= 2) ? opts.positional[1] : "all";

    AppConfig cfg;
    PeripheralDevice devs[MAX_TRACKED_DEVICES];
    int devCount = 0;
    StateSnapshotMeta meta;
    std::string source;
    bool timedOut = false;

    FetchStateEx(opts, opts.fresh, &cfg, devs, &devCount, &meta, &source, &timedOut);
    if (timedOut) {
        return EmitError(opts, EXIT_TIMEOUT, "TIMEOUT", "Daemon refresh timed out.", NULL);
    }

    bool isAll = (_stricmp(target.c_str(), "all") == 0);
    bool isTypeMatch = (_stricmp(target.c_str(), "mouse") == 0 ||
                        _stricmp(target.c_str(), "headset") == 0 ||
                        _stricmp(target.c_str(), "keyboard") == 0 ||
                        _stricmp(target.c_str(), "controller") == 0 ||
                        _stricmp(target.c_str(), "generic") == 0);

    PeripheralDevice matched[MAX_TRACKED_DEVICES];
    int matchedCount = 0;

    for (int i = 0; i < devCount; i++) {
        bool hit = false;
        if (isAll) {
            hit = true;
        } else if (isTypeMatch) {
            hit = (_stricmp(GetDeviceTypeString(devs[i].type), target.c_str()) == 0);
        } else {
            std::string disp = WideToUtf8(GetDeviceDisplayName(&devs[i]));
            std::string defn = WideToUtf8(devs[i].defaultName);
            std::string cust = WideToUtf8(devs[i].customName);
            std::string id = WideToUtf8(devs[i].persistentId);
            if (ContainsCaseInsensitive(disp, target) ||
                ContainsCaseInsensitive(defn, target) ||
                ContainsCaseInsensitive(cust, target) ||
                ContainsCaseInsensitive(id, target)) {
                hit = true;
            }
        }
        if (hit && matchedCount < MAX_TRACKED_DEVICES) {
            matched[matchedCount++] = devs[i];
        }
    }

    if (!isAll && matchedCount == 0) {
        char msg[256];
        sprintf_s(msg, sizeof(msg), "No peripheral matched target '%s'.", target.c_str());
        return EmitError(opts, EXIT_NOT_FOUND, "NOT_FOUND", msg, "kperipheral:no_devices");
    }

    if (opts.json) {
        std::string json = BuildStateJson(
            &cfg, matched, matchedCount, meta.daemonPid, meta.updatedAtUtc,
            true, "battery", source.c_str(), meta.daemonRunning
        );
        json.pop_back();
        char escTarget[256];
        EscapeJsonStringA(target.c_str(), escTarget, sizeof(escTarget));
        json += ",\"target\":\"";
        json += escTarget;
        json += "\"";
        if (opts.speech) {
            std::string speech = BuildSpeechJson(
                matched, matchedCount, cfg, opts.maxSpeechChars,
                NULL, "kperipheral:checking_devices", !isAll
            );
            json += ",\"speech\":";
            json += speech;
        }
        json += "}\n";
        WriteUtf8Out(json);
    } else if (opts.speech) {
        std::string speech = BuildSpeechJson(
            matched, matchedCount, cfg, opts.maxSpeechChars,
            NULL, "kperipheral:checking_devices", !isAll
        );
        speech.push_back('\n');
        WriteUtf8Out(speech);
    } else {
        PrintDevicesHuman(matched, matchedCount, source.c_str(), meta.updatedAtUtc, meta.daemonRunning);
    }
    return EXIT_OK;
}

static int HandleDevices(const GlobalOptions& opts) {
    AppConfig cfg;
    PeripheralDevice saved[MAX_TRACKED_DEVICES];
    int savedCount = 0;
    LoadConfigAndDevices(&cfg, saved, &savedCount, MAX_TRACKED_DEVICES);

    PeripheralDevice detected[MAX_TRACKED_DEVICES];
    int count = 0;
    DiscoverAllPeripherals(detected, &count, MAX_TRACKED_DEVICES);

    // Merge saved custom names and ignore flags
    for (int i = 0; i < count; i++) {
        for (int s = 0; s < savedCount; s++) {
            if (wcscmp(detected[i].persistentId, saved[s].persistentId) == 0 ||
                (wcscmp(detected[i].containerId, L"{00000000-0000-0000-0000-000000000000}") != 0 &&
                 wcscmp(detected[i].containerId, saved[s].containerId) == 0)) {
                wcsncpy_s(detected[i].customName, 128, saved[s].customName, _TRUNCATE);
                detected[i].isIgnored = saved[s].isIgnored;
                detected[i].isHidden = saved[s].isHidden;
                detected[i].lastBattery = saved[s].lastBattery;
                break;
            }
        }
    }

    if (opts.json) {
        std::string out = "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"devices\",\"device_count\":";
        char cntBuf[32];
        sprintf_s(cntBuf, sizeof(cntBuf), "%d", count);
        out += cntBuf;
        out += ",\"devices\":[";

        for (int i = 0; i < count; i++) {
            char escId[256], escDef[256], escCust[256], escDisp[256];
            EscapeJsonStringW(detected[i].persistentId, escId, sizeof(escId));
            EscapeJsonStringW(detected[i].defaultName, escDef, sizeof(escDef));
            EscapeJsonStringW(detected[i].customName, escCust, sizeof(escCust));
            EscapeJsonStringW(GetDeviceDisplayName(&detected[i]), escDisp, sizeof(escDisp));

            char item[1536];
            sprintf_s(item, sizeof(item),
                "%s{\"id\":\"%s\",\"protocol\":\"%s\",\"vendor_id\":\"0x%04X\",\"product_id\":\"0x%04X\","
                "\"type\":\"%s\",\"default_name\":\"%s\",\"custom_name\":\"%s\",\"display_name\":\"%s\","
                "\"is_connected\":%s,\"is_ignored\":%s,\"is_hidden\":%s,\"supported\":true}",
                (i > 0) ? "," : "",
                escId, GetProtocolString(detected[i].protocol),
                detected[i].vendorId, detected[i].productId,
                GetDeviceTypeString(detected[i].type),
                escDef, escCust, escDisp,
                detected[i].isConnected ? "true" : "false",
                detected[i].isIgnored ? "true" : "false",
                detected[i].isHidden ? "true" : "false"
            );
            out += item;
        }
        out += "]}\n";
        WriteUtf8Out(out);
    } else {
        if (count == 0) {
            printf("No supported wireless peripherals currently detected.\n");
        } else {
            for (int i = 0; i < count; i++) {
                std::string name = WideToUtf8(GetDeviceDisplayName(&detected[i]));
                printf("  - %-28s  0x%04X:0x%04X  [%-12s]  [%-10s]  %s\n",
                    name.c_str(),
                    detected[i].vendorId,
                    detected[i].productId,
                    GetProtocolString(detected[i].protocol),
                    GetDeviceTypeString(detected[i].type),
                    detected[i].isConnected ? "connected" : "disconnected");
            }
        }
    }
    return EXIT_OK;
}

static int HandleConfig(const GlobalOptions& opts) {
    std::string sub = (opts.positional.size() >= 2) ? opts.positional[1] : "get";

    AppConfig cfg;
    PeripheralDevice devs[MAX_TRACKED_DEVICES];
    int devCount = 0;
    LoadConfigAndDevices(&cfg, devs, &devCount, MAX_TRACKED_DEVICES);

    WCHAR dataDir[MAX_PATH] = {0};
    GetConfigDirectory(dataDir, MAX_PATH, false);

    if (sub == "get") {
        bool autoStart = IsAutoStartEnabled();
        if (opts.json) {
            char escDir[1024];
            EscapeJsonStringW(dataDir, escDir, sizeof(escDir));
            char out[1536];
            sprintf_s(out, sizeof(out),
                "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"config_get\","
                "\"refresh_interval_ms\":%lu,\"refresh_interval\":\"%s\","
                "\"autostart\":%s,\"low_alert_pct\":%d,\"theme\":\"%s\",\"data_dir\":\"%s\"}\n",
                cfg.refreshIntervalMs,
                GetIntervalLabel(cfg.refreshIntervalMs),
                autoStart ? "true" : "false",
                cfg.lowAlertPct,
                GetThemeModeString(cfg.themeMode),
                escDir
            );
            WriteUtf8Out(out);
        } else {
            std::string dirUtf8 = WideToUtf8(dataDir);
            printf("Refresh Interval : %s (%lu ms)\n", GetIntervalLabel(cfg.refreshIntervalMs), cfg.refreshIntervalMs);
            printf("Start w/ Windows : %s\n", autoStart ? "on" : "off");
            printf("Low Alert Pct    : %d%%\n", cfg.lowAlertPct);
            printf("Theme            : %s\n", GetThemeModeString(cfg.themeMode));
            printf("Data Directory   : %s\n", dirUtf8.c_str());
        }
        return EXIT_OK;
    }

    if (sub == "set") {
        if (!opts.hasInterval && !opts.hasAutoStart && !opts.hasLowAlert && !opts.hasTheme) {
            return EmitError(opts, EXIT_INVALID_ARGS, "INVALID_ARGS",
                "Specify at least one setting: --interval, --autostart, --low-alert, or --theme.", NULL);
        }

        if (opts.hasInterval) cfg.refreshIntervalMs = opts.intervalMs;
        if (opts.hasLowAlert) cfg.lowAlertPct = opts.lowAlertVal;
        if (opts.hasTheme) cfg.themeMode = opts.themeVal;

        if (opts.hasAutoStart) {
            WCHAR daemonExe[MAX_PATH] = {0};
            if (opts.autoStartVal && !LocateDaemonExecutable(daemonExe, MAX_PATH)) {
                return EmitError(opts, EXIT_DAEMON_OFFLINE, "SERVICE_UNAVAILABLE",
                    "Could not locate KerkenezPeripheral.exe to enable autostart.", NULL);
            }
            if (!SetAutoStartEnabled(opts.autoStartVal, daemonExe)) {
                return EmitError(opts, EXIT_RUNTIME_ERROR, "RUNTIME_ERROR",
                    "Failed to update Windows startup registry key.", NULL);
            }
        }

        if (!SaveConfigOnly(&cfg)) {
            return EmitError(opts, EXIT_RUNTIME_ERROR, "IO_ERROR",
                "Failed to save configuration file.", NULL);
        }

        bool reloaded = false;
        if (!opts.hasDataDir) {
            std::string resp;
            if (SendIpcCommand("CONFIG_RELOAD", &resp, 2000) == IPC_OK) {
                reloaded = true;
            }
        }

        bool autoStart = IsAutoStartEnabled();
        if (opts.json) {
            char out[512];
            sprintf_s(out, sizeof(out),
                "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"config_set\","
                "\"refresh_interval_ms\":%lu,\"refresh_interval\":\"%s\","
                "\"autostart\":%s,\"low_alert_pct\":%d,\"theme\":\"%s\",\"daemon_reloaded\":%s}\n",
                cfg.refreshIntervalMs,
                GetIntervalLabel(cfg.refreshIntervalMs),
                autoStart ? "true" : "false",
                cfg.lowAlertPct,
                GetThemeModeString(cfg.themeMode),
                reloaded ? "true" : "false"
            );
            WriteUtf8Out(out);
        } else {
            printf("Configuration updated (interval=%s, autostart=%s, low_alert=%d%%, theme=%s, daemon_reloaded=%s).\n",
                GetIntervalLabel(cfg.refreshIntervalMs),
                autoStart ? "on" : "off",
                cfg.lowAlertPct,
                GetThemeModeString(cfg.themeMode),
                reloaded ? "yes" : "no");
        }
        return EXIT_OK;
    }

    return EmitError(opts, EXIT_INVALID_ARGS, "INVALID_ARGS",
        "Unknown config subcommand. Use 'get' or 'set'.", NULL);
}

static bool WaitForDaemonState(bool wantRunning, DWORD timeoutMs, DWORD* outPid) {
    DWORD deadline = GetTickCount() + timeoutMs;
    while (true) {
        std::string resp;
        IpcResult r = SendIpcCommand("PING", &resp, 500);
        bool running = (r == IPC_OK && resp.find("\"ok\":true") != std::string::npos);
        if (running && outPid) ParseDaemonPidFromPing(resp, outPid);
        if (running == wantRunning) return true;
        if (GetTickCount() >= deadline) return false;
        Sleep(100);
    }
}

static int HandleDaemon(const GlobalOptions& opts) {
    std::string sub = (opts.positional.size() >= 2) ? opts.positional[1] : "status";
    WCHAR pipeName[256] = {0};
    GetIpcPipeName(pipeName, 256);

    if (sub == "status") {
        std::string resp;
        IpcResult r = SendIpcCommand("PING", &resp, 1500);
        bool running = (r == IPC_OK && resp.find("\"ok\":true") != std::string::npos);
        DWORD pid = 0;
        if (running) ParseDaemonPidFromPing(resp, &pid);

        if (opts.json) {
            char escPipe[512];
            EscapeJsonStringW(pipeName, escPipe, sizeof(escPipe));
            char out[768];
            sprintf_s(out, sizeof(out),
                "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"daemon_status\","
                "\"running\":%s,\"pid\":%lu,\"pipe_name\":\"%s\"}\n",
                running ? "true" : "false", pid, escPipe
            );
            WriteUtf8Out(out);
        } else {
            if (running) printf("KerkenezPeripheral daemon is running (PID %lu).\n", pid);
            else printf("KerkenezPeripheral daemon is offline.\n");
        }
        return EXIT_OK;
    }

    if (sub == "start") {
        std::string resp;
        IpcResult r = SendIpcCommand("PING", &resp, 1000);
        if (r == IPC_OK && resp.find("\"ok\":true") != std::string::npos) {
            DWORD pid = 0;
            ParseDaemonPidFromPing(resp, &pid);
            if (opts.json) {
                char out[256];
                sprintf_s(out, sizeof(out),
                    "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"daemon_start\","
                    "\"running\":true,\"already_running\":true,\"pid\":%lu}\n", pid);
                WriteUtf8Out(out);
            } else {
                printf("KerkenezPeripheral daemon is already running (PID %lu).\n", pid);
            }
            return EXIT_OK;
        }

        WCHAR exePath[MAX_PATH] = {0};
        if (!LocateDaemonExecutable(exePath, MAX_PATH)) {
            return EmitError(opts, EXIT_DAEMON_OFFLINE, "SERVICE_UNAVAILABLE",
                "Could not locate KerkenezPeripheral.exe.", NULL);
        }

        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi = {0};
        WCHAR cmdLine[MAX_PATH + 4];
        swprintf_s(cmdLine, MAX_PATH + 4, L"\"%s\"", exePath);

        if (!CreateProcessW(exePath, cmdLine, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
            return EmitError(opts, EXIT_RUNTIME_ERROR, "RUNTIME_ERROR",
                "Failed to start KerkenezPeripheral.exe.", NULL);
        }
        DWORD spawnedPid = pi.dwProcessId;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        DWORD livePid = spawnedPid;
        if (!WaitForDaemonState(true, 3000, &livePid)) {
            return EmitError(opts, EXIT_TIMEOUT, "TIMEOUT",
                "Daemon process started, but IPC pipe did not come online in time.", NULL);
        }

        if (opts.json) {
            char out[256];
            sprintf_s(out, sizeof(out),
                "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"daemon_start\","
                "\"running\":true,\"already_running\":false,\"pid\":%lu}\n", livePid);
            WriteUtf8Out(out);
        } else {
            printf("KerkenezPeripheral daemon started (PID %lu).\n", livePid);
        }
        return EXIT_OK;
    }

    if (sub == "stop") {
        std::string resp;
        IpcResult r = SendIpcCommand("STOP", &resp, 2000);
        if (r == IPC_OFFLINE) {
            return EmitError(opts, EXIT_DAEMON_OFFLINE, "DAEMON_OFFLINE",
                "KerkenezPeripheral daemon is not running.", NULL);
        }
        if (r == IPC_TIMEOUT) {
            return EmitError(opts, EXIT_TIMEOUT, "TIMEOUT",
                "Timed out waiting for daemon to acknowledge stop.", NULL);
        }
        if (r != IPC_OK) {
            return EmitError(opts, EXIT_RUNTIME_ERROR, "RUNTIME_ERROR",
                "Failed to send stop command to daemon.", NULL);
        }

        if (!WaitForDaemonState(false, 3000, NULL)) {
            return EmitError(opts, EXIT_TIMEOUT, "TIMEOUT",
                "Daemon acknowledged stop, but IPC pipe remained open.", NULL);
        }

        if (opts.json) {
            WriteUtf8Out("{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"daemon_stop\",\"running\":false}\n");
        } else {
            printf("KerkenezPeripheral daemon stopped.\n");
        }
        return EXIT_OK;
    }

    if (sub == "restart") {
        std::string resp;
        if (SendIpcCommand("STOP", &resp, 2000) == IPC_OK) {
            WaitForDaemonState(false, 3000, NULL);
        }

        WCHAR exePath[MAX_PATH] = {0};
        if (!LocateDaemonExecutable(exePath, MAX_PATH)) {
            return EmitError(opts, EXIT_DAEMON_OFFLINE, "SERVICE_UNAVAILABLE",
                "Could not locate KerkenezPeripheral.exe.", NULL);
        }

        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi = {0};
        WCHAR cmdLine[MAX_PATH + 4];
        swprintf_s(cmdLine, MAX_PATH + 4, L"\"%s\"", exePath);

        if (!CreateProcessW(exePath, cmdLine, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
            return EmitError(opts, EXIT_RUNTIME_ERROR, "RUNTIME_ERROR",
                "Failed to restart KerkenezPeripheral.exe.", NULL);
        }
        DWORD spawnedPid = pi.dwProcessId;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        DWORD livePid = spawnedPid;
        if (!WaitForDaemonState(true, 3000, &livePid)) {
            return EmitError(opts, EXIT_TIMEOUT, "TIMEOUT",
                "Daemon restarted, but IPC pipe did not come online in time.", NULL);
        }

        if (opts.json) {
            char out[256];
            sprintf_s(out, sizeof(out),
                "{\"ok\":true,\"cli\":\"kperipheral\",\"command\":\"daemon_restart\","
                "\"running\":true,\"pid\":%lu}\n", livePid);
            WriteUtf8Out(out);
        } else {
            printf("KerkenezPeripheral daemon restarted (PID %lu).\n", livePid);
        }
        return EXIT_OK;
    }

    return EmitError(opts, EXIT_INVALID_ARGS, "INVALID_ARGS",
        "Unknown daemon action. Use start, stop, restart, or status.", NULL);
}

int main(int argc, char* argv[]) {
    SetupUtf8Console();

    GlobalOptions opts;
    std::string parseErr;
    if (!ParseArgs(argc, argv, &opts, &parseErr)) {
        return EmitError(opts, EXIT_INVALID_ARGS, "INVALID_ARGS", parseErr.c_str(), NULL);
    }

    if (opts.hasDataDir) {
        SetDataDirOverride(opts.dataDir.c_str());
    }

    if (opts.mcp) {
        return EmitError(opts, EXIT_INVALID_ARGS, "INVALID_ARGS",
            "kperipheral omits --mcp by design; use kperipheral --manifest with RouterLLM/kagent.", NULL);
    }

    if (opts.version) {
        if (opts.json) {
            WriteUtf8Out("{\"ok\":true,\"cli\":\"kperipheral\",\"version\":\"" APP_VERSION_A "\"}\n");
        } else {
            WriteUtf8Out("kperipheral " APP_VERSION_A "\n");
        }
        return EXIT_OK;
    }

    if (opts.manifest) {
        return PrintManifest();
    }

    if (opts.skill) {
        PrintSkill();
        return EXIT_OK;
    }

    if (opts.help || (opts.positional.size() >= 1 && opts.positional[0] == "help")) {
        if (opts.positional.size() >= 1 && opts.positional[0] != "help") {
            PrintCommandHelp(opts.positional[0]);
        } else if (opts.positional.size() >= 2) {
            PrintCommandHelp(opts.positional[1]);
        } else {
            PrintGlobalHelp();
        }
        return EXIT_OK;
    }

    if (opts.positional.empty()) {
        PrintGlobalHelp();
        return EXIT_INVALID_ARGS;
    }

    const std::string& cmd = opts.positional[0];
    if (cmd == "status")  return HandleStatusOrRefresh(opts, false);
    if (cmd == "refresh") return HandleStatusOrRefresh(opts, true);
    if (cmd == "battery") return HandleBattery(opts);
    if (cmd == "devices") return HandleDevices(opts);
    if (cmd == "config")  return HandleConfig(opts);
    if (cmd == "daemon")  return HandleDaemon(opts);

    std::string errMsg = "Unknown command '" + cmd + "'. Run 'kperipheral --help' for usage.";
    return EmitError(opts, EXIT_INVALID_ARGS, "UNKNOWN_COMMAND", errMsg.c_str(), NULL);
}
