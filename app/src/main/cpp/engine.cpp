// HEX▲STRAIN native engine. Each part follows the web version (index.html) closely: the same voices,
// envelopes, shaper curves and routing, so the app sounds like the page, without the browser's limits.
#include "engine.h"
#include <cstring>
#if defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#include <pmmintrin.h>
#endif

// very quiet decaying tails turn into "denormal" numbers, which some processors handle hundreds of times slower;
// flushing them to zero keeps the audio thread's load steady
static inline void denormalsOff() {
#if defined(__x86_64__) || defined(__i386__)
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON); _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
#elif defined(__aarch64__)
    uint64_t fpcr; __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr)); __asm__ __volatile__("msr fpcr, %0" :: "r"(fpcr | (1ull << 24)));
#endif
}

namespace hex {
#ifdef HEX_METER
struct Meter { double pk = 0, ss = 0; long n = 0; void add(double x) { double a = std::fabs(x); if (a > pk) pk = a; ss += x * x; n++; } };
Meter MET[20]; const char* METN[20] = {"kick","bass_postchar","clap","hat","drumbus_preclip","drumbus_out","bass_sum","bass_postcomp","bass_postclip","bass_out","stabs","pad","lead","master_in","m_postglue","m_postclip","m_postlim","out_clamped","rev","dly"};
#define MT(i, x) MET[i].add(x)
#else
#define MT(i, x)
#endif

static inline double mtof(double m) { return 440 * std::pow(2, (m - 69) / 12); }
static inline double hzc(double c) { return std::exp2(c * (1.0 / 1200)); }
// gain staging: how hard each bus hits its clipper, and the master's headroom before glue, clip and limiter
static const double BTRIM = .6, DTRIM = .75, MTRIM = .32, CTRIM = .35, BOUT = .55;
static inline double orD(double v, double d) { return v != 0 ? v : d; }   // JS `x || d`

// ---------------------------------------------------------------- drum voices
struct Voice {
    enum { NONE, SINE, TRI, PING, NOISE, HAT, BURST };
    int kind = NONE, dest = 0;          // dest: 0 kick, 1 snare, 2 clap, 3 hat
    double start = 0, stop = 0, ph = 0, amp = 0, f0 = 0, pingQ = 1;
    bool first = true, freqAuto = false, useHp = false, useSh = false, chokeable = false;
    Param freq, gain; BQ f1; BQ hp; double metal = 0, mph[6] = {0}, mf[6] = {0};
    // reuse without freeing the parameter timelines (no allocation on the audio thread)
    void setRate(double r) { freq.sr = gain.sr = r; }
    void reset() { kind = NONE; dest = 0; start = stop = ph = amp = f0 = 0; pingQ = 1; first = true; freqAuto = useHp = useSh = chokeable = false; freq.now(0); gain.now(0); f1.reset(); hp.reset(); metal = 0; }
};

// ---------------------------------------------------------------- one bass layer (port of the 'bl' worklet)
struct Layer {
    int algo = 0; // 0 sub, 1 grit, 2 reese, 3 smooth, 4 rough, 5 electro, 6 buzz
    Param freq{55}, cut{800}, syn{1.5}, env{0};
    Smooth drive, reso, uni, shape, crush, mov, vol, chG;
    double p[4] = {0, .31, .67, .13}, sp = 0, s[4] = {0, 0, 0, 0}, y = 0, G = .1, lfo = 0, lfo2 = 0, dr[3] = {0, 0, 0}, hold = 0, lp = 0, dc = 0, dcx = 0;
    int hc = 0, cnt = 0; double last = 0; bool hasLast = false;
    BQ hp; Delay chD[2]; double chPh = 0, chRate = .6;
    Rng rng;
    void reset() { for (double& x : p) x = 0; p[1] = .31; p[2] = .67; sp = 0; for (double& x : s) x = 0; y = 0; lp = dc = dcx = 0; hold = 0; hc = 0; }
};

// ---------------------------------------------------------------- stab (short chord hit for accents)
struct Stab {
    bool on = false; int typ = 0, nn = 0, cc = 0, lay = 0; double start = 0, stop = 0, f[5] = {0}, ph[5][5] = {{0}}, det[3] = {1, 1, 1}, vel = 1;
    Param amp, cut; BQ lp;
};
static inline double blepS(double t, double dt) { if (t < dt) { t /= dt; return t + t - t * t - 1; } if (t > 1 - dt) { t = (t - 1) / dt; return t * t + t + t + 1; } return 0.0; }

// ---------------------------------------------------------------- pad / lead synthesizer (one engine, two instances)
// models: 0 super (7 detuned saws), 1 analog (2 saws + square an octave down), 2 pwm (two PWM pulses, Juno strings),
//         3 chip (pulse + square, stepped), 4 sync (hard-synced saw + saw), 5 bell (2-operator FM pluck, inharmonic shimmer)
struct SynVoice {
    bool on = false; double start = 0, stop = 0, ph[8] = {0}, sp = 0, s[4] = {0, 0, 0, 0}, y = 0, G = .1, hold = 0; int cc = 0, hc = 0;
    Param freq{220}, amp{0}, cut{1000}; double base = 1000, dr = 0, drOff = 0, drMul = 1;
};
struct Synth {
    int model = 0; bool lead = false; std::vector<SynVoice> v; double lfo = 0, vibPh = 0, sr = 48000;
    Smooth vol, rev, dly, chG, drive, reso, det, shape, mov, crush; BQ hp1, hp2; Delay ch[2]; double chPh = 0; Param duck{1};
    double rat[8] = {1, 1, 1, 1, 1, 1, 1, 1}, ratDet = -1, vibR = 1; int rc = 0;
    double cutBase = 2000, envAmt = .3, att = .01, dec = .3, sus = .8, rel = .3, glide = 0, srat = 2, far = 0, drift = 0; int lastStep = -1, stack = 0; bool poly = false; int rr = 0;
    void init(double rate, bool isLead) {
        sr = rate; lead = isLead; v.resize(isLead ? 6 : 8); for (auto& x : v) { x.freq.sr = x.amp.sr = x.cut.sr = sr; }
        for (Smooth* s : {&vol, &rev, &dly, &chG, &drive, &reso, &det, &shape, &mov, &crush}) s->init(0, sr);
        hp1.init(BQ::HP, 120, .541, 0, sr); hp2.init(BQ::HP, 120, 1.307, 0, sr); for (auto& d : ch) d.init((int)(sr * .05)); duck.sr = sr;
    }
};

// ---------------------------------------------------------------- mixer strip
struct Par { Shaper sh; BQ tone; Smooth wet, dry; int ty = SH_TANH; double v = 0; };
struct Clip { Shaper sh; Smooth post; };
struct Strip { Par par; Clip clip; BQ lo, mi, hi; Smooth vol, rev, dly, ny; double in = 0; };

struct Engine::Impl {
    double sr; long long n = 0; Rng rng;
    std::unique_ptr<State> st; const J* S = nullptr;
    // sequencer
    bool playing = false; long long step = 0; double nextT = 0, bEnd = 0, hp = 0; int curStep = 0;
    // voices
    std::vector<Voice> vs; int openHat = -1; std::vector<int> act;   // indices of sounding voices
    // strips and buses
    Strip str[4];
    struct { double in = 0, ny = 0; double crP = 0, crH = 0; Smooth crMix, mlpF; BQ mlp; Par par; Comp glue; Smooth mk; Comp nyC; Clip clip; Smooth vol; double bits = 12, down = 1; } DB;
    struct { Param sc{1}, subSc{1}; Comp comp; Smooth mk; Clip clip; Shaper chSat; Smooth chPost; BQ bump[2]; Delay wow[2]; double wowPh = 0; Smooth wowG; BQ lp1[2], lp2[2], space[2]; Smooth vol; BQ msHp1, msHp2; double tone = 3200; } BB;
    Layer L[3]; int sty = 0; double lastF[3] = {0, 0, 0};
    Synth PD, LD; double padEnd = 0; int padChord = -1;
    std::vector<Stab> stabs; struct { Param duck{1}; BQ hp1, hp2; Smooth vol, rev, dly, width; Shaper sh; double drv = 0, bits = 16, crush = 0, crP = 0, crH = 0; Delay haas; Delay ch[2]; double chPh = 0; Smooth chG; } SB;
    // fx
    struct { Delay pre; Delay ap[4]; int apL[4]; Delay line[8]; int len[8]; double lpS[8] = {0}, damp = .3, g[8], inLp = 0, inA = .5, preD = 0; BQ tone[2]; Delay haas[2]; double in = 0; int type = 0; double size = 2; } RV;
    struct { Delay d; Smooth time, fb; BQ tone; Shaper sh; double in = 0, out = 0; } DL;
    struct { BQ hp1[2], hp2[2], low[2]; Comp glue; Smooth mk; Clip clip; Shaper chSat; Smooth chPost; BQ bump[2]; Delay wow[2]; double wowPh = 0; Smooth wowG; Comp lim; Smooth out; BQ sideHp[2], gritBp[2], hissHp[2]; Smooth width, grit; double gEnv = 0; } MS;
    // ---------------- CRIM3S master: the whole mix split in three bands and dirtied in each its own way ----------------
    // low: mono, lightly saturated (the sub must stay solid); mid: driven hard, the distortion's level follows the
    // music so it stays alive; high: bit-crushed and down-sampled; then darkness (low-pass), gated reverb, pumping on
    // the kick, a hard clip and the limiter. Four macros (dirt, dark, space, pump) drive the detail settings.
    struct {
        bool on = false; Smooth dirt, dark, space, pump; BQ lo1[2], lo2[2], hi1[2], hi2[2], dk1[2], dk2[2], kLp;
        int mtype = 0; double mmix = .8, lsat = .3, hlvl = 1, bits = 9, rate = 3, ghold = .18, gfloor = .12, prel = .18;
        double mEnv[2] = {0, 0}, crP[2] = {0, 0}, crH[2] = {0, 0}, fEnv = 0, sEnv = 0, hold = 0, gate = 0, kEnv = 0, kPk = 1e-4;
        double lastDark = -1;
    } CM;
    int rootPc = 9; double sd = .125; Shaper k2sh; long revIdle = 1 << 30, dlIdle = 1 << 30;

