"""Validate actual XeLaTeX output, then assemble handouts without rescaling."""
from zipfile import ZipFile, ZIP_DEFLATED
import shutil
import pymupdf as pdf
from build import HERE, SRC, OUT, CODES, TITLES, IDS, mm

types = {'model': ('01-B5图文参考', 19), 'write': ('02-B5手写横线', 19),
         'cut': ('03-B5裁切图', 4), 'a4': ('04-A4裁切图', 3)}

def near(x,y):
    assert abs(x-y)<.02, (x,y)

def validate(letter, kind, d):
    assert len(d)==types[kind][1]
    w,h=(210,297) if kind=='a4' else (182,257)
    serial=0
    for idx,p in enumerate(d):
        near(p.rect.width/mm,w)
        near(p.rect.height/mm,h)
        if kind in ('write','model') and idx==0:
            assert '指导教师' in p.get_text()
            continue
        text=p.get_text()
        assert '\ufffd' not in text
        if kind=='model':
            assert len(text)>65 and IDS[CODES.index(letter)] in text
            if idx==18:assert all('['+str(i)+']' in text for i in range(1,6))
        if kind=='write' and not 5<=idx<=10:
            assert len(text.strip())<=12
        if kind in ('model','write') and not 5<=idx<=10:continue
        rects=[tuple(round(x/mm,3) for x in g['rect']) for g in p.get_drawings()]
        if kind=='write':
            rows=[y for x,y,a,b in rects if a-x>145]
            cols=[x for x,y,a,b in rects if b-y>62]
            for top in (34,106):
                for y in (top,top+63):near(min(rows,key=lambda v:abs(v-y)),y)
                for x in (20,166):near(min(cols,key=lambda v:abs(v-x)),x)
            for y in (187,196,205,214,223,232):
                assert any(abs(v-y)<.1 for v in rows)
            count=2
        else:
            count,x,y,dy={'model':(2,20,34,72),'cut':(3,18,20,76),'a4':(4,32,15,70)}[kind]
            boxes=sorted(set(r for r in rects if r[2]-r[0]>145 and r[3]-r[1]>62))
            assert len(boxes)==count,(letter,kind,idx,boxes)
            for j,(left,top,right,bottom) in enumerate(boxes):
                near(left,x);near(top,y+j*dy);near(right-left,146);near(bottom-top,63)
            if kind!='model':assert any(abs(a-x0-50)<.01 for x0,y0,a,b in rects)
        for _ in range(count):
            serial+=1
            assert letter+f'{serial:02}' in text,(letter,kind,idx,serial)
    assert serial==12

def package():
    OUT.mkdir(exist_ok=True,parents=True)
    files=[]
    bundles={k:pdf.open() for k in ['参考合订','手写含B5裁图']}
    toc={k:[] for k in bundles}
    for code,title in zip(CODES,TITLES):
        sub=OUT/(code+'-'+title)
        sub.mkdir(exist_ok=True)
        for kind,(name,n) in types.items():
            src=SRC/f'{code}-{kind}.pdf'
            with pdf.open(src) as d:
                validate(code,kind,d)
                if kind!='a4':
                    key='参考合订' if kind=='model' else '手写含B5裁图'
                    obj=bundles[key]
                    toc[key].append([1,code+'　'+title+'　'+name,len(obj)+1])
                    obj.insert_pdf(d)
                dest=sub/(code+'-'+name+'.pdf')
                shutil.copyfile(src,dest)
                files.append(dest)
        print(code,title,'verified')
    local=OUT/'合订与源码'
    local.mkdir(exist_ok=True)
    for key,obj in bundles.items():
        obj.set_toc(toc[key])
        obj.save(local/(key+'.pdf'),garbage=4,deflate=True)
        obj.close()
    with ZipFile(local/'XeLaTeX源码.zip','w',compression=ZIP_DEFLATED) as z:
        for f in sorted(SRC.glob('[ABCD]-*.tex'))+[SRC/'cover.pdf']+sorted((SRC/'fig').glob('*.pdf')):
            z.write(f,f.relative_to(SRC))
        for file in HERE.glob('*'):
            if file.suffix in ('.py','.md','.txt','.ps1','.pdf'):z.write(file,'docs/b5-reports/'+file.name)
    for f in ['参考合订.pdf','手写含B5裁图.pdf']:
        with pdf.open(local/f) as d:assert len(d)==(76 if f.startswith('参考') else 92)
    guide=OUT/'打印说明.txt'
    shutil.copyfile(HERE/'打印说明.txt',guide)
    with ZipFile(local/'B5课设四份打印包.zip','w',compression=ZIP_DEFLATED) as z:
        for f in files+[guide]:z.write(f,f.relative_to(OUT))
    print('16 PDFs, 48 panels, 2 full booklets checked.')

if __name__=='__main__':
    package()
