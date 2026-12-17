#include "align/language.hpp"
#include "align/manifest.hpp"
#include "align/yaml_lite.hpp"

#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <vector>

// Minimal test framework (same style as recording_flow_test.cpp)
static int g_failures = 0;
static int g_tests = 0;

#define ASSERT_EQ(a, b) do { \
    if ((a) != (b)) { \
        std::println(stderr, "FAIL: {}:{}: {} == {} ({} != {})", __FILE__, __LINE__, #a, #b, (long long)(a), (long long)(b)); \
        ++g_failures; \
    } \
} while (false)

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        std::println(stderr, "FAIL: {}:{}: {} is false", __FILE__, __LINE__, #cond); \
        ++g_failures; \
    } \
} while (false)

static void run_test(const char* name, void (*fn)()) {
    ++g_tests;
    std::println("Running: {}", name);
    fn();
}

using namespace align;

// Scratch directory with fixture files.
static std::filesystem::path g_fixture_dir;

static std::filesystem::path write_fixture(const std::string& name, const std::string& text) {
    const auto path = g_fixture_dir / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return path;
}

// Test cases

static void test_yaml_basic() {
    yaml_lite::Node root;
    const std::string err = yaml_lite::parse(
        "# a comment\n"
        "title: Hello World   # trailing comment\n"
        "count: 3\n"
        "quoted: \"a: value #1\"\n"
        "items:\n"
        "  - one\n"
        "  - \"two\"\n"
        "nested:\n"
        "  key: value\n",
        root);
    ASSERT_EQ(err.empty(), true);
    ASSERT_EQ((root.scalar_at("title") == "Hello World"), true);
    ASSERT_EQ((root.scalar_at("count") == "3"), true);
    ASSERT_EQ((root.scalar_at("quoted") == "a: value #1"), true);
    ASSERT_EQ(root.scalar_seq("items").size(), 2);
    ASSERT_EQ((root.scalar_seq("items")[1] == "two"), true);
    const auto* nested = root.find("nested");
    ASSERT_TRUE(nested != nullptr);
    ASSERT_EQ((nested->scalar_at("key") == "value"), true);
}

static void test_yaml_sequence_of_maps() {
    yaml_lite::Node root;
    const std::string err = yaml_lite::parse(
        "sources:\n"
        "  - path: a.md\n"
        "    section: Spoken track\n"
        "  - path: b.srt\n"
        "    anchors: true\n"
        "  - text: \"inline cue\"\n",
        root);
    ASSERT_EQ(err.empty(), true);
    const auto* sources = root.find("sources");
    ASSERT_TRUE(sources != nullptr);
    ASSERT_EQ(sources->seq.size(), 3);
    ASSERT_EQ((sources->seq[0].scalar_at("path") == "a.md"), true);
    ASSERT_EQ((sources->seq[0].scalar_at("section") == "Spoken track"), true);
    ASSERT_EQ((sources->seq[1].scalar_at("anchors") == "true"), true);
    ASSERT_EQ((sources->seq[2].scalar_at("text") == "inline cue"), true);
}

static void test_yaml_same_indent_sequence() {
    yaml_lite::Node root;
    const std::string err = yaml_lite::parse("items:\n- a\n- b\n", root);
    ASSERT_EQ(err.empty(), true);
    ASSERT_EQ(root.scalar_seq("items").size(), 2);
}

static void test_yaml_rejects_unsupported() {
    yaml_lite::Node root;
    ASSERT_TRUE(!yaml_lite::parse("items: [a, b]\n", root).empty());
    ASSERT_TRUE(!yaml_lite::parse("text: |\n  multi line\n", root).empty());
    ASSERT_TRUE(!yaml_lite::parse("a\n  b: c\n", root).empty());   // missing separator
}

static void test_manifest_parse() {
    write_fixture("cue-manifest.yaml",
        "# Episode cues in edit order\n"
        "sources:\n"
        "  - path: whiteboard.md\n"
        "    section: Spoken track\n"
        "  - path: prompter.md\n"
        "  - path: subs.srt\n"
        "    anchors: true\n"
        "  - text: \"A bridging cue.\"\n");

    CueManifest manifest;
    const std::string err = parse_manifest(g_fixture_dir / "cue-manifest.yaml", manifest);
    ASSERT_EQ(err.empty(), true);
    ASSERT_EQ(manifest.sources.size(), 4);
    ASSERT_EQ((manifest.language == "english"), true);  // default
    ASSERT_EQ((manifest.sources[0].path == "whiteboard.md"), true);
    ASSERT_EQ((manifest.sources[0].section == "Spoken track"), true);
    ASSERT_EQ(manifest.sources[1].anchors, false);
    ASSERT_EQ(manifest.sources[2].anchors, true);
    ASSERT_EQ((manifest.sources[3].inline_text == "A bridging cue."), true);
}

