from pathlib import Path
import numpy as np, csv, subprocess, sys, re
import matplotlib
matplotlib.use('pdf')
from matplotlib import pyplot as plt
from matplotlib.ticker import MaxNLocator
from matplotlib.font_manager import FontProperties
from matplotlib.patches import Rectangle

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
TMP=ROOT/'.local/b5reports'
OUT=ROOT/'output/pdf/B5课设报告'
SRC=TMP/'sources'
IDS=['3199','2026','5555','8008']
TITLES=['码元时序与群延时','滤波器设计与码间干扰','噪声与判决可靠性','采样边界与频谱辨析']
CODES='ABCD'
COLORS=['175977','28695B','8C452D','484B85']
NODES=['s','LPF','b','c','w','d','BPF','e','f','g','r']
CN=['双极性基带','发送与接收低通','成形基带','调制信号','加性白噪声','信道输出','接收带通','带通输出','相干混频','判决前基带','判决重建']
EX=['三级滤波的延时对照','不同带宽下的成形波形','同一噪声下的判决变化','采样相位与载波观测']
mm=72/25.4
font=FontProperties(fname='C:/Windows/Fonts/msyh.ttc')
plt.rcParams.update({'pdf.fonttype':42,'font.size':8,'axes.linewidth':.55,'axes.edgecolor':'#81909B','text.color':'#193449','xtick.color':'#2A404E','ytick.color':'#2A404E','lines.linewidth':.82,'xtick.major.size':2,'ytick.major.size':2})
def load_data(k):
    out=subprocess.check_output([str(EXE),'--course-waveforms',IDS[k]])
    (TMP/(IDS[k]+'.csv')).write_bytes(out)
    data=list(csv.DictReader(out.decode('ascii').splitlines()))
    def get(kind,node,col):
        return np.array([float(r[col]) for r in data if r['kind']==kind and r['node']==node])
    d={s:get('time',s,'i') for s in 'sbcwdefgr'}
    for h in ('LPF','BPF'): d[h]=get('impulse',h,'i')
    d['q']=get('decision','g','i')
    d['t']=get('decision','g','x')
    assert len(d['s'])==640 and np.all(d['s']==d['r'])
    assert np.max(abs(d['c']+d['w']-d['d']))<2e-8
    assert np.allclose(d['t'],np.arange(16)*5+2.4375)
    assert np.allclose(d['q'],(d['g'][19::40]+d['g'][20::40])/2)
    for name in 'sbcwdefgr':
        spec=abs(np.fft.fftshift(np.fft.fft(d[name],1024)))/640
        assert np.allclose(spec,get('spectrum',name,'magnitude'),atol=2e-9)
    return d,get