    explicit Impl(double rate) : sr(rate) {
        PD.init(sr, false); LD.init(sr, true);
        stabs.resize(12); for (auto& s : stabs) { s.amp.sr = s.cut.sr = sr; } SB.duck.sr = sr; SB.hp1.init(BQ::HP, 220, .541, 0, sr); SB.hp2.init(BQ::HP, 220, 1.307, 0, sr);
        SB.vol.init(0, sr); SB.rev.init(0, sr); SB.dly.init(0, sr); SB.width.init(.5, sr); SB.haas.init((int)(sr * .02)); SB.sh.set(SH_TANH, 0); SB.ch[0].init((int)(sr * .04)); SB.ch[1].init((int)(sr * .04)); SB.chG.init(0, sr);
        k2sh.set(SH_CLIP, .8); act.reserve(80); vs.resize(72); for (auto& v : vs) v.setRate(sr);
        BB.sc.sr = BB.subSc.sr = sr;
        for (auto& s : str) { s.vol.init(1, sr); s.rev.init(0, sr); s.dly.init(0, sr); s.ny.init(0, sr); initPar(s.par); initClip(s.clip); }
        const double EQF[4][3] = {{60, 150, 4000}, {200, 1000, 6000}, {250, 3200, 9000}, {400, 3000, 10000}};
        for (int i = 0; i < 4; i++) { str[i].lo.init(BQ::LS, EQF[i][0], 1, 0, sr); str[i].mi.init(BQ::PK, EQF[i][1], 1, 0, sr); str[i].hi.init(BQ::HS, EQF[i][2], 1, 0, sr); }
        DB.crMix.init(0, sr); DB.mlp.init(BQ::LP, 20000, .6, 0, sr); initPar(DB.par); DB.glue.init(sr); DB.mk.init(1, sr); DB.nyC.init(sr); DB.nyC.set(-40, 0, 20, .001, .08); initClip(DB.clip); DB.vol.init(1, sr);
        BB.comp.init(sr); BB.comp.set(-24, 30, 12, .005, .12); BB.mk.init(1, sr); initClip(BB.clip); BB.chPost.init(1, sr); BB.wowG.init(0, sr); BB.vol.init(1, sr);
        for (int c = 0; c < 2; c++) { BB.bump[c].init(BQ::PK, 85, 1.1, 0, sr); BB.wow[c].init((int)(sr * .05)); BB.lp1[c].init(BQ::LP, 3200, .541, 0, sr); BB.lp2[c].init(BQ::LP, 3200, 1.307, 0, sr); BB.space[c].init(BQ::HS, 450, .7, 0, sr); }
        BB.msHp1.init(BQ::HP, 150, .541, 0, sr); BB.msHp2.init(BQ::HP, 150, 1.307, 0, sr);
        for (int i = 0; i < 3; i++) initLayer(L[i], 0);
        // reverb
        RV.pre.init((int)(sr * .05));
        const int AP[4] = {142, 107, 379, 277}; for (int i = 0; i < 4; i++) { RV.apL[i] = (int)(AP[i] * sr / 44100); RV.ap[i].init(RV.apL[i] + 2); }
        for (int i = 0; i < 8; i++) RV.line[i].init((int)(sr * .2));
        for (int c = 0; c < 2; c++) { RV.tone[c].init(BQ::LP, 6000, 1, 0, sr); RV.haas[c].init((int)(sr * .03)); }
        setReverb(0, 2);
        DL.d.init((int)(sr * 3.1)); DL.time.init(.25, sr); DL.fb.init(0, sr); DL.tone.init(BQ::LP, 3000, 1, 0, sr); DL.sh.set(SH_TANH, .25);
        for (int c = 0; c < 2; c++) { MS.hp1[c].init(BQ::HP, 30, .541, 0, sr); MS.hp2[c].init(BQ::HP, 30, 1.307, 0, sr); MS.low[c].init(BQ::LS, 80, 1, 0, sr); MS.bump[c].init(BQ::PK, 80, 1, 0, sr); MS.wow[c].init((int)(sr * .05)); }
        MS.glue.init(sr); MS.mk.init(1, sr); initClip(MS.clip); MS.chPost.init(1, sr); MS.wowG.init(0, sr); MS.lim.init(sr); MS.lim.set(-1, 0, 20, .001, .06); MS.out.init(1, sr);
        CM.dirt.init(.6, sr); CM.dark.init(.3, sr); CM.space.init(.5, sr); CM.pump.init(.4, sr); CM.kLp.init(BQ::LP, 150, .7, 0, sr);
        for (int c = 0; c < 2; c++) { CM.lo1[c].init(BQ::LP, 120, .7071, 0, sr); CM.lo2[c].init(BQ::LP, 120, .7071, 0, sr); CM.hi1[c].init(BQ::HP, 3000, .7071, 0, sr); CM.hi2[c].init(BQ::HP, 3000, .7071, 0, sr); CM.dk1[c].init(BQ::LP, 18000, .541, 0, sr); CM.dk2[c].init(BQ::LP, 18000, 1.307, 0, sr); }
        MS.sideHp[0].init(BQ::HP, 250, .541, 0, sr); MS.sideHp[1].init(BQ::HP, 250, 1.307, 0, sr); MS.gritBp[0].init(BQ::HP, 600, .7, 0, sr); MS.gritBp[1].init(BQ::LP, 4000, .7, 0, sr);
        MS.hissHp[0].init(BQ::HP, 3500, .7, 0, sr); MS.hissHp[1].init(BQ::HP, 3500, .7, 0, sr); MS.width.init(0, sr); MS.grit.init(0, sr);
    }
    void initPar(Par& p) { p.tone.init(BQ::LP, 9000, 1, 0, sr); p.wet.init(0, sr); p.dry.init(1, sr); p.sh.set(SH_LIN, 0); }
    void initClip(Clip& c) { c.sh.set(SH_CLIP, 0); c.post.init(2, sr); }
    void setPar(Par& p, double v, int ty) { p.v = v; p.ty = ty; p.sh.set(ty, v); p.wet.tgt = v * .9; p.dry.tgt = 1 - v * (ty == SH_PEDAL ? .8 : .55); p.tone.setIf(ty == SH_PEDAL ? 3600 - v * 1000 : ty == SH_FOLD ? 7000 : 9500 - v * 4500, 1, 0); }
    inline double runPar(Par& p, double x) { double w = p.wet.next(), d = p.dry.next(); return x * d + (w > 1e-5 ? p.tone.run(p.sh.run(x)) * w : 0); }
    // compressors work on blocks of 4 samples (the gain is followed per sample, but computed four times less often)
    int cdiv = 0;
    void setClip(Clip& c, double v) { c.sh.set(SH_CLIP, v); c.post.tgt = 2 / (1 + v * .9); }
    inline double runClip(Clip& c, double x) { return c.sh.run(x * .5) * c.post.next(); }
    void initLayer(Layer& l, int algo) {
        l.algo = algo; l.reset(); l.freq.sr = l.cut.sr = l.syn.sr = l.env.sr = sr;
        for (Smooth* s : {&l.drive, &l.reso, &l.uni, &l.shape, &l.crush, &l.mov, &l.vol, &l.chG}) s->init(0, sr);
        l.drive.init(.4, sr); l.reso.init(.2, sr); l.uni.init(12, sr); l.shape.init(.5, sr); l.mov.init(.3, sr);
        l.hp.init(BQ::HP, 30, .7, 0, sr); for (auto& d : l.chD) d.init((int)(sr * .05));
        l.chRate = .5 + l.rng.next() * .3; l.env.now(0); l.freq.now(55); l.cut.now(800); l.syn.now(1.5);
    }
    void setReverb(int type, double size) {
        RV.type = type; RV.size = std::min(3.0, std::max(.3, size));
        const int base[8] = {1557, 1617, 1491, 1422, 1277, 1356, 1188, 1116};
        double scale = .55 + RV.size * .28;
        double rt = type == 0 ? RV.size * .55 : RV.size;
        for (int i = 0; i < 8; i++) { RV.len[i] = std::min((int)(sr * .19), (int)(base[i] * scale * sr / 44100)); RV.g[i] = std::pow(10, -3.0 * RV.len[i] / (sr * rt)); }
        double a = type == 1 ? .85 : type == 2 ? .55 : type == 3 ? .45 : .3;   // the web IR's noise colour
        RV.inA = a; RV.damp = type == 1 ? .15 : type == 2 ? .35 : type == 3 ? .4 : .55;
        RV.preD = (type == 2 ? .022 : type == 3 ? .04 : 0) * sr;
    }

    // ---------------- state → engine (the web apply()) ----------------
    static int dtype(const J& v) { return shapeOf(v.s("tube")); }
    void applyAll() {
        const J& s0 = *S;
        const char* ids[4] = {"k", "s", "c", "h"};
        for (int i = 0; i < 4; i++) {
            const J& P = s0[ids[i]]; Strip& s = str[i];
            setPar(s.par, P["drive"].n(0), dtype(P["dtype"])); setClip(s.clip, P["clip"].n(0));
            s.lo.setIf(s.lo.f, 1, P["low"].n(0)); s.mi.setIf(s.mi.f, 1, P["mid"].n(0)); s.hi.setIf(s.hi.f, 1, P["high"].n(0));
            s.ny.tgt = P["ny"].n(0); s.rev.tgt = P["rev"].n(0); s.dly.tgt = P["dly"].n(0); s.vol.tgt = P["vol"].n(1);
        }
        { const J& P = s0["db"]; DB.mlp.setIf(orD(P["mlp"].n(0), 20000), .6, 0); DB.bits = P["bits"].n(12); DB.down = P["down"].n(1); DB.crMix.tgt = P["crush"].n(0);
          setPar(DB.par, P["sat"].n(0), shapeOf(P["stype"].s("tanh"))); double gl = P["glue"].n(0); DB.glue.set(-2 - gl * 24, 30, 2 + gl * 4, .01, .15); DB.mk.tgt = 1 + gl * .35;
          setClip(DB.clip, P["clip"].n(0)); DB.vol.tgt = P["vol"].n(1); }
        { const J& P = s0["b"]; std::string ch = P["char"].s("clean"); bool al = ch == "alesis"; double cp = P["comp"].n(0), a = P["charamt"].isNull() ? .5 : P["charamt"].n(.5);
          BB.comp.set(al ? -18 - cp * 12 : -4 - cp * 20, 30, al ? 12 : 3 + cp * 5, al ? .001 : .005, al ? .05 : .12); BB.mk.tgt = al ? 1.5 + cp * .5 : 1 + cp * .35;
          if (ch == "clean") BB.chSat.set(SH_LIN, 0); else BB.chSat.set(ch == "tape" ? SH_TUBE : SH_TANH, ch == "tape" ? .25 + a * .35 : .2 + a * .3);
          BB.chPost.tgt = ch == "clean" ? 1 : 1 / (1 + a * .35); for (auto& b : BB.bump) b.setIf(85, 1.1, ch == "tape" ? 1 + a * 2.5 : 0); BB.wowG.tgt = ch == "tape" ? a * .00035 : 0;
          setClip(BB.clip, P["clip"].n(0)); double sp = P["space"].isNull() ? .5 : P["space"].n(.5); for (auto& b : BB.space) b.setIf(450, .7, -sp * 15);
          double tone = P["tone"].n(3200); for (int c = 0; c < 2; c++) { BB.lp1[c].setIf(tone, .541, 0); BB.lp2[c].setIf(tone, 1.307, 0); } BB.vol.tgt = P["vol"].n(1); }
        { const J& F = s0["fx"]; std::string rt = F["rtype"].s("dark"); int ty = rt == "plate" ? 1 : rt == "hall" ? 2 : rt == "space" ? 3 : 0; double sz = F["rsize"].n(2);
          if (ty != RV.type || std::fabs(sz - RV.size) > .01) setReverb(ty, sz); for (auto& t : RV.tone) t.setIf(F["rtone"].n(6000), 1, 0);
          DL.time.tgt = F["dtime"].n(2) * sd; DL.fb.tgt = F["dfb"].n(0); DL.tone.setIf(F["dtone"].n(3000), 1, 0); }
        { const J& M = s0["m"]; for (auto& b : MS.low) b.setIf(80, 1, M["low"].n(0) * 6); double gl = M["glue"].n(0); MS.glue.set(-3 - gl * 18, 30, 1.5 + gl * 2.5, .01, .2); MS.mk.tgt = 1 + gl * .15;
          setClip(MS.clip, M["clip"].n(0)); std::string c = M["char"].s("clean"); double a = M["charamt"].isNull() ? .3 : M["charamt"].n(.3);
          if (c == "tape") MS.chSat.set(SH_TUBE, .2 + a * .4); else if (c == "clip") MS.chSat.set(SH_CLIP, a); else MS.chSat.set(SH_LIN, 0);
          MS.chPost.tgt = c == "clean" ? 1 : c == "clip" ? 1 / (1 + a * .4) : 1 / (1 + a * .3); for (auto& b : MS.bump) b.setIf(80, 1, c == "tape" ? 1 + a * 2 : 0); MS.wowG.tgt = c == "tape" ? a * .0004 : 0;
          MS.lim.set(M["ceil"].n(-.3) - 1, 0, 20, .001, .06); MS.out.tgt = M["vol"].n(1); MS.width.tgt = M["width"].n(0); MS.grit.tgt = M["grit"].n(0);
          CM.on = M["eng"].s("std") == "crim"; const J& C = s0["cm"];
          CM.dirt.tgt = C["dirt"].n(.6); CM.dark.tgt = C["dark"].n(.3); CM.space.tgt = C["space"].n(.5); CM.pump.tgt = C["pump"].n(.4);
          std::string mt = C["mtype"].s("fuzz"); CM.mtype = mt == "tube" ? 1 : mt == "fold" ? 2 : 0; CM.mmix = C["mmix"].n(.8); CM.lsat = C["lsat"].n(.3);
          CM.hlvl = flin(C["hlvl"].n(0)); CM.bits = C["bits"].n(9); CM.rate = std::max(1.0, C["rate"].n(3)); CM.ghold = C["ghold"].n(.18); CM.gfloor = C["gfloor"].n(.12); CM.prel = C["prel"].n(.18);
          double xl = C["xlo"].n(120), xh = C["xhi"].n(3000);
          for (int c = 0; c < 2; c++) { CM.lo1[c].setIf(xl, .7071, 0); CM.lo2[c].setIf(xl, .7071, 0); CM.hi1[c].setIf(xh, .7071, 0); CM.hi2[c].setIf(xh, .7071, 0); } }
        applyLayers();
        { const J& T = s0["st"]; SB.vol.tgt = T["on"].isNull() || T["on"].n(1) ? T["vol"].n(.6) : 0; SB.rev.tgt = T["rev"].n(.3); SB.dly.tgt = T["dly"].n(0); SB.width.tgt = T["width"].n(.5);
          SB.chG.tgt = T["ch"].n(0); SB.drv = T["drive"].n(.2); SB.sh.set(SH_TANH, SB.drv); SB.crush = T["crush"].n(0); SB.bits = 16 - SB.crush * 11; }
        applySyn(PD, s0["pd"]); applySyn(LD, s0["ld"]);
    }
    void applyLayers() {
        const J& s0 = *S; int ns = (int)s0["la"]["sty"].n(1); if (ns < 1 || ns > 3) ns = 1;
        static const int ALG[4][3] = {{0, 2, 1}, {0, 2, 1}, {0, 3, 4}, {0, 5, 6}};
        if (ns != sty) { sty = ns; for (int i = 0; i < 3; i++) initLayer(L[i], ALG[sty][i]); }
        const char* ids[3] = {"ls", "la", "lb"};
        static const double LG[7] = {1, 2.2, 2.2, 2, 1.6, 1.8, 2};
        for (int i = 0; i < 3; i++) {
            const J& P = s0[ids[i]]; Layer& l = L[i];
            auto setS = [&](Smooth& sm, const char* k) { const J& v = P[k]; if (!v.isNull()) sm.tgt = v.n(sm.tgt); };
            setS(l.drive, "drive"); setS(l.reso, "reso"); setS(l.uni, "uni"); setS(l.shape, "shape"); setS(l.crush, "crush"); setS(l.mov, "mov");
            l.vol.tgt = P["on"].n(1) ? P["vol"].n(.8) * LG[l.algo] : 0;
            l.hp.setIf(orD(P["hp"].n(0), 30), .7, 0); l.chG.tgt = i ? P["ch"].n(0) * .7 : 0;
        }
    }

