#include "core/assemble_flow.hpp"

namespace core {

// Append payload to the log as separate lines so multi-line error messages
// (root cause + proposed fix) stay readable in the TUI log pane.
static void append_log_lines(AssembleState& state, const std::string& payload) {
    std::size_t start = 0;
    while (start <= payload.size()) {
        const auto end  = payload.find('\n', start);
        const auto line = payload.substr(start,
            end == std::string::npos ? std::string::npos : end - start);
        state.log_lines.push_back(line.empty() ? " " : line);
        if (end == std::string::npos) break;
        start = end + 1;
    }
}

std::optional<AssembleCmd> parse_assemble_cmd(const std::string& key) {
    if (key == "q" || key == "b") return AssembleCmd::Back;
    return std::nullopt;
}

AssembleTransition assemble_step(AssembleState       state,
                                  AssembleCmd         cmd,
                                  const std::string&  payload) {
    switch (cmd) {
        case AssembleCmd::Start: {
            if (state.phase != AssemblePhase::Idle)
                return {state, {}};
            state.phase = AssemblePhase::Assembling;
            return {state, {SpawnAssembly{}}};
        }

        case AssembleCmd::ProgressLine: {
            if (state.phase != AssemblePhase::Assembling)
                return {state, {}};
            append_log_lines(state, payload);
            return {state, {AppendLog{payload}}};
        }

        case AssembleCmd::AssemblyDone: {
            if (state.phase != AssemblePhase::Assembling)
                return {state, {}};
            state.phase       = AssemblePhase::Complete;
            state.output_path = payload;
            return {state, {SaveProject{}}};
        }

        case AssembleCmd::AssemblyFailed: {
            if (state.phase != AssemblePhase::Assembling)
                return {state, {}};
            state.phase     = AssemblePhase::Failed;
            state.error_msg = payload;
            // Surface every line of the failure (root cause and proposed fix)
            // in the log so the full message is visible on screen.
            append_log_lines(state, payload);
            return {state, {}};
        }

        case AssembleCmd::Back: {
            return {state, {ExitToSession{}}};
        }
    }
    return {state, {}};
}

AssembleRenderState assemble_render_state(const AssembleState& state) {
    std::string phase_label;
    std::string footer;

    switch (state.phase) {
        case AssemblePhase::Idle:
            phase_label = "idle";
            footer      = "Idle — press any key to begin";
            break;
        case AssemblePhase::Assembling:
            phase_label = "assembling";
            footer      = "Assembling...";
            break;
        case AssemblePhase::Complete:
            phase_label = "complete";
            footer      = "✓ Complete: " + state.output_path;
            break;
        case AssemblePhase::Failed: {
            phase_label = "failed";
            // Keep the footer to a single line; the full message (including
            // any proposed fix) is shown line-by-line in the log above.
            const auto eol = state.error_msg.find('\n');
            footer         = "✗ Failed: " + state.error_msg.substr(0, eol);
            break;
        }
    }

    return AssembleRenderState{
        .phase_label = phase_label,
        .log_lines   = state.log_lines,
        .footer      = footer,
        .allow_back  = true,
    };
}

} // namespace core
