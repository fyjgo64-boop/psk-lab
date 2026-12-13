"""Prepare frame-accurate narration, TeX layers and measurements. Only on D:."""
import csv
import json
import math
import os
import sys
import wave
from pathlib import Path

HERE = Path(__file__).resolve().parent
WORK = Path(sys.argv[1]).resolve()
assert WORK.drive.upper() == 'D:'
os.environ['MPLCONFIGDIR'] = str(WORK / 'mpl')
os.environ['MPLBACKEND'] = 'Agg'
import matplotlib as mpl
from matplotlib.mathtext import math_to_image
import numpy as np
from PIL import Image

FPS = 30
RATE = 22050
SPF = RATE // FPS
book = json.loads((HERE / 'lesson.json').read_text(encoding='utf8'))
(WORK / 'formulas').mkdir(exist_ok=True)
mpl.rcParams.update({'mathtext.fontset':'stix','font.size':28,'savefig.transparent':True})
parts = []
total = 0
ffmeta = [';FFMETADATA1', 'title=从 3199 到抽样判决', 'artist=PSK Lab']
for ch in book:
    ch['start'] = total
    for i, beat in enumerate(ch['steps']):
        file = f"{ch['id']}-{i}"
        out = WORK / 'formulas' / (file+'.png')
        math_to_image('$'+beat['math']+'$',str(out),dpi=240,format='png',color='#f4f9ff')
        # The transparent formula mask is separate from the animated scene.
        with Image.open(out) as im:
            val = im.convert('RGBA')
            assert val.getpixel((0,0))[3]==0, file
        with wave.open(str(WORK / 'voice' / (file+'.wav')),'rb') as f:
            assert f.getparams()[:3]==(1,2,RATE)
            samples = np.frombuffer(f.readframes(f.getnframes()),'<i2')
        voiced = np.flatnonzero(abs(samples.astype('i4'))>55)
        assert len(voiced)>RATE//3 and np.max(abs(samples.astype('i4')))<32768
        samples = samples[max(0,voiced[0]-1500):voiced[-1]+2400]
        gap = 13 if i==0 else 5
        count = gap + math.ceil(len(samples)/SPF) + (24 if i==2 else 8)
        beat.update(start=total-ch['start'],frames=count)
        parts.append(np.pad(samples,(gap*SPF,count*SPF-gap*SPF-len(samples))))
        total += count
    ch['frames'] = total - ch['start']
    ffmeta.extend(['[CHAPTER]', 'TIMEBASE=1/30', f"START={ch['start']}",f'END={total}',f"TITLE={ch['part']} · {ch['title']}"])
with wave.open(str(WORK / 'voice.wav'),'wb') as f:
    f.setparams((1,2,RATE,0,'NONE','not compressed'))
    f.writeframes(np.concatenate(parts).astype('<i2').tobytes())
(WORK / 'chapters.txt').write_text('\n'.join(ffmeta)+'\n',encoding='utf8')
(WORK / 'timing.json').write_text(json.dumps(book,ensure_ascii=False),encoding='utf8')

rows=list(csv.DictReader((WORK / 'actual.csv').open(encoding='utf-8-sig')))
def seq(k,kind='time',field='i'):
    return np.array([float(r[field]) for r in rows if r['node']==k and r['kind']==kind])
Y = {k:seq(k) for k in 'sbcwdefgr'}
lo,hi=seq('LPF','impulse'),seq('BPF','impulse')
def conv(x,h):
    return np.convolve(x,h,mode='same')
carrier=np.cos(np.arange(640)*np.pi/4)
def eq(a,b):
    np.testing.assert_allclose(a,b,rtol=0,atol=2e-7)