    // ---------------- voices ----------------
    Voice* alloc() {
        double t = n / sr; Voice* best = nullptr;
        for (auto& v : vs) { if (v.kind == Voice::NONE || t > v.stop) { bool was = v.kind != Voice::NONE; v.reset(); if (!was) act.push_back((int)(&v - vs.data())); return &v; } if (!best || v.stop < best->stop) best = &v; }
        best->reset(); return best;
    }
    double now() const { return n / sr; }
    void ping(double t, double f, double tau, double amp, int dest, double drop) {
        // Web Audio plays the one-sample impulse at a fractional start time as a single sample scaled by that fraction
        // (Chromium's sub-sample start), so every 808 hit lands a little quieter and varies. Kept for the same sound.
        double pos = t * sr, fl = std::floor(pos), fr = pos - fl; double st0 = fr > 0 ? (fl + 1) / sr : t;
        Voice* v = alloc(); v->kind = Voice::PING; v->dest = dest; v->start = st0; v->stop = t + std::min(4.0, tau * 7 + .05);
        v->amp = amp * tau / 2 * sr * (fr > 0 ? fr : 1); v->f0 = f; v->pingQ = PI * f * tau; v->f1.init(BQ::BP, f, v->pingQ, 0, sr); v->freq.now(f);
        if (drop) { v->freqAuto = true; v->freq.set(f * (1 + drop), t, now()); v->freq.exp(f * (1 - drop * .5), t + tau * 3, now()); }
    }
    void kick(double t, double vel) {
        const J& K = (*S)["k"]; double tune = K["tune"].n(55); int sn = (int)K["snap"].n(2); if (sn == 2) tune = rootTune(tune); else if (sn) tune = snapTune(tune); double f = tune * hzc(hp), v = vel * .6;
        if (K["model"].s("sine") == "808") {
            ping(t, f, K["sdec"].n(.6) / 3, v * K["sub"].n(1), 0, .04);
            double acc = K["acc"].n(0); if (acc > 0) { Voice* b = alloc(); b->kind = Voice::BURST; b->start = t; b->stop = t + 1 / (2 * f); b->f0 = 2 * f; b->amp = v * acc; }
        } else {
            Voice* o = alloc(); o->kind = Voice::SINE; o->start = t; double sdec = K["sdec"].n(.6), pm = K["pmul"].n(3), pt = K["ptime"].n(.04);
            o->stop = t + sdec * 1.6 + .1; o->freq.set(f * pm, t, now()); o->freq.exp(f, t + pt, now());
            o->gain.set(0, t, now()); o->gain.lin(v * K["sub"].n(1), t + .002, now()); o->gain.target(0, t + .01, sdec / 4, now());
        }
        double body = K["body"].n(0); if (body > 0) { Voice* o = alloc(); o->kind = Voice::TRI; o->start = t; double pf = K["pf"].n(150), bd = K["bdec"].n(.06);
            o->stop = t + bd * 2.5 + .05; o->freq.set(pf * 2.5, t, now()); o->freq.exp(pf, t + .02, now()); o->gain.set(v * body * .8, t, now()); o->gain.target(0, t + .003, bd / 3, now()); }
        double click = K["click"].n(0); if (click > 0) { Voice* o = alloc(); o->kind = Voice::NOISE; o->start = t; o->stop = t + .04; o->f1.init(BQ::BP, K["cf"].n(4000), .8, 0, sr);
            o->gain.set(v * click * 1.3, t, now()); o->gain.target(0, t + .001, .004, now()); }
        double k2 = K["k2"].n(0); if (k2 > 0 && (curStep == 0 || curStep == 8)) { Voice* o = alloc(); o->kind = Voice::TRI; o->start = t; o->stop = t + .25; double kf = K["k2f"].n(120);
            o->freq.set(kf * 2.4, t, now()); o->freq.exp(kf, t + .025, now()); o->useHp = true; o->hp.init(BQ::HP, 260, .7, 0, sr); o->useSh = true;
            o->gain.set(v * k2, t, now()); o->gain.target(0, t + .004, .03, now()); }
        duck(t);
    }
    // the 808 tail rings for a long time under the bass, so it plays the current chord's root (the same note as the bass),
    // the nearest one to the set tuning; a kick a tone away from the bass beats against it
    double rootTune(double f) { double best = f, bd = 1e9; for (int m = 21; m < 50; m++) { if (m % 12 != rootPc) continue; double fr = mtof(m), d = std::fabs(std::log(fr / f)); if (d < bd) { bd = d; best = fr; } } return best; }
    double snapTune(double f) {
        int key = (int)(*S)["key"].n(9); const int sc[7] = {0, 2, 3, 5, 7, 8, 10}; double best = f, bd = 1e9;
        for (int m = 24; m < 48; m++) { bool in = false; for (int x : sc) if ((key + x) % 12 == m % 12) in = true; if (!in) continue; double fr = mtof(m), d = std::fabs(std::log(fr / f)); if (d < bd) { bd = d; best = fr; } }
        return best;
    }
    void clapCore(double t, double v, int dest) {
        const J& C = (*S)["c"]; double sp = C["spread"].n(.01), dec = C["dec"].n(.2);
        Voice* o = alloc(); o->kind = Voice::NOISE; o->dest = dest; o->start = t; o->stop = t + sp * 3 + dec * 2 + .05; o->f1.init(BQ::BP, C["tone"].n(1200), 1.2, 0, sr);
        for (double off : {0.0, sp, sp * 2}) { o->gain.set(v, t + off, now()); o->gain.target(0, t + off + .001, .003, now()); }
        o->gain.set(v, t + sp * 3, now()); o->gain.target(0, t + sp * 3 + .001, dec / 3, now());
    }
    void snare(double t, double vel) {
        const J& P = (*S)["s"]; double v = vel * .75, tu = P["tune"].n(180) * hzc(hp), bd = P["bdec"].n(.12);
        if (P["model"].s("synth") == "808") { ping(t, tu, bd / 3, v * .55, 1, .02); ping(t, tu * 2, bd / 5, v * .35, 1, .02); }
        else { Voice* o = alloc(); o->kind = Voice::TRI; o->dest = 1; o->start = t; o->stop = t + bd * 2.5 + .05; o->freq.set(tu * 1.2, t, now()); o->freq.exp(tu, t + .03, now());
            o->gain.set(v * .7, t, now()); o->gain.target(0, t + .004, bd / 3, now()); }
        double nz = P["noise"].n(0); if (nz > 0) { Voice* o = alloc(); o->kind = Voice::NOISE; o->dest = 1; o->start = t; double nd = P["ndec"].n(.15); o->stop = t + nd * 2.5 + .05;
            o->f1.init(BQ::BP, P["nf"].n(3000), .6, 0, sr); o->gain.set(v * nz * .8, t, now()); o->gain.target(0, t + .004, nd / 3, now()); }
        double cl = P["clap"].n(0); if (cl > 0) clapCore(t, v * cl * .8, 1);
    }
    void clap(double t, double v) { clapCore(t, v * .9, 2); }
    void hat(double t, double v, bool open) {
        const J& H = (*S)["h"]; double dec = open ? H["odec"].n(.3) : H["cdec"].n(.04), metal = H["metal"].n(.5), tone = H["tone"].n(1);
        Voice* o = alloc(); o->kind = Voice::HAT; o->dest = 3; o->start = t; o->stop = t + dec * 3 + .05; o->useHp = true; o->hp.init(BQ::HP, H["hp"].n(7000), .7, 0, sr);
        o->metal = metal; const double HF[6] = {205.3, 304.4, 369.6, 522.7, 540, 800}; for (int i = 0; i < 6; i++) { o->mf[i] = HF[i] * tone * hzc(hp); o->mph[i] = rng.next(); }
        o->gain.set(v, t, now()); o->gain.target(0, t + .001, dec / 3, now());
        int idx = (int)(o - vs.data());
        if (open) { o->chokeable = true; openHat = idx; }
        else if (openHat >= 0) { Voice& ov = vs[openHat]; if (ov.kind == Voice::HAT && ov.chokeable) { ov.gain.cancel(t); ov.gain.target(0, t, .006, now()); } openHat = -1; }
    }
    void duck(double t) {
        const J& s0 = *S; if (s0["mute"]["k"].n(0)) return;
        double a = s0["b"]["sc"].n(0), r = s0["b"]["screl"].n(.15) / 3, z = s0["b"]["scsub"].isNull() ? .3 : s0["b"]["scsub"].n(.3), nw = now();
        if (a > 0) { BB.sc.cancel(t); BB.sc.set(1, t, nw); BB.sc.lin(1 - a * .95, t + .006, nw); BB.sc.target(1, t + .01, r, nw); }
        for (Synth* y : {&PD, &LD}) { double a = s0[y == &PD ? "pd" : "ld"]["sc"].n(0); if (a > 0) { y->duck.cancel(t); y->duck.set(1, t, nw); y->duck.lin(1 - a * .9, t + .006, nw); y->duck.target(1, t + .01, .12, nw); } }
        { double st = s0["st"]["sc"].n(0); if (st > 0) { SB.duck.cancel(t); SB.duck.set(1, t, nw); SB.duck.lin(1 - st * .9, t + .006, nw); SB.duck.target(1, t + .01, .07, nw); } }
        if (z > 0) { BB.subSc.cancel(t); BB.subSc.set(1, t, nw); BB.subSc.lin(1 - z * .9, t + .006, nw); BB.subSc.target(1, t + .01, r * 1.15, nw); }
    }