static void test_manifest_language() {
    write_fixture("lang-manifest.yaml",
        "language: spanish\n"
        "sources:\n"
        "  - text: \"Un texto hablado.\"\n");

    CueManifest manifest;
    const std::string err = parse_manifest(g_fixture_dir / "lang-manifest.yaml", manifest);
    ASSERT_EQ(err.empty(), true);
    ASSERT_EQ((manifest.language == "spanish"), true);
    ASSERT_EQ((language::canonicalize(manifest.language) == "spanish"), true);

    // Unknown top-level keys fail loudly.
    write_fixture("typo-manifest.yaml",
        "langauge: spanish\n"
        "sources:\n"
        "  - text: x\n");
    CueManifest bad;
    ASSERT_TRUE(!parse_manifest(g_fixture_dir / "typo-manifest.yaml", bad).empty());
}

static void test_language_models() {
    ASSERT_EQ((language::canonicalize("") == "english"), true);
    ASSERT_EQ((language::canonicalize("EN-US") == "english"), true);
    ASSERT_EQ((language::canonicalize("Español") == "spanish"), true);
    ASSERT_EQ((language::canonicalize("klingon") == ""), true);

    ASSERT_EQ((language::model_name("english") == "vosk-model-small-en-us-0.15"), true);
    ASSERT_EQ((language::model_name("es") == "vosk-model-small-es-0.42"), true);
    ASSERT_EQ((language::model_name("portuguese") == "vosk-model-small-pt-0.3"), true);
    ASSERT_EQ((language::model_name("unknown") == ""), true);

    // Local models are recognized by language token in the directory name.
    ASSERT_EQ((language::model_token("english") == "en-us"), true);
    ASSERT_EQ((language::model_token("de") == "de"), true);
    ASSERT_TRUE(!language::supported().empty());
}

static void test_manifest_rejects_bad_sources() {
    // Unknown key.
    write_fixture("bad1.yaml", "sources:\n  - path: a.md\n    anchor: true\n");
    CueManifest m1;
    ASSERT_TRUE(!parse_manifest(g_fixture_dir / "bad1.yaml", m1).empty());

    // Both path and text.
    write_fixture("bad2.yaml", "sources:\n  - path: a.md\n    text: x\n");
    CueManifest m2;
    ASSERT_TRUE(!parse_manifest(g_fixture_dir / "bad2.yaml", m2).empty());

    // Neither path nor text.
    write_fixture("bad3.yaml", "sources:\n  - section: Spoken track\n");
    CueManifest m3;
    ASSERT_TRUE(!parse_manifest(g_fixture_dir / "bad3.yaml", m3).empty());

    // section on a non-markdown source.
    write_fixture("bad4.yaml", "sources:\n  - path: a.srt\n    section: x\n");
    CueManifest m4;
    ASSERT_TRUE(!parse_manifest(g_fixture_dir / "bad4.yaml", m4).empty());

    // Missing sources key entirely.
    write_fixture("bad5.yaml", "title: hello\n");
    CueManifest m5;
    ASSERT_TRUE(!parse_manifest(g_fixture_dir / "bad5.yaml", m5).empty());
}

static void test_markdown_paragraphs() {
    std::vector<std::string> cues;
    const std::string err = cues_from_markdown(
        "# Title\n"
        "\n"
        "First spoken paragraph.\n"
        "\n"
        "Second spoken paragraph,\n"
        "continued on a second line.\n",
        "", cues);
    ASSERT_EQ(err.empty(), true);
    ASSERT_EQ(cues.size(), 2);
    ASSERT_EQ((cues[0] == "First spoken paragraph."), true);
    ASSERT_EQ((cues[1] == "Second spoken paragraph,\ncontinued on a second line."), true);
}

static void test_markdown_section_filter() {
    const std::string text =
        "# Title\n"
        "\n"
        "## Setup\n"
        "\n"
        "Write the title on the board.\n"
        "\n"
        "## Spoken track\n"
        "\n"
        "First spoken paragraph.\n"
        "\n"
        "Second spoken paragraph.\n"
        "\n"
        "## Notes\n"
        "\n"
        "Not spoken either.\n";

    std::vector<std::string> cues;
    std::string err = cues_from_markdown(text, "Spoken track", cues);
    ASSERT_EQ(err.empty(), true);
    ASSERT_EQ(cues.size(), 2);
    ASSERT_EQ((cues[0] == "First spoken paragraph."), true);

    // Missing section is an error, not a silent empty result.
    std::vector<std::string> none;
    err = cues_from_markdown(text, "Wrong section", none);
    ASSERT_TRUE(!err.empty());
    ASSERT_EQ(none.size(), 0);
}

