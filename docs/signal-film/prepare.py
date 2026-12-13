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
series = '--business' in sys.argv[2:]
book = json.loads(((WORK if series else HERE) / 'lesson.json').read_text(encoding='utf8'))
(WORK / 'formulas').mkdir(exist_ok=True)

# Skia can silently draw empty boxes for absent glyphs. Validate the UI
# strings on Windows before rendering thousands of frames. Formulae are
# typeset independently by Matplotlib and use the STIX fonts.
def check_ui_glyphs():
    if 'WINDIR' not in os.environ:
        return
    from fontTools.ttLib import TTFont
    ui = (HERE / 'scene.cjs').read_text(encoding='utf8')
    if series:
        ui += (HERE / 'business' / 'scenes.cjs').read_text(encoding='utf8')
        ui += json.dumps(book, ensure_ascii=False)
    for ch in book:
        ui += ch['title']+ch['legend']+ch['part']+ch['call']+ch['xlabel']
        for beat in ch['steps']:
            ui += beat['label'] + ''.join(beat['text']) + beat['ref']
    for face in ('msyh.ttc', 'msyhbd.ttc'):
        path = Path(os.environ['WINDIR']) / 'Fonts' / face
        if path.is_file():
            with TTFont(str(path),fontNumber=0) as font:
                glyphs = font.getBestCmap()
                missing = sorted({c for c in ui if ord(c)>127 and ord(c) not in glyphs})
                if missing:
                    raise ValueError(f'Missing screen glyphs in {face}: {missing}')

check_ui_glyphs()
mpl.rcParams.update({'mathtext.fontset':'stix','font.size':28,'savefig.transparent':True})
parts = []
total = 0
ffmeta = [';FFMETADATA1', 'title=从一次点击到第 15 位判决 · 程序怎样收回 3199', 'artist=PSK Lab']
if series:
    ffmeta[1] = 'title=' + book[0]['film']
files = {'s':'simulation.cpp', 'd':'dsp.cpp', 'n':'noise.hpp', 'w':'window.cpp'}
src = {f:(HERE.parents[1]/'src'/f).read_text(encoding='utf8').splitlines() for f in files.values()}

def locate(ref):
    if ref.startswith('~'):
        return dict(origin='教学对照', fragment=ref[1:])
    key, fragment = ref.split(':',1)
    name = files[key]
    lines = [n for n,line in enumerate(src[name],1) if fragment in line]
    if len(lines)!=1:
        raise ValueError(f'Recheck the source excerpt {name} {fragment!r} at {lines}')
    return dict(origin=f'{name}  L{lines[0]}', fragment=fragment)

for ch in book:
    ch['start'] = total
    for i, beat in enumerate(ch['steps']):
        file = f"{ch['id']}-{i}"
        out = WORK / 'formulas' / (file+'.png')
        math_to_image('$'+beat['math']+'$',str(out),dpi=240,format='png',color='#f4f9ff')
        with Image.open(out) as im:
            assert im.convert('RGBA').getpixel((0,0))[3]==0, file
        beat.update(start=total-ch['start'], captions=[], **(beat['location'] if series else locate(beat['ref'])))
        for idx, phrase in enumerate(beat['text']):
            with wave.open(str(WORK / 'voice' / f'{file}-{idx}.wav'),'rb') as f:
                assert f.getparams()[:3]==(1,2,RATE)
                samples = np.frombuffer(f.readframes(f.getnframes()),'<i2')
            voiced = np.flatnonzero(abs(samples.astype('i4'))>55)
            assert len(voiced)>RATE//3 and np.max(abs(samples.astype('i4')))<32768
            samples = samples[max(0,voiced[0]-1350):voiced[-1]+2000]
            last = idx==len(beat['text'])-1
            gap = (12 if i==0 else 5) if idx==0 else 2
            count = gap + math.ceil(len(samples)/SPF) + ((24 if i==2 else 8) if last else 4)
            beat['captions'].append(dict(phrase=phrase, start=total-ch['start'],frames=count))
            parts.append(np.pad(samples,(gap*SPF,count*SPF-gap*SPF-len(samples))))
            total += count
        beat['frames'] = total - ch['start'] - beat['start']
    ch['frames'] = total - ch['start']
    ffmeta.extend(['[CHAPTER]', 'TIMEBASE=1/30', f"START={ch['start']}",f'END={total}',f"TITLE={ch['part']} · {ch['title']}"])
with wave.open(str(WORK / 'voice.wav'),'wb') as f:
    f.setparams((1,2,RATE,0,'NONE','not compressed'))
    f.writeframes(np.concatenate(parts).astype('<i2').tobytes())
(WORK / 'chapters.txt').write_text('\n'.join(ffmeta)+'\n',encoding='utf8')
(WORK / 'timing.json').write_text(json.dumps(book,ensure_ascii=False),encoding='utf8')

if series:
    print(f'{len(book)} chapters, {total} frames, {total/FPS:.2f} seconds')
    sys.exit(0)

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
# Do the same inner loop as the CPU path, including its half-open bounds.
# Rebuild the random sequence independently from noise.hpp at every index.
def uniform(j):
    mask=(1<<64)-1
    x=(3199+j*0x9e3779b97f4a7c15)&mask
    x=((x^(x>>30))*0xbf58476d1ce4e5b9)&mask
    x=((x^(x>>27))*0x94d049bb133111eb)&mask
    return (((x^(x>>31))>>12)+.5)/(1<<52)
u=np.array([uniform(2*n+1) for n in range(640)])
v=np.array([uniform(2*n+2) for n in range(640)])
normal=np.sqrt(-2*np.log(u))*np.cos(2*np.pi*v)
power=np.cumsum(Y['c']**2)
sigma=np.sqrt(power[-1]/16/(2*10**1.2))
eq(normal*sigma,Y['w'])
Y.update(normal=normal,u=u,v=v,energy=power,sigma=float(sigma))
Y['fq'],Y['gq']=seq('f',field='q'),seq('g',field='q')
eq(-2*np.sin(np.arange(640)*np.pi/4)*Y['e'],Y['fq'])
eq(conv(Y['fq'],lo),Y['gq'])
eq((Y['gq'][19::40]+Y['gq'][20::40])*.5,seq('g','decision','q'))
eq(seq('g','decision','x'),(np.arange(16)*40+19.5)/8)
eq(seq('g','decision','target'),(D>=0).astype(int))
mac={}
for name,inp,h,n,out in [('tx','s',lo,580,'b'),('bp','d',hi,580,'e'),
                          ('left','f',lo,579,'g'),('right','f',lo,580,'g'),
                          ('leftQ','fq',lo,579,'gq'),('rightQ','fq',lo,580,'gq')]:
    m=n+64
    first=max(0,m-639)
    terms=[]
    acc=0.
    for tap in range(first,min(m+1,len(h))):
        p=float(h[tap]*Y[inp][m-tap])
        prior=acc
        acc+=p
        terms.append([tap,m-tap,float(Y[inp][m-tap]),float(h[tap]),p,prior,acc])
    eq(acc,Y[out][n])
    mac[name]=terms
eq(mac['tx'][64-5][-1],-.62405003)
eq(mac['bp'][64-5][4],.118002585)
Y['mac']=mac
with (WORK/'trace.csv').open('w',encoding='utf-8-sig',newline='') as f:
    writer=csv.writer(f)
    writer.writerow(['stage','tap','input_index','sample','weight','product','previous','sum'])
    for name,rows2 in mac.items():
        writer.writerows([[name,*term] for term in rows2])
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