    // ---------------- pad and lead ----------------
    static int modelOf(const std::string& m) { return m == "analog" ? 1 : m == "pwm" ? 2 : m == "chip" ? 3 : m == "sync" ? 4 : m == "bell" ? 5 : 0; }
    void applySyn(Synth& y, const J& P) {
        y.model = modelOf(P["model"].s("super")); y.vol.tgt = (P["on"].isNull() || P["on"].n(1)) ? P["vol"].n(.5) : 0;
        y.rev.tgt = P["rev"].n(.3); y.dly.tgt = P["dly"].n(0); y.chG.tgt = P["ch"].n(.4); y.drive.tgt = P["drive"].n(.2); y.reso.tgt = P["res"].n(.2);
        y.det.tgt = P["det"].n(12); y.shape.tgt = P["shape"].n(.5); y.mov.tgt = P["mov"].n(.2); y.crush.tgt = P["crush"].n(0);
        y.cutBase = P["cut"].n(2000); y.envAmt = P["env"].n(.3); y.att = std::max(.001, P["att"].n(.01)); y.dec = std::max(.01, P["dec"].n(.3)); y.sus = P["sus"].isNull() ? .8 : P["sus"].n(.8);
        y.rel = std::max(.01, P["rel"].n(.3)); y.glide = P["glide"].n(0); y.srat = P["srat"].n(2); y.far = P["far"].n(0); y.drift = P["drift"].n(0); y.stack = (int)P["stack"].n(0); y.poly = y.model == 5 || P["poly"].n(0) != 0;
        double hp = P["hp"].n(120); if (!y.lead) hp = std::max(hp, 220.0); y.hp1.setIf(hp, .541, 0); y.hp2.setIf(hp, 1.307, 0);
    }
    void synNote(Synth& y, SynVoice& v, double t, double f, double len, double vel, bool legato) {
        double nw = now(); bool was = v.on && t < v.stop;
        if (legato && y.glide > .001 && v.on && t < v.stop) { v.freq.cancel(t); v.freq.set(v.freq.val, t, nw); v.freq.exp(f, t + y.glide, nw); }
        else { v.freq.cancel(t); v.freq.set(f, t, nw); }
        double base = std::min(14000.0, y.cutBase * std::pow(f / 261.6, .5)), pk = std::min(16000.0, base * (1 + y.envAmt * 6)); v.base = base;
        if (legato && v.on && t < v.stop) { v.amp.cancel(t); v.amp.target(vel * y.sus, t, .01, nw); }   // tied note: keep sounding, no new attack
        else {
            v.cut.cancel(t); v.cut.set(pk, t, nw); v.cut.target(base, t + y.att, y.dec / 3, nw);
            v.amp.cancel(t); v.amp.target(0, t, .002, nw); v.amp.lin(vel, t + y.att, nw); v.amp.target(vel * y.sus, t + y.att, y.dec / 3, nw);
            if (!v.on) for (double& p : v.ph) p = rng.next();
        }
        if (!(legato && v.on && t < v.stop)) v.drOff = (rng.next() * 2 - 1) * y.drift * 14;   // each new note lands a little off pitch
        v.amp.target(0, t + len, y.rel / 3, nw); v.stop = t + len + y.rel * 4 + .05; v.on = true; if (!was) v.start = t;
    }
    // the pad: whole chord, held until the chord changes (or retriggered every bar / on off-beat eighths)
    void padStep(int s, long long bar, double t, int ci, int pc, int q, int bpc) {
        const J& P = (*S)["pd"]; if (!(P["on"].isNull() || P["on"].n(1)) || (*S)["mute"]["pd"].n(0)) return;
        std::string ry = P["ry"].s("held"); bool trig = false; double len = 0;
        if (ry == "off8") { if (s % 4 == 2) { trig = true; len = sd * 1.6; } }
        else if (ry == "bar") { if (s == 0) { trig = true; len = sd * 16 - .02; } }
        else if (s == 0 && (bar % bpc == 0 || ci != padChord)) { trig = true; len = sd * 16 * bpc - .02; }
        if (!trig) return; padChord = ci;
        std::string vo = P["voic"].s("triad"); int third = q == 1 ? 4 : 3, base = 57 + ((pc - 9) % 12 + 12) % 12 + 12 * (int)P["oct"].n(0); int iv[5], nn;
        if (vo == "open") { iv[0] = -12; iv[1] = 7; iv[2] = third + 12; iv[3] = 12; nn = 4; } else if (vo == "7") { iv[0] = 0; iv[1] = third; iv[2] = 7; iv[3] = q == 1 ? 11 : 10; nn = 4; }
        else { iv[0] = 0; iv[1] = third; iv[2] = 7; iv[3] = 12; nn = 4; }
        // release the previous chord, start the new one on free voices
        for (auto& v : PD.v) if (v.on && v.stop > t + PD.rel * 4) { v.amp.cancel(t); v.amp.target(0, t, PD.rel / 3, now()); v.stop = t + PD.rel * 4 + .05; }
        for (int i = 0; i < nn; i++) { SynVoice* best = &PD.v[0]; for (auto& v : PD.v) { if (!v.on || t >= v.stop) { best = &v; break; } if (v.stop < best->stop) best = &v; }
            best->on = false; synNote(PD, *best, t, mtof(base + iv[i]), len, .8, false); }
    }
    // the lead: a melody of chord/scale degrees from its grid ('~' holds the previous note)
    static int degree(char c, int q) { switch (c) { case '1': return 0; case '2': return 2; case '3': return q == 1 ? 4 : 3; case '4': return 5; case '5': return 7; case '6': return q == 1 ? 9 : 8; case '7': return q == 1 ? 11 : 10; case '8': return 12; } return -99; }
    void leadStep(int s, long long bar, double t, int pc, int q) {
        const J& s0 = *S; const J& P = s0["ld"]; if (!(P["on"].isNull() || P["on"].n(1)) || s0["mute"]["ld"].n(0)) return;
        // "half": the 16 steps of the melody spread over two bars, one step every eighth note
        bool half = P["half"].n(0) != 0; int idx = s; double stepLen = sd;
        if (half) { if (s % 2) return; idx = (int)(((bar % 2) * 16 + s) / 2); stepLen = sd * 2; }
        const J& lp = s0["lp"]; std::string c = lp[idx].s(); if (c.empty() || c == "." || c == "~") return;
        int dgr = degree(c[0], q); if (dgr == -99) return;
        int d = 1; while (d < 16 && lp[(idx + d) % 16].s() == "~") d++;
        double len = d * stepLen * (d > 1 ? 1 : P["gate"].isNull() ? .8 : P["gate"].n(.8));
        int base = 69 + ((pc - 9) % 12 + 12) % 12 + 12 * (int)P["oct"].n(0);
        if (LD.poly) {   // plucks and bells: each note on its own voice, so the tails ring under the next notes
            SynVoice* best = &LD.v[0]; for (auto& v : LD.v) { if (!v.on || t >= v.stop) { best = &v; break; } if (v.start < best->start) best = &v; }
            best->on = false; synNote(LD, *best, t, mtof(base + dgr), len, 1, false); return;
        }
        // mono lead, optionally stacked: an octave below, or an octave below plus a fifth, each on its own (detuned) voice
        static const int ST[3] = {0, -12, 7}; int nst = 1 + std::min(2, std::max(0, LD.stack));
        for (int k = 0; k < nst; k++) { SynVoice& v = LD.v[k]; bool legato = LD.glide > .001 && v.on && t < v.stop - LD.rel * 3.5;
            synNote(LD, v, t, mtof(base + dgr + ST[k]) * (k ? hzc(k == 1 ? 4 : -5) : 1), len, k ? .7 : 1, legato); }
    }
    inline void synSample(Synth& y, double t, double& oL, double& oR) {
        double drive = y.drive.next(), reso = y.reso.next(), det = y.det.next(), shape = y.shape.next(), mov = y.mov.next(), crush = y.crush.next(), vol = y.vol.next(), rv = y.rev.next(), dv = y.dly.next(), chg = y.chG.next();
        double k = reso * 3.9, pre = 1 + drive * 5, comp = (1 + k * .45) / std::sqrt(pre);
        y.lfo += .21 / sr; if (y.lfo >= 1) y.lfo -= 1; y.vibPh += 5.6 / sr; if (y.vibPh >= 1) y.vibPh -= 1;
        static const double SUP[7] = {0, -1, 1, -.62, .62, -.3, .3};
        if ((y.rc++ & 31) == 0) { y.vibR = y.lead ? hzc(fsin(y.vibPh) * mov * 40) : 1;
            if (std::fabs(det - y.ratDet) > .01) { y.ratDet = det; for (int i = 0; i < 7; i++) y.rat[i] = hzc(SUP[i] * det); y.rat[7] = hzc(-det * .3); } }
        double vib = y.vibR, fmov = y.lead ? 1 : 1 + mov * .5 * fsin(y.lfo);
        double mix = 0; bool any = false;
        for (auto& v : y.v) {
            if (!v.on) continue; if (t > v.stop) { v.on = false; continue; } if (t < v.start) continue; any = true;
            if (y.drift > .001 && (v.cc & 63) == 0) { v.dr = v.dr * .995 + rng.bi() * .06; if (v.dr > 1) v.dr = 1; if (v.dr < -1) v.dr = -1; v.drMul = hzc(v.dr * y.drift * 28 + v.drOff); }
            else if (y.drift <= .001) v.drMul = 1;
            double f = v.freq.at(t) * vib * v.drMul, a = v.amp.at(t), fc = v.cut.at(t) * fmov, x = 0;
            if (a < 2e-5 && t > v.start + y.att + .1 && v.amp.ev.empty()) { v.on = false; continue; }   // fully faded: free the voice early
            switch (y.model) {
            case 0: for (int i = 0; i < 7; i++) { double dt = f * y.rat[i] / sr, p = v.ph[i] + dt; if (p >= 1) p -= 1; v.ph[i] = p; x += (2 * p - 1 - blepS(p, dt)) * (i ? .55 : 1); } x *= .28; break;
            case 1: for (int i = 0; i < 2; i++) { double dt = f * (i ? y.rat[2] : y.rat[7]) / sr, p = v.ph[i] + dt; if (p >= 1) p -= 1; v.ph[i] = p; x += (2 * p - 1 - blepS(p, dt)) * .5; }
                    { double dt = f * .5 / sr, p = v.ph[2] + dt; if (p >= 1) p -= 1; v.ph[2] = p; double q2 = p - .5; if (q2 < 0) q2 += 1; x += ((p < .5 ? 1 : -1) + blepS(p, dt) - blepS(q2, dt)) * shape * .45; } x *= .6; break;
            case 2: { v.ph[6] += (.6 + mov * 3) / sr; if (v.ph[6] >= 1) v.ph[6] -= 1;
                    for (int i = 0; i < 2; i++) { double w = .5 + (.2 + shape * .25) * fsin(v.ph[6] + i * .37), dt = f * y.rat[i ? 2 : 1] / sr, p = v.ph[i] + dt; if (p >= 1) p -= 1; v.ph[i] = p; double q2 = p - w; if (q2 < 0) q2 += 1; x += ((p < w ? 1 : -1) + blepS(p, dt) - blepS(q2, dt)) * .45; } break; }
            case 3: { const double w[2] = {.25, .5}; for (int i = 0; i < 2; i++) { double dt = f * (i ? 2 * y.rat[2] : 1) / sr, p = v.ph[i] + dt; if (p >= 1) p -= 1; v.ph[i] = p; double q2 = p - w[i]; if (q2 < 0) q2 += 1; x += ((p < w[i] ? 1 : -1) + blepS(p, dt) - blepS(q2, dt)) * (i ? .25 : .55); }
                    int ds = 1 + (int)(crush * 6); if (++v.hc >= ds) { v.hc = 0; double qq = std::exp2(12 - crush * 8); v.hold = std::round(x * qq) / qq; } x = v.hold; break; }
            case 5: { // FM bell: the modulator's depth falls fast (bright strike, then a clean ringing tone); a quiet inharmonic partial adds the metal
                double age = t - v.start, idx = (.6 + shape * 5) * std::exp(-age / (.03 + y.dec * .25)) + .25 + shape * .3;
                double dtm = f * y.srat / sr, pm = v.ph[1] + dtm; if (pm >= 1) pm -= 1; v.ph[1] = pm;
                double dt = f / sr, p = v.ph[0] + dt; if (p >= 1) p -= 1; v.ph[0] = p; double pp = p + idx * fsin(pm) * .159; pp -= std::floor(pp);
                double dts = f * 5.42 / sr, ps = v.ph[2] + dts; if (ps >= 1) ps -= 1; v.ph[2] = ps;
                x = fsin(pp) * .8 + fsin(ps) * .22 * std::exp(-age * 7); break; }
            default: { double r2 = y.srat * (1 + shape * (1 - std::min(1.0, (t - v.start) * 3))), dt = f / sr, p = v.ph[0] + dt; bool wr = p >= 1; if (wr) p -= 1; v.ph[0] = p;
                    double ps = v.sp + dt * r2; if (wr) ps = p * r2; ps -= std::floor(ps); v.sp = ps; x = (2 * ps - 1) * .55;
                    double dt2 = f * y.rat[2] / sr, p2 = v.ph[1] + dt2; if (p2 >= 1) p2 -= 1; v.ph[1] = p2; x += (2 * p2 - 1 - blepS(p2, dt2)) * .35; }
            }
            if ((v.cc++ & 7) == 0) { double g = std::tan(PI * std::min(fc, sr * .42) / sr); v.G = g / (1 + g); }
            double u = ftanh(x * pre - k * v.y); for (int j = 0; j < 4; j++) { double vv = (u - v.s[j]) * v.G, yy = vv + v.s[j]; v.s[j] = yy + vv; u = yy; } v.y = u;
            mix += u * comp * a;
        }
        if (!any && std::fabs(mix) < 1e-12) { y.ch[0].push(0); y.ch[1].push(0); oL = oR = 0; return; }
        double x = y.hp2.run(y.hp1.run(mix)) * y.duck.at(t) * vol;
        y.chPh += .45 / sr; if (y.chPh >= 1) y.chPh -= 1; double sn = fsin(y.chPh);
        y.ch[0].push(x); y.ch[1].push(x); double c0 = y.ch[0].read((.011 + .005 * sn) * sr), c1 = y.ch[1].read((.019 - .006 * sn) * sr);
        // chorus: the two delayed copies go to opposite sides and the dry part shrinks as it rises, so a high setting is really wide
        double dryG = 1 - y.far * .8, dg = 1 - chg * .55; oL = (x * dg + c0 * chg * 1.1) * dryG; oR = (x * dg + c1 * chg * 1.1) * dryG; synRev += x * (rv + y.far * 1.2); synDly += x * dv;
    }
    double synRev = 0, synDly = 0;

