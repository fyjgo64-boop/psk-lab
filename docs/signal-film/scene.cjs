// PSK Lab. Continuous camera, finite sample records and moving readout planes.
// All world geometry is projected into a 1920 x 1080 Skia frame, without a browser.
const {createCanvas,loadImage}=require('@napi-rs/canvas');
const path=require('node:path');
const W=1920,H=1080, pi=Math.PI, tau=2*pi;
const teal='#58ebcf', blue='#72b8ff', gold='#ffb45c', lilac='#bdabff', rose='#ff807d', green='#a9eb81', snow='#eff8ff', muted='#aac0d6', line='#779cb7', hold='#071427';
const L=74, edge=1215;
const {sin,cos,abs,max,min,round}=Math;
const clamp=(x,a=0,b=1)=>max(a,min(b,x));
const ramp=(x,a=0,b=1)=>clamp((x-a)/(b-a));
const mix=(a,b,t)=>a+(b-a)*t;
const smooth=x=>clamp(x)**2*(3-2*clamp(x));
const ease=(t,a=0,b=1)=>smooth(ramp(t,a,b));
const span=(n,fn)=>Array.from({length:n},(_,i)=>fn(i));
const norm=v=>max(1e-8,...v.map(abs));
const fmt=(x,n=3)=>(abs(x)<.5*10**(-n)?0:x).toFixed(n).replace('-','−');
const signed=(x,n=3)=>(x>=.5*10**(-n)?'+':'')+fmt(x,n);
const xy=(p,x=0,y=0)=>[p[0]+x,p[1]+y];
const alpha=(c,v)=>c+round(clamp(v)*255).toString(16).padStart(2,'0');
const canvas=createCanvas(W,H), ctx=canvas.getContext('2d',{alpha:false});
const bg=createCanvas(W,H), brush=bg.getContext('2d');
let book,record,maths,step,t,part,local,play,manual,source,caption,substep,progress;
function box(x,y,w,h,c,r=0,border=''){
  ctx.beginPath();if(r)ctx.roundRect(x,y,w,h,r);else ctx.rect(x,y,w,h);
  if(c){ctx.fillStyle=c;ctx.fill()}
  if(border){ctx.lineWidth=1;ctx.strokeStyle=border;ctx.stroke()}
}
function text(str,x,y,size=24,c=snow,weight=400,align='left',style='ui',width=3000){
  const face=style==='ui'?'"Microsoft YaHei"':style==='num'?'"Consolas","Microsoft YaHei"':'"Segoe UI","Microsoft YaHei"';
  ctx.font=weight+' '+size+'px '+face;ctx.textAlign=align;ctx.textBaseline='middle';
  ctx.fillStyle=c;
  if(manual&&ctx.measureText(str).width>width+3)console.log('fit',record.id,str,round(ctx.measureText(str).width),width);
  ctx.fillText(String(str),x,y,width);
}
function stroke(points,col,w=1,dash=[]){
  if(!points.length)return;
  ctx.beginPath();ctx.moveTo(...points[0]);
  for(let i=1;i<points.length;i++)ctx.lineTo(...points[i]);
  ctx.strokeStyle=col;ctx.lineWidth=w;
  if(dash.length)ctx.setLineDash(dash);
  ctx.stroke();if(dash.length)ctx.setLineDash([]);
}
function poly(points,fill,border=null,w=1){
  ctx.beginPath();ctx.moveTo(...points[0]);for(let i=1;i<points.length;i++)ctx.lineTo(...points[i]);ctx.closePath();
  ctx.fillStyle=fill;ctx.fill();
  if(border){ctx.strokeStyle=border;ctx.lineWidth=w;ctx.stroke()}
}
function dot([x,y],r,fill,outline=null,w=1){
  ctx.beginPath();ctx.arc(x,y,r,0,tau);ctx.fillStyle=fill;ctx.fill();
  if(outline){ctx.strokeStyle=outline;ctx.lineWidth=w;ctx.stroke()}
}
function light(p,col,r=7){
  dot(p,r*2.35,alpha(col,.10));dot(p,r*1.58,alpha(col,.24));dot(p,r,col,hold,1.6);dot(xy(p,-r*.14,-r*.17),r*.42,snow)
}
function tag(str,p,col,align='center',size=23){
  ctx.font='bold '+size+'px "Microsoft YaHei"';
  const width=ctx.measureText(str).width+25;
  const x=p[0]-(align==='left'?0:align==='right'?width:width*.5);
  box(x,p[1]-size*.86,width,size*1.72,'#0b2136',8,alpha(col,.49));
  text(str,x+width/2,p[1],size,col,700,'center')
}
function arrow(a,b,col,width=3,size=12){
  const ang=Math.atan2(b[1]-a[1],b[0]-a[0]);
  stroke([a,b],col,width);
  poly([b,xy(b,-size*cos(ang+.46),-size*sin(ang+.46)),xy(b,-size*cos(ang-.46),-size*sin(ang-.46))],col);
}
function cardData(entries){
  const w=(edge-L-12)/entries.length;
  entries.forEach(([name,value,color],i)=>{
    const x=L+w*i;
    if(i)stroke([[x,845],[x,900]],'#28435c',1.2);
    const a=x+(i===0?6:26);
    text(name,a,848,19,muted,400,'left','ui',w-30);
    text(value,a,886,29,color,700,'left','std',w-34);
  })
}
function subtitle(str){
  let split=str.length;
  if(str.length>37){
    let best=Infinity;
    for(let i=1;i<str.length;i++){
      const d=abs(i-str.length*.5)+('。？！'.includes(str[i-1])?0:'，、'.includes(str[i-1])?2:14);
      if(d<best&&max(i,str.length-i)<36){split=i;best=d}
    }
  }
  if(split===str.length)text(str,960,983,36,snow,500,'center','ui',1740);
  else{
    text(str.slice(0,split),960,958,34.8,snow,500,'center','ui',1720);
    text(str.slice(split),960,1010,34.8,snow,500,'center','ui',1720);
  }
}
function background(){
  const g=brush.createRadialGradient(600,440,10,650,500,1390);
  g.addColorStop(0,'#102d40');g.addColorStop(.45,'#0a1c30');g.addColorStop(1,'#071122');
  brush.fillStyle=g;brush.fillRect(0,0,W,H);
  for(let x=0;x<=W;x+=34)for(let y=0;y<=930;y+=34){brush.fillStyle='rgba(151,196,222,0.105)';brush.fillRect(x,y,1.4,1.4)}
  const shade=brush.createLinearGradient(0,810,0,954);
  shade.addColorStop(0,'#07132400');shade.addColorStop(1,'#060f1e');
  brush.fillStyle=shade;brush.fillRect(0,810,W,H-810);
}
function shell(){
  ctx.drawImage(bg,0,0);
  ctx.lineJoin='round';ctx.lineCap='round';
  const i=book.indexOf(record);
  const logo=[8,19,31,17,9,24,14];
  logo.forEach((v,j)=>stroke([[L+3+j*7,57-v*.5],[L+3+j*7,57+v*.5]],teal,3.8));
  text('PSK LAB',L+67,56,27,snow,700,'left','std');
  stroke([[277,43],[277,70]],alpha(line,.43),1.45);
  const way=record.way||['运行','取位','系数','展开 s','低通 b','调制 c','信道 d','接收 e–g','判决','观测','实验','复盘'];
  for(let j=0;j<way.length;j++){
    const x=325+j*94,now=j===record.stage,col=now?teal:(j<record.stage?'#c2d2df':'#829cb1');
    if(now)box(x-45,35,90,43,alpha(teal,.12),7,alpha(teal,.58));
    text(way[j],x,57,now?21:20.5,col,now?700:400,'center','ui',87);
  }
  stroke([[1410,44],[1410,69]],alpha(line,.48),1.2);
  text(record.part,1649,56,22.5,teal,700,'right','ui',217);
  stroke([[1673,42],[1673,70]],alpha(line,.47),1.3);
  text(('0'+(i+1)).slice(-2)+'  /  '+book.length,1842,58,25,snow,600,'right','num');
  const gap=6,w=(W-2*L+gap)/book.length;
  for(let j=0;j<book.length;j++){
    box(L+j*w,94,w-gap,3.8,j<i?'#45978f':'#24394e',1);
    if(j===i)box(L+j*w,94,max(2,(w-gap)*t),3.8,teal,1);
  }
  text(record.title,L,164,50,snow,700,'left','ui',1710);
  text(record.legend,L+2,233,24,muted,400,'left','ui',1113);
  stroke([[1237,221],[1237,904]],'#2a445e',1.3);
  text('执行位置',1277,234,21.5,muted,500);
  text(record.call,1844,234,25,snow,700,'right','num',444);
  for(let j=0;j<3;j++){
    const beat=record.steps[j],col=[blue,lilac,teal][j];
    const y=267+213*j, started=play-beat.start;
    const shine=j===step?.56+.44*ease(started,0,12):0;
    if(shine) {
      let grad=ctx.createLinearGradient(1261,y,1863,y);
      grad.addColorStop(0,alpha(col,.127*shine));grad.addColorStop(1,alpha(col,.021));
      box(1264,y,596,199,grad,6);
      box(1264,y,5,199,col,3)
    }
    ctx.globalAlpha=j===step?1:started<0?.34:.77;
    const [noun,sub]=beat.label.split('｜');
    text(noun,1290,y+25,22.5,col,700,'left','ui',189);
    const nw=ctx.measureText(noun).width;
    text(sub,1290+nw+18,y+25,21.75,snow,400,'left','ui',553-nw-17);
    const im=maths[j],h=min(64,im.height*.403,im.height*548/im.width),width=h*im.width/im.height;
    ctx.drawImage(im,1290,y+82-h/2,width,h);
    text(beat.origin,1290,y+136,18.8,col,600,'left','num',544);
    text(beat.fragment,1290,y+171,min(20.7,995/beat.fragment.length),'#d2e1f1',400,'left','num',550);
    ctx.globalAlpha=1;
    if(j!==2)stroke([[1275,y+206],[1842,y+206]],'#203b52',1);
  }
  stroke([[L,919],[W-L,919]],'#1d344b',1.5);
  ctx.globalAlpha=.5+.5*ease(progress,0,.054);
  subtitle(caption.phrase);
  ctx.globalAlpha=1;
}
// Orthographic-like pinhole camera. x and depth z span 0..1, y is world height.
function camera(o={}){
  const {wide=875,depth=574,cx=650,cy=543,pitch=.68,yaw=.19+sin(t*pi*1.52-.7)*.063,dist=3250}=o;
  const cp=cos(pitch),sp=sin(pitch),ca=cos(yaw),sa=sin(yaw);
  const P=(x,y,z)=>{
    const X=wide*(x-.5),Z=depth*(z-.5),d=X*sa+Z*ca;
    const k=dist/(dist-d*cp-y*sp);
    return [cx+(X*ca-Z*sa)*k,cy+(d*sp-y*cp)*k];
  };
  return P
}
function grid(P,cols=8,rows=6,plane=0,bg=true){
  if(bg)poly([P(0,plane,0),P(1,plane,0),P(1,plane,1),P(0,plane,1)],'#09223688','#3d607e',1.25)
  for(let i=0;i<=cols;i++)stroke([P(i/cols,plane,0),P(i/cols,plane,1)],alpha(line,i%2?.20:.35),1);
  for(let i=0;i<=rows;i++)stroke([P(0,plane,i/rows),P(1,plane,i/rows)],alpha(line,.245),1.1);
}
function clock(P,values,label=record.xlabel,y=0,shift=0){
  for(let i=0;i<values.length;i++){
    const frac=i/(values.length-1),p=P(frac,y,1);
    stroke([p,xy(p,-1,6)],'#7292ac',1.4);
    text(String(values[i]),p[0]-2,p[1]+22+shift,20.8,muted,500,'center','num')
  }
  const left=P(0,y,1)[1]<P(1,y,1)[1];
  text(label,left?82:1197,796,21.8,muted,400,left?'left':'right','ui',500);
}
function ribbon(P,pts,z,col,w=2.7,opacity=.15,zero=0,dash=[]){
  let path=pts.map(([x,y])=>P(x,y,z));
  if(opacity)poly([...path,P(pts.at(-1)[0],zero,z),P(pts[0][0],zero,z)],alpha(col,opacity));
  if(!dash.length)stroke(path,alpha(col,.085),w*3.4);
  stroke(path,col,w,dash);
}
function slab(P,x,h=85,col=gold,z0=0,z1=1,down=h){
  poly([P(x,h,z0),P(x,h,z1),P(x,-down,z1),P(x,-down,z0)],alpha(col,.074),alpha(col,.34),1.05);
  stroke([P(x,0,z0),P(x,0,z1)],alpha(col,.76),1.6,[6,5]);
}
function named(P,z,label,color,pos=0){
  const p=P(0,pos,z);
  stroke([xy(p,-14,0),p],color,2.1);
  text(label,p[0]-23,p[1],22,color,700,'right','ui',max(70,p[0]-53));
}
function head(P,x,y,z,c=gold,r=6){
  const b=P(x,0,z),a=P(x,y,z);
  stroke([a,b],alpha(c,.9),2);
  light(a,c,r);return a
}
function rvalues(v,mag=1,stairs=false){
  const last=v.length-1;
  if(stairs)return v.flatMap((y,i)=>[[i/(last+1),y*mag],[(i+1)/(last+1),y*mag]]);
  return v.map((y,i)=>[i/last,mag*y])
}
function lanes(series,opts={}){
  const total=series.length, multiple=total>4;
  let {P=camera(multiple?{depth:564,pitch:.755,cy:526,cx:670,yaw:.114+.042*sin(t*4-.9)}:{depth:548,pitch:.595,cy:515,cx:674}),ticks=[0,20,40,60,80],u=part,
       amp=multiple?35:85,spectral=false,xname=record.xlabel,mark=true}=opts;
  grid(P,ticks.length-1,multiple?total-1:6);
  const z0=spectral?.18:multiple?0:.10,z1=multiple?.96:spectral?.99:.83;
  if(mark)slab(P,u,amp*1.2,gold,z0,z1,spectral?10:amp);
  series.forEach(([label,v,col,sc,flags={}],j)=>{
    const z=mix(z0,z1,j/(total-1));
    named(P,z,label,col);
    stroke([P(0,0,z),P(1,0,z)],alpha(col,.34),1.4);
    const scale=amp/(sc||norm(v));
    if(flags.under)ribbon(P,rvalues(flags.under,scale),z,'#d9e4f5',1.7,0,0,[6,5]);
    if(flags.stems){
      v.forEach((y,i)=>{
        const x=i/(v.length-1);stroke([P(x,0,z),P(x,y*scale,z)],alpha(col,.79),1.75);dot(P(x,y*scale,z),3,col)
      });
    }else ribbon(P,rvalues(v,scale,flags.step),z,col,flags.width||(multiple?1.85:2.65),flags.fill||.15);
    const i=clamp(round((v.length-1)*u),0,v.length-1);
    if(mark)head(P,i/(v.length-1),v[i]*scale,z,gold,multiple?4.55:6.9);
    if(flags.more)flags.more(P,z,scale);
  });
  clock(P,ticks,xname,0,multiple?22:0);
  return P;
}
function slice(v,a,b){return v.slice(a,b+1)}
const bits='0011000110011001';
function over(){
  const S=source;
  const u=step===0?.90*ease(local,.01,.84):step===1?mix(.90,580/639,ease(local,0,.25)):580/639;
  lanes([['s   基带',S.s,teal],['b   低通',S.b,blue],['c   调制',S.c,lilac],['d   信道',S.d,gold],['e   带通',S.e,blue],['f   解调',S.f,lilac],['g   低通',S.g,teal],['r   重构',S.r,green],['w   噪声',S.w,rose]],{u});
  const n=round(u*639);
  cardData([['主波形与额外波形','7 + 2 = 9',snow],['下标 n = '+n,fmt(n/8,3)+' ms',gold],['重构 r[n]',signed(S.r[n],0),green],['噪声 w[n]',signed(S.w[n],6),rose]])
}
function prism(P,start,end,height,z0,z1,c,vis=1){
  const a=P(start,0,z1),b=P(end,0,z1),d=P(start,height,z1),e=P(end,height,z1),q=P(end,height,z0),r=P(start,height,z0);
  poly([r,q,e,d],alpha(c,.72*vis),alpha(c,.87),1.3);
  poly([q,e,b,P(end,0,z0)],alpha(c,.21*vis),alpha(c,.75),1.1);
  poly([a,b,e,d],alpha(c,.42*vis),alpha(c,.92),1.35);
}
function encode(){
  const P=camera({wide:1010,depth:350,pitch:.34,yaw:.25-.37*ease(t),cy:534,cx:629});
  grid(P,16,4);
  const idx=step===2?14:step===1?min(14,12+Math.floor(3*ease(local,.02,.64))):min(12,Math.floor(13*ease(local,.0,.56)));
  for(let j=0;j<4;j++){
    const p=P((j+.5)/4,165,0);
    text('3199'[j],p[0],p[1]-9,49,j===Math.floor(idx/4)?teal:snow,700,'center','num');
    stroke([P(j/4+.018,139,0),P((j+1)/4-.018,139,0)],alpha(muted,.54),1.6);
  }
  for(let i=0;i<16;i++){
    const x=(i+.5)/16,s=(bits[i]==='0'?-1:1),c=s<0?gold:teal;
    const wave=clamp(.3+.7*ease(part*12-i*.46+1,0,1));
    prism(P,x-.023,x+.023,s*111*wave,.22,.68,c,i===idx?1:.71);
    const top=P(x,s*111*wave,.68);
    text(bits[i],top[0],top[1]-(s>0?48:24),28,c,700,'center','num');
    const ix=P(x,-137,1);text(i+1,ix[0],ix[1]+22,21,i===idx?teal:muted,600,'center','num');
    if(i===idx){light(P(x,0,.68),snow);stroke([P(x,0,.68),P(x,-134,1)],'#ffefd1',1.5,[3,4])}
  }
  text('位序，从 1 开始',1183,789,22,muted,400,'right');
  const n=Number('3199'[Math.floor(idx/4)]),b=3-idx%4;
  cardData([['当前整数',String(n),snow],['右移 '+b+' 位',n+' >> '+b+'  =  '+(n>>b),blue],['取最低位',(n>>b)+' & 1  =  '+bits[idx],gold],['写入发送比特','sent['+idx+']  =  '+bits[idx],teal]])
}
function branches(){
  const tt=span(481,i=>.02*i/480),bit=x=>x<.010?0:1;
  const parts=[tt.map(x=>bit(x)*cos(tau*1000*x)),tt.map(x=>cos(tau*(bit(x)?1100:900)*x)),tt.map(x=>(2*bit(x)-1)*cos(1000*tau*x))];
  const u=ease(local,.01,.95);
  lanes([['ASK',parts[0],blue],['FSK',parts[1],lilac],['BPSK',parts[2],teal]],{ticks:[0,5,10,15,20],amp:69,u,mark:true});
  cardData([['码元序列','0     0     1     1',snow],['载波振幅',u<.5?'0':'1',blue],['载波频率',u<.5?'900 Hz':'1100 Hz',lilac],['载波相位',u<.5?'180°':'0°',teal]])
}
function design(){
  const S=source,xx=span(801,i=>2*i);
  const gain=f=>clamp((300-abs(f))/200);
  const hz=step===0?mix(0,300,ease(local,0,.86)):step===1?mix(300,1200,ease(local,0,.58)):mix(1200,3*8000/129,ease(local,.015,.47));
  const u=hz/1600;
  const P=lanes([['低通',xx.map(f=>S.L[f]),blue,1.08,{under:xx.map(gain)}],['带通',xx.map(f=>S.B[f]),teal,1.08,{under:xx.map(f=>gain(f-1000))}]],{ticks:[0,400,800,1200,1600],amp:152,spectral:true,u,P:camera({cy:574,cx:665,depth:520,pitch:.54})});
  for(const [a,z,fn] of [[0,.18,v=>gain(v)],[1000,.99,v=>gain(v-1000)]]){
    for(let j=0;j<=25;j++){
      let f=j*8000/129;
      dot(P(f/1600,fn(f)*152/1.08,z),3.9,gold,hold,1)
    }
  }
  const f=round(hz);
  cardData([['检测频率',f+' Hz',gold],['低通增益',fmt(S.L[f],5),blue],['带通增益',fmt(S.B[f],5),teal],['设计点间隔','62.02 Hz',snow]])
}
function windowScene(){
  const S=source,resp=step===2;
  const variants=['hann','hamming','blackman'].map((k,i)=>[['Hann','Hamming','Blackman'][i],S[k+(resp?'resp':'')],[blue,teal,lilac][i],1.05]);
  const u=resp?mix(.24,.5,ease(local,0,.59)):ease(local);
  lanes(variants,{u,amp:102,spectral:true,ticks:resp?[0,200,400,600,800]:[0,32,64,96,128],xname:resp?'低通频率 / Hz':'窗系数下标 n',P:camera({cy:547,pitch:.60,wide:828,cx:674})});
  const k=round(u*(resp?800:128));
  cardData(variants.map(([name,v,c])=>[name+(resp?'   |H|':'   w[n]'),fmt(v[k],5),c]));
}

