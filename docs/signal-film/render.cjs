const fs=require('node:fs'),path=require('node:path'), {spawn}=require('node:child_process'),{once}=require('node:events');
const VIDEO=path.resolve(process.argv[2]);
const scene=require('./scene.cjs');
const film=JSON.parse(fs.readFileSync(path.join(VIDEO,'timing.json'),'utf-8'));
const input=JSON.parse(fs.readFileSync(path.join(VIDEO,'signal.json'),'utf-8'));
const make=process.argv[3];
let ids=process.argv.slice(4).map(Number);
if(!ids.length)ids=film.map((_,j)=>j);
async function episode(index){
    let reel=film[index];
    const out=path.join(VIDEO,reel.id);
    const draw=await scene.setup(VIDEO,film,input,index,make==='preview');
    if(make==='preview'){
        for(let i of [0,1,2]){
            let s=reel.steps[i], f=s.start+Math.round(s.frames*.59);
            fs.writeFileSync(out+i+'.png',draw(f).toBuffer('image/png'));
        }
        return;
    }
    let max=make==='test'?90:reel.frames;
    const dest=make==='test'?out+'.test.mp4':out+'.mp4';
    const ff=spawn('ffmpeg',['-y','-hide_banner','-loglevel','error','-threads','1','-f','rawvideo','-pix_fmt','rgba','-s','1920x1080','-r','30','-i','pipe:0','-an','-vf','scale=in_range=full:out_range=tv:out_color_matrix=bt709,format=yuv420p','-c:v','libx264','-threads','3','-preset','veryfast','-crf',reel.way?'20':'15','-tune','animation','-g',reel.way?'180':'90','-colorspace','bt709','-color_primaries','bt709','-color_trc','bt709',dest],{stdio:['pipe','inherit','inherit'],windowsHide:true});
    const end=once(ff,'close'),t=Date.now();
    for(let f=0;f<max;f++){
        let frame=draw(f).data();
        if(!ff.stdin.write(frame))await once(ff.stdin,'drain');
    }
    ff.stdin.end();
    let [code]=await end;
    if(code)throw new Error('ffmpeg '+code);
    console.log(index,reel.id,max,'frames',Math.round(1000*max/(Date.now()-t)),'fps',fs.statSync(dest).size);
}
(async()=>{for(const n of ids)await episode(n)})().catch(e=>{console.error(e);process.exit(1)});