    // ---------------- stabs ----------------
    void stab(double t, double vel, int pc, int q) {
        const J& T = (*S)["st"]; std::string ty = T["typ"].s("rave"), vo = T["voic"].s("triad");
        Stab* best = &stabs[0]; for (auto& s : stabs) { if (!s.on || t > s.stop) { best = &s; break; } if (s.stop < best->stop) best = &s; }
        Stab& s = *best; s.on = true; s.typ = ty == "witch" ? 0 : ty == "chip" ? 1 : 2; s.start = t; s.vel = vel;
        int third = q == 1 ? 4 : 3, base = 57 + ((pc - 9) % 12 + 12) % 12 + 12 * (int)T["oct"].n(0);
        int iv[5]; int nn = 0;
        if (vo == "power") { iv[0] = 0; iv[1] = 7; iv[2] = 12; nn = 3; } else if (vo == "7") { iv[0] = 0; iv[1] = third; iv[2] = 7; iv[3] = q == 1 ? 11 : 10; nn = 4; }
        else if (vo == "oct") { iv[0] = 0; iv[1] = 12; nn = 2; } else { iv[0] = 0; iv[1] = third; iv[2] = 7; iv[3] = 12; nn = 4; }
        s.nn = nn; s.lay = (int)T["lay"].n(0); for (int i = 0; i < nn; i++) { s.f[i] = mtof(base + iv[i]); for (int k = 0; k < 5; k++) s.ph[i][k] = rng.next(); }
        double d = T["det"].n(12), off = (rng.next() * 2 - 1) * T["drift"].n(0) * 20; s.det[0] = hzc(-d + off); s.det[1] = hzc(off); s.det[2] = hzc(d + off);
        double dec = std::max(.03, T["dec"].n(.3)), cut = T["cut"].n(2500), env = T["env"].n(.5), nw = now();
        s.amp.now(0); s.amp.set(0, t, nw); s.amp.lin(vel, t + .003, nw); s.amp.target(0, t + .005, dec / 3, nw); s.stop = t + dec * 3 + .05;
        s.cut.now(cut); s.cut.set(std::min(16000.0, cut * (1 + env * 8)), t, nw); s.cut.target(cut, t + .003, dec * .5 / 3, nw);
        s.lp.init(BQ::LP, cut, T["res"].n(3), 0, sr); s.cc = 0;
    }
    inline double stabSample(Stab& s, double t) {
        if (t < s.start) return 0;
        double a = s.amp.at(t), c = s.cut.at(t); if ((s.cc++ & 15) == 0) s.lp.set(std::min(c, sr * .45), s.lp.q, 0);
        double x = 0;
        for (int i = 0; i < s.nn; i++) {
            double f = s.f[i], v = 0;
            if (s.typ == 1) {   // chip: pulse 25 %, square detuned, square an octave up
                const double w[3] = {.25, .5, .5}, m[3] = {1, 1, 2}, g[3] = {.5, .35, .2};
                for (int k = 0; k < 3; k++) { double ff = f * m[k] * (k == 1 ? s.det[2] : 1), dt = ff / sr, p = s.ph[i][k] + dt; if (p >= 1) p -= 1; s.ph[i][k] = p; double q2 = p - w[k]; if (q2 < 0) q2 += 1; v += ((p < w[k] ? 1 : -1) + blepS(p, dt) - blepS(q2, dt)) * g[k]; }
            } else {            // witch / rave: three detuned saws
                for (int k = 0; k < 3; k++) { double ff = f * s.det[k], dt = ff / sr, p = s.ph[i][k] + dt; if (p >= 1) p -= 1; s.ph[i][k] = p; v += (2 * p - 1 - blepS(p, dt)) * .33; }
            }
            // extra layers: a soft pulse an octave up (body, the "indie keys" shimmer) and a glassy sine two octaves up
            if (s.lay >= 1) { double dt = f * 2 * s.det[0] / sr, p = s.ph[i][3] + dt; if (p >= 1) p -= 1; s.ph[i][3] = p; double q2 = p - .35; if (q2 < 0) q2 += 1; v += ((p < .35 ? 1 : -1) + blepS(p, dt) - blepS(q2, dt)) * .22; }
            if (s.lay >= 2) { double dt = f * 4 * s.det[2] / sr, p = s.ph[i][4] + dt; if (p >= 1) p -= 1; s.ph[i][4] = p; v += fsin(p) * .18 * std::exp(-(t - s.start) * 5); }
            x += v;
        }
        return s.lp.run(x / std::sqrt((double)std::max(1, s.nn))) * a;
    }

    // ---------------- bass layers ----------------
    void lnote(int id, double t, double f, double len, bool slide, double vel, bool acc) {
        const char* ids[3] = {"ls", "la", "lb"}; const J& P = (*S)[ids[id]]; Layer& l = L[id];
        if (!P["on"].n(1)) return;
        double nw = now(), gl = std::max(.012, orD(P["glide"].n(0), .05));
        bool is808 = (id == 0 && P["typ"].s() == "b808") || (l.algo == 1 && (*S)["ls"]["typ"].s() == "b808" && P["pat"].s() == "S");
        l.freq.cancel(t);
        if (slide && l.hasLast) { l.freq.set(l.last, t, nw); l.freq.exp(f, t + gl, nw); }
        else if (is808 && P["pd"].n(0) > 0) { l.freq.set(f * std::pow(2, P["pd"].n(0) / 12), t, nw); l.freq.exp(f, t + orD(P["pt"].n(0), .05), nw); }
        else l.freq.set(f, t, nw);
        l.last = f; l.hasLast = true;
        if (id != 0) {
            double kt = P["kt"].isNull() ? .4 : P["kt"].n(.4), base = std::min(9000.0, P["cut"].n(800) * std::pow(f / 55, kt)), pk = std::min(14000.0, base * (1 + P["env"].n(0) * 6 * (acc ? 1.4 : 1)));
            l.cut.cancel(t); if (slide) l.cut.target(base, t, .05, nw); else { l.cut.set(pk, t, nw); l.cut.target(base, t + .002, std::max(.02, orD(P["dec"].n(0), .2)) / 3, nw); }
            if (l.algo == 5 && !slide) { double b = orD(P["srat"].n(0), 1.8), top = std::min(15.0, b + P["senv"].n(0) * 6 * (acc ? 1.4 : 1)); l.syn.cancel(t); l.syn.set(top, t, nw); l.syn.target(b, t + .004, orD(P["sdec"].n(0), .15) / 3, nw); }
        } else l.cut.set(20000, t, nw);
        double v = vel * (acc ? 1.15 : 1); if (slide) return;
        Param& g = l.env; g.cancel(t); g.target(0, t, .0015, nw);
        if (is808) { g.target(v, t + .004, .002, nw); g.target(0, t + .012, std::max(.05, orD(P["dec"].n(0), 1)) / 4, nw); }
        else { g.target(v, t + .004, orD(P["att"].n(0), .004) / 3, nw); double sus = P["sus"].isNull() ? .85 : P["sus"].n(.85); g.target(v * sus, t + .02, .08, nw); g.target(0, t + len, std::max(.01, orD(P["rel"].n(0), .05)) / 3, nw); }
    }
    static double subF(double f) { return f > 100 ? f / 2 : f; }   // reference tracks keep the bass at 50–90 Hz, so only really high notes fold down
    // the sub layer's pitch: default only folds high notes down; "oct" -1 always plays an octave under the bass line
    double subOf(double f) { double o = (*S)["ls"]["oct"].n(0); return o < 0 ? (f / 2 >= 45 ? f / 2 : f) : o > 0 ? f : subF(f); }
    int lowRoot(int pc, double lo) { for (int m = 12; m < 72; m++) if (m % 12 == pc && mtof(m) >= lo) return m; return 36 + pc; }
    static double noteOff(char c, int q) { return c == '3' ? (q == 1 ? 4 : 3) : c == 'O' ? 12 : c == '5' ? 7 : c == 'L' ? -12 : 0; }
    void layStep2(int id, const J& BX, int s, double t, int off0, int q, int oct) {
        if (BX.isNull()) return; std::string code = BX["notes"][s].s(); if (code.empty()) return;
        int d = 1; while (d < 16 && BX["notes"][(s + d) % 16].s().empty()) d++;
        const char* ids[3] = {"ls", "la", "lb"}; const J& P = (*S)[ids[id]]; const J& B = (*S)["b"];
        double len = std::max(.03, d * sd * (P["gate"].isNull() ? .9 : P["gate"].n(.9)));
        int root = lowRoot((((int)(*S)["key"].n(9) + off0) % 12 + 12) % 12, B["lo"].n(46)); double mm = root + noteOff(code[0], q) + 12 * oct, hi = B["hi"].n(55) + (oct > 0 ? 12 : 0);
        while (mm > hi) mm -= 12; double f = mtof(mm); if (id == 0) f = subOf(f);
        lnote(id, std::max(now(), t), f, len, BX["sl"][s].n(0) != 0, .9, BX["ac"][s].n(0) != 0);
    }
    void layStep(int id, int s, double t, int off0, int q) {
        const J& s0 = *S; const J& P = id == 0 ? s0["ls"] : s0["lb"]; std::string pn = P["pat"].s("A");
        if (!P["on"].n(1) || pn == "A") return;
        int oct = id == 2 ? (int)P["oct"].n(0) : 0;
        if (id == 2 && pn == "S") { layStep2(2, s0["bps"], s, t, off0, q, oct); return; }
        layStep2(id, id == 0 ? s0["bps"] : s0["bpb"], s, t, off0, q, oct);
    }