exports.setup=async function(work,chapters,data,index,check=false){
  book=chapters;record=book[index];source=data;manual=check;
  background();
  maths=await Promise.all(record.steps.map((b,i)=>loadImage(path.join(work,'formulas',record.id+'-'+i+'.png'))));
  return function draw(frame){
    play=frame;t=frame/(record.frames-1);
    step=frame>=record.steps[2].start?2:frame>=record.steps[1].start?1:0;
    local=(frame-record.steps[step].start)/(record.steps[step].frames-1);
    part=step+local;
    const phrases=record.steps[step].captions;
    substep=phrases.length>1&&frame>=phrases[1].start?1:0;
    caption=phrases[substep];progress=(frame-caption.start)/(caption.frames-1);
    ctx.save();shell();
    const scene={overview:hook,start,encode,branches,design,coef,repeat,index:alignment,window:windowScene,tx:accum,delay,mod,shift,spectra,energy,noise:gaussian,bp,mix:iqMixer,rx,pair:adjacent,decision,threshold,eye,sample,orders,phase,summary,inspect:over,finish}[record.id];
    if(record.way) require('./business/scenes.cjs')({record,source,play,t,part,local,step,progress,substep,
      ctx,box,text,stroke,poly,dot,light,tag,arrow,cardData,camera,grid,ribbon,lanes,prism,
      teal,blue,gold,lilac,rose,green,snow,muted,line,hold,clamp,ramp,mix,ease,span,norm,fmt,signed,xy,alpha});
    else scene();
    const shade=1-min(ease(frame,0,11),ease(record.frames-frame,0,11));
    if(shade>0)box(0,0,W,H,alpha('#061020',shade));
    ctx.restore();
    return canvas;
  };
}


