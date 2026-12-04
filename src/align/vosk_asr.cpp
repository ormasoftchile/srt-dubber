#include "align/vosk_asr.hpp"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "align/language.hpp"
#include "vosk/vosk_api.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>
#endif

namespace align::vosk {
namespace {

struct VoskApi {
#ifdef _WIN32
    HMODULE module = nullptr;
#else
    void* module = nullptr;
#endif
    decltype(&vosk_set_log_level) set_log_level = nullptr;
    decltype(&vosk_model_new) model_new = nullptr;
    decltype(&vosk_model_free) model_free = nullptr;
    decltype(&vosk_recognizer_new) recognizer_new = nullptr;
    decltype(&vosk_recognizer_free) recognizer_free = nullptr;
    decltype(&vosk_recognizer_set_words) recognizer_set_words = nullptr;
    decltype(&vosk_recognizer_accept_waveform_s) recognizer_accept_waveform_s = nullptr;
    decltype(&vosk_recognizer_result) recognizer_result = nullptr;
    decltype(&vosk_recognizer_final_result) recognizer_final_result = nullptr;
    decltype(&vosk_recognizer_reset) recognizer_reset = nullptr;

    bool is_loaded() const { return module != nullptr && model_new != nullptr; }
};

VoskApi& api()
{
    static VoskApi table;
    return table;
}

std::string g_load_error;

#ifdef _WIN32
constexpr const char* kLibraryName = "libvosk.dll";
#else
#ifdef __APPLE__
constexpr const char* kLibraryName = "libvosk.dylib";
#else
constexpr const char* kLibraryName = "libvosk.so";
#endif
#endif

std::filesystem::path exe_dir()
{
#ifdef _WIN32
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(buf).parent_path();
    }
#elif defined(__linux__)
    char buf[PATH_MAX]{};
    const ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        buf[len] = '\0';
        return std::filesystem::path(buf).parent_path();
    }
#endif
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

// Candidate locations for the runtime library, most specific first.
std::vector<std::filesystem::path> library_candidates()
{
    std::vector<std::filesystem::path> out;
    const auto exe = exe_dir();
    out.push_back(exe / kLibraryName);

#ifdef _WIN32
    if (const char* base = std::getenv("LOCALAPPDATA")) {
        out.push_back(std::filesystem::path(base) / "srt-dubber" / "vosk" / kLibraryName);
        // Shared with the virtual-overlay prompter's install script.
        out.push_back(std::filesystem::path(base) / "VirtualOverlay" / "vosk" / kLibraryName);
    }
#else
    out.push_back(std::filesystem::path("/usr/local/lib") / kLibraryName);
    out.push_back(std::filesystem::path("/usr/lib") / kLibraryName);
#endif
    out.push_back(std::filesystem::current_path() / kLibraryName);
    return out;
}

bool load_library_at(const std::filesystem::path& path)
{
#ifdef _WIN32
    api().module = LoadLibraryW(path.c_str());
    return api().module != nullptr;
#else
    api().module = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    return api().module != nullptr;
#endif
}

template <typename Fn>
bool bind(Fn& slot, const char* name)
{
#ifdef _WIN32
    slot = reinterpret_cast<Fn>(GetProcAddress(api().module, name));
#else
    slot = reinterpret_cast<Fn>(dlsym(api().module, name));
#endif
    return slot != nullptr;
}

bool bind(void*& slot, const char* name)
{
#ifdef _WIN32
    slot = reinterpret_cast<void*>(GetProcAddress(api().module, name));
#else
    slot = dlsym(api().module, name);
#endif
    return slot != nullptr;
}

bool is_valid_model_dir(const std::filesystem::path& dir)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        return false;
    }
    const bool has_am = std::filesystem::exists(dir / "am" / "final.mdl", ec) ||
                        std::filesystem::exists(dir / "final.mdl", ec);
    const bool has_conf = std::filesystem::exists(dir / "conf" / "mfcc.conf", ec) ||
                          std::filesystem::exists(dir / "mfcc.conf", ec);
    const bool has_graph = std::filesystem::exists(dir / "graph" / "HCLG.fst", ec) ||
                           std::filesystem::exists(dir / "HCLG.fst", ec) ||
                           (std::filesystem::exists(dir / "graph" / "HCLr.fst", ec) &&
                            std::filesystem::exists(dir / "graph" / "Gr.fst", ec));
    return has_am && has_conf && has_graph;
}

