// Android side of the HEX▲STRAIN engine: Oboe output stream, master fade, scope, JNI entry points.
#include <jni.h>
#include <oboe/Oboe.h>
#include <android/log.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <dlfcn.h>
#include <unistd.h>
#include "engine.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "HexStrain", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "HexStrain", __VA_ARGS__)

namespace {

using hex::Engine;


// Android 13+ performance hints (ADPF): the audio thread reports how long each callback took, so the system keeps
// the CPU fast enough for it instead of letting it slow down to save power. Loaded at run time (older phones skip it).
struct PerfHint {
    typedef void* (*GetMgr)(); typedef void* (*Create)(void*, const int32_t*, size_t, int64_t); typedef int (*Report)(void*, int64_t); typedef int (*Target)(void*, int64_t);
    GetMgr getMgr = nullptr; Create create = nullptr; Report report = nullptr; Target target = nullptr; void* session = nullptr; bool tried = false; int64_t lastTarget = 0;
    void onCallback(int64_t workNs, int64_t periodNs) {
        if (!tried) {
            tried = true;
            if (void* lib = dlopen("libandroid.so", RTLD_NOW)) {
                getMgr = (GetMgr)dlsym(lib, "APerformanceHint_getManager"); create = (Create)dlsym(lib, "APerformanceHint_createSession");
                report = (Report)dlsym(lib, "APerformanceHint_reportActualWorkDuration"); target = (Target)dlsym(lib, "APerformanceHint_updateTargetWorkDuration");
                if (getMgr && create && report) { void* m = getMgr(); int32_t tid = (int32_t)gettid(); if (m) session = create(m, &tid, 1, periodNs); lastTarget = periodNs; }
                LOGI("performance hint session: %s", session ? "on" : "off");
            }
        }
        if (!session) return;
        if (target && std::llabs(periodNs - lastTarget) > periodNs / 8) { target(session, periodNs); lastTarget = periodNs; }
        report(session, workNs);
    }
};

class Player : public oboe::AudioStreamDataCallback, public oboe::AudioStreamErrorCallback {
public:
    // Opens the stream (not started) and builds a fresh engine at its rate. Returns the sample rate.
    int init(int eco) {
        std::lock_guard<std::mutex> g(mx);
        wantRate = eco ? 32000 : 0;
        closeStream(); engine.reset();
        if (!openStream()) return 0;
        rate = stream->getSampleRate();
        engine.reset(new Engine(rate));
        gain = 0; gTarget = 0; gStep = 0;
        LOGI("stream open: %d Hz, burst %d", rate, stream->getFramesPerBurst());
        return rate;
    }
    Engine* eng() { return engine.get(); }
    bool start() {
        std::lock_guard<std::mutex> g(mx);
        if (!engine) return false;
        warm = 8; peak.store(0);
        if (!stream && !openStream()) return false;
        wantRun = true;
        return stream->requestStart() == oboe::Result::OK;
    }
    void stop() {
        std::lock_guard<std::mutex> g(mx);
        wantRun = false;
        if (stream) stream->requestStop();
    }
    void shutdown() { std::lock_guard<std::mutex> g(mx); wantRun = false; closeStream(); }
    // fade the master level to target over secs (the page's gain ramps)
    void setGain(float target, float secs) {
        float cur = gain.load();
        gTarget.store(target);
        gStep.store(secs <= 0 ? 1.f : std::fabs(target - cur) / (secs * (float)rate) + 1e-9f);
    }
    void scope(float* out) { std::lock_guard<std::mutex> g(scMx); int w = scW; for (int i = 0; i < 1024; i++) { int k = (w + i) & 1023; out[2 * i] = scL[k]; out[2 * i + 1] = scR[k]; } }
    int rate = 48000;

