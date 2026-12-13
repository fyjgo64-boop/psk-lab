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
const fmt=(x,n=3)=>x.toFixed(n).replace('-','−');
const signed=(x,n=3)=>(x>=0?'+':'')+fmt(x,n);
const xy=(p,x=0,y=0)=>[p[0]+x,p[1]+y];
const alpha=(c,v)=>c+round(clamp(v)*255).toString(16).padStart(2,'0');
const canvas=createCanvas(W,H), ctx=canvas.getContext('2d',{alpha:false});
const bg=createCanvas(W,H), brush=bg.getContext('2d');
let book,record,maths,step,t,part,local,play,manual,source;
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
  const i=book.indexOf(record), pc=(record.start+play)/(book.at(-1).start+book.at(-1).frames);
  const logo=[8,19,31,17,9,24,14];
  logo.forEach((v,j)=>stroke([[L+3+j*7,57-v*.5],[L+3+j*7,57+v*.5]],teal,3.8));
  text('PSK LAB',L+67,56,27,snow,700,'left','std');
  stroke([[277,43],[277,70]],alpha(line,.43),1.45);
  text('数字通信计算机仿真',304,57,23,muted);
  const group=record.part;
  text(group,1641,56,23,teal,700,'right');stroke([[1673,42],[1673,70]],alpha(line,.47),1.3);
  text(('0'+(i+1)).slice(-2)+'  /  '+book.length,1842,58,25,snow,600,'right','num');
  const gap=6,w=(W-2*L+gap)/book.length;
  for(let j=0;j<book.length;j++){
    box(L+j*w,94,w-gap,3.8,j<i?'#45978f':'#24394e',1);
    if(j===i)box(L+j*w,94,max(2,(w-gap)*t),3.8,teal,1);
  }
  text(record.title,L,166,52,snow,700,'left','ui',1640);
  text(record.legend,L+2,233,25,muted,400,'left','ui',1110);
  stroke([[1237,222],[1237,904]],'#2a445e',1.3);
  text('输入与计算',1290,233,26,snow,700);
  text('FORMULA  /  '+String(step+1).padStart(2,'0'),1842,232,19,muted,400,'right','num');
  for(let j=0;j<3;j++){
    const beat=record.steps[j],col=[blue,lilac,teal][j];
    const y=285+203*j, started=play-beat.start;
    const shine=j===step?.60+.4*ease(started,0,12):0;
    const amount=started>=0?1:.39;
    if(shine) {
      let grad=ctx.createLinearGradient(1274,y,1870,y);
      grad.addColorStop(0,alpha(col,.107*shine));grad.addColorStop(1,alpha(col,0));
      box(1273,y-5,592,171,grad,5);
      box(1273,y-5,4.5,171,col,3)
    }
    ctx.globalAlpha=amount;
    const [noun,sub]=beat.label.split('｜');
    text(noun,1298,y+26,24,col,700,'left','ui',204);
    const nw=ctx.measureText(noun).width;
    text(sub,1298+nw+20,y+26,22,'#c6d7e8',400,'left','ui',538-nw-17);
    const im=maths[j],h=min(87,im.height*.402,im.height*533/im.width),w=h*im.width/im.height;
    ctx.drawImage(im,1298,y+99-h/2,w,h);
    ctx.globalAlpha=1;
    if(j!==2)stroke([[1290,y+182],[1842,y+182]],'#203b52',1);
  }
  stroke([[L,919],[W-L,919]],'#1d344b',1.5);
  ctx.globalAlpha=.3+.7*ease(local,0,.055);
  subtitle(record.steps[step].text);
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
  const u=.006+.899*ease(t,0,.90);
  lanes([['s   基带',S.s,teal],['b   低通',S.b,blue],['c   调制',S.c,lilac],['d   信道',S.d,gold],['e   带通',S.e,blue],['f   解调',S.f,lilac],['g   低通',S.g,teal],['r   判决',S.r,green]],{u});
  const k=min(15,Math.floor(u*16));
  cardData([['发送数码','3  1  9  9',snow],['扫描时间',fmt(80*u,2)+' ms',gold],['位序',String(k+1).padStart(2,'0')+' / 16',teal],['本位输入',bits[k]+'   →   '+(bits[k]==='0'?'−1':'+1'),blue]])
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
  const idx=step===2?14:min(15,Math.floor(16*ease(part,0,2)));
  for(let j=0;j<4;j++){
    const p=P((j+.5)/4,165,0);
    text('3199'[j],p[0],p[1]-9,49,j===Math.floor(idx/4)?teal:snow,700,'center','num');
    stroke([P(j/4+.018,139,0),P((j+1)/4-.018,139,0)],alpha(muted,.54),1.6);
  }
  for(let i=0;i<16;i++){
    const x=(i+.5)/16,s=(bits[i]==='0'?-1:1),c=s<0?gold:teal;
    const wave=clamp(.3+.7*ease(part*11-i*.46+1,0,1));
    prism(P,x-.023,x+.023,s*111*wave,.22,.68,c,i===idx?1:.71);
    const top=P(x,s*111*wave,.68);
    text(bits[i],top[0],top[1]-(s>0?48:24),28,c,700,'center','num');
    const ix=P(x,-137,1);text(i+1,ix[0],ix[1]+22,21,i===idx?teal:muted,600,'center','num');
    if(i===idx){light(P(x,0,.68),snow);stroke([P(x,0,.68),P(x,-134,1)],'#ffefd1',1.5,[3,4])}
  }
  text('位序，从 1 开始',1183,789,22,muted,400,'right');
  cardData([['数码的四位权重','8    4    2    1',snow],['第 '+(idx+1)+' 位的样点下标',idx*40+'  –  '+(idx*40+39),gold],['总点数','16 × 40 = 640',teal]])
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
  const hz=step===0?mix(0,300,ease(local)):step===1?mix(300,1000,ease(local)):mix(1000,1200,ease(local,.02,.62));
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
    part=step+local;ctx.save();shell();
    const scene={overview:over,encode,branches,design,window:windowScene,tx,delay,mod,shift,spectra,noise,bp,mix:mixer,rx,decision,threshold,eye,sample,orders,phase,summary}[record.id];
    scene();
    const shade=1-min(ease(frame,0,11),ease(record.frames-frame,0,11));
    if(shade>0)box(0,0,W,H,alpha('#061020',shade));
    ctx.restore();
    return canvas;
  };
}



