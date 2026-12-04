"""Tnie i obrabia nagrania głosu z vocobox/human-voice-dataset (licencja MIT) na sample instrumentu Głos.
Wszystkie sample tonalne są strojone do C3 (130,81 Hz), żeby aplikacja mogła je transponować.
Użycie: python3 make.py <katalog_martin> <katalog_wyjściowy>"""
import sys, os, numpy as np
from scipy.io import wavfile
from scipy.signal import resample_poly, lfilter, butter, sosfilt
import warnings; warnings.filterwarnings('ignore')
SRC, OUT = sys.argv[1], sys.argv[2]; os.makedirs(OUT, exist_ok=True)
SR = 32000
rng = np.random.default_rng(7)

def load(rel):
    sr, x = wavfile.read(os.path.join(SRC, rel)); x = x.astype(np.float64)
    if x.ndim > 1: x = x.mean(1)
    x = resample_poly(x, SR, sr)            # 44,1 kHz → 32 kHz
    x -= x.mean(); x /= np.abs(x).max()
    e = np.abs(x); i0 = np.argmax(e > .05); i1 = len(x) - np.argmax(e[::-1] > .05)
    return x[i0:i1]

def fades(x, a=.004, r=.03, curve=2.):
    n = len(x); A = int(a*SR); R = min(int(r*SR), n-A)
    g = np.ones(n); g[:A] = np.linspace(0, 1, A)**2 if A else 1
    g[n-R:] = np.linspace(1, 0, R)**curve
    return x*g

def norm(x, peak=.89):
    return x/np.abs(x).max()*peak

def save(name, x):
    x = norm(x); wavfile.write(os.path.join(OUT, name+'.wav'), SR, (x*32767).astype(np.int16))
    print(f'{name:10s} {len(x)/SR:5.2f} s')

def f0med(x):
    out=[]
    for i in range(0,len(x)-2048,1024):
        fr=x[i:i+2048]-x[i:i+2048].mean();r=np.correlate(fr,fr,'full')[2047:]
        lo,hi=SR//600,SR//70;j=lo+np.argmax(r[lo:hi])
        if r[j]>.3*r[0]:
            a,b,c=r[j-1],r[j],r[j+1];j=j+.5*(a-c)/(a-2*b+c)   # interpolacja paraboliczna
            out.append(SR/j)
    return float(np.median(out))

def tune(x, target=130.81):
    f=f0med(x);ratio=target/f              # >1 → podnieś wysokość (skróć)
    n=int(len(x)/ratio);y=np.interp(np.arange(n)*ratio,np.arange(len(x)),x)
    print(f'   strojenie {f:6.1f} Hz → {target} Hz ({12*np.log2(ratio):+.2f} półtonu)');return y

def chop(x, start=.25, dur=.18):
    s = int(start*SR); return fades(x[s:s+int(dur*SR)], .003, .05)

# Levinson-Durbin LPC → szept: obwiednia widma samogłoski nałożona na szum
def lpc(fr, p):
    r = np.correlate(fr, fr, 'full')[len(fr)-1:len(fr)+p]
    if r[0] <= 0: return np.r_[1, np.zeros(p)]
    r[0] *= 1.0001; a = np.zeros(p+1); a[0] = 1; e = r[0]
    for i in range(1, p+1):
        k = -(r[i] + a[1:i] @ r[i-1:0:-1]) / e
        a[1:i+1] = a[1:i+1] + k*np.r_[a[i-1:0:-1], 1]; e *= (1-k*k)
    return a

def whisper(x, p=26, N=1024, H=256):
    w = np.hanning(N); y = np.zeros(len(x)+N); nz = rng.standard_normal(len(x)+N)
    pre = lfilter([1, -.9], [1], x)                 # pre-emfaza: wyraźniejsze formanty
    for i in range(0, len(x)-N, H):
        fr = pre[i:i+N]*w; a = lpc(fr, p)
        g = np.sqrt(np.mean((x[i:i+N]*w)**2))
        ex = nz[i:i+N]; seg = lfilter([1], a, ex); seg /= (np.sqrt(np.mean(seg**2))+1e-9)
        y[i:i+N] += seg*w*g
    y = y[:len(x)]
    return sosfilt(butter(2, 300, 'high', fs=SR, output='sos'), y)

def env(n, shape):
    t = np.linspace(0, 1, n)
    return {'in': t**1.6*(1-np.clip((t-.92)/.08, 0, 1)),   # wdech: narasta i urywa
            'out': (1-t)**2.2*np.clip(t/.03, 0, 1)}[shape]  # wydech: atak i opada

def softclip(x, d): return np.tanh(x*d)/np.tanh(d)

A = load('voyels/exports/mono/_-a-c3.wav'); E = load('voyels/exports/mono/_-e-c3.wav')
I = load('voyels/exports/mono/_-i-c3.wav'); O = load('voyels/exports/mono/_-o-c3.wav')
U = load('voyels/exports/mono/_-ou-c3.wav')
A,E,I,O,U=[tune(v) for v in (A,E,I,O,U)]
HI = load('notes/exports/mono/A#4.wav')