    // ---------------- sequencer (the web schedStep) ----------------
    void hit(int which, int val, double t, double v, int k, int s) {
        if (!val) return; const J& s0 = *S; double hpc = s0["hpitch"].n(0), ht = s0["htime"].n(0), hv = s0["hvel"].n(0);
        auto H = [&](double tt, double& m) { hp = (rng.next() * 2 - 1) * hpc; double tj = tt + (rng.next() * 2 - 1) * ht / 1000; m = 1 - rng.next() * hv; return std::max(now(), tj); };
        auto fire = [&](double tt, double vv) { switch (which) { case 0: kick(tt, vv); break; case 1: snare(tt, vv); break; case 2: clap(tt, vv); break; case 3: hat(tt, vv, false); break; case 4: hat(tt, vv, true); break; } };
        if (val == 1 || val == 3) { double m; double tt = H(t, m); fire(tt, v * m * (val == 3 ? .3 : 1)); }
        else if (val == 2) for (int i = 0; i < k; i++) { double m; double tt = H(t + i * sd / k, m); fire(tt, v * m * (i ? .7 : 1)); }
    }
    void schedStep(long long stepN, double t) {
        const J& s0 = *S; int s = (int)(stepN % 16); curStep = s; long long bar = stepN / 16;
        const J& prog = s0["prog"]; size_t np = std::max<size_t>(1, prog.arr.size()); int bpc = std::max(1, (int)s0["bpc"].n(1));
        int ci = (int)((bar / bpc) % (long long)np); int off0 = (int)prog[ci][0].n(0), q = (int)prog[ci][1].n(0); rootPc = (((int)s0["key"].n(9) + off0) % 12 + 12) % 12;
        const J& M = s0["mute"]; if (stepN % 2) t += s0["swing"].n(0) * sd * .66;
        const J& P = s0["dp"];
        if (!P.isNull()) {
            if (!M["k"].n(0)) hit(0, (int)P["k"][s].n(0), t, .95, 2, s);
            if (!M["s"].n(0)) hit(1, (int)P["s"][s].n(0), t, .8, 2, s);
            if (!M["c"].n(0)) hit(2, (int)P["c"][s].n(0), t, .75, 2, s);
            if (!M["h"].n(0)) { hit(3, (int)P["h"][s].n(0), t, s % 4 == 0 ? .5 : .38, 3, s); hit(4, (int)P["o"][s].n(0), t, .42, 2, s); }
        }
        const J& B = s0["b"]; bool bon = B["on"].isNull() ? true : B["on"].n(1) != 0;
        if (!M["b"].n(0) && bon) { layStep(0, s, t, off0, q); layStep(2, s, t, off0, q); }
        const J& BP = s0["bp"]; std::string code = BP["notes"][s].s();
        if (!code.empty() && !M["b"].n(0) && bon) {
            int d = 1; while (d < 16 && BP["notes"][(s + d) % 16].s().empty()) d++;
            bool nextSl = BP["sl"][(s + d) % 16].n(0) != 0 && d < 16;
            double len = nextSl ? d * sd + .03 : d * sd * B["gate"].n(.9);
            bool slide = BP["sl"][s].n(0) != 0 && bEnd > t - .005;
            int root = lowRoot((((int)s0["key"].n(9) + off0) % 12 + 12) % 12, B["lo"].n(46)); double mm = root + noteOff(code[0], q); while (mm > B["hi"].n(55)) mm -= 12;
            bool hum = B["bhum"].n(0) != 0; double hj = hum ? (rng.next() * 2 - 1) * s0["htime"].n(0) / 1000 : 0, vm = hum ? 1 - rng.next() * s0["hvel"].n(0) * .6 : 1;
            bool acc = BP["ac"][s].n(0) != 0; double A = acc ? (B["acc"].isNull() ? .5 : B["acc"].n(.5)) : 0, vel = (acc ? 1 : .8) * (1 + A * .2) * vm;
            double tt = std::max(now(), t + hj), f = mtof(mm), HI = mtof(B["hi"].n(55)) + .5; while (f > HI) f /= 2;
            len = std::max(.03, len);
            lnote(1, tt, f, len, slide, vel, acc);
            if (s0["ls"]["pat"].s("A") == "A") lnote(0, tt, subOf(f), len, slide, vel, acc);
            if (s0["lb"]["pat"].s("A") == "A") lnote(2, tt, f * std::pow(2, s0["lb"]["oct"].n(0)), len, slide, vel, acc);
            bEnd = tt + len;
        }
        padStep(s, bar, t, ci, (((int)s0["key"].n(9) + off0) % 12 + 12) % 12, q, bpc);
        leadStep(s, bar, std::max(now(), t), (((int)s0["key"].n(9) + off0) % 12 + 12) % 12, q);
        { const J& T = s0["st"]; bool ton = T["on"].isNull() ? true : T["on"].n(1) != 0;
          if (ton && !M["st"].n(0)) { std::string pn = s0["stpat"].s("off"); int val = 0;
            if (pn == "acc") val = (BP["ac"][s].n(0) != 0 && !BP["notes"][s].s().empty()) ? 2 : 0; else val = (int)s0["sp"][s].n(0);
            if (val) stab(std::max(now(), t), val == 2 ? 1.0 : .7, (((int)s0["key"].n(9) + off0) % 12 + 12) % 12, q); } }
        chord = ci;
    }
    int chord = 0;
    void killAll(double t) { for (auto& l : L) { l.env.cancel(t); l.env.target(0, t, .03, now()); } for (auto& s : stabs) { s.amp.cancel(t); s.amp.target(0, t, .02, now()); } for (Synth* y : {&PD, &LD}) for (auto& v : y->v) { v.amp.cancel(t); v.amp.target(0, t, .05, now()); } padChord = -1; }

