#include "speech/vosk.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>

#include <nlohmann/json.hpp>

#include "speech/text.hpp"

#ifdef _WIN32
#include <windows.h>
#include "speech/vosk_api.h"
#endif

namespace fs = std::filesystem;

namespace speech {

namespace {

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

fs::path local_app_data() {
    const auto v = env("LOCALAPPDATA");
    return v.empty() ? fs::path{} : fs::path(v);
}

bool has_model_files(const fs::path& dir) {
    std::error_code ec;
    return fs::exists(dir / "am" / "final.mdl", ec) || fs::exists(dir / "final.mdl", ec);
}

// A folder that is a model, or that contains model folders (small English preferred).
fs::path find_model(const fs::path& root) {
    std::error_code ec;
    if (root.empty() || !fs::is_directory(root, ec)) return {};
    if (has_model_files(root)) return root;
    std::vector<fs::path> found;
    for (const auto& e : fs::directory_iterator(root, ec))
        if (e.is_directory(ec) && has_model_files(e.path())) found.push_back(e.path());
    if (found.empty()) return {};
    auto rank = [](const fs::path& p) {
        const auto n = p.filename().string();
        const bool en = n.find("en-us") != std::string::npos;
        const bool small = n.find("small") != std::string::npos;
        return en && small ? 0 : en ? 1 : small ? 2 : 3;
    };
    std::sort(found.begin(), found.end(), [&](const fs::path& a, const fs::path& b) {
        return rank(a) != rank(b) ? rank(a) < rank(b) : a.filename() < b.filename();
    });
    return found.front();
}

} // namespace

VoskPaths locate_vosk(const fs::path& library_override, const fs::path& model_override) {
    VoskPaths p;
    std::error_code ec;

    std::vector<fs::path> libs;
    if (!library_override.empty()) libs.push_back(library_override);
    if (const auto v = env("SRT_DUBBER_VOSK_DIR"); !v.empty()) libs.push_back(v);
    if (const auto base = local_app_data(); !base.empty()) {
        libs.push_back(base / "srt-dubber" / "vosk");
        libs.push_back(base / "VirtualOverlay" / "vosk");
    }
    for (const auto& d : libs)
        if (fs::exists(d / "libvosk.dll", ec)) { p.library_dir = d; break; }

    std::vector<fs::path> models;
    if (!model_override.empty()) models.push_back(model_override);
    if (const auto v = env("SRT_DUBBER_VOSK_MODEL"); !v.empty()) models.push_back(v);
    if (const auto base = local_app_data(); !base.empty()) {
        models.push_back(base / "srt-dubber" / "models");
        models.push_back(base / "VirtualOverlay" / "models");
    }
    for (const auto& d : models) {
        auto m = find_model(d);
        if (!m.empty()) { p.model_dir = m; break; }
    }

    if (p.library_dir.empty())
        p.error = "libvosk.dll not found. Run scripts\\Get-Vosk.ps1 or set SRT_DUBBER_VOSK_DIR.";
    else if (p.model_dir.empty())
        p.error = "No Vosk model found. Run scripts\\Get-Vosk.ps1 or set SRT_DUBBER_VOSK_MODEL.";
    return p;
}

std::vector<std::string> build_grammar(const std::vector<std::string>& clip_texts) {
    std::set<std::string> distinct;
    for (const auto& t : clip_texts)
        for (auto& w : match_words(t, true)) {
            // Digits are spoken, not typed: the grammar only ever sees spelled-out words.
            distinct.insert(std::move(w));
        }
    distinct.insert("sorry");
    std::vector<std::string> out(distinct.begin(), distinct.end());
    out.push_back("[unk]");
    return out;
}

#ifdef _WIN32

namespace {

struct Api {
    HMODULE module = nullptr;
    decltype(&vosk_set_log_level) set_log_level = nullptr;
    decltype(&vosk_model_new) model_new = nullptr;
    decltype(&vosk_model_free) model_free = nullptr;
    decltype(&vosk_recognizer_new) recognizer_new = nullptr;
    decltype(&vosk_recognizer_new_grm) recognizer_new_grm = nullptr;
    decltype(&vosk_recognizer_set_words) set_words = nullptr;
    decltype(&vosk_recognizer_accept_waveform_s) accept = nullptr;
    decltype(&vosk_recognizer_result) result = nullptr;
    decltype(&vosk_recognizer_partial_result) partial_result = nullptr;
    decltype(&vosk_recognizer_final_result) final_result = nullptr;
    decltype(&vosk_recognizer_free) recognizer_free = nullptr;
};

template <typename T>
T symbol(HMODULE m, const char* name) {
    return reinterpret_cast<T>(GetProcAddress(m, name));
}

} // namespace

struct VoskEngine::Impl {
    Api api;
    VoskModel* model = nullptr;

