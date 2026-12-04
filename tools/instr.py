"""Instrument-level proxies: bass harmonics / envelope / slides, synth peak width (detune), mid-band envelopes, brightness."""
import sys, json
import numpy as np
from scipy import signal
sys.path.insert(0, '/tmp/an')
from analyze import load

def mono(x): return x.mean(1)

def bass_metrics(m, sr):
    y = signal.sosfilt(signal.butter(6, 450, 'low', fs=sr, output='sos'), m)
    n = 16384; hop = 8192; H = []; noise = []; f0s = []
    win = np.hanning(n)
    for i in range(0, len(y) - n, hop):
        seg = y[i:i + n] * win; X = np.abs(np.fft.rfft(seg, 2 * n)); f = np.fft.rfftfreq(2 * n, 1 / sr)
        k = (f > 35) & (f < 150)
        if X[k].max() < 5e-3 * n: continue
        f0 = f[k][np.argmax(X[k])]
        # the strongest low peak can be the 2nd harmonic: prefer a sub-octave if it is within 10 dB
        k2 = (f > f0 / 2 * .97) & (f < f0 / 2 * 1.03)
        if f0 / 2 > 33 and X[k2].max() > X[k].max() * .3: f0 = f[k2][np.argmax(X[k2])]
        hs = []
        for h in range(1, 7):
            kk = (f > h * f0 * .97) & (f < h * f0 * 1.03)
            hs.append(X[kk].max() if kk.any() else 1e-9)
        hs = 20 * np.log10(np.array(hs) / hs[0] + 1e-9); H.append(hs); f0s.append(f0)
        # energy between harmonics (noise / distortion / detune) in 40–400 Hz
        band = (f > 40) & (f < 400); near = np.zeros_like(f, bool)
        for h in range(1, 12): near |= (f > h * f0 - 4) & (f < h * f0 + 4)
        noise.append(10 * np.log10(X[band & ~near].__pow__(2).sum() / (X[band & near].__pow__(2).sum() + 1e-12) + 1e-12))
    H = np.median(np.array(H), 0) if H else np.zeros(6)
    # envelope of the bass band: attack, how much it decays within a note, how deep the gaps go
    lb = signal.sosfilt(signal.butter(4, [35, 200], 'bandpass', fs=sr, output='sos'), m)
    env = signal.sosfiltfilt(signal.butter(2, 40, 'low', fs=sr, output='sos'), np.abs(lb)); ds = 48; e = env[::ds]; fr = sr / ds
    e_db = 20 * np.log10(e + 1e-6); pk, _ = signal.find_peaks(e_db, prominence=6, distance=int(fr * .1))
    att = []; dec = []; dips = []
    for a, b in zip(pk[:-1], pk[1:]):
        st = max(0, a - int(fr * .08)); seg = e[st:a + 1]
        if len(seg) > 2:
            lo, hi = seg.min(), seg.max(); t10 = np.argmax(seg >= lo + .1 * (hi - lo)); t90 = np.argmax(seg >= lo + .9 * (hi - lo)); att.append((t90 - t10) / fr * 1000)
        j = a + int(fr * .15)
        if j < b: dec.append(e_db[j] - e_db[a])
        dips.append(e_db[a:b].min() - e_db[a])
    # slides: continuous f0 movement in a finer track
    n2 = 8192; hop2 = 1024; tr = []
    for i in range(0, min(len(y), sr * 60) - n2, hop2):
        X = np.abs(np.fft.rfft(y[i:i + n2] * np.hanning(n2), 4 * n2)); f = np.fft.rfftfreq(4 * n2, 1 / sr); k = (f > 35) & (f < 150)
        tr.append(f[k][np.argmax(X[k])] if X[k].max() > 2e-3 * n2 else np.nan)
    tr = np.array(tr); st = 12 * np.log2(tr / 55); d = np.abs(np.diff(st)); ok = ~np.isnan(d)
    slide = float(((d > .15) & (d < 2.5))[ok].mean()) if ok.any() else 0
    return dict(harm=[round(v, 1) for v in H], between=float(np.median(noise)) if noise else 0, attack_ms=float(np.median(att)) if att else 0,
                decay150=float(np.median(dec)) if dec else 0, gap_db=float(np.median(dips)) if dips else 0, slide=slide)

def synth_metrics(x, sr, lo=300, hi=3000):
    m = mono(x); y = signal.sosfilt(signal.butter(4, [lo, hi], 'bandpass', fs=sr, output='sos'), m)
    n = 8192; f, t, Z = signal.stft(y, sr, nperseg=n, noverlap=n - 2048); A = np.abs(Z); k = (f > lo) & (f < hi); A = A[k]; fk = f[k]
    widths = []
    for j in range(0, A.shape[1], 4):
        col = 20 * np.log10(A[:, j] + 1e-9); mx = col.max()
        pk, pr = signal.find_peaks(col, height=mx - 25, prominence=10)
        if len(pk) == 0: continue
        w = signal.peak_widths(col, pk, rel_height=.5)[0]  # in bins at half-prominence
        widths += list(w * (fk[1] - fk[0]) / fk[pk] * 1200)   # width in cents of the peak frequency
    # amplitude movement in the band (chorus, tremolo, pumping): 1–12 Hz modulation depth of the envelope
    env = signal.sosfiltfilt(signal.butter(2, 25, 'low', fs=sr, output='sos'), np.abs(y))[::48]; fr = sr / 48
    e = 20 * np.log10(env + 1e-6); ehp = signal.sosfiltfilt(signal.butter(2, [1, 12], 'bandpass', fs=fr, output='sos'), e)
    cen = float((np.abs(Z[(f > 200) & (f < 8000)]).mean(1) * f[(f > 200) & (f < 8000)]).sum() / np.abs(Z[(f > 200) & (f < 8000)]).mean(1).sum())
    s = (x[:, 0] - x[:, 1]) / 2; yb = signal.sosfilt(signal.butter(4, [lo, hi], 'bandpass', fs=sr, output='sos'), s)
    wid = 10 * np.log10((yb ** 2).mean() / ((y ** 2).mean() + 1e-12) + 1e-12)
    return dict(peak_cents=float(np.median(widths)) if widths else 0, mod_db=float(np.std(ehp)), centroid=cen, width=wid)

def seg(x, sr, a, b): return x[int(a * sr):int(b * sr)]

if __name__ == '__main__':
    jobs = json.loads(sys.argv[2]); out = {}
    for name, path, a, b in jobs:
        sr, x = load(path); x = seg(x, sr, a, b) if b else x
        r = {}
        try: r['bass'] = bass_metrics(mono(x), sr)
        except Exception as e: r['bass'] = str(e)
        r['mid'] = synth_metrics(x, sr, 300, 3000); r['hi'] = synth_metrics(x, sr, 2000, 8000)
        out[name] = r; print(name, json.dumps(r))
    json.dump(out, open(sys.argv[1], 'w'), indent=1)