    // how much of each callback's time the engine uses (1 = all of it), smoothed and peak
    std::atomic<float> load{0}, peak{0}; std::atomic<int> warm{8}; PerfHint hint;
    int xruns() { std::lock_guard<std::mutex> g(mx); if (!stream) return 0; auto r = stream->getXRunCount(); return r ? r.value() : -1; }
    int bufFrames() { std::lock_guard<std::mutex> g(mx); return stream ? stream->getBufferSizeInFrames() : 0; }
    oboe::DataCallbackResult onAudioReady(oboe::AudioStream*, void* data, int32_t n) override {
        auto t0 = std::chrono::steady_clock::now();
        float* out = static_cast<float*>(data);
        Engine* e = engine.get();
        if (!e) { std::fill(out, out + n * 2, 0.f); return oboe::DataCallbackResult::Continue; }
        int done = 0;
        while (done < n) {
            int m = std::min(256, n - done);
            e->render(bufL, bufR, m);
            float g = gain.load(std::memory_order_relaxed), t = gTarget.load(std::memory_order_relaxed), st = gStep.load(std::memory_order_relaxed);
            float* o = out + done * 2;
            for (int i = 0; i < m; i++) {
                if (g < t) { g += st; if (g > t) g = t; } else if (g > t) { g -= st; if (g < t) g = t; }
                o[2 * i] = bufL[i] * g; o[2 * i + 1] = bufR[i] * g;
            }
            gain.store(g, std::memory_order_relaxed);
            if (scMx.try_lock()) {
                for (int i = 0; i < m; i++) { scL[scW] = o[2 * i]; scR[scW] = o[2 * i + 1]; scW = (scW + 1) & 1023; }
                scMx.unlock();
            }
            done += m;
        }
        { double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), l = el * rate / std::max(1, n);
          hint.onCallback((int64_t)(el * 1e9), (int64_t)(1e9 * n / std::max(1, rate)));
          // skip the first callbacks after a start (stream warm-up); the peak fades with a 3 s time constant whatever the callback size
          if (warm > 0) warm--; else {
            double k = 1.0 - std::exp(-(double)n / std::max(1, rate) / 3.0);
            load.store((float)(load.load() * .97 + l * .03)); peak.store((float)std::max(peak.load() * (1.0 - k), l)); } }
        return oboe::DataCallbackResult::Continue;
    }
    // headphones pulled, Bluetooth switched: reopen on the new device at the same rate and carry on
    void onErrorAfterClose(oboe::AudioStream*, oboe::Result err) override {
        LOGE("stream closed: %s, reopening", oboe::convertToText(err));
        std::thread([this] {
            std::lock_guard<std::mutex> g(mx);
            stream.reset();
            if (openStream() && wantRun) stream->requestStart();
        }).detach();
    }

private:
    bool openStream() {
        oboe::AudioStreamBuilder b;
        b.setDirection(oboe::Direction::Output)
            ->setFormat(oboe::AudioFormat::Float)
            ->setChannelCount(2)
            // not the low-latency path: it gives tiny buffers (512 frames) that a busy phone cannot keep full;
            // the normal path allows a few thousand frames of slack, and a drum machine does not need 10 ms latency
            ->setPerformanceMode(oboe::PerformanceMode::None)
            ->setBufferCapacityInFrames(8192)

            ->setSharingMode(oboe::SharingMode::Shared)
            ->setUsage(oboe::Usage::Media)
            ->setContentType(oboe::ContentType::Music)
            ->setDataCallback(this)
            ->setErrorCallback(this);
        if (wantRate) b.setSampleRate(wantRate)->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium);
        else if (engine) b.setSampleRate(rate)->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium);
        oboe::Result r = b.openStream(stream);
        if (r != oboe::Result::OK) { LOGE("openStream failed: %s", oboe::convertToText(r)); stream.reset(); return false; }
        // a few bursts of buffer: a drum machine does not need the lowest latency, and this keeps it glitch-free
        stream->setBufferSizeInFrames(std::min(stream->getBufferCapacityInFrames(), std::max(stream->getFramesPerBurst() * 8, 2048)));
        return true;
    }
    void closeStream() { if (stream) { stream->stop(); stream->close(); stream.reset(); } }

    std::mutex mx;
    std::shared_ptr<oboe::AudioStream> stream;
    std::unique_ptr<Engine> engine;
    bool wantRun = false; int wantRate = 0;
    std::atomic<float> gain{0}, gTarget{0}, gStep{0};
    float bufL[256], bufR[256];
    std::mutex scMx; float scL[1024] = {0}, scR[1024] = {0}; int scW = 0;
};

Player& player() { static Player p; return p; }

}  // namespace

extern "C" {

JNIEXPORT jint JNICALL Java_audio_hexstrain_NativeAudio_init(JNIEnv*, jclass, jint eco) { return player().init(eco); }
JNIEXPORT jboolean JNICALL Java_audio_hexstrain_NativeAudio_start(JNIEnv*, jclass) { bool ok = player().start(); player().setGain(1, .05f); return ok; }
JNIEXPORT void JNICALL Java_audio_hexstrain_NativeAudio_stop(JNIEnv*, jclass) { player().stop(); }
JNIEXPORT void JNICALL Java_audio_hexstrain_NativeAudio_shutdown(JNIEnv*, jclass) { player().shutdown(); }

JNIEXPORT void JNICALL Java_audio_hexstrain_NativeAudio_post(JNIEnv* env, jclass, jstring cmds) {
    Engine* e = player().eng(); if (!e) return;
    const char* c = env->GetStringUTFChars(cmds, nullptr);
    std::string all(c); env->ReleaseStringUTFChars(cmds, c);
    // a state line can be long and holds no newlines; other commands are one per line
    if (all.compare(0, 6, "STATE ") == 0) { e->post(all); return; }
    size_t a = 0;
    while (a < all.size()) {
        size_t b = all.find('\n', a); if (b == std::string::npos) b = all.size();
        if (b > a) e->post(all.substr(a, b - a));
        a = b + 1;
    }
}

JNIEXPORT jintArray JNICALL Java_audio_hexstrain_NativeAudio_status(JNIEnv* env, jclass) {
    jintArray arr = env->NewIntArray(8);
    Engine* e = player().eng(); if (!e) return arr;
    hex::Status s = e->status(); Player& P = player();
    jint v[8] = {s.step, s.chord, s.playing, (jint)std::lround(P.load.load() * 100), (jint)std::lround(P.peak.load() * 100), P.xruns(), P.rate, P.bufFrames()};
    env->SetIntArrayRegion(arr, 0, 8, v);
    return arr;
}

JNIEXPORT void JNICALL Java_audio_hexstrain_NativeAudio_scope(JNIEnv* env, jclass, jfloatArray out) {
    float b[2048]; player().scope(b); env->SetFloatArrayRegion(out, 0, 2048, b);
}

}  // extern "C"