    ~Impl() {
        if (model && api.model_free) api.model_free(model);
        if (api.module) FreeLibrary(api.module);
    }
};

VoskEngine::VoskEngine() : impl_(std::make_unique<Impl>()) {}
VoskEngine::~VoskEngine() = default;

std::unique_ptr<VoskEngine> VoskEngine::open(const VoskPaths& paths, std::string& error) {
    if (!paths.ok()) { error = paths.error; return nullptr; }
    std::unique_ptr<VoskEngine> engine(new VoskEngine());
    auto& api = engine->impl_->api;

    api.module = LoadLibraryExW((paths.library_dir / "libvosk.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!api.module) { error = "could not load libvosk.dll from " + paths.library_dir.string(); return nullptr; }
    api.set_log_level = symbol<decltype(api.set_log_level)>(api.module, "vosk_set_log_level");
    api.model_new = symbol<decltype(api.model_new)>(api.module, "vosk_model_new");
    api.model_free = symbol<decltype(api.model_free)>(api.module, "vosk_model_free");
    api.recognizer_new = symbol<decltype(api.recognizer_new)>(api.module, "vosk_recognizer_new");
    api.recognizer_new_grm = symbol<decltype(api.recognizer_new_grm)>(api.module, "vosk_recognizer_new_grm");
    api.set_words = symbol<decltype(api.set_words)>(api.module, "vosk_recognizer_set_words");
    api.accept = symbol<decltype(api.accept)>(api.module, "vosk_recognizer_accept_waveform_s");
    api.result = symbol<decltype(api.result)>(api.module, "vosk_recognizer_result");
    api.partial_result = symbol<decltype(api.partial_result)>(api.module, "vosk_recognizer_partial_result");
    api.final_result = symbol<decltype(api.final_result)>(api.module, "vosk_recognizer_final_result");
    api.recognizer_free = symbol<decltype(api.recognizer_free)>(api.module, "vosk_recognizer_free");
    if (!api.model_new || !api.recognizer_new || !api.accept || !api.result || !api.final_result ||
        !api.set_words || !api.recognizer_free) {
        error = "libvosk.dll is missing required entry points";
        return nullptr;
    }
    if (api.set_log_level) api.set_log_level(-1);

    engine->impl_->model = api.model_new(paths.model_dir.string().c_str());
    if (!engine->impl_->model) { error = "could not load Vosk model " + paths.model_dir.string(); return nullptr; }
    return engine;
}

TranscribeResult VoskEngine::transcribe(std::span<const int16_t> pcm,
                                        const std::vector<std::string>& grammar,
                                        const std::function<void(double)>& progress)
{
    TranscribeResult out;
    const auto& api = impl_->api;

    VoskRecognizer* rec = nullptr;
    if (!grammar.empty() && api.recognizer_new_grm)
        rec = api.recognizer_new_grm(impl_->model, 16000.0f, nlohmann::json(grammar).dump().c_str());
    if (!rec) rec = api.recognizer_new(impl_->model, 16000.0f);
    if (!rec) { out.error = "could not create a Vosk recogniser"; return out; }
    api.set_words(rec, 1);

    auto collect = [&](const char* json) {
        if (!json) return;
        const auto doc = nlohmann::json::parse(json, nullptr, false);
        if (doc.is_discarded() || !doc.contains("result")) return;
        for (const auto& w : doc["result"]) {
            Recognised r;
            const std::string raw = w.value("word", "");
            r.text = raw == "[unk]" ? raw : normalize_word(raw);
            if (r.text.empty()) continue;
            r.start_ms = static_cast<int64_t>(w.value("start", 0.0) * 1000.0 + 0.5);
            r.end_ms = static_cast<int64_t>(w.value("end", 0.0) * 1000.0 + 0.5);
            out.words.push_back(std::move(r));
        }
    };

    constexpr std::size_t kChunk = 16000;   // one second
    for (std::size_t i = 0; i < pcm.size(); i += kChunk) {
        const auto n = static_cast<int>(std::min(kChunk, pcm.size() - i));
        if (api.accept(rec, pcm.data() + i, n)) collect(api.result(rec));
        if (progress) progress(static_cast<double>(i + n) / static_cast<double>(pcm.size()));
    }
    collect(api.final_result(rec));
    api.recognizer_free(rec);
    out.ok = true;
    return out;
}

struct VoskStream::Impl {
    VoskEngine::Impl* engine = nullptr;
    VoskRecognizer* rec = nullptr;

    ~Impl() {
        if (rec && engine) engine->api.recognizer_free(rec);
    }
};

VoskStream::VoskStream() : impl_(std::make_unique<Impl>()) {}
VoskStream::~VoskStream() = default;

std::unique_ptr<VoskStream> VoskEngine::open_stream(const std::vector<std::string>& grammar) {
    const auto& api = impl_->api;
    VoskRecognizer* rec = nullptr;
    if (!grammar.empty() && api.recognizer_new_grm)
        rec = api.recognizer_new_grm(impl_->model, 16000.0f, nlohmann::json(grammar).dump().c_str());
    if (!rec) rec = api.recognizer_new(impl_->model, 16000.0f);
    if (!rec) return nullptr;
    api.set_words(rec, 1);

    std::unique_ptr<VoskStream> stream(new VoskStream());
    stream->impl_->engine = impl_.get();
    stream->impl_->rec = rec;
    return stream;
}

namespace {

void collect_words(const char* json, std::vector<Recognised>& out) {
    if (!json) return;
    const auto doc = nlohmann::json::parse(json, nullptr, false);
    if (doc.is_discarded() || !doc.contains("result")) return;
    for (const auto& w : doc["result"]) {
        Recognised r;
        const std::string raw = w.value("word", "");
        r.text = raw == "[unk]" ? raw : normalize_word(raw);
        if (r.text.empty()) continue;
        r.start_ms = static_cast<int64_t>(w.value("start", 0.0) * 1000.0 + 0.5);
        r.end_ms = static_cast<int64_t>(w.value("end", 0.0) * 1000.0 + 0.5);
        out.push_back(std::move(r));
    }
}

} // namespace

VoskStream::Update VoskStream::accept(std::span<const int16_t> pcm) {
    Update up;
    const auto& api = impl_->engine->api;
    if (api.accept(impl_->rec, pcm.data(), static_cast<int>(pcm.size()))) {
        up.utterance_finished = true;
        collect_words(api.result(impl_->rec), up.words);
    } else if (api.partial_result) {
        const auto doc = nlohmann::json::parse(api.partial_result(impl_->rec), nullptr, false);
        if (!doc.is_discarded()) up.partial = doc.value("partial", "");
    }
    return up;
}

VoskStream::Update VoskStream::finish() {
    Update up;
    up.utterance_finished = true;
    collect_words(impl_->engine->api.final_result(impl_->rec), up.words);
    return up;
}

#else

struct VoskEngine::Impl {};
VoskEngine::VoskEngine() = default;
VoskEngine::~VoskEngine() = default;

struct VoskStream::Impl {};
VoskStream::VoskStream() = default;
VoskStream::~VoskStream() = default;
std::unique_ptr<VoskStream> VoskEngine::open_stream(const std::vector<std::string>&) { return nullptr; }
VoskStream::Update VoskStream::accept(std::span<const int16_t>) { return {}; }
VoskStream::Update VoskStream::finish() { return {}; }

std::unique_ptr<VoskEngine> VoskEngine::open(const VoskPaths&, std::string& error) {
    error = "speech recognition is only implemented on Windows";
    return nullptr;
}

TranscribeResult VoskEngine::transcribe(std::span<const int16_t>, const std::vector<std::string>&,
                                        const std::function<void(double)>&) {
    TranscribeResult out;
    out.error = "speech recognition is only implemented on Windows";
    return out;
}

#endif

TranscribeResult transcribe(std::span<const int16_t> pcm,
                            const VoskPaths& paths,
                            const std::vector<std::string>& grammar,
                            const std::function<void(double)>& progress)
{
    std::string error;
    auto engine = VoskEngine::open(paths, error);
    if (!engine) {
        TranscribeResult out;
        out.error = error;
        return out;
    }
    return engine->transcribe(pcm, grammar, progress);
}

} // namespace speech