function delay(){
  const P=camera({cx:666,cy:546,wide:856,depth:510,pitch:.646,yaw:.14+.07*sin(t*4)});
  grid(P,8,6);
  const corr=ease(part,2.07,2.81);
  const heights=[0,ease(part,0,.84),ease(part,1,1.4),ease(part,1.38,1.9)];
  const centers=heights.map((_,i)=>heights.slice(0,i+1).reduce((a,b)=>a+b,0)*8*(1-corr));
  slab(P,.125,135,gold,0,1,0);
  let prior;
  for(let i=0;i<=3;i++){
    const z=.08+i*.29,u=(4+centers[i])/32;
    const col=[snow,blue,lilac,teal][i];
    const band=span(241,j=>[j/240,126*Math.exp(-((j/240-u)**2)/.00094)]);
    named(P,z,['输入','发送低通','接收带通','接收低通'][i],col);
    ribbon(P,band,z,col,3,.25);
    const p=head(P,u,126,z,col);
    if(prior&&heights[i]>.01)arrow(xy(prior,0,13),xy(p,0,-12),alpha(gold,.74),2.2,11);
    tag(fmt(centers[i],Number.isInteger(centers[i])?0:1)+' ms',xy(p,31,-12),col,'left',21);
    prior=p;
  }
  clock(P,[-4,0,4,8,12,16,20,24,28]);
  cardData([['每级对称中心','64 点  /  8 ms',blue],['三段累计群延时','192 点  /  24 ms',gold],
            ['离线对齐方式',step===2?'各取下标 64 … 703':'保留因果延时',teal]]);
}
// Phasor on a time axis. The continuous guide interpolates b[n] only;
// the dots on its projection are the actual simulator output.
function mod(){
  const P=camera({wide:890,depth:456,cx:641,cy:553,pitch:.51,yaw:.535-.782*ease(t)});
  grid(P,10,4);
  const b=x=>{let n=560+40*x,i=Math.floor(n);return mix(source.b[i],source.b[i+1],n-i)};
  const ph=x=>[x,129*b(x)*cos(tau*5*x),.50+129*b(x)*sin(tau*5*x)/456];
  const u=step===0?ease(local):step===1?1-ease(local):.5*ease(local,0,.63);
  const track=span(501,j=>ph(j/500));
  const wall=[P(0,-150,0),P(1,-150,0),P(1,150,0),P(0,150,0)];
  poly(wall,'#498ed618','#4b719e',1.5);
  for(let j=0;j<=10;j++)stroke([P(j/10,-150,0),P(j/10,150,0)],alpha(blue,.19));
  stroke([P(0,0,.5),P(1,0,.5)],alpha(snow,.67),1.75,[8,5]);
  stroke([P(0,0,0),P(1,0,0)],alpha(blue,.64),1.8);
  stroke(track.map(([x,y])=>P(x,y,0)),alpha(blue,.52),2.25);
  for(let j=0;j<=40;j++){
    const p=P(j/40,129*source.c[560+j],0);
    if(!(j%2))stroke([p,P(...ph(j/40))],alpha(blue,.24),1.4,[3,5]);
    dot(p,4.55,blue,hold,1.3);
  }
  for(let j=1;j<track.length;j++){
    const c=track[j][2]>.5?teal:'#349d9b';
    stroke([P(...track[j-1]),P(...track[j])],c,4.9);
  }
  const R=abs(b(u))*129,A=P(u,0,.5),V=P(...ph(u)),D=P(u,ph(u)[1],0);
  const ring=span(97,j=>P(u,R*cos(tau*j/96),.5+R*sin(tau*j/96)/456));
  poly(ring,alpha(gold,.07),alpha(gold,.69),1.7);
  arrow(A,V,gold,4.2,17);stroke([V,D],gold,2.6,[5,4]);light(V,gold,8);light(D,blue,7.4);
  const n=round(40*u)+560;
  tag('同相投影   c[n]',[255,297],blue);tag('旋转向量',[944,297],teal);
  clock(P,['70','71','72','73','74','75'],record.xlabel,0,14);
  cardData([['最近的样点  n',String(n),gold],['基带  b[n]',signed(source.b[n],5),teal],
            ['载波  cos θ',fmt(cos(pi*n/4),4),snow],['实信号  c[n]',signed(source.c[n],5),blue]]);
}
function shift(){
  const a=ease(part,1.02,1.94),offset=a*128,fs=source.Fb;
  const B=i=>mix(fs[Math.floor(i)],fs[Math.ceil(i)],i%1);
  const left=span(385,i=>B(320+i+offset)/2),right=span(385,i=>B(320+i-offset)/2);
  const P=camera({cx:660,cy:583,depth:531,pitch:.61,yaw:.19-.25*ease(t)});
  grid(P,6,6);
  for(let k=0;k<3;k++){
    const z=[.05,.51,.96][k];
    const amp=260;
    const col=[blue,lilac,teal][k];
    named(P,z,['低通后','平移副本','调制后'][k],col);
    if(k===1) {
      ribbon(P,rvalues(left,amp),z,lilac,2.55);
      ribbon(P,rvalues(right,amp),z,gold,2.55);
      for(const [d,c] of [[-1,lilac],[1,gold]]){
        let u=.5+d*offset/384;light(P(u,amp*fs[512]/2,z),c,6);
        if(a>.35)tag((d<0?'−':'+')+round(a*1000)+' Hz',P(u,114,z),c,'center',21);
      }
    } else{
      const v=slice(k?source.Fc:fs,320,704);
      ctx.globalAlpha=k===2?.15+.85*ease(part,1.72,2.18):1;
      ribbon(P,rvalues(v,amp),z,col,3.15,.18);
      const u=k===0?.5:.5+1/3;
      head(P,u,v[round(384*u)]*amp,z,col);
      ctx.globalAlpha=1;
    }
  }
  clock(P,[-1500,-1000,-500,0,500,1000,1500]);
  cardData([['基带幅度峰值',fmt(norm(fs),5),blue],['两份副本的中心','± '+round(a*1000)+' Hz',gold],['调制后幅度峰值',fmt(norm(source.Fc),5),teal]]);
}
function spectra(){
  const S=source,u=.5-.445*cos(pi*part*1.66667);
  lanes([['有限帧',slice(S.Fc,600,680),blue],['周期延拓',slice(S.lines,55,105),gold,0,{stems:true}],
         ['随机码元',slice(S.psd,176,336),teal]],
         {ticks:[687.5,843.75,1000,1156.25,1312.5],u,amp:106,spectral:true,P:camera({cx:683,cy:566,pitch:.61,depth:565,wide:844})});
  cardData([['有限序列  /  幅度','FFT 间距  7.8125 Hz',blue],['周期信号  /  幅度','谱线间距  12.5 Hz',gold],
            ['随机过程  /  功率谱密度','连续谱，无载波冲激',teal]]);
}
function filtered(pass){
  const S=source,f1=pass?S.Fd:S.Ff,f2=pass?S.Fe:S.Fg,R=pass?S.B:S.L;
  const i=round(320*(step===0?(pass?.4:.8)*ease(local):step===1?mix(pass?.4:.8,1,ease(local)):mix(1,pass?.4:.8,ease(local,.02,.46))));
  const scale=max(...f1,...f2);
  const loc=span(321,i=>R[round(i*7.8125)]);
  lanes([[pass?'输入 d':'输入 f',slice(f1,512,832),blue,scale],[pass?'带通增益':'低通增益',loc,lilac,1.1],[pass?'输出 e':'输出 g',slice(f2,512,832),teal,scale]],
        {u:i/320,spectral:true,amp:108,ticks:[0,500,1000,1500,2000,2500],P:camera({cx:678,cy:561,depth:555,pitch:.62,wide:862})});
  cardData([['检测频率',fmt(i*7.8125,1)+' Hz',gold],['输入幅度',fmt(f1[512+i],5),blue],['滤波器增益',fmt(loc[i],5),lilac],['输出幅度',fmt(f2[512+i],5),teal]]);
}
function bp(){if(step===1)accum('bp');else filtered(true)}
function rx(){filtered(false)}