// Pick the best model inside a models root for a language: prefer the exact
// expected name, then any installed model carrying the language token,
// preferring the small variants.
std::string scan_root_for_language(const std::filesystem::path& root,
                                   const std::string& expected_name,
                                   const std::string& token)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        return {};
    }

    if (is_valid_model_dir(root / expected_name)) {
        return (root / expected_name).string();
    }

    std::vector<std::string> found;
    for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
        if (!entry.is_directory(ec)) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (!token.empty() && name.find(token) != std::string::npos &&
            is_valid_model_dir(entry.path())) {
            found.push_back(entry.path().string());
        }
    }
    if (found.empty()) {
        return {};
    }

    std::ranges::stable_sort(found, [](const std::string& a, const std::string& b) {
        return (a.find("small") != std::string::npos) >
               (b.find("small") != std::string::npos);
    });
    return found.front();
}

// Where models are searched for (most specific first).
std::vector<std::filesystem::path> model_roots()
{
    std::vector<std::filesystem::path> roots;
    if (const char* env = std::getenv("VOSK_MODEL_PATH")) {
        roots.emplace_back(env);
    }
#ifdef _WIN32
    if (const char* base = std::getenv("LOCALAPPDATA")) {
        // Shared with the virtual-overlay prompter's model script.
        roots.emplace_back(std::filesystem::path(base) / "VirtualOverlay" / "models");
        roots.emplace_back(std::filesystem::path(base) / "srt-dubber" / "models");
    }
#else
    if (const char* base = std::getenv("HOME")) {
        roots.emplace_back(std::filesystem::path(base) / ".local" / "share" / "srt-dubber" / "models");
    }
#endif
    roots.emplace_back(std::filesystem::current_path() / "models");
    roots.emplace_back(exe_dir() / "models");
    return roots;
}

// Where downloaded models land.
std::filesystem::path download_models_dir()
{
#ifdef _WIN32
    if (const char* base = std::getenv("LOCALAPPDATA")) {
        return std::filesystem::path(base) / "srt-dubber" / "models";
    }
#else
    if (const char* base = std::getenv("HOME")) {
        return std::filesystem::path(base) / ".local" / "share" / "srt-dubber" / "models";
    }
#endif
    return std::filesystem::current_path() / "models";
}

std::string quote_arg(const std::filesystem::path& p)
{
    return "\"" + p.string() + "\"";
}

int run_shell(const std::string& cmd)
{
    return std::system(cmd.c_str());
}

// Download with curl (ships with Windows 10+ and common on macOS/Linux),
// falling back to PowerShell on Windows.
bool download_file(const std::string& url, const std::filesystem::path& out)
{
    std::string cmd = "curl -L --retry 3 --retry-delay 2 -o " + quote_arg(out) + " " + url;
    int code = run_shell(cmd);
#ifdef _WIN32
    if (code != 0) {
        cmd = "powershell -NoProfile -ExecutionPolicy Bypass -Command \"Invoke-WebRequest -Uri '" +
              url + "' -OutFile '" + out.string() + "'\"";
        code = run_shell(cmd);
    }
#endif
    std::error_code ec;
    return code == 0 && std::filesystem::exists(out, ec) &&
           std::filesystem::file_size(out, ec) > 1000000;
}

// Extract a model zip (single top-level directory) into 'dir'.
bool extract_zip(const std::filesystem::path& zip, const std::filesystem::path& dir)
{
#ifdef _WIN32
    // tar.exe (bsdtar) ships with Windows 10+ and handles zip archives.
    std::string cmd = "tar -xf " + quote_arg(zip) + " -C " + quote_arg(dir);
    if (run_shell(cmd) == 0) {
        return true;
    }
    cmd = "powershell -NoProfile -ExecutionPolicy Bypass -Command \"Expand-Archive -Path '" +
          zip.string() + "' -DestinationPath '" + dir.string() + "' -Force\"";
    return run_shell(cmd) == 0;
#else
    std::string cmd = "unzip -qo " + quote_arg(zip) + " -d " + quote_arg(dir);
    if (run_shell(cmd) == 0) {
        return true;
    }
    cmd = "tar -xf " + quote_arg(zip) + " -C " + quote_arg(dir);
    return run_shell(cmd) == 0;
#endif
}