    // ---------------- per-sample processing ----------------
    inline double voiceSample(Voice& v, double t) {
        if (t < v.start) return 0;
        double g = v.gain.at(t), x = 0;
        switch (v.kind) {
        case Voice::SINE: { double f = v.freq.at(t); v.ph += f / sr; if (v.ph >= 1) v.ph -= 1; x = fsin(v.ph) * g; break; }
        case Voice::TRI: { double f = v.freq.at(t); v.ph += f / sr; if (v.ph >= 1) v.ph -= 1; x = (1 - 4 * std::fabs(v.ph - .5)); if (v.useHp) x = v.hp.run(x); if (v.useSh) x = k2sh.run(x); x *= g; break; }
        case Voice::PING: { if (v.freqAuto && ((int)(t * sr) & 31) == 0) v.f1.set(v.freq.at(t), v.pingQ, 0); double in = v.first ? v.amp : 0; v.first = false; x = v.f1.run(in); break; }
        case Voice::NOISE: { x = v.f1.run(rng.bi()) * g; break; }
        case Voice::HAT: { double m = 0; if (v.metal > 0) { for (int i = 0; i < 6; i++) { v.mph[i] += v.mf[i] / sr; if (v.mph[i] >= 1) v.mph[i] -= 1; m += v.mph[i] < .5 ? 1 : -1; } m *= v.metal * .18; }
            if (v.metal < 1) m += rng.bi() * (1 - v.metal) * .9; x = v.hp.run(m) * g; break; }
        case Voice::BURST: { v.ph += v.f0 / sr; x = fsin(v.ph) * v.amp; break; }
        }
        return x;
    }
    inline double layerSample(Layer& l, double t, double& outL, double& outR) {
        double f = l.freq.at(t), fc = l.cut.at(t), r2 = l.syn.at(t), e = l.env.at(t);
        double drive = l.drive.next(), reso = l.reso.next(), uni = l.uni.next(), shape = l.shape.next(), crush = l.crush.next(), mov = l.mov.next(), vol = l.vol.next(), chg = l.chG.next();
        double k = reso * 3.9, pre = 1 + drive * 5, comp = (1 + k * .45) / std::sqrt(pre);
        auto blep = [](double tt, double dt) { if (tt < dt) { tt /= dt; return tt + tt - tt * tt - 1; } if (tt > 1 - dt) { tt = (tt - 1) / dt; return tt * tt + tt + tt + 1; } return 0.0; };
        auto saw = [&](int i, double ff) { double dt = ff / sr, p = l.p[i] + dt; if (p >= 1) p -= 1; l.p[i] = p; return 2 * p - 1 - blep(p, dt); };
        auto pul = [&](int i, double ff, double w) { double dt = ff / sr, p = l.p[i] + dt; if (p >= 1) p -= 1; l.p[i] = p; double q = p - w; if (q < 0) q += 1; return (p < w ? 1 : -1) + blep(p, dt) - blep(q, dt); };
        auto tri = [&](int i, double ff) { double dt = ff / sr, p = l.p[i] + dt; if (p >= 1) p -= 1; l.p[i] = p; return 1 - 4 * std::fabs(p - .5); };
        auto ladder = [&](double x, double fcc) { if ((l.cnt++ & 7) == 0) { double g = std::tan(PI * std::min(fcc, sr * .42) / sr); l.G = g / (1 + g); } double u = ftanh(x * pre - k * l.y);
            for (int j = 0; j < 4; j++) { double vv = (u - l.s[j]) * l.G, y = vv + l.s[j]; l.s[j] = y + vv; u = y; } l.y = u; return u * comp; };
        if ((l.cnt & 127) == 0) for (int i = 0; i < 3; i++) l.dr[i] = l.dr[i] * .9995 + l.rng.bi() * .01;
        double v = 0;
        switch (l.algo) {
        case 0: { // 808 / sub: a sine with a little 2nd harmonic, driven asymmetrically so the distortion adds warm even
            // harmonics (audible on small speakers) instead of the hollow, "plastic" odd ones of a symmetric clipper
            double dt = f / sr, p = l.p[0] + dt; if (p >= 1) p -= 1; l.p[0] = p; double p2 = p * 2; p2 -= std::floor(p2);
            double x = (fsin(p) + shape * .35 * fsin(p2)) / (1 + shape * .2);
            double g = 1 + drive * 4, gn = 1 + drive * .6; v = x > 0 ? ftanh(x * g) / ftanh(g) : ftanh(x * gn) / ftanh(gn);
            l.lp += (v - l.lp) * std::min(1.0, std::min(fc, f * 10 + 200) * TAU / sr); v = l.lp; l.cnt++; break; }
        case 1: { // 808 grit layer: two saturation stages (asymmetric, then soft) and a 2-pole low-pass that follows the note,
            // so it growls in the 100–800 Hz range without the fizz on top; a slow wobble of that filter keeps it alive
            double dt = f / sr, p = l.p[0] + dt; if (p >= 1) p -= 1; l.p[0] = p; double p2 = p * 2; p2 -= std::floor(p2);
            // a second, detuned sine beats against the first (the dirty, unstable body of the reference basses); the input is
            // shifted before the clipper, so the hard top and the soft bottom have different widths: strong 2nd harmonic
            double dt3 = f * hzc(uni + l.dr[2] * 8) / sr, p3 = l.p[3] + dt3; if (p3 >= 1) p3 -= 1; l.p[3] = p3;
            double x = (fsin(p) + shape * .3 * fsin(p2) + (uni > .5 ? .6 * fsin(p3) : 0)) / (uni > .5 ? 1.4 : 1) + shape * .3;
            double g = 1 + drive * 10, gn = 1.3, y = x > 0 ? ftanh(x * g) / ftanh(g) : ftanh(x * gn) / ftanh(gn) * .7; y = ftanh(y * 1.4);
            l.lfo += .35 / sr; if (l.lfo >= 1) l.lfo -= 1;
            if ((l.cnt++ & 7) == 0) { double fl = std::max(250.0, std::min(fc, f * (5 + drive * 10) * (1 + mov * .3 * fsin(l.lfo)))); l.G = std::tan(PI * std::min(fl, sr * .42) / sr); }
            double gg = l.G, k = 1.2, a1 = 1 / (1 + gg * (gg + k)), a2 = gg * a1, a3 = gg * a2;
            double v3 = y - l.s[1], v1 = a1 * l.s[0] + a2 * v3, v2 = l.s[1] + a2 * l.s[0] + a3 * v3; l.s[0] = 2 * v1 - l.s[0]; l.s[1] = 2 * v2 - l.s[1];
            v = v2 * .85; break; }
        case 2: { l.lfo += (.07 + mov * .5) / sr; if (l.lfo >= 1) l.lfo -= 1; double m = fsin(l.lfo), c1 = uni * (1 + .3 * m) + l.dr[0] * 20, c2 = -uni * (1 - .3 * m) + l.dr[1] * 20;
            double c3 = uni * .5 * (1 - .4 * m) + l.dr[2] * 20;
            v = (saw(0, f) + saw(1, f * hzc(c1)) + saw(2, f * hzc(c2)) * .9 + saw(3, f * hzc(-c3)) * .8) * .26; v = ladder(v, fc * (1 + mov * .35 * m)); break; }
        case 3: v = (saw(0, f) * .55 + saw(1, f * hzc(uni + l.dr[0] * 10)) * .45 + tri(2, f * .5) * shape * .9) * .42; v = ladder(v, fc); break;
        case 4: { l.lfo += (2 + mov * 9) / sr; if (l.lfo >= 1) l.lfo -= 1; double w = .5 + .4 * fsin(l.lfo);
            double x = pul(0, f, w) * .5 + pul(1, f * hzc(uni), .5) * .3 + saw(2, f * hzc(-uni)) * .3;
            int ds = 1 + (int)std::floor(crush * 7); if (++l.hc >= ds) { l.hc = 0; double qq = std::exp2(16 - crush * 12); l.hold = std::round(x * qq) / qq; } x = l.hold;
            x *= 1 + drive * 18; x = x > .9 ? .9 : x < -.6 ? -.6 : x; x -= .15; v = ladder(x * .8, fc); break; }
        case 5: { double rr = r2 + .001, dt = f / sr, p = l.p[0] + dt; bool wr = p >= 1; if (wr) p -= 1; l.p[0] = p; double ps = l.sp + dt * rr, corr = 0;
            if (wr) { double b = 2 * (ps - std::floor(ps)) - 1; ps = p * rr; double af = 2 * (ps - std::floor(ps)) - 1; corr = (af - b) * .5 * blep(p, dt); } if (ps >= 1) ps -= std::floor(ps); l.sp = ps;
            double sy = 2 * ps - 1 - blep(ps, std::min(.5, dt * rr)) - corr; v = (sy * .5 + saw(1, f * hzc(uni)) * .3 + pul(2, f * .5, .5) * shape * .45) * .6; v = ladder(v, fc); break; }
        default: { l.lfo2 += f * (.12 + shape * .5) / sr; if (l.lfo2 >= 1) l.lfo2 -= 1; double cents = -(l.lfo2 * 2 - 1) * mov * 60;
            double dt3 = f * .5 / sr, p3 = l.p[2] + dt3; if (p3 >= 1) p3 -= 1; l.p[2] = p3;
            v = pul(0, f * hzc(cents), .5) * .45 + pul(1, f * hzc(uni + cents), .5) * .3 + fsin(p3) * crush * .6; v = ladder(v, fc); }
        }
        double y = v - l.dcx + .9995 * l.dc; l.dcx = v; l.dc = y;
        double h = l.hp.run(y * e), oL = h, oR = h;
        if (chg > 1e-4) {
            l.chPh += l.chRate / sr; if (l.chPh >= 1) l.chPh -= 1; double sn = fsin(l.chPh);
            l.chD[0].push(h); l.chD[1].push(h);
            double d0 = l.chD[0].read((.011 + .002 * sn) * sr), d1 = l.chD[1].read((.016 + .004 * sn) * sr), gl, gr, gl2, gr2;
            panGains(-.75, gl, gr); panGains(.75, gl2, gr2); oL += (d0 * gl + d1 * gl2) * chg; oR += (d0 * gr + d1 * gr2) * chg;
        }
        outL = oL * vol; outR = oR * vol; return 0;
    }
    inline double midDist(double x, double g) {
        double y = x * g;
        switch (CM.mtype) {
            case 1: return y > 0 ? ftanh(y) : ftanh(y * .6) * .9;           // tube: soft, warm, asymmetric
            case 2: return fsin(y * .15);                                    // fold: the wave folds back on itself, metallic
            default: { double z = y + .2; return z > 1 ? 1 : z < -.6 ? -.6 : z; }   // fuzz: hard and lopsided
        }
    }
    void crimMaster(double& ml, double& mr) {
        double dirt = CM.dirt.next(), dark = CM.dark.next();
        if ((int)(dark * 200) != (int)(CM.lastDark * 200)) { CM.lastDark = dark; double fc = 18000 * std::exp2(-dark * 3.3); for (int c = 0; c < 2; c++) { CM.dk1[c].setIf(fc, .541, 0); CM.dk2[c].setIf(fc, 1.307, 0); } }
        double lo[2], x[2] = {ml, mr}, out[2];
        double g = 1 + dirt * 24, wet = CM.mmix * (.2 + .8 * dirt), bits = std::max(4.0, CM.bits + (1 - dirt) * 7), q = std::exp2(bits - 1);
        int div = (int)std::round(CM.rate * (1 + dark * 1.5)); double crW = dirt * .8;
        for (int c = 0; c < 2; c++) {
            double l = CM.lo2[c].run(CM.lo1[c].run(x[c])), h = CM.hi2[c].run(CM.hi1[c].run(x[c])), m = x[c] - l - h;
            double ls = 1 + CM.lsat * 2; lo[c] = ftanh(l * ls) / ls * (1 + CM.lsat * .6);
            double a = std::fabs(m); CM.mEnv[c] += (a - CM.mEnv[c]) * (a > CM.mEnv[c] ? .01 : .0008);
            double d = midDist(m / (CM.mEnv[c] * 3 + 1e-4), g) * CM.mEnv[c] * 1.4; m = m * (1 - wet) + d * wet;
            // high band: sample-and-hold at a lower rate, and fewer bits
            if (++CM.crP[c] >= div) { CM.crP[c] = 0; CM.crH[c] = std::round(h * q) / q; }
            h = (h * (1 - crW) + CM.crH[c] * crW) * CM.hlvl;
            out[c] = CM.dk2[c].run(CM.dk1[c].run(m + h));
        }
        double lm = (lo[0] + lo[1]) * .5;   // the low end in mono
        ml = lm + out[0]; mr = lm + out[1]; MT(14, ml);
        // the ugly glue: a hard clip whose drive grows with dirt (the limiter then only catches what is left)
        double cg = (1 + dirt * 1.5) * .8, mk = (1 + dirt * .4) / cg;
        ml = std::max(-1.0, std::min(1.0, ml * cg)) * mk; mr = std::max(-1.0, std::min(1.0, mr * cg)) * mk; MT(15, ml);
    }
    inline void reverb(double in, double& oL, double& oR) {
        RV.pre.push(in); double x = RV.preD > 0 ? RV.pre.readI((int)RV.preD) : in;
        RV.inLp += (x - RV.inLp) * RV.inA; x = RV.inLp;
        for (int i = 0; i < 4; i++) { double z = RV.ap[i].readI(RV.apL[i] - 1), y = z - .7 * x; RV.ap[i].push(x + .7 * y); x = y; }
        double yv[8], sum = 0; for (int i = 0; i < 8; i++) { yv[i] = RV.line[i].readI(RV.len[i] - 1); sum += yv[i]; }
        double h = sum * .25;
        for (int i = 0; i < 8; i++) { double v = yv[i] - h; RV.lpS[i] += (v - RV.lpS[i]) * (1 - RV.damp); RV.line[i].push(RV.lpS[i] * RV.g[i] + x * ((i & 1) ? .5 : -.5)); }
        double l = (yv[0] + yv[2] + yv[4] + yv[6]) * .35, r = (yv[1] + yv[3] + yv[5] + yv[7]) * .35;
        l = RV.tone[0].run(l); r = RV.tone[1].run(r);
        RV.haas[0].push(l); RV.haas[1].push(r); oL = RV.haas[0].readI((int)(.003 * sr)) * .8; oR = RV.haas[1].readI((int)(.017 * sr)) * .8;
    }

