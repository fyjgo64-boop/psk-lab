"""Publish a text equivalent of the timed lessons, with links back to the actual C++ sources."""
from pathlib import Path
import sys
import json

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BASE = Path(sys.argv[1]).resolve()
assert BASE.drive.upper()=='D:' and ROOT.drive.upper()=='D:'
VIDEOS=ROOT/'output/video'
part_names={'receiver':'02_Receiver','packets':'03_Packets','media':'04_Media','services':'05_Services'}
def stamp(frame):
    m,s=divmod(frame//30,60)
    return f'{m:02}:{s:02}'
def write(p,lines):
    p.write_text('\n'.join(lines).rstrip()+'\n',encoding='utf8',newline='\n')
def ref(beat):
    name, pos = beat['location']['origin'].split('  L')
    path='include/psklab' if beat['ref'].startswith('obs:') else 'src'
    line=(ROOT/path/name).read_text(encoding='utf8').splitlines()[int(pos)-1].strip()
    assert line.startswith(beat['location']['fragment'].rstrip('…')), (name, pos)
    return f'[{name} 第 {pos} 行](../../../{path}/{name}#L{pos})'
links=['# PSK Lab 业务动画分章索引','','四部共 44 分 33 秒。时间码从各自影片开头起算，向下取到整秒。点击章节标题可读逐句讲解、手算式和对应源码。','',
       '[手推练习与解答](README.md) · [五部连播清单](../../../output/video/PSK_Lab_Course.m3u8)','']
playlist=['#EXTM3U','#EXTINF:1040,01  机器怎样收回 3199','PSK_Lab_3199_Machine.mp4']
for key,suffix in part_names.items():
    book=json.loads((BASE/key/'timing.json').read_text(encoding='utf8'))
    movie=f'PSK_Lab_{suffix}.mp4'
    num=suffix[:2]
    title=book[0]['film'].split(' · ')[-1]
    frames=sum(x['frames'] for x in book)
    video=f'../../../output/video/{movie}'
    assert (VIDEOS/movie).is_file() and (VIDEOS/movie).stat().st_size<100*1024**2
    playlist.extend([f'#EXTINF:{round(frames/30)},{num}  {title}',movie])
    links.extend([f'## [{num}　{title}]({video})','','| 起点 | 问题 | 第一个执行位置 |','|---|---|---|'])
    body=[f'# {num}　{title}','','[播放本片]('+video+') · [分章索引](index.md) · [手推练习](README.md)','',
          '每段先读问题，再看式子。标出的读数按展示精度舍入，复算时保留未舍入值。','']
    for i,ch in enumerate(book,1):
        anchor=f's{i:02}'
        when=stamp(ch['start'])
        links.append(f"| {when} | [{ch['title']}]({key}.md#{anchor}) | {ref(ch['steps'][0])} |")
        body.extend([f'<a id="{anchor}"></a>','',f"## {i:02}　{ch['title']}",'',f"{when}　{ch['legend']}",''])
        for step in ch['steps']:
            at=stamp(ch['start']+step['start'])
            label=step['label'].replace('｜','　')
            body.extend([f'### {at}　{label}','',step['text'][0],'','$$',step['math'],'$$','',
                         *step['text'][1:],'',f"**{step['stat'][0]}**　{step['stat'][1]}　·　{ref(step)}",''])
    links.append('')
    write(HERE/(key+'.md'),body)
write(HERE/'index.md',links)
write(VIDEOS/'PSK_Lab_Course.m3u8',playlist)