// Frame indices are zero-based. The two points straddling the bit centre
// belong to g_I, so interpolation precedes the sign decision.
function decision(){
  const P=camera({wide:929,depth:399,cy:526,cx:633,pitch:.34,yaw:.16*sin(4*t-.3)});
  const zoom=ease(part,.84,1.32)-ease(part,1.95,2.38);
  const a=mix(480,575.5,zoom),b=mix(640,583.5,zoom),x=n=>(n-a)/(b-a);
  const gain=127, y=n=>source.g[n]*gain;
  grid(P,8,4);
  poly([P(0,0,0),P(1,0,0),P(1,0,1),P(0,0,1)],alpha(gold,.1),alpha(gold,.6),1.45);
  const v=span(Math.floor(min(639,b))-Math.ceil(a)+1,j=>Math.ceil(a)+j);
  ribbon(P,v.map(n=>[x(n),y(n)]),.5,teal,3.5,.17);
  const u=part<1?mix(x(560),x(579.5),ease(part,.08,.71)):x(579.5);
  slab(P,u,160,gold,.12,.89,155);
  if(zoom>.4){
    v.forEach(n=>{
      const p=P(x(n),y(n),.5);
      if([579,580].includes(n)){
        head(P,x(n),y(n),.5,blue,7);
        tag(fmt(source.g[n],6),xy(p,n===579?-26:26,54),blue,n===579?'right':'left',23);
      }else dot(p,5,teal,hold,1.4);
    });
  }
  for(let k=12;k<16;k++){
    const q=x(k*40+19.5);
    if(q<0||q>1)continue;
    const v=source.decision[k],c=k===14?gold:teal;
    const p=head(P,q,v*gain,.5,c,k===14?9:6.5);
    tag(zoom>.4?'579.5':'第 '+(k+1)+' 位',P(q,194,.5),c,'center',22);
    if(zoom<.4&&part>=2.33)tag(v<0?'0':'1',xy(p,0,v<0?46:47),c,'center',25);
  }
  text('0',...xy(P(0,0,.5),-29,0),27,gold,600,'center','num');
  clock(P,zoom>0?span(5,i=>fmt(mix(a,b,i/4),1)):[60,65,70,75,80],zoom>0?'样点 n':'时间 / ms',-126);
  cardData([['左邻点  g[579]',fmt(source.g[579],6),blue],['右邻点  g[580]',fmt(source.g[580],6),blue],
            ['判决量  z',fmt(source.decision[14],6),gold],['最后四位',step===2?'1001   →   9':'1  0  ?  1',teal]]);
}
function threshold(){
  const P=camera({wide:916,depth:362,cy:536,cx:621,pitch:.29,yaw:.29-.42*ease(t)});
  const dB=step===0?12:step===1?mix(12,3,ease(local,.04,.85)):mix(3,2.9,ease(local,.32,.57));
  const zAt=d=>source.mu+source.noise*10**((12-d)/20);
  const root=12-20*Math.log10(-source.mu/source.noise);
  const zoom=ease(part,1.79,2.25);
  const a=mix(0,2.8,zoom),b=mix(12,3.1,zoom);
  const x=d=>(d-a)/(b-a),y=175/max(abs(zAt(a)),abs(zAt(b)));
  const vals=span(361,i=>[i/360,y*zAt(mix(a,b,i/360))]);
  grid(P,6,3);
  ribbon(P,vals,.48,teal,4.35,.13);
  stroke([P(0,0,.48),P(1,0,.48)],gold,2.6);
  const c=zAt(dB)<0?blue:rose;
  tag('判 1',P(.04,189,.5),rose);
  tag('判 0',P(.04,-165,.5),blue);
  const center=P(x(root),0,.48);
  stroke([center,xy(center,0,-103)],alpha(gold,.8),1.7,[5,4]);light(center,gold,6.9);
  tag('过零点  '+fmt(root,3)+' dB',xy(center,0,-128),gold);
  slab(P,x(dB),135,c,.05,.94,135);head(P,x(dB),y*zAt(dB),.48,c,9);
  clock(P,span(7,i=>fmt(mix(a,b,i/6),zoom>.001?2:0)),record.xlabel,-131);
  cardData([['输入  Eb / N0',fmt(dB,2)+' dB',gold],['噪声项',signed(zAt(dB)-source.mu,6),lilac],
            ['第 15 位判决量',signed(zAt(dB),6),c],['末位 BCD',zAt(dB)<0?'1001   →   9':'1011   →   ?',c]]);
}
function eye(){
  const P=camera({wide:863,depth:558,cy:539,cx:682,pitch:.665,yaw:.168+.049*sin(5*t)});
  grid(P,8,6);
  const m=[10,6,4],cols=[teal,blue,rose];
  const x=step===2?.5:.5-.43*cos(tau*local*.75);
  slab(P,x,85,gold,.04,.95,82);
  for(let i=0;i<3;i++){
    const z=.08+.415*i,group=source['eye'+m[i]],c=cols[i];
    named(P,z,fmt(m[i]/10,1)+' ×',c);
    stroke([P(0,0,z),P(1,0,z)],alpha(snow,.45),1.4,[4,6]);
    const count=step===i?round(mix(4,group.length,ease(local,0,.54))):group.length;
    for(let j=0;j<count;j++){
      const v=group[j];
      stroke(v.map((s,k)=>P(k/80,s*61,z)),alpha(c,step>=i?.28:.080),1.5);
    }
    if(step>=i){
      const k=round(x*80);
      const v=group[i===2?39:0],p=P(k/80,61*v[k],z);
      stroke(v.map((s,k)=>P(k/80,s*61,z)),c,2.6);
      light(p,gold,6);
      if(i===2)tag('第 47 位   '+signed(v[40],6),xy(p,68,52),gold,'left',20);
    }
  }
  clock(P,['−1','−0.5','0','0.5','1'],record.xlabel,-61);
  cardData(source.eyestats.map(([op,err],k)=>['带宽 × '+fmt(m[k]/10,1)+'   /   眼高与误码数',fmt(op,5)+'    '+err+' / 1024',cols[k]]));
}
function sample(){
  const P=camera({wide:845,cx:686,cy:508,depth:569,pitch:.70,yaw:.185+.056*sin(t*4)});
  grid(P,6,6);
  const hz=step===1?1300:1000,phi=step===2?pi/2*ease(local,.05,.48):0;
  const fs=[8000,6400,4000,2000];
  const mag=61,period=.003;
  for(let i=0;i<4;i++){
    const z=.05+.289*i,c=[teal,blue,lilac,gold][i];
    const val=u=>mag*cos(tau*hz*period*u+phi);
    named(P,z,fmt(fs[i]/1000,i===1?1:0)+' kHz',c);
    stroke([P(0,0,z),P(1,0,z)],alpha(snow,.39),1.3);
    stroke(span(301,j=>P(j/300,val(j/300),z)),alpha(c,.74),2.6);
    if(i===3&&step===1)stroke(span(301,j=>P(j/300,mag*cos(tau*700*period*j/300),z)),snow,2.6,[6,4]);
    for(let j=0;j<=Math.floor(period*fs[i]);j++){
      const u=j/(period*fs[i]),p=P(u,val(u),z);
      stroke([P(u,0,z),p],alpha(c,.64),1.8);
      dot(p,5.45,c,hold,1.45);
      if(step<2&&round(ease(local)*period*fs[i])===j)light(p,c,6);
    }
  }
  clock(P,[0,.5,1,1.5,2,2.5,3],record.xlabel,-44);
  cardData([['输入频率',hz+' Hz',teal],['初相',fmt(180*phi/pi,1)+'°',blue],
            ['2 kHz 采样的结果',step===0?'载波恰在奈奎斯特频率':step===1?'虚线 700 Hz 也经过各点':'首点电压  '+fmt(cos(phi),4),gold]]);
}
function orders(){
  const P=camera({wide:825,cx:683,cy:523,pitch:.709,yaw:.162+.052*sin(3*t),depth:553});
  grid(P,9,5);
  const order=[32,33,63,64,127,128];
  const sel=step===0?min(5,Math.floor(ease(local)*6)):step===1?5:4;
  for(let i=0;i<6;i++){
    const z=.055+.176*i,u=order[i]/144,c=i===sel?gold:(order[i]%2?lilac:teal);
    named(P,z,order[i]+' 阶',c);
    stroke([P(0,0,z),P(1,0,z)],alpha(c,.43),1.7);
    for(let j=0;j<=72;j++){
      const p=P(j/72,0,z);dot(p,j%8?1.65:3.2,alpha(c,j%8?.49:.92));
    }
    const w=u*ease(t,.005,.185);
    prism(P,.0001,max(.001,w),27,z-.033,z+.033,c,.77);
    const p=head(P,w,27,z,c,6.2);
    if(t>.15)tag(String(order[i]/2)+' 点',xy(p,22,-1),c,'left',20);
  }
  clock(P,[0,8,16,24,32,40,48,56,64,72]);
  const m=order[sel];
  cardData([['当前阶数  M',String(m),gold],['系数个数',String(m+1),snow],['对称中心',String(m/2)+' 点',teal],['单级时延',fmt(m/16,4)+' ms',lilac]]);
}

