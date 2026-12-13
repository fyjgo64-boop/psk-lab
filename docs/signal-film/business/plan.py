"""Build lesson timelines from real signal traces and checked experiment records."""
import csv
import json
import sys
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
DATA = ROOT / 'docs/data'
WORK = Path(sys.argv[1]).resolve()
assert WORK.drive.upper() == 'D:'
series = sys.argv[2]
OUT = WORK / series
OUT.mkdir(parents=True, exist_ok=True)
names = {
    'receiver': ('02  同步与计算', '星座为什么会转，接收机怎样追上它', '分组 星座 失步 导频 捕获 跟踪 判决 扫描 线程 分块 核验 复盘'),
    'packets': ('03  文件链路', '最后的 434 字节怎样穿过三条链路', '封帧 纠错 成形 正交 前缀 训练 选阶 均衡 反馈 白化 拒收 落盘'),
    'media': ('04  连续音视频', '一帧画面怎样按时到达屏幕', '输入 编码 采集 时钟 封装 预算 调速 切换 解码 呈现 对齐 验收'),
    'services': ('05  业务与复现', '多种业务共用一条信道，故障怎样回放', '移动 衰落 分片 排队 调度 过载 仪器 资源 日志 归档 同步 复盘'),
}
part, title, nav = names[series]
files = dict(s='simulation', d='dsp', u='cuda_backend.cu', c='check', l='link', r='radio',
             f='transfer_page', p='pdf_preview', h='../include/psklab/link.hpp', g='experiments',
             m='media', b='bilibili_live', a='audio_capture', k='camera_capture', q='video_quality',
             v='live_page', w='stream', y='av_playback', n='native_preview', t='av_container',
             j='services', i='observation', z='signal_panel', e='experiment', x='replay',
             o='system_probe', rb='resources', rt='resource_trace', dg='diagnostics', ep='experiment_page',
             vc='video_compare', sh='stream.hpp', sp='services_page', rp='resource_panel', win='window', obs='../include/psklab/observation.hpp')
def locate(ref):
    if ref.startswith('~'):
        return dict(origin='教学推算',fragment=ref[1:])
    key, number = ref.split(':')
    name = files[key]
    path = ROOT / 'src' / (name if '.' in name else name+'.cpp')
    raw = path.read_text(encoding='utf8').splitlines()[int(number)-1].strip()
    assert len(raw) > 3, (ref, raw)
    return dict(origin=f'{path.name}  L{number}', fragment=raw if len(raw)<=51 else raw[:49]+'…')

book = []
for section in (HERE/(series+'.txt')).read_text(encoding='utf8').strip().split('\n\n'):
    header, *beats = section.splitlines()
    ident, stage, heading, legend, call, view = header.split('@')
    assert len(beats) == 3 and ident.isalpha(), header
    steps = []
    for row in beats:
        label, math, ref, words, stat = row.split('@')
        sentences = words.split('^')
        assert 1 <= len(sentences) <= 2 and max(map(len,sentences)) <= 68, row
        assert '｜' in label and len(stat.split('|')) == 2, row
        steps.append(dict(label=label,math=math,ref=ref,location=locate(ref),text=sentences,stat=stat.split('|')))
    book.append(dict(id=ident,part=part,stage=int(stage),title=heading,legend=legend,call=call,
                     view=view,way=nav.split(),film='PSK Lab · '+part+' · '+title,xlabel='',steps=steps))
assert len({ch['id'] for ch in book}) == len(book)
assert sorted(set(ch['stage'] for ch in book)) == list(range(12))
def rows(path):
    with path.open(encoding='utf-8-sig',newline='') as f:
        yield from csv.reader(f)
tr = defaultdict(list)
for kind, key, *vals in rows(WORK/'probe.csv'):
    tr[kind+key].append([float(s) for s in vals])
def save(name, obj):
    (OUT/name).write_text(json.dumps(obj,ensure_ascii=False,allow_nan=False),encoding='utf8')