// The displayed output sample is aligned, so the sum reads a later sample of
// the full convolution. Indices outside the finite input return zero.
function tx(){
  const taps=source.lp, data=taps.map((h,i)=>source.s[644-i]??0);
  const terms=taps.map((h,i)=>h*data[i]);
  const i=round(128*ease(part,.35,2.62));
  lanes([['倒序输入',data,blue,1,{stems:true}],['系数',taps,lilac],['乘积',terms,teal,0,{stems:true}]],
        {ticks:[0,32,64,96,128],u:i/128,amp:69});
  const sum=terms.slice(0,i+1).reduce((a,b)=>a+b,0);
  cardData([['输入  s['+(644-i)+']',644-i>639?'0   帧外补零':signed(data[i],0),blue],['系数  h₁['+i+']',signed(taps[i],6),lilac],['本项乘积',signed(terms[i],6),teal],['前 '+(i+1)+' 项之和',signed(sum,6),gold]]);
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
function focus(){return step===0?ease(local):step===1?1-ease(local):.5*ease(local,.02,.55)}
function localTime(series){
  const u=focus(),i=round(u*40),n=i+560;
  lanes(series.map(([name,v,c])=>[name,slice(v,560,600),c]),{u:i/40,amp:69,ticks:[70,71,72,73,74,75]});
  cardData([['样点 n',String(n),gold],...series.map(([name,v,c])=>[name,signed(v[n],6),c])]);
}
function noise(){localTime([['发射 c',source.c,blue],['噪声 w',source.w,lilac],['接收 d',source.d,teal]])}
function mixer(){localTime([['带通 e',source.e,blue],['本振 × 2',span(640,n=>2*cos(pi*n/4)),lilac],['解调 f',source.f,teal]])}
function filtered(pass){
  const S=source,f1=pass?S.Fd:S.Ff,f2=pass?S.Fe:S.Fg,R=pass?S.B:S.L;
  const i=round(320*(step===0?(pass?.4:.8)*ease(local):step===1?mix(pass?.4:.8,1,ease(local)):mix(1,pass?.4:.8,ease(local,.02,.46))));
  const scale=max(...f1,...f2);
  const loc=span(321,i=>R[round(i*7.8125)]);
  lanes([[pass?'输入 d':'输入 f',slice(f1,512,832),blue,scale],[pass?'带通增益':'低通增益',loc,lilac,1.1],[pass?'输出 e':'输出 g',slice(f2,512,832),teal,scale]],
        {u:i/320,spectral:true,amp:108,ticks:[0,500,1000,1500,2000,2500],P:camera({cx:678,cy:561,depth:555,pitch:.62,wide:862})});
  cardData([['检测频率',fmt(i*7.8125,1)+' Hz',gold],['输入幅度',fmt(f1[512+i],5),blue],['滤波器增益',fmt(loc[i],5),lilac],['输出幅度',fmt(f2[512+i],5),teal]]);
}
function bp(){filtered(true)}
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
  cardData([['输入  Eb / N₀',fmt(dB,2)+' dB',gold],['噪声项',signed(zAt(dB)-source.mu,6),lilac],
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