// A BPSK constellation at a fixed sampling instant. This plane visualizes the
// ideal unit phasor; the two terminal counts below are experimental outcomes.
function phase(){
  const P=camera({cx:468,cy:539,wide:602,depth:602,pitch:.815+.154*sin(pi*t),yaw:.28-.42*t});
  const pt=(I,Q,h=0)=>P(.5+.429*I,h,.5-.429*Q);
  const phi=step===0?90*ease(local,.08,.88):step===1?90+90*ease(local,0,.54):180-179.95*ease(local,.1,.74);
  const a=phi*pi/180,ix=cos(a),qy=sin(a);
  for(const j of [-1,1]){
    const c=j===-1?gold:teal;
    poly([pt(0,-1.14),pt(1.15*j,-1.14),pt(1.15*j,1.14),pt(0,1.14)],alpha(c,.085),alpha(c,.41),1.4);
  }
  grid(P,8,8,0,false);
  for(const rad of [.25,.5,.75,1]){
    stroke(span(181,i=>pt(rad*cos(i*tau/180),rad*sin(i*tau/180))),alpha(snow,rad===1?.7:.29),rad===1?2.6:1.2)
  }
  const O=pt(0,0);
  arrow(pt(-1.17,0),pt(1.2,0),snow,1.9,13);
  arrow(pt(0,-1.15),pt(0,1.15),snow,1.9,13);
  text('I',...xy(pt(1.2,0),16,0),27,snow,700,'center','num');
  text('Q',...xy(pt(0,1.15),-22,0),27,snow,700,'center','num');
  const trace=span(100,i=>pt(.68*cos(a*i/99),.68*sin(a*i/99),6));
  stroke(trace,lilac,3.6);
  for(let s of [-1,1]){
    const c=s===1?teal:gold;
    const v=pt(s*ix,s*qy),p=pt(s*ix,0);
    stroke([v,p],alpha(c,.87),2.15,[5,4]);
    stroke([O,p],alpha(c,.7),6);
    arrow(O,v,c,4.1,16);light(v,c,8);dot(p,4,snow);
    tag('发 '+(s>0?1:0),xy(v,0,s*qy>.55?37:-38),c,'center',21);
  }
  light(O,snow,4);
  const deg=fmt(phi,step===2?2:1)+'°';
  text('发 1 时的同相投影',867,354,23,muted,500);
  text(signed(abs(ix)<1e-10?0:ix,4),863,414,52,teal,700,'left','num');
  stroke([[870,466],[1170,466]],alpha(muted,.45),1.5);
  stroke([[1020,452],[1020,480]],snow,1.8);
  arrow([1020,466],[1020+ix*145,466],teal,5.2,15);
  for(let j=-1;j<=1;j++)text(String(j),1020+145*j,499,21,muted,400,'center','num');
  text('按投影符号判决',866,591,23,muted);
  const out=abs(ix)<1e-8?'落在门限上':ix>0?'发 1   →   判 1':'发 1   →   判 0';
  text(out,863,644,33,ix>0?teal:rose,700);
  cardData([[step===2?'校正中剩余相位':'初相差',deg,lilac],['两向量模长','1.0000',teal],
            [step===2?'前导同步结果':'初相 180° 实测',step===2?'3199    /    增加 320 ms':'16 位全部判反',step===2?teal:rose]]);
}
function summary(){
  const P=camera({wide:1010,cx:637,cy:532,depth:316,pitch:.32,yaw:.21-.21*ease(part,0,2.35)});
  grid(P,16,4);
  const d=source.decision, v=source.g, gain=118;
  const pos=part<1?mix(19.5,619.5,ease(local,0,.93)):part<2?mix(19.5,619.5,ease(local,0,.80)):619.5;
  const num=clamp(Math.floor((pos-19.5)/40+1.00001),1,16);
  const decoded=d.map(x=>Number(x>=0)),digits=span(4,j=>parseInt(decoded.slice(4*j,4*j+4).join(''),2));
  stroke([P(0,0,.5),P(1,0,.5)],gold,2.1);
  ribbon(P,v.map((y,n)=>[n/640,y*gain]),.5,blue,2.85,.12);
  if(step<=1)slab(P,pos/640,166,snow,.11,.90,157);
  for(let i=0;i<16;i++){
    const x=(40*i+19.5)/640,c=decoded[i]?teal:gold;
    if(step===0&&i>=num)continue;
    head(P,x,d[i]*gain,.50,c,i===num-1&&step===0?8:5.9);
    if(step>1||(step===1&&i<num)){
      const p=P(x,-196,.5);text(String(decoded[i]),p[0],p[1],30,c,700,'center','num');
    }
  }
  for(let i=0;i<4;i++){
    const x=i/4,p=P(x+.125,205,.5);
    stroke([P(x+.009,172,.5),P(x+.241,172,.5)],alpha(teal,.68),2.8);
    const done=step===2&&local>.07+i*.103;
    text(done?String(digits[i]):'?',...p,done?48:28,done?teal:muted,700,'center','num');
  }
  text('0',...xy(P(0,0,.5),-14,0),24,gold,600,'right','num');
  text('抽样间隔  5 ms',1188,797,22,muted,500,'right');
  const errors=decoded.reduce((n,d,i)=>n+Number(d!==Number(bits[i])),0);
  cardData(step===2?
    [['发送输入','3  1  9  9',blue],['接收恢复',digits.join('  '),teal],['本帧误码数',errors+' / 16',gold],['有效载荷时长','80 ms',snow]]:
    [['当前第 '+num+' 位',fmt(40*(num-1)+19.5,1)+' 点',snow],['接收同相值',signed(d[num-1],6),blue],
     ['判决结果',String(decoded[num-1]),teal],['已读中心',num+' / 16',gold]]);
}