void parse_result(const char* json, RecognizeResult& out)
{
    if (json == nullptr) {
        return;
    }
    const auto doc = nlohmann::json::parse(json, nullptr, false);
    if (doc.is_discarded()) {
        return;
    }

    if (doc.contains("text") && doc["text"].is_string()) {
        std::string text = doc["text"].get<std::string>();
        if (!text.empty()) {
            if (!out.text.empty()) {
                out.text += " ";
            }
            out.text += text;
        }
    }

    if (doc.contains("result") && doc["result"].is_array()) {
        for (const auto& w : doc["result"]) {
            AsrWord word;
            word.text = w.value("word", std::string{});
            word.start_s = w.value("start", 0.0);
            word.end_s = w.value("end", 0.0);
            if (!word.text.empty()) {
                out.words.push_back(std::move(word));
            }
        }
    }
}

} // namespace

std::string load()
{
    if (api().is_loaded()) {
        return {};
    }
    if (!g_load_error.empty()) {
        return g_load_error;
    }

    bool loaded = false;
#ifdef _WIN32
    // Plain name first: the loader searches the app dir and PATH.
    api().module = LoadLibraryA(kLibraryName);
    loaded = api().module != nullptr;
#endif
    if (!loaded) {
        for (const auto& candidate : library_candidates()) {
            if (load_library_at(candidate)) {
                loaded = true;
                break;
            }
        }
    }

    if (!loaded) {
        g_load_error = std::string(kLibraryName) +
                       " was not found on PATH or in the usual install locations.\n" +
                       runtime_hint();
        return g_load_error;
    }

    const struct { void** slot; const char* name; } required[] = {
        { reinterpret_cast<void**>(&api().set_log_level), "vosk_set_log_level" },
        { reinterpret_cast<void**>(&api().model_new), "vosk_model_new" },
        { reinterpret_cast<void**>(&api().model_free), "vosk_model_free" },
        { reinterpret_cast<void**>(&api().recognizer_new), "vosk_recognizer_new" },
        { reinterpret_cast<void**>(&api().recognizer_free), "vosk_recognizer_free" },
        { reinterpret_cast<void**>(&api().recognizer_set_words), "vosk_recognizer_set_words" },
        { reinterpret_cast<void**>(&api().recognizer_accept_waveform_s), "vosk_recognizer_accept_waveform_s" },
        { reinterpret_cast<void**>(&api().recognizer_result), "vosk_recognizer_result" },
        { reinterpret_cast<void**>(&api().recognizer_final_result), "vosk_recognizer_final_result" },
        { reinterpret_cast<void**>(&api().recognizer_reset), "vosk_recognizer_reset" },
    };

    for (const auto& entry : required) {
        if (!bind(*entry.slot, entry.name)) {
            g_load_error = std::string(kLibraryName) + " is missing entry point " +
                           entry.name + ".\n" + runtime_hint();
#ifdef _WIN32
            FreeLibrary(api().module);
#else
            dlclose(api().module);
#endif
            api().module = nullptr;
            return g_load_error;
        }
    }

    api().set_log_level(-1);  // keep KALDI chatter out of the CLI output
    return {};
}

bool available()
{
    return api().is_loaded();
}

std::string runtime_hint()
{
    return
        "Fix: install the Vosk runtime (Apache-2.0):\n"
        "  1. Download the zip for your platform from\n"
        "     https://github.com/alphacep/vosk-api/releases (vosk-win64 / vosk-linux-x86_64)\n"
        "  2. Place libvosk (plus its bundled helper DLLs on Windows) next to the\n"
        "     srt-dubber executable, or run scripts/Get-VoskRuntime.ps1\n"
        "Note: a normal build fetches the runtime automatically; a missing\n"
        "library usually means the build tree was moved or a manual install.";
}

std::string model_hint()
{
    return
        "Fix: srt-dubber downloads the speech model automatically on first use.\n"
        "If that fails, run scripts/Get-VoskModel.ps1, or download a model from\n"
        "https://alphacephei.com/vosk/models, extract it, and pass its directory\n"
        "with --model (or set VOSK_MODEL_PATH).";
}

