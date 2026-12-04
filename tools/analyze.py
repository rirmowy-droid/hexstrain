"""Mix analysis for reference tracks vs app renders: loudness, dynamics, spectrum, stereo, tempo, key, bass, density."""
import sys, json
import numpy as np
from scipy.io import wavfile
from scipy import signal

def load(path):
    sr, x = wavfile.read(path)
    if x.dtype == np.int16: x = x / 32768.0
    elif x.dtype == np.int32: x = x / 2147483648.0
    else: x = x.astype(np.float64)
    if x.ndim == 1: x = np.stack([x, x], 1)
    return sr, x

def kweight(x, sr):
    # BS.1770 K-weighting: high shelf + RLB high-pass
    f0, G, Q = 1681.974450955533, 3.999843853973347, .7071752369554196
    K = np.tan(np.pi * f0 / sr); Vh = 10 ** (G / 20); Vb = Vh ** .4996667741545416
    a0 = 1 + K / Q + K * K
    b = [(Vh + Vb * K / Q + K * K) / a0, 2 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0]
    a = [1, 2 * (K * K - 1) / a0, (1 - K / Q + K * K) / a0]
    y = signal.lfilter(b, a, x, axis=0)
    f0, Q = 38.13547087602444, .5003270373238773; K = np.tan(np.pi * f0 / sr)
    b = [1, -2, 1]; a = [1, 2 * (K * K - 1) / (1 + K / Q + K * K), (1 - K / Q + K * K) / (1 + K / Q + K * K)]
    return signal.lfilter(b, a, y, axis=0)

def loudness(x, sr):
    y = kweight(x, sr); blk = int(.4 * sr); hop = int(.1 * sr)
    ms = np.array([(y[i:i + blk] ** 2).mean(0).sum() for i in range(0, len(y) - blk, hop)])
    L = -.691 + 10 * np.log10(ms + 1e-12)
    g = ms[L > -70]; Lr = -.691 + 10 * np.log10(g.mean()) - 10
    g2 = ms[(L > -70) & (L > Lr)]; I = -.691 + 10 * np.log10(g2.mean())
    # short-term (3 s) for LRA
    blk3 = int(3 * sr); st = np.array([-.691 + 10 * np.log10((y[i:i + blk3] ** 2).mean(0).sum() + 1e-12) for i in range(0, max(1, len(y) - blk3), int(sr))])
    st = st[st > -70]; st = st[st > I - 20]
    lra = np.percentile(st, 95) - np.percentile(st, 10) if len(st) > 3 else 0
    return I, lra, st

BANDS = [20, 40, 60, 80, 120, 160, 250, 400, 630, 1000, 1600, 2500, 4000, 6300, 10000, 16000]

def bands(x, sr):
    m = x.mean(1); s = (x[:, 0] - x[:, 1]) / 2
    f, Pm = signal.welch(m, sr, nperseg=16384); _, Ps = signal.welch(s, sr, nperseg=16384)
    tot = Pm.sum(); out = []; side = []
    for a, b in zip(BANDS[:-1], BANDS[1:]):
        k = (f >= a) & (f < b); out.append(10 * np.log10(Pm[k].sum() / tot + 1e-14)); side.append(10 * np.log10(Ps[k].sum() / (Pm[k].sum() + 1e-14) + 1e-14))
    # spectral tilt: slope of dB per octave from 100 Hz to 10 kHz on log-frequency smoothed spectrum
    k = (f > 100) & (f < 10000); slope = np.polyfit(np.log2(f[k]), 10 * np.log10(Pm[k] + 1e-14), 1)[0]
    return out, side, slope

def band_crest(x, sr, lo, hi):
    m = x.mean(1); sos = signal.butter(4, [lo, hi], 'bandpass', fs=sr, output='sos'); y = signal.sosfilt(sos, m)
    return 20 * np.log10(np.abs(y).max() / np.sqrt((y ** 2).mean()) + 1e-12), np.percentile(20 * np.log10(np.abs(y) + 1e-9), 99.9)

def onset_env(x, sr, lo=0, hi=None):
    m = x.mean(1); f, t, Z = signal.stft(m, sr, nperseg=2048, noverlap=2048 - 512)
    A = np.abs(Z); k = (f >= lo) & (f < (hi or sr / 2)); A = np.log1p(100 * A[k])
    fl = np.maximum(0, np.diff(A, axis=1)).sum(0); return fl, sr / 512

def tempo(x, sr):
    fl, fr = onset_env(x, sr); fl = fl - signal.medfilt(fl, 31)
    ac = np.correlate(fl, fl, 'full')[len(fl) - 1:]; best = None
    cands = []
    for bpm in np.arange(60, 190, .25):
        lag = fr * 60 / bpm; i = int(round(lag))
        if i + 2 >= len(ac): continue
        sc = ac[i] + .5 * ac[int(round(lag * 2))] + .5 * ac[int(round(lag / 2))] if lag * 2 < len(ac) else ac[i]
        cands.append((sc, bpm))
    cands.sort(reverse=True); return cands[0][1], [round(c[1], 1) for c in cands[:5]]

def onset_rate(x, sr, lo=0, hi=None):
    fl, fr = onset_env(x, sr, lo, hi); fl = fl - signal.medfilt(fl, 15); thr = np.percentile(fl, 90) * .6
    pk, _ = signal.find_peaks(fl, height=max(thr, 1e-6), distance=int(fr * .07)); return len(pk) / (len(fl) / fr)

PCN = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'H']
MAJ = np.array([6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88]); MIN = np.array([6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17])