function hook(){
  const v=[source.s,source.b,source.c],labels=['基带 s','成形 b','发射 c'];
  const u=step===0?.5*ease(local,.03,.86):step===1?.5+.39*sin(tau*ease(local,0,.46)):.5;
  const index=round(u*80)+540;
  const P=lanes(v.map((a,i)=>[labels[i],slice(a,540,620),[gold,lilac,teal][i],1.25]),
    {ticks:[540,560,580,600,620],xname:'样点下标 n',u:(index-540)/80,amp:86});
  if(step===2||index===580&&step===1){
    tag('s[580] = −1',xy(P(.50,-69,.1),-30,-38),gold,'right',22);
    tag('c[580] = +1.091667',xy(P(.50,75,.83),40,-31),teal,'left',22);
  }
  cardData([['当前下标',String(index),snow],['基带 s[n]',signed(v[0][index],0),gold],['发射信号 c[n]',signed(v[2][index],6),teal],['接收判决','第 15 位   ?',blue]]);
}
function start(){
  const P=camera({wide:867,cx:645,cy:530,depth:451,pitch:.47,yaw:.22-.13*t});
  grid(P,12,6);
  const data=[['界面线程','检查输入框','3199','4 个十进制字符'],['任务参数','复制到后台','8000 Hz','BPSK  /  12 dB'],['计算线程','生成运行记录','Run','7 个波形数组']];
  for(let j=0;j<3;j++){
    const u=.012+.34*j,z=.09+.27*j,c=[blue,lilac,teal][j],a=.34+.66*ease(part,j-.08,j+.32);
    const h=72+54*a;
    ctx.globalAlpha=a;
    prism(P,u,u+.28,h,z,z+.27,c,.58);
    const p=P(u+.14,h,z+.113),q=P(u+.14,0,z+.27);
    tag(data[j][0],xy(p,0,-55),c,'center',21);
    text(data[j][2],...xy(p,0,0),30,snow,700,'center','num');
    text(data[j][1],...xy(q,0,-47),23,snow,700,'center');
    text(data[j][3],...xy(q,0,43),21,c,600,'center');
    if(j<2)arrow(P(u+.30,64,z+.13),P(u+.354,64,z+.4),snow,2.9,12);
    ctx.globalAlpha=1;
  }
  const x=237;
  ['s','b','c','d','e','f','g'].forEach((v,i)=>{
    const a=step===2?ease(local,.08+i*.056,.32+i*.056):0;
    box(x+i*116,725,102,57,alpha(teal,.08+.11*a),7,alpha(teal,.22+.68*a));
    text(v,x+i*116+51,752,26,a>.3?teal:muted,700,'center','num');
  });
  text('run.nodes',x-19,753,21,muted,600,'right','num');
  cardData([['运行方式','CPU  /  单帧仿真',blue],['码元速率','200 Bd',lilac],['采样率','8 kHz',teal],['码元时长','5 ms',gold]]);
}

