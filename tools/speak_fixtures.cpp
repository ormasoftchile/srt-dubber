// Writes the 18 reproducible Speak scenario fixtures: speak-fixtures <output-dir>
#include <cstdio>

#include "speak_fixtures.hpp"

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::fprintf(stderr, "Usage: speak-fixtures <output-dir>\n");
        return 1;
    }
    sim::write_fixtures(argv[1]);
    std::printf("Wrote S01..S18 fixtures to %s\n", argv[1]);
    return 0;
}