source = {}
if series == 'receiver':
    assert [tr['summary'+k][0][0] for k in ('4off','4on','8off','8on')] == [1008,0,1014,0]
    assert abs(tr['summary4on'][0][1]-7.013449) < 1e-6
    assert tr['point4on'][0][6] == 2830.5 and tr['point4on'][0][1] == 3
    sync = list(rows(WORK/'sync.csv'))[1:]
    assert [int(x[-3]) for x in sync] == [1008,0,1029,0,1015,1021,1014,0,1032,1,1002,1059]
    assert float(sync[1][14]) == 131.375
    ber = list(rows(WORK/'sweep.csv'))[1:]
    assert len(ber)==28 and [int(x[3]) for x in ber[:7]] == [2371,1588,678,132,4,0,0]
    source['ber'] = [[float(x[4]) or float(x[5]) for x in ber[i:i+7]] for i in range(0,28,7)]
    source['perf'] = [float(x[2]) for x in list(rows(DATA/'course-defense/cpu-cuda.csv'))[1:]]
    assert source['perf'][::4] == [.4917,284.5825]
    source.update({k:v for k,v in tr.items() if k.startswith('point')})
elif series == 'packets':
    assert [tr['frame'+str(i)][0][:3] for i in range(5)] == [[1,n,14560] for n in (14696,16320,4616,5096)]+[[0,32936,14560]]
    assert tr['frame3'][0][-2:]==[16,20] and tr['frame4'][0][3:6]==[5626,1810,0]
    source.update({k:v for k,v in tr.items() if k.startswith(('tone','decision','node'))})
    assert source['node01'][80:96]==source['node01'][144:160]
    assert 29*1024+434 == json.loads((DATA/'course-defense/real-media.json').read_text())['pdf_round_trip']['payload_bytes']
    test = json.loads((DATA/'ofdm37/results.json').read_text())['controls']
    assert [test[k]['packets'][0]['batch4096']['rejected'] for k in ('before','pn-only')]==[2,0]
    sample = next(x for x in rows(DATA/'ofdm37/decisions.csv') if x[:3]==['before','9','-16'])
    assert sample[3:5]==['0','1']
    source['old'] = list(map(float,sample[5:9]))+[0.,0.]
elif series == 'media':
    camera = json.loads((DATA/'m8-sync.json').read_text())['records'][:10]
    source['cam']=[[r['capture_size'][1],r['capture_fps']] for r in camera]
    assert camera[4]['capture_size']==[1280,720] and camera[9]['capture_size']==[1920,1080]
    cold = json.loads((DATA/'course-defense/preview-window-recheck.json').read_text())['runs']
    source['drops']=[[cold[k]['presented_frames'],cold[k]['preview_queue_drops']]
                     for k in ['original_offscreen','old_window_cold','fixed_window_cold']]
    assert source['drops']==[[116,64],[111,69],[180,0]]
    assert cold['fixed_window_longer']['presented_frames']==900
    test=json.loads((DATA/'ofdm37/results.json').read_text())
    source['profiles']=[[r['decoded_frames'],r['quality']['ssim'],r['quality']['psnr_db']] for r in test['recordings']]
    assert [x[0] for x in source['profiles']]==[11242,22484,22484,22484,44968]
    assert test['totals']['packet_frames']==854705 and test['totals']['packet_errors']==0
elif series == 'services':
    source.update(mobile=tr['mobile0'],node=tr['node03'])
    assert len(source['mobile'])==401
    assert len(source['node'])==512
    import numpy as np
    service=list(rows(DATA/'m9-services.csv'))[1:]
    assert all(int(x[6])==int(x[7])+int(x[10])+int(x[11]) for x in service)
    assert [int(service[i][8]) for i in (8,12,16)]==[1,30,30]
    assert [float(service[i][-1]) for i in (12,16)]==[37.568,19.104]
    source['service']=service
    old=json.loads((DATA/'m8-sync.json').read_text())['records']
    assert len(old)==15 and all(x['passed'] for x in old)
    assert sum(x['raw_iq_checked'] for x in old)==290
    source['sync']=[row['replay_p95_ms'] for row in old]
    assert max(source['sync'])==40.625
    n=np.array(tr['noise3'])
    assert len(n)==4096 and abs(np.mean((n*n).sum(axis=1))-.000200214139)<1e-11
    z=n[:,0]+1j*n[:,1]
    w=np.hanning(256)
    cuts=np.lib.stride_tricks.sliding_window_view(z,256)[::128]
    power=np.mean(np.abs(np.fft.fft(w*cuts))**2,axis=0)/(2e6*np.sum(w*w))
    assert cuts.shape==(31,256)
    source['psd']=(10*np.log10(np.fft.fftshift(power))).tolist()
    source['hist']=(np.histogram(z.real/np.sqrt(10**-3.7/2),bins=32,range=(-4,4))[0]*4/len(n)).tolist()
    source['noise']=n[:164].tolist()
save('signal.json',source)
save('lesson.json',book)