// From the signed frequencies k=-5..5 to the centre of the symmetric FIR.
// The old array is drawn behind the active calculation so the viewer can
// match a conjugate pair even after switching from magnitude to time.
function coef(){
  const P=camera({cx:640,cy:563,wide:900,depth:458,pitch:.59,yaw:.17-.29*t});
  grid(P,12,4);
  const amp=k=>clamp((300-abs(k)*8000/129)/200);
  const n=step===0?round(3*ease(local,.05,.65)):3;
  const phase=ease(part,1.03,1.45)-ease(part,2.02,2.56);
  for(let j=-5;j<=5;j++){
    const x=(j+6)/12,color=j===n?gold:j===-n?lilac:blue;
    const index=j<0?129+j:j;
    const angle=-tau*64*j/129*phase,a=amp(j);
    const p=P(x,0,.18),q=P(x,128*a*cos(angle),.18+128*a*sin(angle)/458);
    stroke([p,q],color,5);dot(q,6.3,color,hold,1.8);
    if(abs(j)===n)light(q,color,8.1);
    const label=P(x,165,.18);
    text(index,...label,23,color,600,'center','num');
  }
  text('k',...P(0,165,.18),24,muted,600,'center','num');
  if(step===1){
    const a=P(.25,0,.18),b=P(.75,0,.18);
    stroke([a,b],alpha(lilac,.62),1.8,[5,6]);
    tag('共轭配对',P(.5,-37,.18),lilac,'center',21);
  }
  const scale=2330,delta=ease(part,2.02,2.64);
  ctx.globalAlpha=.28+.72*delta;
  ribbon(P,rvalues(source.lp,scale),.96,teal,3,.19);
  head(P,.50,scale*source.lp[64],.96,teal,6.3);
  tag('h1[64]   '+fmt(source.lp[64],6),P(.77,62,.96),teal,'center',21);
  ctx.globalAlpha=1;
  clock(P,[0,32,64,96,128],record.xlabel,-33);
  const sum=span(129,k=>amp(min(k,129-k))).reduce((a,b)=>a+b,0);
  cardData([['正频点 k = '+n,fmt(n*8000/129,3)+' Hz',gold],['目标增益',fmt(amp(n),6),blue],['镜像下标',String((129-n)%129),lilac],['中心系数',fmt(sum,5)+' / 129',teal]]);
}
function repeat(){
  const P=camera({cx:657,cy:548,wide:935,depth:462,pitch:.54,yaw:.155*sin(t*5)});
  grid(P,16,4);
  const data=bits.slice(-4),c=step===0?ease(local,.03,.89):1;
  const count=step===0?0:step===1?round(40*ease(local,.05,.84)):40;
  const idx=step===2?round(mix(560,580,ease(local,0,.42))):560+max(0,count-1);
  for(let j=0;j<4;j++){
    const x=(j+.5)/4,sign=2*Number(data[j])-1,col=sign<0?gold:teal;
    const p=P(x,115,.035);
    tag('第 '+(j+13)+' 位    '+data[j],xy(p,0,-42),j===2?gold:muted,'center',22);
    prism(P,x-.033,x+.033,sign*74*(.29+.71*c),.075,.24,col,j===2?1:.46);
    const tm=P(x,sign*74,.24);
    text(signed(sign,0),...xy(tm,0,sign>0?-18:21),24,col,700,'center','num');
    if(j===2){
      for(let k=0;k<40;k+=4){
        const a=P((80+k+.5)/160,0,.795);
        stroke([P(x,sign*74,.24),a],alpha(gold,k<count?.52:.09),1.4,[3,4]);
      }
    }
    for(let k=0;k<40;k++){
      const i=j*40+k,x=(i+.5)/160;
      const h=sign*61,z=.82;
      const active=j===2&&k<count;
      const a=P(x,0,z),b=P(x,h,z);
      if(j===2&&k>=count){dot(a,2,gold);continue}
      ctx.globalAlpha=active?1:.47;
      stroke([a,b],alpha(col,.73),2.8);dot(b,2.72,col);
      ctx.globalAlpha=1;
      if(i+480===idx&&count)light(b,snow,5.5);
    }
  }
  clock(P,[480,520,560,600,640],record.xlabel,-86);
  cardData([['第 15 位符号','−1 + j0',gold],['本位已展开',count+' / 40',teal],['写入范围','560 … 599',blue],
            ['整帧样点数','16 × 40 = 640',lilac]]);
}
function fullShape(){
  if(source.full)return source.full;
  const v=span(768,()=>0);
  for(let n=0;n<640;n++)for(let j=0;j<129;j++)v[n+j]+=source.s[n]*source.lp[j];
  source.full=v;
  return v;
}
function alignment(){
  const P=camera({wide:957,depth:467,pitch:.576,cy:530,cx:652,yaw:.18-.30*t});
  const full=fullShape(),x=n=>n/767;
  grid(P,12,4);
  const cut=ease(part,.95,1.74),m=step===0?round(767*ease(local,.08,.76)):step===1?round(mix(767,64,ease(local,.03,.60))):round(mix(64,644,ease(local,.03,.50)));
  for(const [a,b] of [[0,64],[704,767]]){
    const f=[P(x(a),0,0),P(x(b),0,0),P(x(b),0,1),P(x(a),0,1)];
    poly(f,alpha(rose,.04+.19*cut),alpha(rose,.16+.60*cut),1.8);
  }
  ribbon(P,full.map((v,i)=>[x(i),72*v]),.15,blue,3,.14);
  const kept=source.b.map((v,i)=>[x(i+64),72*v]);
  ctx.globalAlpha=.18+.82*cut;
  ribbon(P,kept,.82,teal,3.2,.21);
  ctx.globalAlpha=1;
  const x1=x(64),x2=x(703);
  stroke([P(x1,0,0),P(x1,0,1)],teal,2,[6,5]);
  stroke([P(x2,0,0),P(x2,0,1)],teal,2,[6,5]);
  slab(P,x(m),109,gold,.15,.82,108);
  head(P,x(m),72*full[m],.15,gold);
  if(m>=64&&m<=703&&step>=1)head(P,x(m),72*full[m],.82,gold);
  tag('完整结果    0 … 767',P(.26,137,.15),blue,'center',21);
  if(step>=1)tag('保留    64 … 703',[608,760],teal,'center',21);
  if(step===2&&m===644)tag('644 → 580',[957,759],gold,'center',21);
  for(let n of [0,64,192,464,767]){
    const p=P(x(n),-78,1);text(n,...xy(p,0,19),20,muted,500,'center','num');
  }
  text(record.xlabel,1192,798,21,muted,400,'right');
  cardData([['输入长度','640 点',snow],['完整卷积','768 点',blue],['当前位置','y['+m+']',gold],['对齐后地址',m>=64&&m<=703?'b['+(m-64)+']':'裁掉的边缘',teal]]);
}