std::string locate_model(const std::string& configured_path,
                         const std::string& language_canonical)
{
    const std::string expected = language::model_name(language_canonical);
    const std::string token = language::model_token(language_canonical);
    if (expected.empty()) {
        return {};
    }

    if (!configured_path.empty()) {
        std::error_code ec;
        if (std::filesystem::is_directory(configured_path, ec) &&
            is_valid_model_dir(configured_path)) {
            return configured_path;
        }
        const std::string resolved =
            scan_root_for_language(configured_path, expected, token);
        if (!resolved.empty()) {
            return resolved;
        }
    }

    for (const auto& root : model_roots()) {
        const std::string resolved = scan_root_for_language(root, expected, token);
        if (!resolved.empty()) {
            return resolved;
        }
    }
    return {};
}

std::string ensure_model(const std::string& configured_path,
                         const std::string& language,
                         const std::function<void(const std::string&)>& log,
                         std::string& out_path)
{
    auto say = [&](const std::string& line) {
        if (log) {
            log(line);
        }
    };

    // An explicit model path wins - and must be valid, loudly.
    if (!configured_path.empty()) {
        if (is_valid_model_dir(configured_path)) {
            out_path = configured_path;
            return {};
        }
        return "not a valid Vosk model directory: " + configured_path + "\n" + model_hint();
    }

    const std::string canonical = language::canonicalize(language);
    if (canonical.empty()) {
        std::string names;
        for (const auto& name : language::supported()) {
            if (!names.empty()) {
                names += ", ";
            }
            names += name;
        }
        return "unsupported language: " + language + "\nSupported: " + names +
               "\nOther languages can still be used by passing --model <dir>.";
    }

    out_path = locate_model({}, canonical);
    if (!out_path.empty()) {
        return {};
    }

    // Not installed: download the language's model into the per-user dir.
    const std::string name = language::model_name(canonical);
    const std::string url = "https://alphacephei.com/vosk/models/" + name + ".zip";
    const std::filesystem::path root = download_models_dir();
    std::error_code ec;
    std::filesystem::create_directories(root, ec);

    say("Vosk model for " + canonical + " is not installed; downloading " + name +
        " (one-time, may take a few minutes)...");
    const std::filesystem::path zip = root / (name + ".zip");
    if (!download_file(url, zip)) {
        return "failed to download " + url + "\n" + model_hint();
    }

    say("extracting " + name + " ...");
    const bool extracted = extract_zip(zip, root);
    std::filesystem::remove(zip, ec);
    if (!extracted) {
        return "failed to extract " + name + ".zip\n" + model_hint();
    }

    out_path = scan_root_for_language(root, name, language::model_token(canonical));
    if (out_path.empty()) {
        return "the downloaded model is not usable: " + (root / name).string() + "\n" +
               model_hint();
    }
    say("model installed: " + out_path);
    return {};
}

RecognizeResult recognize(const std::string& model_path,
                          const std::int16_t* samples,
                          std::size_t sample_count,
                          int sample_rate)
{
    RecognizeResult out;
    if (const std::string err = load(); !err.empty()) {
        out.error = err;
        return out;
    }
    if (samples == nullptr || sample_count == 0) {
        out.error = "no audio to recognize (the media file may have no audio track)";
        return out;
    }
    if (model_path.empty()) {
        out.error = "no Vosk model found.\n" + model_hint();
        return out;
    }

    VoskModel* model = api().model_new(model_path.c_str());
    if (model == nullptr) {
        out.error = "Vosk failed to load the model at: " + model_path + "\n" + model_hint();
        return out;
    }

    VoskRecognizer* rec = api().recognizer_new(model, static_cast<float>(sample_rate));
    if (rec == nullptr) {
        api().model_free(model);
        out.error = "Vosk failed to create a recognizer for model: " + model_path;
        return out;
    }

    // Word timestamps on: results carry absolute stream times.
    api().recognizer_set_words(rec, 1);

    // Feed in 0.2 s chunks so the endpointer can cut utterances promptly.
    constexpr std::size_t kChunkSamples = 3200;
    for (std::size_t off = 0; off < sample_count; off += kChunkSamples) {
        const std::size_t count = std::min(kChunkSamples, sample_count - off);
        if (api().recognizer_accept_waveform_s(rec, samples + off, static_cast<int>(count))) {
            parse_result(api().recognizer_result(rec), out);
        }
    }
    parse_result(api().recognizer_final_result(rec), out);

    api().recognizer_free(rec);
    api().model_free(model);

    out.ok = true;
    return out;
}

} // namespace align::vosk