    void render(float* outL, float* outR, int frames, Engine* E) {
        for (int i = 0; i < frames; i++) {
            double t = n / sr;
            if (S && playing) { while (nextT < t + .05) { schedStep(step, nextT); E->stepNow.store((int)(step % 16)); E->chordNow.store(chord); nextT += sd; step++; } }
            // drums
            for (auto& s : str) s.in = 0;
            for (size_t a = 0; a < act.size();) { Voice& v = vs[act[a]]; if (v.kind == Voice::NONE || t > v.stop) { v.kind = Voice::NONE; act[a] = act.back(); act.pop_back(); continue; } str[v.dest].in += voiceSample(v, t); a++; }
            double db = 0, rev = 0, dly = 0, ny = 0;
            for (auto& s : str) { double x = runPar(s.par, s.in); x = runClip(s.clip, x); if (s.lo.g != 0) x = s.lo.run(x); if (s.mi.g != 0) x = s.mi.run(x); if (s.hi.g != 0) x = s.hi.run(x);
                x *= s.vol.next(); if (&s == &str[0]) MT(0, x); db += x; double r = s.rev.next(), d = s.dly.next(), y = s.ny.next(); if (r > 1e-5) rev += x * r; if (d > 1e-5) dly += x * d; if (y > 1e-5) ny += x * y; }
            // drum bus
            { double mix = DB.crMix.next(); double x = db;
              if (mix > .001) { if (++DB.crP >= DB.down) { DB.crP = 0; double q = std::exp2(DB.bits - 1); DB.crH = std::round(x * q) / q; } x = x * (1 - mix * .85) + DB.crH * mix; }
              x = DB.mlp.run(x); x = runPar(DB.par, x); x = DB.glue.run1(x) * DB.mk.next();
              double nyx = DB.nyC.run1(ny) * 2.2; MT(4, x + nyx); x = runClip(DB.clip, (x + nyx) * DTRIM) / DTRIM; db = x * DB.vol.next(); MT(5, db); }
            // bass layers → bass bus
            double bl = 0, br = 0, sc = BB.sc.at(t), ssc = BB.subSc.at(t);
            for (int k = 0; k < 3; k++) { Layer& ly = L[k]; if (ly.vol.tgt == 0 && ly.vol.v < 1e-6) continue; double a, b; layerSample(ly, t, a, b); if (k == 0) { a *= ssc; b *= ssc; } bl += a; br += b; }
            bl *= sc * BTRIM; br *= sc * BTRIM; MT(6, bl);
            { BB.comp.run(bl, br); double g = BB.mk.next(); bl *= g; br *= g; MT(7, bl);
              double cp = BB.clip.post.next(); bl = BB.clip.sh.run(bl * .5) * cp / BTRIM; br = BB.clip.sh.run(br * .5) * cp / BTRIM; MT(8, bl);
              double chp = BB.chPost.next(); bl = BB.chSat.run(bl * CTRIM) * chp * (BOUT / CTRIM); br = BB.chSat.run(br * CTRIM) * chp * (BOUT / CTRIM); MT(1, bl);
              if (BB.bump[0].g != 0) { bl = BB.bump[0].run(bl); br = BB.bump[1].run(br); }
              double wg = BB.wowG.next(); BB.wowPh += .55 / sr; if (BB.wowPh >= 1) BB.wowPh -= 1; double wd = (.004 + wg * fsin(BB.wowPh)) * sr;
              BB.wow[0].push(bl); BB.wow[1].push(br); if (wg > 1e-7) { bl = BB.wow[0].read(wd); br = BB.wow[1].read(wd); } else { int di = (int)(.004 * sr); bl = BB.wow[0].readI(di); br = BB.wow[1].readI(di); }
              bl = BB.space[0].run(BB.lp2[0].run(BB.lp1[0].run(bl))); br = BB.space[1].run(BB.lp2[1].run(BB.lp1[1].run(br)));
              double v = BB.vol.next(); bl *= v; br *= v;
              double mid = (bl + br) * .5, side = BB.msHp2.run(BB.msHp1.run((bl - br) * .5)); bl = mid + side; br = mid - side; MT(9, bl); }
            // stabs
            double sl = 0, sr2 = 0;
            { double x = 0; bool any = false; for (auto& s : stabs) { if (!s.on) continue; if (t > s.stop) { s.on = false; continue; } any = true; x += stabSample(s, t); }
              double vol = SB.vol.next(), rv = SB.rev.next(), dv = SB.dly.next(), w = SB.width.next(), dk = SB.duck.at(t);
              if (any || std::fabs(SB.crH) > 1e-9) {
                if (SB.crush > .01) { if (++SB.crP >= 1 + SB.crush * 2) { SB.crP = 0; double q = std::exp2(SB.bits - 1); SB.crH = std::round(x * q) / q; } x = SB.crH; }
                if (SB.drv > .01) x = SB.sh.run(x * (1 + SB.drv * 2)) / (1 + SB.drv * .6);
                x = SB.hp2.run(SB.hp1.run(x)) * dk * vol; SB.haas.push(x); double h = SB.haas.readI((int)(.009 * sr)) * w * .5;
                sl = x + h; sr2 = x - h; MT(10, x); rev += x * rv; dly += x * dv;
                double cg = SB.chG.next(); SB.chPh += .5 / sr; if (SB.chPh >= 1) SB.chPh -= 1; double sn = fsin(SB.chPh);
                SB.ch[0].push(x); SB.ch[1].push(x);
                if (cg > 1e-4) { double c0 = SB.ch[0].read((.013 + .004 * sn) * sr), c1 = SB.ch[1].read((.019 - .005 * sn) * sr); sl = sl * (1 - cg * .3) + c0 * cg; sr2 = sr2 * (1 - cg * .3) + c1 * cg; }
              } else { SB.haas.push(0); SB.ch[0].push(0); SB.ch[1].push(0); } }
            // pad and lead
            double pl, pr, ll, lr; synRev = synDly = 0; synSample(PD, t, pl, pr); synSample(LD, t, ll, lr); MT(11, pl); MT(12, ll); rev += synRev; dly += synDly; sl += pl + ll; sr2 += pr + lr;
            // fx
            double rl = 0, rr = 0; if (std::fabs(rev) > 1e-7) revIdle = 0; else revIdle++; if (revIdle < (long)(sr * 4)) reverb(rev, rl, rr);
            double dout = 0; if (std::fabs(dly) > 1e-7) dlIdle = 0; else dlIdle++;
            if (dlIdle < (long)(sr * 6)) { double dt = DL.time.next(); double de = DL.d.read(dt * sr - 1); double dto = DL.tone.run(de); DL.d.push(dly + DL.sh.run(dto) * DL.fb.next()); dout = dto * .7; }
            // master
            MT(18, rl); MT(19, dout);
            double duck = 1;
            if (CM.on) {
                // gated reverb: every drum hit opens the reverb, which is cut off after the hold time ("space" lengthens it)
                double sp = CM.space.next(), a = std::fabs(db);
                CM.fEnv += (a - CM.fEnv) * (a > CM.fEnv ? .2 : .0015); CM.sEnv = std::max(CM.fEnv, CM.sEnv * .99995);
                if (CM.fEnv > CM.sEnv * .55 && CM.fEnv > 1e-3) CM.hold = CM.ghold * (.5 + sp);
                CM.hold -= 1 / sr; double gt = CM.hold > 0 ? 1 : CM.gfloor; CM.gate += (gt - CM.gate) * (gt > CM.gate ? .05 : .0012);
                double rg = CM.gate * (.6 + sp * 1.6); rl *= rg; rr *= rg;
                // pumping: everything except the drums ducks on the kick
                double pu = CM.pump.next(), k = std::fabs(CM.kLp.run(db)); CM.kEnv += (k - CM.kEnv) * (k > CM.kEnv ? .1 : 1 / (CM.prel * sr));
                CM.kPk = std::max(CM.kEnv, CM.kPk * .99998); duck = 1 - pu * .75 * std::min(1.0, CM.kEnv / (CM.kPk + 1e-9));
            }
            double ml = (db + (bl + rl + dout + sl) * duck) * MTRIM, mr = (db + (br + rr + dout + sr2) * duck) * MTRIM; MT(13, ml);
            ml = MS.hp2[0].run(MS.hp1[0].run(ml)); mr = MS.hp2[1].run(MS.hp1[1].run(mr));
            // grit: the mids (600 Hz–4 kHz) hard-driven in parallel, plus hiss that follows the music's level, different
            // in each channel: the noisy, wide top the reference records have and clean synths lack
            { double gr = MS.grit.next(); double mid = (ml + mr) * .5;
              double b = MS.gritBp[1].run(MS.gritBp[0].run(mid)); double a = std::fabs(mid); MS.gEnv += (a - MS.gEnv) * (a > MS.gEnv ? .02 : .0004);
              if (gr > 1e-4) { double d = ftanh(b * 9) * .12 * gr; double nc = rng.bi(), nL = MS.hissHp[0].run(nc * .7 + rng.bi() * .5), nR = MS.hissHp[1].run(nc * .7 + rng.bi() * .5); double h = MS.gEnv * gr * .22;
                ml += d + nL * h; mr += d + nR * h; } }
            // width: lift the side signal above 250 Hz (the low end stays mono)
            { double w = MS.width.next(); if (w > 1e-4) { double m = (ml + mr) * .5, s = (ml - mr) * .5; s += MS.sideHp[1].run(MS.sideHp[0].run(s)) * w; ml = m + s; mr = m - s; } } if (MS.low[0].g != 0) { ml = MS.low[0].run(ml); mr = MS.low[1].run(mr); }
            if (CM.on) crimMaster(ml, mr); else {
            MS.glue.run(ml, mr); double g = MS.mk.next(); ml *= g; mr *= g; MT(14, ml);
            double cp = MS.clip.post.next(); ml = MS.clip.sh.run(ml * .5) * cp; mr = MS.clip.sh.run(mr * .5) * cp; MT(15, ml);
            double chp = MS.chPost.next(); ml = MS.chSat.run(ml * CTRIM) * chp / CTRIM; mr = MS.chSat.run(mr * CTRIM) * chp / CTRIM;
            if (MS.bump[0].g != 0) { ml = MS.bump[0].run(ml); mr = MS.bump[1].run(mr); } }
            { double wg = MS.wowG.next(); MS.wowPh += .5 / sr; if (MS.wowPh >= 1) MS.wowPh -= 1; MS.wow[0].push(ml); MS.wow[1].push(mr); if (wg > 1e-7) { double wd = (.004 + wg * fsin(MS.wowPh)) * sr; ml = MS.wow[0].read(wd); mr = MS.wow[1].read(wd); } else { int di = (int)(.004 * sr); ml = MS.wow[0].readI(di); mr = MS.wow[1].readI(di); } }
            MS.lim.run(ml, mr); double o = MS.out.next();
            ml *= o; mr *= o; MT(16, ml);
#ifdef HEX_METER
            if (std::fabs(ml) > 1) MET[17].n++;
#endif
            outL[i] = (float)std::max(-1.0, std::min(1.0, ml)); outR[i] = (float)std::max(-1.0, std::min(1.0, mr));
            n++;
        }
    }
};

Engine::Engine(double sampleRate) : p(new Impl(sampleRate)), sr(sampleRate) { for (auto& r : retired) r.store(nullptr); }
Engine::~Engine() { delete p; delete pending.exchange(nullptr); freeRetired(); }

void Engine::post(const std::string& line) {
    if (line.compare(0, 6, "STATE ") == 0) {
        auto* s = new State(); s->j = JP(line.substr(6)).parse();
        freeRetired(); State* old = pending.exchange(s); delete old;
    } else if (line == "PLAY") playReq.store(1);
    else if (line == "STOP") playReq.store(2);
}

void Engine::render(float* L, float* R, int n) {
    denormalsOff();
    if (State* s = pending.exchange(nullptr)) {
        State* old = p->st.release(); p->st.reset(s); p->S = &p->st->j;
        p->sd = 60.0 / std::max(30.0, p->st->j["bpm"].n(120)) / 4;
        p->applyAll();
        if (old) { bool parked = false; for (auto& r : retired) { State* expect = nullptr; if (r.compare_exchange_strong(expect, old)) { parked = true; break; } } if (!parked) delete old; }
    }
    int r = playReq.exchange(0);
    if (r == 1 && p->S) { p->playing = true; p->step = 0; p->bEnd = 0; p->padChord = -1; p->nextT = p->now() + .06; playingFlag.store(1); }
    if (r == 2) { p->playing = false; p->killAll(p->now()); playingFlag.store(0); }
    p->render(L, R, n, this);
}

}  // namespace hex