static void test_deck_sidecar_cues() {
    std::vector<std::string> cues;
    const std::string err = cues_from_deck_sidecar(
        "deck:\n"
        "  title: Episode 01 - Demo 1\n"
        "  theme: dark\n"
        "\n"
        "items:\n"
        "  - id: first-slide\n"
        "    cues:\n"
        "      - \"First cue.\"\n"
        "      - \"Second cue.\"\n"
        "\n"
        "  - id: second-slide\n"
        "    cues:\n"
        "      - \"Third cue.\"\n"
        "    checkpoint: act1-end\n"
        "\n"
        "recording:\n"
        "  autoStart: false\n"
        "\n"
        "export:\n"
        "  subtitles: true\n",
        cues);
    ASSERT_EQ(err.empty(), true);
    ASSERT_EQ(cues.size(), 3);
    ASSERT_EQ((cues[0] == "First cue."), true);
    ASSERT_EQ((cues[2] == "Third cue."), true);
}

static void test_extract_all_source_kinds() {
    write_fixture("spoken.md",
        "# Title\n\n## Spoken track\n\nSpoken one.\n\nSpoken two.\n\n## Setup\n\nHidden.\n");
    write_fixture("subs.srt",
        "1\n00:00:01,000 --> 00:00:02,000\nKnown one.\n\n2\n00:00:03,000 --> 00:00:04,000\nKnown two.\n");
    write_fixture("deck.yaml",
        "items:\n  - id: a\n    cues:\n      - \"Deck cue.\"\n");

    CueSource md;
    md.path = "spoken.md";
    md.section = "Spoken track";
    SourceCues md_cues;
    ASSERT_EQ(extract_cues(md, g_fixture_dir, md_cues).empty(), true);
    ASSERT_EQ(md_cues.texts.size(), 2);
    ASSERT_EQ(md_cues.anchors.size(), 0);

    CueSource srt;
    srt.path = "subs.srt";
    srt.anchors = true;
    SourceCues srt_cues;
    ASSERT_EQ(extract_cues(srt, g_fixture_dir, srt_cues).empty(), true);
    ASSERT_EQ(srt_cues.texts.size(), 2);
    ASSERT_EQ(srt_cues.anchors.size(), 2);
    ASSERT_EQ(srt_cues.anchors[0].start_ms, 1000);

    CueSource deck;
    deck.path = "deck.yaml";
    SourceCues deck_cues;
    ASSERT_EQ(extract_cues(deck, g_fixture_dir, deck_cues).empty(), true);
    ASSERT_EQ((deck_cues.texts[0] == "Deck cue."), true);

    CueSource inline_cue;
    inline_cue.inline_text = "Handwritten.";
    SourceCues inline_cues;
    ASSERT_EQ(extract_cues(inline_cue, g_fixture_dir, inline_cues).empty(), true);
    ASSERT_EQ(inline_cues.texts.size(), 1);
}

static void test_extract_errors() {
    CueSource missing;
    missing.path = "nope.md";
    SourceCues out;
    ASSERT_TRUE(!extract_cues(missing, g_fixture_dir, out).empty());

    write_fixture("notes.txt", "plain text");
    CueSource unsupported;
    unsupported.path = "notes.txt";
    ASSERT_TRUE(!extract_cues(unsupported, g_fixture_dir, out).empty());

    write_fixture("empty.yaml", "title: no items\n");
    CueSource no_items;
    no_items.path = "empty.yaml";
    ASSERT_TRUE(!extract_cues(no_items, g_fixture_dir, out).empty());
}

int main() {
    g_fixture_dir = std::filesystem::temp_directory_path() / "srt-dubber-manifest-tests";
    std::filesystem::create_directories(g_fixture_dir);

    run_test("test_yaml_basic", test_yaml_basic);
    run_test("test_yaml_sequence_of_maps", test_yaml_sequence_of_maps);
    run_test("test_yaml_same_indent_sequence", test_yaml_same_indent_sequence);
    run_test("test_yaml_rejects_unsupported", test_yaml_rejects_unsupported);
    run_test("test_manifest_parse", test_manifest_parse);
    run_test("test_manifest_language", test_manifest_language);
    run_test("test_language_models", test_language_models);
    run_test("test_manifest_rejects_bad_sources", test_manifest_rejects_bad_sources);
    run_test("test_markdown_paragraphs", test_markdown_paragraphs);
    run_test("test_markdown_section_filter", test_markdown_section_filter);
    run_test("test_deck_sidecar_cues", test_deck_sidecar_cues);
    run_test("test_extract_all_source_kinds", test_extract_all_source_kinds);
    run_test("test_extract_errors", test_extract_errors);

    std::error_code ec;
    std::filesystem::remove_all(g_fixture_dir, ec);

    std::println("{} test(s), {} failure(s)", g_tests, g_failures);
    return g_failures == 0 ? 0 : 1;
}
