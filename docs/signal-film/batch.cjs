// Separate processes keep the Skia surface and the encoder local to each worker.
const fs=require('node:fs'),path=require('node:path'),{spawn}=require('node:child_process'),{once}=require('node:events');
const root=path.resolve(process.argv[2]),book=JSON.parse(fs.readFileSync(path.join(root,'timing.json'),'utf8'));
let ids=process.argv.slice(3).map(Number);
if(!ids.length)ids=book.map((_,n)=>n);
if(ids.some(i=>!book[i]))throw Error('Bad chapter index');
const jobs=Number(process.env.PSK_VIDEO_JOBS||3);
if(!Number.isInteger(jobs)||jobs<1||jobs>8)throw Error('PSK_VIDEO_JOBS must be 1 to 8');
async function worker(){
  while(ids.length){
    const i=ids.shift();
    const proc=spawn(process.execPath,[path.join(__dirname,'render.cjs'),root,'film',String(i)],{stdio:'inherit',windowsHide:true});
    const [code]=await once(proc,'exit');
    if(code)throw Error('Chapter '+i+' failed: '+code);
  }
}
fs.writeFileSync(path.join(root,'list.txt'),book.map(ch=>"file '"+ch.id+".mp4'\n"+(ch.way?"duration "+(ch.frames/30).toFixed(9)+"\n":"")).join(''));
Promise.all(Array.from({length:jobs},worker)).catch(e=>{ids.length=0;console.error(e);process.exitCode=1});
