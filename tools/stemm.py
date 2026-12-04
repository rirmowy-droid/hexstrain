"""Per-stem metrics: kick, bass, synths, hats; same code for separated references and the app's solo renders."""
import sys, json
import numpy as np
from scipy import signal
sys.path.insert(0, '/tmp/an')
from analyze import load
from instr import bass_metrics, synth_metrics

def env_db(y, sr, lp=60, ds=48):
    e = signal.sosfiltfilt(signal.butter(2, lp, 'low', fs=sr, output='sos'), np.abs(y))[::ds]; return 20 * np.log10(e + 1e-7), sr / ds

def hits(y, sr, prom=8):
    e, fr = env_db(y, sr, 80); pk, _ = signal.find_peaks(e, prominence=prom, distance=int(fr * .09)); return e, fr, pk

def kick_metrics(x, sr):
    m = x.mean(1); e, fr, pk = hits(m, sr, 10); d20 = []; pitch = []; body = []
    for p in pk[:80]:
        seg = e[p:p + int(fr * .8)]; below = np.where(seg < seg[0] - 20)[0]; d20.append(below[0] / fr * 1000 if len(below) else 800)
        i = int(p * 48); s = m[i + int(.03 * sr): i + int(.03 * sr) + 4096]
        if len(s) == 4096:
            X = np.abs(np.fft.rfft(s * np.hanning(4096), 32768)); f = np.fft.rfftfreq(32768, 1 / sr); k = (f > 30) & (f < 200); pitch.append(f[k][np.argmax(X[k])])
            b1 = (X[(f > 30) & (f < 90)] ** 2).sum(); b2 = (X[(f > 90) & (f < 300)] ** 2).sum(); body.append(10 * np.log10(b2 / (b1 + 1e-12) + 1e-12))
    secs = len(m) / sr
    return dict(decay20_ms=float(np.median(d20)) if d20 else 0, pitch_hz=float(np.median(pitch)) if pitch else 0, body_db=float(np.median(body)) if body else 0, per_s=len(pk) / secs)

def hat_metrics(x, sr):
    m = x.mean(1); y = signal.sosfilt(signal.butter(4, 5000, 'high', fs=sr, output='sos'), m); e, fr, pk = hits(y, sr, 6); d = []
    for p in pk[:200]:
        seg = e[p:p + int(fr * .5)]; below = np.where(seg < seg[0] - 15)[0]; d.append(below[0] / fr * 1000 if len(below) else 500)
    f, P = signal.welch(y, sr, nperseg=8192); cen = float((P * f).sum() / P.sum())
    return dict(per_s=len(pk) / (len(m) / sr), decay15_ms=float(np.median(d)) if d else 0, centroid=cen)

def synth_more(x, sr):
    r = synth_metrics(x, sr, 200, 5000)
    m = x.mean(1); y = signal.sosfilt(signal.butter(4, [200, 5000], 'bandpass', fs=sr, output='sos'), m)
    e, fr, pk = hits(y, sr, 6); dec = []
    for p in pk[:200]:
        j = p + int(fr * .25)
        if j < len(e): dec.append(e[j] - e[p])
    # polyphony: strong spectral peaks per frame between 200 Hz and 5 kHz
    f, t, Z = signal.stft(y, sr, nperseg=8192, noverlap=8192 - 4096); A = 20 * np.log10(np.abs(Z) + 1e-9); k = (f > 200) & (f < 5000); poly = []
    for j in range(A.shape[1]):
        col = A[k, j]
        if col.max() < -60: continue
        pp, _ = signal.find_peaks(col, height=col.max() - 18, prominence=12); poly.append(len(pp))
    act = float((e > np.percentile(e, 95) - 20).mean())
    r.update(notes_per_s=len(pk) / (len(m) / sr), decay250=float(np.median(dec)) if dec else 0, peaks=float(np.median(poly)) if poly else 0, active=act)
    return r

if __name__ == '__main__':
    jobs = json.loads(sys.argv[2]); out = {}
    for name, kind, path in jobs:
        sr, x = load(path)
        r = kick_metrics(x, sr) if kind == 'kick' else hat_metrics(x, sr) if kind == 'hat' else synth_more(x, sr) if kind == 'syn' else bass_metrics(x.mean(1), sr)
        if kind == 'bass':
            e, fr = env_db(signal.sosfilt(signal.butter(4, 200, 'low', fs=sr, output='sos'), x.mean(1)), sr, 20); r['active'] = float((e > np.percentile(e, 95) - 12).mean())
        out[name] = r
    json.dump(out, open(sys.argv[1], 'w'), indent=1)