def chart(k,j,d,get):
    code=CODES[k];ink='#'+COLORS[k]; accent='#BD561F' if k!=2 else '#126685'
    fig=plt.figure(figsize=(146/25.4,63/25.4))
    fig.add_artist(Rectangle((0,0),1,1,transform=fig.transFigure,fill=False,ec='#657888',lw=.75))
    def label(x,y,t,sz=8,**kw):
        fig.text(x,y,t,fontsize=sz,fontproperties=font,**kw)
    sub=CN[j] if j<11 else EX[k]
    label(.024,.908,f'{code}{j+1:02}    {sub}',9.1,color=ink)
    label(.978,.912,f'{IDS[k]}     /     '+('8 kHz     200 Bd' if j!=11 or k!=3 else '1 kHz     90°'),7.8,ha='right')
    axs=[fig.add_axes([.098,y,.868,.267]) for y in (.565,.14)]
    def axes(i,x,y,unit,tag,lim,ticks,c=ink,step=False):
        a=axs[i];a.plot(x,y,color=c,lw=.8,drawstyle='steps-post' if step else 'default')
        a.grid(color='#DBE2E7',lw=.45);a.set_axisbelow(True)
        a.set_xlim(*lim);a.set_xticks(ticks)
        a.yaxis.set_major_locator(MaxNLocator(nbins=3,min_n_ticks=2))
        a.tick_params(pad=1.9,labelsize=7.5)
        a.margins(y=.13)
        a.set_ylabel(tag,labelpad=1,fontsize=7.5)
        a.text(1,-.34,unit,va='top',ha='right',fontsize=7.5,transform=a.transAxes)
        if np.min(y)<0 and np.max(y)>0:a.axhline(0,lw=.43,color='#75838A',zorder=0)
        return a
    if j<11:
        node=NODES[j];x=d[node]
        if node in ('LPF','BPF'):
            axes(0,np.arange(129),x,'n','h[n]',(0,128),range(0,129,16))
            a=axes(1,get('response',node,'x'),get('response',node,'magnitude'),'Hz','|H|',(0,2000),range(0,2001,250))
            a.plot(get('response',node,'x'),get('response',node,'target'),lw=1,ls='--',color=accent)
            a.text(.99,.78,'- -  设计目标',fontproperties=font,color=accent,fontsize=7.6,ha='right',transform=a.transAxes)
            a.set_yticks([0,.5,1])
        else:
            step=node in ('s','r')
            a=axes(0,np.arange(641 if step else 640)/8,np.r_[x,x[-1]] if step else x,'ms',node+'[n]',(0,80),range(0,81,10),step=step)
            if node=='g':a.scatter(d['t'],d['q'],c=accent,s=10,zorder=3)
            if step:a.set_yticks([-1,0,1])
            f=get('spectrum',node,'x')/1000
            axes(1,f,get('spectrum',node,'magnitude'),'kHz','|X| / 640',(-4,4),range(-4,5),accent)
    elif k==0:
        b=np.convolve(d['s'],d['LPF']);n=np.arange(len(b));c=b*np.cos(np.pi*n/4)
        e=np.convolve(c,d['BPF']);g=np.convolve(2*e*np.cos(np.pi*(np.arange(len(e))-64)/4),d['LPF'])
        assert (len(b),len(c),len(e),len(g))==(768,768,896,1024)
        for i,(x,name) in enumerate([(d['s'],'s[n]'),(g,'g[n]')]):
            a=axes(i,np.arange(len(x))/8,x,'ms',name,(0,128),range(0,129,16),step=i==0)
            a.axvline((19.5+i*192)/8,ls='--',color=accent,lw=.9)
            a.text(.99,.08,'t = %.4f ms'%((19.5+i*192)/8),transform=a.transAxes,ha='right',fontsize=7.4,backgroundcolor='white')
    elif k==1:
        for i,w in enumerate([.5,1.5]):
            f=np.fft.fftfreq(129,1/8000)
            h=np.fft.ifft(np.clip((300*w-abs(f))/(200*w),0,1)*np.exp(-2j*np.pi*f*64/8000)).real
            b=np.convolve(d['s'],h,'same')
            a=axes(i,np.arange(640)/8,b,'ms',f'b / {w:g}x',(0,80),range(0,81,10))
            a.plot(np.arange(640)/8,d['s'],ls='--',color=accent,lw=.6,drawstyle='steps-post')
            a.set_ylim(-1.6,1.6)
    elif k==2:
        for i,db in enumerate([12,0]):
            e=np.convolve(d['c']+d['w']*10**((12-db)/20),d['BPF'],'same')
            g=np.convolve(2*e*np.cos(np.pi*np.arange(640)/4),d['LPF'],'same')
            y=.5*(g[19::40]+g[20::40])
            if not i:assert np.allclose(y,d['q'],atol=1e-7)
            else:assert (np.flatnonzero(np.sign(y)!=d['s'][::40])+1).tolist()==[15] and round(y[14],2)==.24
            a=axes(i,np.arange(640)/8,g,'ms',f'{db} dB',(0,80),range(0,81,10))
            a.scatter(d['t'],y,color=accent,s=9,zorder=4)
    else:
        for i,fs in enumerate([8000,2000]):
            t=np.arange(0,.00401,.000005);z=np.arange(int(.004*fs)+1)/fs
            a=axes(i,t*1000,-np.sin(2*np.pi*1000*t),'ms','%g kHz'%(fs/1000),(0,4),np.arange(0,4.1,.5))
            a.scatter(z*1000,-np.sin(2*np.pi*1000*z),s=10,c=accent,zorder=3)
    fig.savefig(SRC/'fig'/f'{code}{j+1:02}.pdf')
    plt.close(fig)


