// HEX▲STRAIN native engine: the drum machine and the layered bass of the web version, rewritten in C++.
// The page sends its whole state as JSON ("STATE {...}"); the engine runs the sequencer and all the sound.
#pragma once
#include <atomic>
#include <memory>
#include <string>
#include "dsp.h"
#include "json.h"

namespace hex {

struct State { J j; };

struct Status { int step = 0, chord = 0, playing = 0; float load = 0; };

class Engine {
public:
    explicit Engine(double sampleRate);
    ~Engine();
    void post(const std::string& line);        // any thread
    void render(float* L, float* R, int n);   // audio thread
    Status status() const { Status s; s.step = stepNow.load(); s.chord = chordNow.load(); s.playing = playingFlag.load(); return s; }
    double rate() const { return sr; }
    void freeRetired() { for (auto& r : retired) delete r.exchange(nullptr); }
    struct Impl; Impl* p;
private:
    double sr;
    // the audio thread never frees memory: old states wait here and the next post() frees them
    std::atomic<State*> pending{nullptr}, retired[8];
    std::atomic<int> playReq{0}, stepNow{0}, chordNow{0}, playingFlag{0};
};

}  // namespace hex