// Read one row at a time from the independently recomputed CPU sums.
// Each row stores tap index, input index, sample, coefficient, product,
// previous accumulator and new accumulator, in that order.
function accum(which='tx'){
  const rows=source.mac[which],band=which==='bp';
  const k=band?round(mix(5,64,ease(local,.0,.48))):
    step===0?5:step===1?round(mix(5,64,ease(local,.025,.55))):round(mix(64,128,ease(local,.01,.50)));
  const row=rows[k-5];
  const P=camera({wide:861,depth:484,cy:531,cx:714,pitch:.766,yaw:.11-.16*t});
  grid(P,5,6);
  const windows=[['输入 '+(band?'d':'s'),1,2,blue],[band?'带通 h2':'低通 h1',0,3,lilac],['乘积',0,4,teal]];
  for(let j=0;j<3;j++){
    const z=.07+.35*j,[name,index,value,c]=windows[j];
    named(P,z+.101,name,c,58);
    for(let i=-2;i<=2;i++){
      const x=.5+i*.2,rec=rows[k+i-5],p=P(x,46,z+.103);
      const hot=i===0;
      prism(P,x-.091,x+.091,48,z,z+.185,c,rec?(hot?1:.32):.035);
      const top=rec?(j===2?'乘积 '+rec[0]:'[ '+rec[index]+' ]'):'跳过';
      text(top,...xy(p,0,-47),19.5,rec?(hot?gold:muted):'#70859d',600,'center','ui');
      text(rec?signed(rec[value],j===0&&!band?0:6):'—',...p,hot?23:21,hot?snow:rec?c:'#657c95',700,'center','num');
      if(hot){
        const q=P(x+.102,38,z+.1);
        light(q,gold,4);
      }
    }
    if(j!==2)text(j===0?'×':'=',...P(.018,50,z+.26),32,gold,700,'right','num');
  }
  const a=P(.5,48,.956);
  arrow(xy(a,0,13),[a[0],711],gold,2.6,12);
  box(162,714,964,82,'#0b253b',11,alpha(teal,.42));
  text('累加器',189,754,23,teal,700);
  text(fmt(row[5],6)+'   +   ('+signed(row[4],6)+')   =   '+fmt(row[6],6),686,754,29,snow,700,'center','num',788);
  cardData([['当前抽头  i',String(k),gold],['输入下标','644 − '+k+' = '+row[1],blue],['参与乘加',String(k-4)+' / 124',lilac],['累加结果',signed(row[6],6),teal]]);
}
function energy(){
  const c=source.c,energy=source.energy,n=round(639*ease(part,.06,.93));
  const compact=v=>v.map((val,i)=>i<=n?val:0);
  lanes([['发射 c',c,blue,1.35],['模平方',c.map(x=>x*x),lilac,1.9],['能量和',compact(energy),teal,energy[639]]],
    {P:camera({wide:841,cx:675,cy:540,depth:503,pitch:.64,yaw:-.075-.035*sin(t*4)}),amp:89,u:n/639,ticks:[0,213,426,639]});
  const eb=energy[639]/16;
  cardData([['遍历进度',(n+1)+' / 640',blue],['累计能量',fmt(energy[n],5),teal],
            ['每比特能量',step?fmt(eb,5):'待求和完成',lilac],['噪声标准差',step===2?fmt(source.sigma,6):'待换算',gold]]);
}
function gaussian(){
  if(step===2){
    const n=round(560+20*ease(local,0,.31));
    const data=[['发射 c',source.c,blue],['噪声 w',source.w,lilac],['接收 d',source.d,teal]];
    lanes(data.map(([name,v,c])=>[name,slice(v,560,600),c,2.5]),{u:(n-560)/40,amp:85,ticks:[70,71,72,73,74,75]});
    cardData([['当前样点',String(n),gold],...data.map(([name,v,c])=>[name,signed(v[n],6),c])]);
    return;
  }
  const P=camera({wide:777,depth:516,cx:639,cy:529,pitch:.788,yaw:.133+.071*sin(3*part)});
  const u=source.u,v=source.v,draw=ease(part,.98,1.63);
  const point=i=>{
    const r=Math.sqrt(-2*Math.log(u[i])),a=tau*v[i];
    return [mix(u[i],.5+r*cos(a)/7.4,draw),mix(1-v[i],.5-r*sin(a)/6.5,draw)];
  };
  grid(P,8,8);
  const n=round(mix(505,580,ease(part,.035,.54)));
  for(let i=0;i<640;i++){
    const [x,z]=point(i);
    if(i!==n)dot(P(x,0,z),2.45,alpha(blue,.63));
  }
  const [x,z]=point(n),p=P(x,0,z),origin=P(.5*draw,0,1-.5*draw);
  const axisX=P(x,0,1-.5*draw),axisY=P(.5*draw,0,z);
  stroke([P(0,0,1-.5*draw),P(1,0,1-.5*draw)],teal,2.25);
  stroke([P(.5*draw,0,0),P(.5*draw,0,1)],lilac,2.25);
  if(draw>.05){
    const R=Math.sqrt(-2*Math.log(u[n]));
    stroke(span(120,k=>P(.5+R*cos(tau*k/119)/7.4,0,.5-R*sin(tau*k/119)/6.5)),gold,2.5);
    arrow(origin,p,gold,3.5,12);
  }
  stroke([axisX,p,axisY],gold,2,[4,5]);light(p,gold,7.1);
  stroke([p,xy(p,0,-69)],gold,1.75);
  tag('n = '+n,xy(p,0,-88),gold,'center',22);
  tag(step?'第一路  z':'均匀数  u',xy(P(.61,0,1-.5*draw),36,34),teal,'center',22);
  tag(step?'第二路':'均匀数  v',xy(P(.5*draw,0,.13),-36,0),lilac,'right',22);
  cardData([['均匀数 u',fmt(u[n],6),blue],['均匀数 v',fmt(v[n],6),lilac],
            ['高斯样本 z',step?signed(source.normal[n],6):'等待变换',teal],['噪声 σz',step?signed(source.w[n],6):'等待缩放',gold]]);
}
function iqMixer(){
  const n=step===0?round(mix(560,575,ease(local))):step===1?round(mix(575,579,ease(local,.0,.47))):local>.11?580:579;
  const data=[['输入 e',source.e,blue,1.5],['同相 I',source.f,teal,2.5],['正交 Q',source.fq,lilac,2.5]];
  lanes(data.map(([k,v,c,d])=>[k,slice(v,560,600),c,d]),{ticks:[70,71,72,73,74,75],amp:77,u:(n-560)/40});
  cardData([['当前样点',String(n),gold],...data.map(([name,v,c])=>[name,signed(v[n],6),c])]);
}
function adjacent(){
  const S=source.mac;
  const P=camera({wide:832,cx:684,cy:523,depth:520,pitch:.645,yaw:.156-.19*t});
  const progress=step===0?ease(local,.06,.84):1,progress2=step===1?ease(local,.04,.78):step===2?1:0;
  grid(P,8,6);
  const rows=[['左邻点',S.left,S.leftQ,blue,progress],['右邻点',S.right,S.rightQ,teal,progress2]];
  const values=[];
  rows.forEach(([name,a,q,c,u],j)=>{
    const z=.13+.51*j,scale=140;
    const count=round((a.length-1)*u),k=a[count][0];
    named(P,z,name,c);
    for(const [terms,col] of [[q,lilac],[a,c]]){
      const data=terms.map(row=>[row[0]/128,row[6]*scale]);
      stroke(data.map(([x,y])=>P(x,y,z)),alpha(col,.24),1.65,[5,4]);
      ribbon(P,data.slice(0,count+1),z,col,3,.105);
      head(P,k/128,terms[count][6]*scale,z,col,6.4);
    }
    values.push([a[count][6],q[count][6]]);
    tag('g['+(579+j)+']   抽头 '+k,P(.27,96,z),c,'center',21);
  });
  clock(P,[0,32,64,96,128],record.xlabel,-55);
  tag('虚部累计值 Q',[998,304],lilac,'center',21);
  cardData([['左路 I 累加',signed(values[0][0],6),blue],['左路 Q 累加',signed(values[0][1],6),lilac],
            ['右路 I 累加',step?signed(values[1][0],6):'等待左格',teal],['右路 Q 累加',step?signed(values[1][1],6):'等待左格',lilac]]);
}

// Final audit of the same time index through all seven arrays. Only the
// final two complex samples are interpolated before testing the sign.
function finish(){
  const P=camera({wide:990,depth:280,cy:566,pitch:.34,cx:636,yaw:.20-.25*ease(t)});
  const keys=['s','b','c','d','e','f','g'],labels=['展开','成形','调制','加噪','带通','解调','低通'];
  const where=step===0?round(2*ease(local,0,.52)):step===1?2+round(4*ease(local,.02,.49)):6;
  grid(P,7,3);
  for(let i=0;i<7;i++){
    const x=(i+.5)/7,y=source[keys[i]][580],col=y>=0?teal:gold;
    const vis=i<=where?1:.22;
    ctx.globalAlpha=vis;
    const p=P(x,0,.5),height=y*105;
    prism(P,x-.037,x+.037,height,.34,.66,col,.81);
    const a=P(x,height,.5);
    if(i===where)light(a,snow,7.2);
    text(keys[i]+'  '+labels[i],...P(x,222,.5),23.5,snow,700,'center');
    text(signed(y,4),...P(x,177,.5),23.8,col,600,'center','num');
    if(i<6)arrow(xy(p,43,0),xy(P((i+1.5)/7,0,.5),-45,0),muted,1.8,10);
    ctx.globalAlpha=1;
  }
  const bits=source.decision.slice(12).map(z=>Number(z>=0)),z=source.decision[14];
  const opened=step===2&&local>.11;
  text('n = 580',149,301,24,muted,600,'left','num');
  text('每列取同一个下标的实部',1132,301,23,muted,400,'right');
  if(step>0)tag(opened?'末组   '+bits.join('   ')+'      →     9':'末组   1   0   ?   1',[636,787],opened?teal:gold,'center',25);
  const answer=source.decision.map(a=>Number(a>=0)).join('').match(/.{4}/g).map(q=>parseInt(q,2)).join('');
  cardData(step===0?[['输入电平 s[580]','−1',gold],['成形 b[580]',fmt(source.b[580],6),gold],['载波 cos θ','−1',lilac],['发射 c[580]',signed(source.c[580],6),teal]]:
   [['g 的左邻值',fmt(source.g[579],6),blue],['g 的右邻值',fmt(source.g[580],6),lilac],['中心判决量',opened?fmt(z,6):'两点取平均',gold],['收到的数字',opened?answer:'3 1 9 ?',teal]]);
}