# 1. krótkie chopy samogłosek (C3)
for n, x in [('a', A), ('e', E), ('i', I), ('o', O), ('u', U)]:
    save('ch_'+n, chop(x))
# 2. długie samogłoski (pady, przeciągane nuty, witch house)
save('long_a', fades(A[int(.05*SR):int(1.05*SR)], .02, .25))
save('long_o', fades(O[int(.05*SR):int(1.05*SR)], .02, .25))
# 3. szepty, wdech i wydech (jak oddechy i westchnienia w „Disease”)
wa = whisper(A); wi = whisper(I)
save('sz_a', fades(wa[int(.1*SR):int(.55*SR)], .01, .15))
seg = wa[int(.1*SR):int(.42*SR)]; save('wdech', seg*env(len(seg), 'in'))
seg = whisper(O)[int(.1*SR):int(.5*SR)]; save('wydech', seg*env(len(seg), 'out'))
seg = wi[int(.1*SR):int(.22*SR)]; save('ts', fades(sosfilt(butter(2, 2500, 'high', fs=SR, output='sos'), seg), .002, .08))
# 4. krzyk: wysoka nuta, przester i krótki spadek wysokości na końcu
h = HI[int(.05*SR):int(.6*SR)]; h = softclip(h*1.0, 4.)
h = sosfilt(butter(2, [250, 7000], 'band', fs=SR, output='sos'), h)
save('krzyk', fades(h, .006, .2, 1.5))
# 5. odwrócony głos (przejścia na końcu frazy)
r = fades(A[int(.05*SR):int(.85*SR)], .005, .5, 3.)[::-1]
save('rev_a', fades(r, .02, .01))

# ---------- barwa kobieca: TD-PSOLA (wysokość ×2) + przesunięcie formantów ----------
def marks(x, f0):
    P = SR/f0; m = []; i = int(np.argmax(np.abs(x[:int(P)])))
    while i < len(x)-int(P):
        m.append(i); c = int(i+P); w = int(P*.15)
        lo, hi = max(0, c-w), min(len(x), c+w); i = lo+int(np.argmax(x[lo:hi])) if hi > lo else c
    return np.array(m)

def psola(x, f0, pitch=2., form=1.18, breath=.06):
    mk = marks(x, f0); P = SR/f0; Pn = P/pitch; L = int(2*P)
    gl = max(8, int(L/form)); win = np.hanning(gl)
    y = np.zeros(len(x)+L); t = mk[0]
    while t < mk[-1]:
        j = mk[np.argmin(np.abs(mk-t))]; a = max(0, j-L//2); g = x[a:a+L]
        if len(g) < L: break
        g2 = np.interp(np.linspace(0, L-1, gl), np.arange(L), g)*win     # skrócony ziarno → formanty w górę
        o = int(t)-gl//2
        if o >= 0: y[o:o+gl] += g2
        t += Pn
    y = y[:len(x)]
    if breath:                                   # odrobina oddechu: szum z barwą samogłoski
        b = whisper(y); y = y/np.abs(y).max()+breath*b/(np.abs(b).max()+1e-9)
    return sosfilt(butter(2, 160, 'high', fs=SR, output='sos'), y)

def fshift(x, form=1.18):                        # szum/szept: proste przesunięcie formantów
    n = int(len(x)/form); return np.interp(np.arange(n)*form, np.arange(len(x)), x)

F0 = 130.81
FA, FE, FI, FO, FU = [psola(v, F0) for v in (A, E, I, O, U)]
for n, x in [('a', FA), ('e', FE), ('i', FI), ('o', FO), ('u', FU)]:
    save('ch_'+n+'_f', chop(x))
save('long_a_f', fades(FA[int(.05*SR):int(1.05*SR)], .02, .25))
save('long_o_f', fades(FO[int(.05*SR):int(1.05*SR)], .02, .25))
save('sz_a_f', fades(fshift(wa[int(.1*SR):int(.6*SR)]), .01, .15))
seg = fshift(wa[int(.1*SR):int(.48*SR)]); save('wdech_f', seg*env(len(seg), 'in'))
seg = fshift(whisper(O)[int(.1*SR):int(.56*SR)]); save('wydech_f', seg*env(len(seg), 'out'))
seg = fshift(wi[int(.1*SR):int(.24*SR)]); save('ts_f', fades(sosfilt(butter(2, 2800, 'high', fs=SR, output='sos'), seg), .002, .08))
hf = psola(HI[int(.05*SR):int(.7*SR)], f0med(HI[int(.05*SR):int(.7*SR)]), 1.5, 1.15, .1)
hf = sosfilt(butter(2, [300, 8000], 'band', fs=SR, output='sos'), softclip(hf/np.abs(hf).max(), 4.))
save('krzyk_f', fades(hf, .006, .2, 1.5))
r = fades(FA[int(.05*SR):int(.85*SR)], .005, .5, 3.)[::-1]
save('rev_a_f', fades(r, .02, .01))
