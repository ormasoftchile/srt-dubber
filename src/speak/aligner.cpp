#include "speak/aligner.hpp"

#include <algorithm>
#include <limits>
#include <unordered_map>

#include "speech/text.hpp"

namespace speak {

namespace {

enum Op : std::uint8_t { kNone = 255, kStart = 0, kMatch, kSub, kIns, kDel, kJump };

struct Event {
    Op op;
    int heard;      // heard index (Match, Sub, Ins)
    int script;     // flat script index (Match, Sub, Del)
};

constexpr int kInf = std::numeric_limits<int>::max() / 4;

struct Interner {
    std::unordered_map<std::string, int> ids;
    std::vector<std::string> words;
    int intern(const std::string& w) {
        auto [it, inserted] = ids.try_emplace(w, static_cast<int>(words.size()));
        if (inserted) words.push_back(w);
        return it->second;
    }
};

} // namespace

AlignmentResult align(const std::vector<ScriptClip>& clips,
                      const std::vector<HeardWord>& heard,
                      const AlignOptions& opt)
{
    AlignmentResult result;

    std::vector<int> clip_of;
    std::vector<int> clip_start(clips.size(), 0);
    std::vector<int> clip_len(clips.size(), 0);
    Interner script_vocab;
    std::vector<int> script_id;
    for (std::size_t c = 0; c < clips.size(); ++c) {
        clip_start[c] = static_cast<int>(clip_of.size());
        clip_len[c] = static_cast<int>(clips[c].words.size());
        for (const auto& w : clips[c].words) {
            clip_of.push_back(static_cast<int>(c));
            script_id.push_back(script_vocab.intern(w));
        }
    }
    const int n = static_cast<int>(clip_of.size());
    const int m = static_cast<int>(heard.size());
    if (n == 0) return result;

    Interner heard_vocab;
    std::vector<int> heard_id(m);
    for (int j = 0; j < m; ++j) heard_id[j] = heard_vocab.intern(heard[j].text);
    const int vs = static_cast<int>(script_vocab.words.size());
    const int vh = static_cast<int>(heard_vocab.words.size());

    std::vector<std::uint8_t> matches(static_cast<std::size_t>(vs) * vh, 0);
    std::vector<std::uint8_t> heard_unk(vh, 0);
    std::vector<std::uint8_t> heard_sorry(vh, 0);
    for (int h = 0; h < vh; ++h) {
        const auto& hw = heard_vocab.words[h];
        heard_unk[h] = hw == kUnknownWord;
        heard_sorry[h] = hw == kSorryWord;
        if (heard_unk[h]) continue;
        for (int s = 0; s < vs; ++s)
            matches[static_cast<std::size_t>(h) * vs + s] = speech::words_match(hw, script_vocab.words[s]);
    }
    const int sorry_script = script_vocab.ids.contains(kSorryWord) ? script_vocab.ids[kSorryWord] : -1;

    const std::size_t stride = static_cast<std::size_t>(n) + 1;
    std::vector<std::uint8_t> ops((static_cast<std::size_t>(m) + 1) * stride, kNone);
    std::unordered_map<std::uint64_t, int> jump_from;
    auto key = [&](int j, int i) { return static_cast<std::uint64_t>(j) * stride + static_cast<std::uint64_t>(i); };

    std::vector<int> prev(stride, kInf), cur(stride, kInf);

    auto relax = [&](int j) {
        auto delete_pass = [&] {
            for (int i = 0; i < n; ++i) {
                if (cur[i] >= kInf) continue;
                const int cand = cur[i] + opt.del_cost;
                if (cand < cur[i + 1]) {
                    cur[i + 1] = cand;
                    ops[key(j, i + 1)] = kDel;
                }
            }
        };
        delete_pass();
        int best_i = 0;
        for (int i = 1; i <= n; ++i)
            if (cur[i] < cur[best_i]) best_i = i;
        const int best = cur[best_i];
        if (best < kInf) {
            for (std::size_t c = 0; c < clips.size(); ++c) {
                if (clip_len[c] == 0) continue;
                const int s = clip_start[c];
                if (best + opt.jump_cost < cur[s]) {
                    cur[s] = best + opt.jump_cost;
                    ops[key(j, s)] = kJump;
                    jump_from[key(j, s)] = best_i;
                }
            }
            delete_pass();
        }
    };

    // A recording may begin at any clip (resumed sessions).
    for (std::size_t c = 0; c < clips.size(); ++c) {
        if (clip_len[c] == 0) continue;
        cur[clip_start[c]] = 0;
        ops[key(0, clip_start[c])] = kStart;
    }
    relax(0);

    for (int j = 1; j <= m; ++j) {
        std::swap(prev, cur);
        std::fill(cur.begin(), cur.end(), kInf);
        const int h = heard_id[j - 1];
        for (int i = 0; i <= n; ++i) {
            if (prev[i] >= kInf) continue;

            int ins = opt.ins_cost;
            if (heard_unk[h]) ins = opt.unk_ins_cost;
            else if (heard_sorry[h] && (i >= n || script_id[i] != sorry_script)) ins = opt.sorry_cost;
            if (prev[i] + ins < cur[i]) {
                cur[i] = prev[i] + ins;
                ops[key(j, i)] = kIns;
            }

            if (i < n) {
                const bool match = matches[static_cast<std::size_t>(h) * vs + script_id[i]] != 0;
                const int sub = match ? 0 : (heard_unk[h] ? opt.unk_cost : opt.sub_cost);
                if (prev[i] + sub < cur[i + 1]) {
                    cur[i + 1] = prev[i] + sub;
                    ops[key(j, i + 1)] = match ? kMatch : kSub;
                }
            }
        }
        relax(j);
    }

    int end_i = 0;
    for (int i = 1; i <= n; ++i)
        if (cur[i] <= cur[end_i]) end_i = i;   // ties prefer more progress
    if (cur[end_i] >= kInf) return result;
    result.cost = cur[end_i];

    std::vector<Event> events;
    {
        int i = end_i, j = m;
        for (;;) {
            const Op op = static_cast<Op>(ops[key(j, i)]);
            if (op == kStart || op == kNone) break;
            switch (op) {
            case kMatch:
            case kSub:
                events.push_back({op, j - 1, i - 1});
                --j; --i;
                break;
            case kIns:
                events.push_back({kIns, j - 1, i});
                --j;
                break;
            case kDel:
                events.push_back({kDel, -1, i - 1});
                --i;
                break;
            case kJump:
                events.push_back({kJump, -1, i});
                i = jump_from.at(key(j, i));
                break;
            default:
                break;
            }
        }
    }
    std::reverse(events.begin(), events.end());

    // Group events into attempts: one per contiguous read of a clip.
    struct Open {
        bool active = false;
        Attempt a;
        int max_pos = -1;
        int first_pos = -1;
        int pending_unknown = 0;   // inserted words only count once the attempt continues past them
        int pending_extra = 0;
    } open;
    auto close = [&] {
        if (open.active && open.a.matched > 0) {
            // A lone "sorry" at the start of a clip whose script begins with "sorry" is the command,
            // not the beginning of that clip's narration.
            if (open.a.matched == 1 && open.a.length > 1 && open.first_pos == 0 &&
                heard[open.a.first_heard].text == kSorryWord && script_id[clip_start[open.a.clip]] == sorry_script) {
                result.sorry_heard.push_back(open.a.first_heard);
            } else {
                open.a.reached_end = open.max_pos >= open.a.length - opt.tail_words;
                open.a.serial = static_cast<int>(result.attempts.size());
                result.attempts.push_back(open.a);
            }
        }
        open = Open{};
    };

    for (const auto& ev : events) {
        if (ev.op == kJump) {
            close();
            continue;
        }
        if (ev.op == kIns) {
            const int h = heard_id[ev.heard];
            if (heard_sorry[h] && !(ev.script < n && script_id[ev.script] == sorry_script)) {
                result.sorry_heard.push_back(ev.heard);
            } else if (open.active && open.a.matched > 0) {
                if (heard_unk[h]) ++open.pending_unknown;
                else ++open.pending_extra;
            }
            continue;
        }
        const int c = clip_of[ev.script];
        if (!open.active || open.a.clip != c) {
            close();
            open.active = true;
            open.a.clip = c;
            open.a.length = clip_len[c];
            open.a.first_heard = -1;
        }
        open.a.unknown += open.pending_unknown;
        open.a.extra += open.pending_extra;
        open.pending_unknown = open.pending_extra = 0;
        if (ev.op == kDel) continue;
        const int pos = ev.script - clip_start[c];
        open.max_pos = std::max(open.max_pos, pos);
        if (open.a.first_heard < 0) { open.a.first_heard = ev.heard; open.first_pos = pos; }
        open.a.last_heard = ev.heard;
        if (ev.op == kMatch) ++open.a.matched;
        else if (heard_unk[heard_id[ev.heard]]) ++open.a.unknown;
    }
    close();

    std::sort(result.sorry_heard.begin(), result.sorry_heard.end());

    // Attach each "sorry" to the attempt it rejects.
    for (const int j : result.sorry_heard) {
        int before = -1;
        for (std::size_t k = 0; k < result.attempts.size(); ++k) {
            auto& a = result.attempts[k];
            if (a.first_heard <= j && j <= a.last_heard) {
                a.contains_sorry = true;
                before = -2;
                break;
            }
            if (a.last_heard < j) before = static_cast<int>(k);
        }
        if (before < 0) continue;
        auto& a = result.attempts[before];
        const bool next_is_same_clip = static_cast<std::size_t>(before) + 1 < result.attempts.size() &&
                                       result.attempts[before + 1].clip == a.clip;
        if (!a.reached_end || next_is_same_clip) a.followed_by_sorry = true;
    }

    result.ok = true;
    return result;
}

} // namespace speak