eq(conv(Y['s'],lo),Y['b'])
eq(Y['b']*carrier,Y['c'])
eq(Y['c']+Y['w'],Y['d'])
eq(conv(Y['d'],hi),Y['e'])
eq(2*carrier*Y['e'],Y['f'])
eq(conv(Y['f'],lo),Y['g'])
D = seq('g','decision')
eq(D, (Y['g'][19::40]+Y['g'][20::40])*.5)
eq(Y['r'],Y['s'])
assert ''.join('1' if z>=0 else '0' for z in D)=='0011000110011001'
eq(np.mean(Y['c']**2)*40,17.47916705)
eq([Y[k][580] for k in 'bcwdefg'],[-1.09166657,1.09166657,.09413116,1.18579772,.68475199,-1.36950398,-.66711943])
weights=np.loadtxt(HERE.parent/'data'/'passband-primer'/'decision15.csv',skiprows=1,delimiter=',')[:,6]
mu,noise=weights@Y['c'],weights@Y['w']
eq(mu+noise,D[14])
eq(mu+noise*10**((12-2.9)/20),.0069461551)
eq(mu+noise*10**((12-3.)/20),-.0050710202)
Y.update(mu=float(mu),noise=float(noise),decision=D,lp=lo,bp=hi)
for k in 'bcdefg':
    Y['F'+k]=np.abs(np.fft.fftshift(np.fft.fft(Y[k],1024)))/640
    eq(Y['F'+k],seq(k,'spectrum','magnitude'))
Y['lines']=abs(np.fft.fft(Y['c']))/640
pulse=np.pad(np.ones(40),(128,128))
band=conv(pulse,lo)*np.cos((np.arange(pulse.size)-128)*np.pi/4)
Y['psd']=np.abs(np.fft.rfft(band,2048))**2/(40*8000)
for k,h in [('L',lo),('B',hi)]:
    Y[k]=abs(np.fft.rfft(h,8000))
eq(Y['B'][1200],.50092191)
m=np.arange(129)-64
for k,w in [('hann',np.hanning(129)),('hamming',np.hamming(129)),('blackman',np.blackman(129))]:
    h=w*.1*np.sinc(.1*m)
    Y[k]=w
    Y[k+'resp']=abs(np.fft.rfft(h/h.sum(),8000))[:801]
eq(round(Y['hammingresp'][400],5),.50076)
# Prefix of psk::randomBits(1024,3199). Full-frame eye statistics are separate.
bits='111000000110111011010101011011100010101010101101000110000011011001011110'
s=np.repeat([2*int(b)-1 for b in bits],40)
cos=np.cos(np.arange(len(s))*np.pi/4)
for v in [.4,.6,1]:
    def fir(fc):
        hz=np.abs(np.fft.fftfreq(129,1/8000))
        A=np.clip((300*v-abs(hz-fc))/(200*v),0,1)
        return np.roll(np.fft.ifft(A).real,64)
    h1,h2=fir(0),fir(1000)
    if v==1:
        eq(h1,lo)
        eq(h2,hi)
    g=conv(2*cos*conv(cos*conv(s,h1),h2),h1)
    # Keep only interior segments: remove both ends affected by truncated input.
    Y['eye'+str(round(v*10))]=[np.interp(40*j+19.5+np.arange(-40,41),np.arange(len(g)),g) for j in range(7,65)]
    if v==.4: eq(Y['eye4'][46-7][40],.00089233)
with (HERE.parent/'data/passband-primer/measures.csv').open(encoding='utf8') as f:
    meta={r['id']:r for r in csv.DictReader(f)}
Y['eyestats']=[[float(meta['b'+k]['eye']),int(meta['b'+k]['errors'])] for k in ['10','6','4']]
assert Y['eyestats'][-1][1]==53
(WORK/'signal.json').write_text(json.dumps(Y,default=lambda v:v.tolist(),separators=(',',':')),encoding='utf8')
print('checked all nodes, 16 decisions, 58 eye traces per setting and spectra')
print(len(book), 'chapters,',total, 'frames,',round(total/FPS,2),'seconds')
