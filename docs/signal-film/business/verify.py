"""Compare the decoded presentation timeline to all 3 reference shots of every chapter."""
import csv
import json
import math
import subprocess
import sys
from pathlib import Path
import numpy as np
from PIL import Image

def check(directory, movie):
    book = json.loads((directory / 'timing.json').read_text(encoding='utf8'))
    info = json.loads(subprocess.check_output(['ffprobe','-v','error','-show_chapters',
                                              '-show_streams','-of','json',movie]))
    assert len(info['chapters']) == len(book)
    video = next(s for s in info['streams'] if s['codec_type']=='video')
    audio = next(s for s in info['streams'] if s['codec_type']=='audio')
    frames = sum(c['frames'] for c in book)
    assert (video['width'],video['height'],video['avg_frame_rate']) == (1920,1080,'30/1')
    assert (video['codec_name'],audio['codec_name'],audio['tags']['language']) == ('h264','aac','zho')
    assert int(video['nb_frames']) == frames and abs(float(audio['duration'])-frames/30)<.034
    todo=[]
    for ch, meta in zip(book,info['chapters']):
        assert meta['tags']['title']==ch['part']+' · '+ch['title']
        assert abs(float(meta['start_time'])-ch['start']/30)<.001
        assert abs(float(meta['end_time'])-(ch['start']+ch['frames'])/30)<.001
        for i,step in enumerate(ch['steps']):
            f=ch['start']+step['start']+math.floor(step['frames']*.59+.5)
            todo.append((f,ch['id']+str(i)))
    select='+'.join(f'eq(n,{f})' for f,_ in todo)
    vf=f"select='{select}',scale=960:540:flags=area,format=gray"
    cmd=['ffmpeg','-nostdin','-v','error','-xerror','-threads','5','-i',movie,'-an',
         '-vf',vf,'-fps_mode','passthrough','-pix_fmt','gray','-f','rawvideo','pipe:1']
    rows=[]
    with subprocess.Popen(cmd,stdout=subprocess.PIPE) as process:
        for f,key in todo:
            raw=process.stdout.read(960*540)
            assert len(raw)==960*540,(key,f)
            img=np.frombuffer(raw,np.uint8).reshape(540,960).astype(float)
            with Image.open(directory/(key+'.png')) as ref:
                delta=np.abs(img-np.array(ref.convert('L').resize((960,540),Image.Resampling.BOX),float))
            areas=[delta[120:460,35:610],delta[130:455,630:935],delta[462:527,30:930]]
            rows.append((key,f,*[float(d.mean()) for d in areas]))
        assert process.stdout.read()==b'' and process.wait()==0
    with (directory/'frame-matches.csv').open('w',encoding='utf8',newline='') as out:
        writer=csv.writer(out)
        writer.writerow(['shot','frame','scene_mae','formula_mae','caption_mae'])
        writer.writerows(rows)
    peak=np.max([r[2:] for r in rows],axis=0)
    print(movie.name,frames,'frames,',len(rows),'shots, max mean pixel difference:',peak,flush=True)
    assert all(peak<6)

if __name__=='__main__':
    check(Path(sys.argv[1]), Path(sys.argv[2]))
