// Building blocks that behave like the Web Audio nodes the web version of HEX▲STRAIN uses:
// AudioParam timelines, biquads (Web Audio formulas), wave shapers, the dynamics compressor, delays.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace hex {

constexpr double PI = 3.14159265358979323846, TAU = 2 * PI;

// fast approximations (accurate to well under 0.01 dB where it matters), so the phone keeps up
inline double ftanh(double x) { if (x > 4.97) return 1; if (x < -4.97) return -1; double x2 = x * x; return x * (135135 + x2 * (17325 + x2 * (378 + x2))) / (135135 + x2 * (62370 + x2 * (3150 + 28 * x2))); }
struct SinTab { float t[4097]; SinTab() { for (int i = 0; i <= 4096; i++) t[i] = (float)std::sin(TAU * i / 4096); } };
inline double fsin(double ph) {   // ph in cycles
    static const SinTab T; ph -= std::floor(ph); double p = ph * 4096; int i = (int)p; double f = p - i; return T.t[i] + (T.t[i + 1] - T.t[i]) * f; }
inline double fexp2(double x) { return std::exp2(x); }
inline double fdb(double x) { return x > 1e-12 ? 6.020599913279624 * std::log2(x) : -1000; }       // 20·log10
inline double flin(double d) { return std::exp2(d * 0.16609640474436813); }                        // 10^(d/20)

struct Rng { uint32_t s = 0x9E3779B9u; double next() { s = s * 1664525u + 1013904223u; return s / 4294967296.0; } double bi() { return next() * 2 - 1; } };

// ---------- AudioParam timeline (setValueAtTime, linear/exponential ramps, setTargetAtTime, cancel) ----------
struct Param {
    enum { SET, LIN, EXP, TGT };
    struct Ev { int type; double t, v, tau, sv; bool on; double k = 0; };
    double val = 0, lastT = 0, lastV = 0;
    std::vector<Ev> ev;
    Param(double v = 0) : val(v), lastV(v) { ev.reserve(16); }
    void add(Ev e, double now) {
        if (ev.empty()) { lastT = now; lastV = val; }
        auto it = ev.begin(); while (it != ev.end() && it->t <= e.t) ++it;  // keep sorted by time
        ev.insert(it, e);
        if (ev.size() > 48) ev.erase(ev.begin());                         // never grow without bound
    }
    void set(double v, double t, double now) { add({SET, t, v, 0, 0, false}, now); }
    void lin(double v, double t, double now) { add({LIN, t, v, 0, 0, false}, now); }
    void exp(double v, double t, double now) { add({EXP, t, v, 0, 0, false}, now); }
    double sr = 48000;
    void target(double v, double t, double tau, double now) { Ev e{TGT, t, v, std::max(1e-5, tau), 0, false}; e.k = std::exp(-1 / (e.tau * sr)); add(e, now); }
    // removes everything scheduled at or after t; a target that already started keeps running
    void cancel(double t) { ev.erase(std::remove_if(ev.begin(), ev.end(), [&](const Ev& e) { return e.t >= t && !(e.type == TGT && e.on); }), ev.end()); }
    void now(double v) { ev.clear(); val = lastV = v; }
    // value at time t (call with increasing t)
    double at(double t) {
        while (!ev.empty()) {
            Ev& e = ev.front();
            if (e.type == SET) { if (e.t <= t) { val = e.v; lastT = e.t; lastV = val; ev.erase(ev.begin()); continue; } break; }
            if (e.type == LIN || e.type == EXP) {
                if (e.t <= t) { val = e.v; lastT = e.t; lastV = val; ev.erase(ev.begin()); continue; }
                e.on = true; double span = e.t - lastT, f = span > 0 ? (t - lastT) / span : 1; f = f < 0 ? 0 : f;
                if (e.type == LIN) val = lastV + (e.v - lastV) * f;
                else val = (lastV > 0 && e.v > 0) || (lastV < 0 && e.v < 0) ? lastV * std::pow(e.v / lastV, f) : (f < 1 ? lastV : e.v);
                break;
            }
            // target
            if (e.t > t) break;
            if (!e.on) { e.on = true; e.sv = val; val = e.v + (e.sv - e.v) * std::exp(-(t - e.t) / e.tau); }
            else val = e.v + (val - e.v) * e.k;                       // one sample further along the curve
            if (ev.size() > 1 && ev[1].t <= t) { lastT = ev[1].t; lastV = val; ev.erase(ev.begin()); continue; }
            break;
        }
        return val;
    }
};