def chroma(x, sr):
    m = x.mean(1); f, t, Z = signal.stft(m, sr, nperseg=8192, noverlap=8192 - 2048); A = np.abs(Z)
    k = (f > 55) & (f < 2000); midi = 69 + 12 * np.log2(f[k] / 440); pc = np.round(midi).astype(int) % 12
    C = np.zeros((12, A.shape[1]))
    for p in range(12): C[p] = A[k][pc == p].sum(0)
    return C / (C.sum(0, keepdims=True) + 1e-12), sr / 2048

def key(C):
    prof = C.mean(1); best = []
    for r in range(12):
        best.append((np.corrcoef(prof, np.roll(MAJ, r))[0, 1], PCN[r] + '-dur')); best.append((np.corrcoef(prof, np.roll(MIN, r))[0, 1], PCN[r] + '-moll'))
    best.sort(reverse=True); return best[0][1], round(best[0][0], 2), best[1][1]

def bass_notes(x, sr):
    m = x.mean(1); sos = signal.butter(4, 140, 'low', fs=sr, output='sos'); y = signal.sosfilt(sos, m)
    n = 16384; hop = 4096; notes = []; sustain = []
    env = np.abs(signal.hilbert(y[: min(len(y), sr * 60)]))
    for i in range(0, len(y) - n, hop):
        seg = y[i:i + n] * np.hanning(n); X = np.abs(np.fft.rfft(seg, 4 * n)); f = np.fft.rfftfreq(4 * n, 1 / sr)
        k = (f > 28) & (f < 140)
        if X[k].max() < 1e-3 * len(seg): continue
        fpk = f[k][np.argmax(X[k])]; notes.append(fpk)
    notes = np.array(notes)
    midi = np.round(69 + 12 * np.log2(notes / 440)).astype(int)
    vals, cnt = np.unique(midi, return_counts=True); order = np.argsort(cnt)[::-1][:5]
    names = [f"{PCN[v % 12]}{v // 12 - 1} {440 * 2 ** ((v - 69) / 12):.0f}Hz {100 * cnt[i] / cnt.sum():.0f}%" for v, i in zip(vals[order], order)]
    # how "held" the low end is: fraction of time the <140 Hz envelope is above half its 95th percentile
    e = signal.sosfilt(signal.butter(2, 20, 'low', fs=sr, output='sos'), np.abs(y))
    held = float((e > .5 * np.percentile(e, 95)).mean())
    return names, held, float(np.median(notes)) if len(notes) else 0

def width(x):
    m = (x[:, 0] + x[:, 1]) / 2; s = (x[:, 0] - x[:, 1]) / 2
    return 10 * np.log10((s ** 2).mean() / ((m ** 2).mean() + 1e-12) + 1e-12), float(np.corrcoef(x[:, 0], x[:, 1])[0, 1])

def flatness(x, sr, lo, hi):
    m = x.mean(1); f, t, Z = signal.stft(m, sr, nperseg=4096); P = np.abs(Z) ** 2; k = (f >= lo) & (f < hi)
    g = np.exp(np.log(P[k] + 1e-14).mean(0)); a = P[k].mean(0) + 1e-14; return float(np.median(g / a))

def chord_rate(C, fr, bpm):
    # how often the harmony changes: count large chroma changes, per bar
    sm = signal.convolve(C, np.ones((1, int(fr * 1.0))) / int(fr * 1.0), mode='same')
    d = np.linalg.norm(np.diff(sm[:, ::max(1, int(fr * .5))], axis=1), axis=0)
    thr = np.percentile(d, 80); ch = (d > thr).sum(); secs = C.shape[1] / fr
    return ch / (secs / (4 * 60 / bpm))

def loudest_segment(x, sr, secs=30):
    blk = int(secs * sr)
    if len(x) <= blk: return x
    e = np.array([(x[i:i + blk] ** 2).mean() for i in range(0, len(x) - blk, sr)]); i = int(np.argmax(e)) * sr
    return x[i:i + blk]

def analyze(path, seg=True):
    sr, x = load(path); full = x
    I, lra, st = loudness(full, sr)
    xs = loudest_segment(x, sr) if seg else x
    pk = 20 * np.log10(np.abs(xs).max() + 1e-12); rms = 20 * np.log10(np.sqrt((xs ** 2).mean()) + 1e-12)
    b, side, slope = bands(xs, sr); w, corr = width(xs)
    bpm, bcands = tempo(xs, sr); C, fr = chroma(xs, sr); k = key(C)
    bn, held, bmed = bass_notes(xs, sr)
    r = dict(file=path.split('/')[-1], dur=len(full) / sr, LUFS=I, LRA=lra, peak=pk, rms=rms, crest=pk - rms, PLR=pk - I,
             bands=b, side=side, tilt=slope, width=w, corr=corr, bpm=bpm, bpm_cands=bcands, key=k, bass=bn, bass_held=held, bass_med=bmed,
             crest_sub=band_crest(xs, sr, 30, 100)[0], crest_lowmid=band_crest(xs, sr, 150, 500)[0], crest_mid=band_crest(xs, sr, 800, 3000)[0], crest_hi=band_crest(xs, sr, 5000, 14000)[0],
             onsets=onset_rate(xs, sr), onsets_low=onset_rate(xs, sr, 30, 150), onsets_hi=onset_rate(xs, sr, 6000),
             flat_mid=flatness(xs, sr, 500, 4000), flat_hi=flatness(xs, sr, 4000, 12000), chords_per_bar=chord_rate(C, fr, bpm),
             st_curve=[round(v, 1) for v in st[::max(1, len(st) // 24)]])
    return r

if __name__ == '__main__':
    out = [analyze(p) for p in sys.argv[2:]]
    json.dump(out, open(sys.argv[1], 'w'), indent=1, default=float)