REFS=['[1] 教务处．通讯系统数字仿真课程设计指导书．2025，2—5 页．',
      '[2] 郭肖楠．数字通信计算机仿真课程设计．秋季课件，10—42 页．',
      '[3] 丁玉美等．数字信号处理．第 2 版．西安电子科技大学出版社，2000．',
      '[4] 樊昌信等．通信原理．第 5 版．国防工业出版社，2001．',
      '[5] PSK Lab．数字通信计算机仿真课程设计指导书（扩展版）．2026．']
def head(k,a4=False):
    return r"""\documentclass{article}
\usepackage[paperwidth=WIDTHmm,paperheight=HEIGHTmm,margin=0mm,noheadfoot]{geometry}
\usepackage{fontspec,xeCJK,graphicx,xcolor,amsmath,amssymb}
\setmainfont{Cambria}
\setCJKmainfont{SimSun}
\newCJKfontfamily\hei{Microsoft YaHei}[BoldFont=Microsoft YaHei Bold]
\definecolor{theme}{HTML}{ACCENT}
\definecolor{ink}{HTML}{172B37}
\definecolor{muted}{HTML}{485967}
\definecolor{guide}{HTML}{B3BEC4}
\definecolor{faint}{HTML}{DFE7EB}
\setlength{\parindent}{0pt}
\setlength{\unitlength}{1mm}
\pagestyle{empty}
\topskip=0pt
\newcommand{\sheet}{\clearpage\noindent\begin{picture}(0,0)}
\newcommand{\finish}{\end{picture}\par}
\newcommand{\atp}[3]{\put(#1,-#2){\makebox(0,0)[l]{#3}}}
\newcommand{\midp}[3]{\put(#1,-#2){\makebox(0,0){#3}}}
\newcommand{\rightp}[3]{\put(#1,-#2){\makebox(0,0)[r]{#3}}}
\newcommand{\rulep}[5]{\put(#1,-#2){\color{#5}\rule{#3mm}{#4mm}}}
\newcommand{\words}[2]{\setbox0=\hbox{\fontsize{14}{16}\selectfont #2}\ifdim\wd0>146mm\errmessage{Text wider than line at #1 on page \thepage}\fi\atp{20}{#1}{\color{ink}\box0}}
\newcommand{\eqn}[2]{\setbox0=\hbox{\fontsize{13.6}{15}\selectfont $#2$}\ifdim\wd0>146mm\errmessage{Formula exceeds line}\fi\midp{93}{#1}{\color{theme}\box0}}
\newcommand{\panel}[3]{\put(#1,-#2){\includegraphics[width=146mm,height=63mm]{fig/#3.pdf}}}
\newcommand{\tinytext}[1]{{\hei\fontsize{8.5}{10}\selectfont #1}}
\newcommand{\boldtext}[1]{{\hei\bfseries\fontsize{11}{14}\selectfont #1}}
\newcommand{\writing}[1]{\rulep{20}{#1}{146}{.115}{guide}}
\newcommand{\boxflow}[3]{\put(#1,-#2){\color{theme}\linethickness{.32mm}\framebox(40,12){\boldtext{#3}}}}
\newcommand{\guidebox}[3]{\put(#1,-#2){\color{faint}\linethickness{.14mm}\framebox(40,12){}}}
\begin{document}
\color{ink}
""".replace('WIDTH','210' if a4 else '182').replace('HEIGHT','297' if a4 else '257').replace('ACCENT',COLORS[k])
def txt(s):
    return s.replace('γ',r'\ensuremath{\gamma}').replace('%',r'\%').replace('&',r'\&').replace('_',r'\_').replace('N₀',r'\ensuremath{N_0}').replace('−',r'\ensuremath{-}').replace('→',r'\ensuremath{\rightarrow}').replace('≈',r'\ensuremath{\approx}').replace('×',r'\ensuremath{\times}').replace('π',r'\ensuremath{\pi}').replace('σ',r'\ensuremath{\sigma}').replace('≥',r'\ensuremath{\geq}').replace('≤',r'\ensuremath{\leq}').replace('φ',r'\ensuremath{\phi}').replace('τ',r'\ensuremath{\tau}').replace('∞',r'\ensuremath{\infty}')