// smoothed control value (setTargetAtTime(v, now, .02) from the UI)
struct Smooth { double v = 0, tgt = 0, a = 0.001; void init(double x, double sr, double tau = .02) { v = tgt = x; a = 1 - std::exp(-1 / (tau * sr)); } double next() { v += (tgt - v) * a; return v; } };

// ---------- biquad, Web Audio formulas (lowpass/highpass Q in dB, shelves with S = 1) ----------
struct BQ {
    enum { LP, HP, BP, PK, LS, HS, AP };
    int type = LP; double f = 350, q = 1, g = 0, sr = 48000;
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void init(int ty, double fr, double qq, double gg, double rate) { type = ty; sr = rate; set(fr, qq, gg); }
    void set(double fr, double qq, double gg) {
        f = fr; q = qq; g = gg;
        double nyq = sr / 2, fn = std::min(std::max(fr, 1.0), nyq * .999) / nyq, w0 = PI * fn, cw = std::cos(w0), sw = std::sin(w0);
        double A = std::pow(10, gg / 40), B0, B1, B2, A0, A1, A2;
        switch (type) {
        case LP: { double al = sw / (2 * std::pow(10, qq / 20)); B0 = (1 - cw) / 2; B1 = 1 - cw; B2 = B0; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break; }
        case HP: { double al = sw / (2 * std::pow(10, qq / 20)); B0 = (1 + cw) / 2; B1 = -(1 + cw); B2 = B0; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break; }
        case BP: { double al = sw / (2 * std::max(qq, 1e-4)); B0 = al; B1 = 0; B2 = -al; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; break; }
        case PK: { double al = sw / (2 * std::max(qq, 1e-4)); B0 = 1 + al * A; B1 = -2 * cw; B2 = 1 - al * A; A0 = 1 + al / A; A1 = -2 * cw; A2 = 1 - al / A; break; }
        case LS: { double al = sw / 2 * std::sqrt(2.0), sa = 2 * std::sqrt(A) * al;
            B0 = A * ((A + 1) - (A - 1) * cw + sa); B1 = 2 * A * ((A - 1) - (A + 1) * cw); B2 = A * ((A + 1) - (A - 1) * cw - sa);
            A0 = (A + 1) + (A - 1) * cw + sa; A1 = -2 * ((A - 1) + (A + 1) * cw); A2 = (A + 1) + (A - 1) * cw - sa; break; }
        case HS: { double al = sw / 2 * std::sqrt(2.0), sa = 2 * std::sqrt(A) * al;
            B0 = A * ((A + 1) + (A - 1) * cw + sa); B1 = -2 * A * ((A - 1) + (A + 1) * cw); B2 = A * ((A + 1) + (A - 1) * cw - sa);
            A0 = (A + 1) - (A - 1) * cw + sa; A1 = 2 * ((A - 1) - (A + 1) * cw); A2 = (A + 1) - (A - 1) * cw - sa; break; }
        default: { double al = sw / (2 * std::max(qq, 1e-4)); B0 = 1 - al; B1 = -2 * cw; B2 = 1 + al; A0 = 1 + al; A1 = -2 * cw; A2 = 1 - al; }
        }
        b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
    }
    void setIf(double fr, double qq, double gg) { if (std::fabs(fr - f) > 1e-3 * f || qq != q || std::fabs(gg - g) > 1e-3) set(fr, qq, gg); }
    inline double run(double x) { double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
    void reset() { z1 = z2 = 0; }
};

// ---------- wave shaper curves (same formulas as the web curve(), clipCurve(), stairBits()) ----------
enum Shape { SH_LIN, SH_TANH, SH_TUBE, SH_PEDAL, SH_FOLD, SH_CLIP, SH_STAIR };
inline int shapeOf(const std::string& s) { return s == "tube" ? SH_TUBE : s == "pedal" ? SH_PEDAL : s == "fold" ? SH_FOLD : SH_TANH; }
struct Shaper {
    int type = SH_LIN; double v = 0, k = 1, tk = 1, bb = 0, n0 = 0, nm = 1, g = 1;
    int tabType = -1; double tabV = -1; float tab[4097];
    void set(int ty, double amt) { setCurve(ty, amt); if (type != SH_LIN && type != SH_STAIR && (type != tabType || v != tabV)) { tabType = type; tabV = v; for (int i = 0; i <= 4096; i++) tab[i] = (float)calc(i / 2048.0 - 1); } }
    void setCurve(int ty, double amt) {
        if (ty == SH_STAIR) { type = ty; v = std::round(amt * 2) / 2; k = std::pow(2, v - 1); return; }
        v = std::round(amt * 50) / 50; type = (ty != SH_CLIP && v < .02) ? SH_LIN : ty;
        if (type == SH_TANH) { k = 1 + v * v * 14; tk = std::tanh(k); }
        else if (type == SH_TUBE) { k = 1 + v * v * 10; bb = .35 * v; n0 = std::tanh(k * bb); nm = std::max(std::fabs(std::tanh(k * (1 + bb)) - n0), std::fabs(std::tanh(k * (-1 + bb)) - n0)); }
        else if (type == SH_PEDAL) k = 2 + v * v * 50;
        else if (type == SH_FOLD) g = 1 + v * 6;
        else if (type == SH_CLIP) g = 1 + v * 2.2;
    }
    inline double run(double x) const {
        if (type == SH_LIN) return x < -1 ? -1 : x > 1 ? 1 : x;
        if (type == SH_STAIR) { x = x < -1 ? -1 : x > 1 ? 1 : x; return std::round(x * k) / k; }
        x = x < -1 ? -1 : x > 1 ? 1 : x; double p = (x + 1) * 2048; int i = (int)p; if (i >= 4096) return tab[4096]; double f = p - i; return tab[i] + (tab[i + 1] - tab[i]) * f;
    }
    double calc(double x) const {
        switch (type) {
        case SH_TANH: return std::tanh(k * x) / tk;
        case SH_TUBE: return (std::tanh(k * (x + bb)) - n0) / nm;
        case SH_PEDAL: { double y = k * x; return y > 0 ? std::min(1.0, y) : std::max(-.7, y); }
        case SH_FOLD: return std::sin(g * x * PI / 2);
        case SH_CLIP: { double y = x * g, a = std::fabs(y), T = .8; return (y < 0 ? -1 : 1) * (a < T ? a : T + (1 - T) * std::tanh((a - T) / (1 - T))); }
        case SH_STAIR: return std::round(x * k) / k;
        }
        return x;
    }
};

// ---------- dynamics compressor: a port of Chromium's DynamicsCompressorKernel (what Web Audio runs) ----------
// knee curve, adaptive release, sin-warped gain, automatic make-up gain and the 6 ms look-ahead.
struct Comp {
    double sr = 48000, thr = -24, knee = 30, ratio = 12, att = .003, rel = .25;
    double linThr = 0, kneeThr = 0, kneeThrDb = 0, ykneeThrDb = 0, slope = 1, K = 1, makeup = 1;
    double kA = 0, kB = 0, kC = 0, kD = 0, kE = 0, satRelFrames = 120, attFrames = 144;
    double detAvg = 0, cGain = 1, maxAtt = -1, envRate = 1, scaledDesired = 1; int div = 0;
    std::vector<double> dl[2]; int pdLen = 0, w = 0;
    static double toDb(double x) { return fdb(x); }
    static double toLin(double d) { return flin(d); }
    double kneeCurve(double x, double k) const { return x < linThr ? x : linThr + (1 - std::exp2(-1.4426950408889634 * k * (x - linThr))) / k; }
    double saturate(double x, double k) const { if (x < kneeThr) return kneeCurve(x, k); double yDb = ykneeThrDb + slope * (toDb(x) - kneeThrDb); return toLin(yDb); }
    double slopeAt(double x, double k) const { if (x < linThr) return 1; double x2 = x * 1.001; return (toDb(kneeCurve(x2, k)) - toDb(kneeCurve(x, k))) / (toDb(x2) - toDb(x)); }
    void init(double rate) { sr = rate; pdLen = (int)std::round(.006 * sr); for (auto& d : dl) d.assign(1024, 0); w = 0; update(); }
    void update() {
        linThr = toLin(thr); slope = 1 / std::max(1.0, ratio);
        { double x = toLin(thr + knee), minK = .1, maxK = 10000, k = 5; for (int i = 0; i < 15; i++) { double sl = slopeAt(x, k); if (sl < slope) maxK = k; else minK = k; k = std::sqrt(minK * maxK); } K = k; }
        kneeThrDb = thr + knee; kneeThr = toLin(kneeThrDb); ykneeThrDb = toDb(kneeCurve(kneeThr, K));
        makeup = std::pow(1 / saturate(1, K), .6);
        double relF = sr * std::max(.0001, rel), y1 = relF * .09, y2 = relF * .16, y3 = relF * .42, y4 = relF * .98;
        kA = 0.9999999999999998 * y1 + 1.8432219684323923e-16 * y2 - 1.9373394351676423e-16 * y3 + 8.824516011816245e-18 * y4;
        kB = -1.5788320352845888 * y1 + 2.3305837032074286 * y2 - 0.9141194204840429 * y3 + 0.1623677525612032 * y4;
        kC = 0.5334142869106424 * y1 - 1.272736789213631 * y2 + 0.9258856042207512 * y3 - 0.18656310191776226 * y4;
        kD = 0.08783463138207234 * y1 - 0.1694162967925622 * y2 + 0.08588057951595272 * y3 - 0.00429891410546283 * y4;
        kE = -0.042416883008123074 * y1 + 0.1115693827987602 * y2 - 0.09764676325265872 * y3 + 0.028494263462021576 * y4;
        satRelFrames = .0025 * sr / 4; attFrames = std::max(.001, att) * sr / 4;
    }
    void set(double t, double k, double r, double a, double rl) { if (t != thr || k != knee || r != ratio || a != att || rl != rel) { thr = t; knee = std::max(0.0, k); ratio = r; att = a; rel = rl; update(); } }
    void division() {
        if (!std::isfinite(detAvg)) detAvg = 1;
        double desired = std::min(1.0, std::max(0.0, detAvg)); scaledDesired = std::asin(desired) / (PI / 2);
        bool releasing = scaledDesired > cGain; double diff = scaledDesired > 0 ? toDb(cGain / scaledDesired) : 1e9;
        if (releasing) {
            maxAtt = -1; if (!std::isfinite(diff)) diff = -1;
            double x = std::min(0.0, std::max(-12.0, diff)); x = .25 * (x + 12);
            double x2 = x * x, relFrames = kA + kB * x + kC * x2 + kD * x2 * x + kE * x2 * x2;
            envRate = toLin(5 / (relFrames / 4));
        } else {
            if (!std::isfinite(diff) || diff > 1e8) diff = 1;
            if (maxAtt == -1 || maxAtt < diff) maxAtt = diff;
            double eff = std::max(.5, maxAtt); envRate = 1 - std::pow(.25 / eff, 1 / attFrames);
        }
    }
    double pk4 = 0, g4 = 1; int c4 = 0;
    inline double gainFor(double absIn) {
        if (absIn > pk4) pk4 = absIn; if (++c4 < 4) return g4; c4 = 0; double x = pk4; pk4 = 0; g4 = gain4(x); return g4;
    }
    inline double gain4(double absIn) {
        if (div == 0) division(); div = (div + 4) & 31;
        double shaped = saturate(absIn, K), atten = absIn <= .0001 ? 1 : shaped / absIn, attDb = std::max(2.0, -toDb(atten));
        double satRel = toLin(attDb / satRelFrames) - 1, rate = atten > detAvg ? satRel : 1;
        detAvg += (atten - detAvg) * rate; detAvg = std::min(1.0, detAvg); if (!std::isfinite(detAvg)) detAvg = 1;
        if (envRate < 1) cGain += (scaledDesired - cGain) * envRate; else { cGain *= envRate; cGain = std::min(1.0, cGain); }
        return makeup * std::sin(PI / 2 * cGain);
    }
    // stereo, in place (the output is delayed by the 6 ms look-ahead, like Web Audio)
    inline void run(double& L, double& R) {
        double g = gainFor(std::max(std::fabs(L), std::fabs(R)));
        dl[0][w] = L; dl[1][w] = R; int ri = (w - pdLen) & 1023; L = dl[0][ri] * g; R = dl[1][ri] * g; w = (w + 1) & 1023;
    }
    inline double run1(double x) { double g = gainFor(std::fabs(x)); dl[0][w] = x; int ri = (w - pdLen) & 1023; w = (w + 1) & 1023; return dl[0][ri] * g; }
};

// ---------- delay line with fractional read ----------
struct Delay {
    std::vector<double> b; int w = 0, n = 1;
    void init(int len) { n = 1; while (n < len + 4) n <<= 1; b.assign(n, 0); w = 0; }
    inline void push(double x) { b[w] = x; w = (w + 1) & (n - 1); }
    inline double readI(int d) const { return b[(w - 1 - d) & (n - 1)]; }
    inline double read(double d) const { double p = w - 1 - d; while (p < 0) p += n; int i = (int)p; double f = p - i; return b[i & (n - 1)] * (1 - f) + b[(i + 1) & (n - 1)] * f; }
};

// equal-power panner for a mono source (Web Audio StereoPanner)
inline void panGains(double pan, double& l, double& r) { double th = (pan + 1) * PI / 4; l = std::cos(th); r = std::sin(th); }

}  // namespace hex
