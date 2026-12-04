// Desktop test: renders a saved page state through the native engine to a WAV file and reports speed.
// g++ -O2 -std=c++17 -I app/src/main/cpp tools/enginetest/harness.cpp app/src/main/cpp/engine.cpp -o /tmp/hexh
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>
#include "engine.h"
int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: harness state.json seconds out.wav [rate]\n"); return 1; }
    std::ifstream f(argv[1]); std::stringstream ss; ss << f.rdbuf();
    double secs = atof(argv[2]); int rate = argc > 4 ? atoi(argv[4]) : 44100;
    hex::Engine e(rate); e.post("STATE " + ss.str()); e.post("PLAY");
    int N = (int)(secs * rate); std::vector<float> L(N), R(N);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i += 256) { int m = std::min(256, N - i); e.render(L.data() + i, R.data() + i, m); }
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fprintf(stderr, "rendered %.1f s in %.3f s (%.1f%% of real time)\n", secs, el, 100 * el / secs);
    FILE* o = fopen(argv[3], "wb"); int bytes = N * 4;
    auto u32 = [&](uint32_t v) { fwrite(&v, 4, 1, o); }; auto u16 = [&](uint16_t v) { fwrite(&v, 2, 1, o); };
    fwrite("RIFF", 1, 4, o); u32(36 + bytes); fwrite("WAVEfmt ", 1, 8, o); u32(16); u16(1); u16(2); u32(rate); u32(rate * 4); u16(4); u16(16); fwrite("data", 1, 4, o); u32(bytes);
    for (int i = 0; i < N; i++) { int16_t a = (int16_t)(L[i] * 32767), b = (int16_t)(R[i] * 32767); fwrite(&a, 2, 1, o); fwrite(&b, 2, 1, o); }
    fclose(o); return 0;
}