def wrap(s):
    def width(a):
        return sum(1 if ord(t)>127 else .59 if t not in ' .il1,' else .34 for t in a)
    toks=re.findall(r'[0-9a-zA-Z]+(?:[./][0-9a-zA-Z]+)*|.',s)
    line='　　';lines=[]
    for q,token in enumerate(toks):
        add=1 if q+1<len(toks) and toks[q+1] in '》）】。、．，：？；％”！' else 0
        if width(line+token)+add>27.1 and token not in '。、，）》；”！：？':
            while line.endswith(('《','（','“','[')):
                token=line[-1]+token;line=line[:-1]
            lines.append(line.rstrip());line=token.lstrip()
        else:line+=token
    if line.strip():lines.append(line)
    return lines
def flow(hand):
    out=[]
    for n,L in enumerate(['四位十进制数','BCD 与极性映射','发送低通','乘载波','叠加白噪声','接收带通','相干混频','接收低通','抽样与译码']):
        i,j=divmod(n,3);x=20+(j if i!=1 else 2-j)*53;y=51+i*21
        out.append(('\\guidebox' if hand else '\\boxflow')+f'{{{x}}}{{{y}}}{{{L}}}')
        if not hand and n!=8:
            if j==2:out.append(fr'\put({x+20},-{y}){{\vector(0,-1){{9}}}}')
            elif i==1:out.append(fr'\put({x},-{y-6}){{\vector(-1,0){{13}}}}')
            else:out.append(fr'\put({x+40},-{y-6}){{\vector(1,0){{13}}}}')
    return out
def section(k,num,name,hand):
    code=CODES[k]
    h=[r'\sheet']
    if hand:
        h+=[r'\writing{30}',r'\rulep{20}{238}{146}{.1}{guide}',r'\midp{93}{243}{\color{guide}\tinytext{'+code+f'  /  {num:02}'+'}}']
    else:
        h+=[r'\atp{20}{14}{\color{theme}\tinytext{燕山大学　数字通信计算机仿真课程设计}}',
            r'\rightp{166}{14}{\color{theme}\tinytext{'+TITLES[k]+'}}',r'\rulep{20}{18}{146}{.35}{theme}',
            r'\atp{20}{27.5}{\color{theme}\hei\bfseries\fontsize{17}{19}\selectfont '+(f'{num:02}　' if num else '')+name+'}',
            r'\rulep{20}{238}{146}{.15}{guide}',
            r'\atp{20}{243}{\color{muted}\tinytext{BPSK　/　频率采样法　　示例 '+IDS[k]+'}}',
            r'\rightp{166}{243}{\color{theme}\boldtext{'+code+('　%02d'%num if num else '　目录')+'}}']
    return h
