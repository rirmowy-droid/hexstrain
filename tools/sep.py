"""Classical source separation (no neural models): HPSS + REPET-SIM + band split.
Stems: drums, kick (drums < 150 Hz), bass (harmonic, repeating, < 250 Hz), synths (harmonic, repeating, > 150 Hz), vocals (non-repeating harmonic, centred)."""
import sys
import numpy as np
from scipy import signal, ndimage
from scipy.io import wavfile
sys.path.insert(0, '/tmp/an')
from analyze import load

N, HOP = 4096, 1024

def stft(x, sr): f, t, Z = signal.stft(x, sr, nperseg=N, noverlap=N - HOP); return f, Z
def istft(Z, sr, n): _, y = signal.istft(Z, sr, nperseg=N, noverlap=N - HOP); y = y[:n]; return np.pad(y, (0, n - len(y)))

def separate(x, sr):
    n = len(x); f, ZL = stft(x[:, 0], sr); _, ZR = stft(x[:, 1], sr); ZM = (ZL + ZR) / 2; ZS = (ZL - ZR) / 2
    M = np.abs(ZM)
    # 1) harmonic / percussive: median across time keeps steady partials, across frequency keeps hits
    Hm = ndimage.median_filter(M, size=(1, 17)); Pm = ndimage.median_filter(M, size=(17, 1))
    # margin 2: a bin is harmonic only if clearly steadier than percussive, and the reverse; the rest (vibrato, slides,
    # breath, the vocal) is a residual that goes to the vocal candidates
    mH = (Hm > 2 * Pm).astype(float); mP = (Pm > 2 * Hm).astype(float)
    mH = ndimage.uniform_filter(mH, 3); mP = ndimage.uniform_filter(mP, 3); mRes = np.clip(1 - mH - mP, 0, 1)
    Hmag = M * mH
    # 2) REPET-SIM on the harmonic part: each frame is rebuilt from the median of its most similar frames (the loop);
    #    what cannot be rebuilt from repetition (the vocal, solo lines) is the "non-repeating" part
    V = Hmag[(f > 100) & (f < 8000)]; Vn = V / (np.linalg.norm(V, axis=0, keepdims=True) + 1e-12)
    Sim = Vn.T @ Vn; np.fill_diagonal(Sim, 0)
    T = Hmag.shape[1]; mind = int(1.0 * sr / HOP); K = 12; R = np.zeros_like(Hmag)
    for j in range(T):
        s = Sim[j].copy(); lo, hi = max(0, j - mind), min(T, j + mind); s[lo:hi] = -1   # ignore its own neighbourhood
        idx = np.argpartition(-s, K)[:K]; R[:, j] = np.median(Hmag[:, idx], axis=1)
    R = np.minimum(R, Hmag); mRep = R / (Hmag + 1e-12)
    # vocals sit in the centre: weigh the non-repeating part by how centred each bin is
    cen = np.abs(ZM) ** 2 / (np.abs(ZM) ** 2 + np.abs(ZS) ** 2 + 1e-12)
    vband = ((f > 120) & (f < 9000))[:, None]; cw = np.clip((cen - .5) * 2, 0, 1)
    mVoc = (mH * (1 - mRep) + mRes) * cw * vband
    mRepH = np.clip(mH - mH * (1 - mRep) * cw * vband, 0, 1)
    mP = mP + mRes * (1 - cw * vband)
    low = (f < 250)[:, None] * 1.0; xover = np.clip((f - 150) / 100, 0, 1)[:, None]
    masks = {'drums': mP, 'kick': mP * (f < 150)[:, None], 'bass': mRepH * (1 - xover), 'synths': mRepH * xover, 'vocals': mVoc}
    out = {}
    for k, m in masks.items():
        out[k] = np.stack([istft(ZL * m, sr, n), istft(ZR * m, sr, n)], 1)
    return out

if __name__ == '__main__':
    path, a, b, tag = sys.argv[1], float(sys.argv[2]), float(sys.argv[3]), sys.argv[4]
    sr, x = load(path); x = x[int(a * sr):int(b * sr)]
    st = separate(x, sr)
    for k, y in st.items():
        wavfile.write(f'/tmp/an/sep/{tag}_{k}.wav', sr, (np.clip(y, -1, 1) * 32767).astype(np.int16))
        print(tag, k, 'rms %.1f dB' % (20 * np.log10(np.sqrt((y ** 2).mean()) + 1e-9)))