def book(k,hand=False):
    code=CODES[k]
    content=(HERE/(code+'.txt')).read_text(encoding='utf8').strip().split('## ')[1:]
    assert len(content)==17
    pages=[p.strip().splitlines() for p in content]
    doc=[head(k),r'\sheet\put(0,-257){\includegraphics[width=182mm,height=257mm]{cover.pdf}}\finish']
    doc+=section(k,0,'目录',hand)
    for i,(name,*_) in enumerate(pages,1):
        y=44+(i-1)*11
        if hand:doc.append(fr'\writing{{{y+2.8}}}')
        else:
            doc+=[fr'\atp{{20}}{{{y}}}{{\color{{theme}}\boldtext{{{i:02}}}}}',
                  fr'\atp{{31}}{{{y}}}{{\fontsize{{13.5}}{{15}}\selectfont {name}}}',
                  fr'\rulep{{141}}{{{y}}}{{13}}{{.12}}{{guide}}',fr'\rightp{{166}}{{{y}}}{{\boldtext{{{i}}}}}']
    doc.append(r'\finish')
    for i,(name,*body) in enumerate(pages,1):
        fig=4<=i<=9
        doc+=section(k,i,name,hand)
        n=6 if fig else 13 if i==2 else 21
        if fig:
            for h in range(2):
                serial=(i-4)*2+1+h
                no=f'{code}{serial:02}'
                cap=body.pop(0)
                if hand:
                    doc += [fr'\put(20.07,-{96.93+h*72})' + r'{\color{guide}\linethickness{.14mm}\framebox(145.86,62.86){\tinytext{'+no+r'　146 mm × 63 mm}}}',fr'\writing{{{104+h*72}}}']
                else:
                    doc+=[fr'\panel{{20}}{{{97+h*72}}}{{{no}}}',fr'\midp{{93}}{{{101+h*72}}}'+r'{\color{theme}\hei\fontsize{10}{12}\selectfont '+f'图 {serial+1}　'+txt(cap)+'}']
        if i==2:doc+=flow(hand)
        if i==2:
            cap=body.pop(0)
            if hand:doc.append(r'\writing{109.5}')
            else:doc.append(r'\midp{93}{106}{\color{theme}\hei\fontsize{10}{12}\selectfont '+'图 1　'+txt(cap)+'}')
        if i==17:n=10
        ys=[(229 if fig else 224)-9*(n-1-h) for h in range(n)] if i!=17 else [44+h*9 for h in range(n)]
        entries=[]
        for p in body:
            if not p:continue
            if entries and n>=13 and p[0]!='=' and not entries[-1][1].startswith(r'\color{theme}\boldtext'):
                entries.append(('skip',''))
            if p[0]=='=': entries.append(('eqn',p[1:]))
            elif p[0]=='>':entries.append(('words',r'\color{theme}\boldtext{'+txt(p[1:])+'}'))
            else:entries.extend(('words',txt(t)) for t in wrap(p))
        while len(entries)>n and ('skip','') in entries:entries.remove(('skip',''))
        if len(entries)>n:raise ValueError((code,i,name,len(entries),n,entries[-2:]))
        if not hand:print(f'{code}{i:02} {len(entries)}/{n}')
        if hand:doc.extend(fr'\writing{{{y+3}}}' for y in ys)
        else:
            for y,(typ,t) in zip(ys,entries):
                if typ!='skip':doc.append('\\'+typ+f'{{{y}}}{{{t}}}')
        if i==17:
            if hand:doc.extend(fr'\writing{{{137+9*h}}}' for h in range(11))
            else:
                doc.append(r'\atp{20}{134}{\color{theme}\boldtext{参考文献}}')
                for j,ref in enumerate(REFS):
                    l=ref.rfind('．',0,-1)
                    if j<2:l=ref.find('．',9)
                    if j==4:l=ref.find('（')-1
                    for q,v in enumerate([ref[:l+1],ref[l+1:]]):
                        doc.append(fr'\atp{{{20+q*7}}}{{{143+18*j+9*q}}}{{\fontsize{{12.5}}{{14}}\selectfont {v}}}')
        doc.append(r'\finish')
    return '\n'.join(doc+[r'\end{document}'])
def cuts(k,a4):
    count=4 if a4 else 3
    doc=[head(k,a4)]
    x=32 if a4 else 18
    for p in range(12//count):
        doc.extend([r'\sheet',fr'\atp{{{x}}}{{10}}{{\color{{theme}}\tinytext{{{CODES[k]}　{TITLES[k]}　/　裁切图　{p+1} · {12//count}}}}}',
                    fr'\rulep{{{x+96}}}{{9.5}}{{50}}{{.3}}{{ink}}',fr'\rightp{{{x+94}}}{{9.5}}{{\tinytext{{50 mm}}}}'])
        for j in range(count):
            y=15+j*70 if a4 else 20+j*76
            pic=f'{CODES[k]}{p*count+j+1:02}'
            doc.append(fr'\panel{{{x}}}{{{y+63}}}{{{pic}}}')
        if not a4:doc.append(r'\midp{91}{243}{\tinytext{单面打印　/　实际大小 100\%　/　沿外框裁切　146 mm × 63 mm}}')
        doc.append(r'\finish')
    return '\n'.join(doc+[r'\end{document}'])


def run():
    global EXE
    EXE=ROOT/(sys.argv[1] if len(sys.argv)>1 and not sys.argv[1].startswith('--') else 'build/studio/psklab_check.exe')
    (SRC/'fig').mkdir(exist_ok=True,parents=True);OUT.mkdir(exist_ok=True,parents=True)
    (SRC/'cover.pdf').write_bytes((HERE/'cover.pdf').read_bytes())
    for k,code in enumerate(CODES):
        assert (HERE/(code+'.txt')).is_file()
        if '--reuse' not in sys.argv:
            d,g=load_data(k)
            for j in range(12):chart(k,j,d,g)
        for typ,body in [('model',book(k)),('write',book(k,True)),('cut',cuts(k,False)),('a4',cuts(k,True))]:
            (SRC/f'{code}-{typ}.tex').write_text(body,encoding='utf-8')
if __name__=='__main__':run()
