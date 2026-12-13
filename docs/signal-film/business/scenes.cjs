// Pinhole projections and annotated traces for the extension lessons.
// Each data marker lives in the same coordinates as its projected trace.
// The 3-D diagrams illustrate memory and queues, the scatter plots use measured points.
module.exports=function(V){
  const {record:R,source:S,t,part,local:L,step:j,progress,substep,ctx,box,text,stroke,poly,dot,
    light,tag,arrow,cardData,camera,grid,ribbon,lanes,prism,teal,blue,gold,lilac,rose,green,
    snow,muted,line,hold,clamp,ramp,mix,ease,span,norm,fmt,signed,xy,alpha}=V;
  const {sin,cos,PI,abs,sqrt,round,floor,min,max,log10,hypot}=Math, tau=2*PI;
  const a=[blue,lilac,teal,gold,rose,green], u=ease(L,.025,.86), v=(j+u)/3, col=a[j];
  const [mode,...args]=R.view.split(';');
  const labels=R.steps.map(b=>b.label.split('｜')[0]), vals=R.steps.map(b=>b.stat[1]);
  function note(s,x=635,y=305,c=snow,sz=24,w=1050){
    text(s,x,y,sz,c,600,'center','ui',w)
  }
  function caption(s,c=teal){tag(s,[635,784],c,'center',22)}
  function cam(o={}){return camera({wide:917,depth:426,cx:645,cy:575,pitch:.53,yaw:.16-.25*t,...o})}
  function chain(){
    const P=cam({depth:294,pitch:.42}), active=labels[j];
    grid(P,9,4);
    for(let k=0;k<3;k++){
      const x=(k+.5)/3, c=a[k], y=68+38*ease(part-k,0,.45);
      ctx.globalAlpha=k<=j?1:.55;
      for(let b=0;b<4;b++){
        const z=.23+.135*b;
        prism(P,x-.116,x+.116,y,z,z+.093,c,k===j?.95:.55);
      }
      note(('0'+(k+1))+'   '+labels[k],...P(x,194,.42),c,26,268);
      note(vals[k],...P(x,-115,.62),snow,23,301);
      if(k!==2)arrow(P(x+.122,42,.51),P(x+.204,42,.51),muted,3);
      ctx.globalAlpha=1;
    }
    const p=P(.037+v*.924,129,.45);
    light(p,gold,10);stroke([p,xy(p,0,50)],gold,1.6);
    note(R.steps[j].label.split('｜')[1],635,311,col,29);
    caption((j<2?'下一步   →   '+labels[j+1]:'本步输出   '+vals[j]),j<2?muted:teal)
  }
  function bars(names,rows,legends,title,opts={}){
    const count=names.length, P=cam({wide:850,cy:620,depth:305,pitch:.49,yaw:.14-.22*t});
    const scale=opts.perGroup?null:norm(rows.flat());
    grid(P,count,4);
    for(let b=0;b<rows.length;b++){
      const c=opts.colors?.[b]||a[b], z=.08+b*.65/max(1,rows.length-1);
      note(legends[b],(b+.5)*1040/rows.length+115,309,c,23,1000/rows.length);
      for(let k=0;k<count;k++){
        const x=(k+.5)/count+(b-(rows.length-1)/2)*.29/count;
        const val=rows[b][k], y=202*val/(scale||norm(rows.map(r=>r[k])))*(.1+.9*ease(t,0,.19));
        const w=.31/count/rows.length;
        prism(P,x-w,x+w,y,z,z+.14,c,.92);
        if(rows.length===1||b===j||opts.all)
          note(String(val),...P(x,y+34,z+.08),c,21,125);
        if(b===rows.length-1)note(names[k],...P((k+.5)/count,-43,.99),snow,22,840/count);
      }
    }
    caption(title,col);
  }
  function scope(){
    const m=mode==='scatter'&&j===2||mode==='gray'&&j===2?8:4;
    const cloud=mode.startsWith('scatter'), on=mode==='scatter', phase=mode==='phase', rot=mode==='turn';
    const X=422,Y=536,B=150, F=(x,y)=>[X+x*B,Y-y*B], A=(angle,r=1)=>F(cos(angle)*r,sin(angle)*r);
    for(const r of [.5,1,1.5])stroke(span(101,k=>A(k*tau/100,r)),alpha(line,.34),1.5);
    for(let k=0;k<m;k++)stroke([F(0,0),A(k*tau/m,1.62)],alpha(muted,.58),1.45,[5,6]);
    for(const [angle,name] of [[0,'I'],[.25*tau,'Q']]){
      arrow(A(angle+PI,1.53),A(angle,1.60),muted,2);
      note(name,...xy(A(angle,1.62),16,5),snow,22);
    }
    const angle0=5*PI/4;
    for(let k=0;k<m;k++){
      const th=(2*k+1)*PI/m,p=A(th),c=teal;
      stroke([xy(p,-9),xy(p,9)],c,2.4);stroke([xy(p,0,-9),xy(p,0,9)],c,2.4);
      if(!phase)note((k^(k>>1)).toString(2).padStart(m===8?3:2,'0'),...A(th,1.44),c,22);
    }
    function side(title,rows){
      note(title,941,384,col,26,400);
      rows.forEach(([s,n,c],i)=>{
        const y=452+i*86;stroke([[755,y-33],[1130,y-33]],alpha(line,.32));
        text(s,758,y,22,muted);text(n,1126,y,24,c||snow,600,'right','num',245)
      })
    }
    if(cloud){
      const trace=S['point'+m+(on?'on':'off')], n=round(mix(1,trace.length,on&&m===8?u:min(1,1.45*v)));
      for(let i=0;i<n;i+=on?1:2)dot(F(trace[i][4],trace[i][5]),on?2.3:2.95,alpha(on?blue:gold,.6));
      const k=trace[n-1], p=F(k[4],k[5]);arrow(F(0,0),p,gold,2.6);light(p,gold,6);
      side((m===8?'8PSK':'QPSK')+(on?'    同步开启':'    同步关闭'),
        [['符号下标',String(n-1)],['实测 I',signed(k[4],4),gold],['实测 Q',signed(k[5],4),gold],['发送标签',k[1].toString(2).padStart(m===8?3:2,'0'),teal]]);
      caption('无噪声实测     ·     十字为参考位置，圆点为接收样本',blue);
    }else if(phase||rot){
      const add=12.6*PI/180, offset=55*PI/180;
      const x=phase?0:angle0, sh=phase?(j?1:u):j?1:u;
      const frac=phase?(j===0?0:j===1?u:1):0;
      const stop=phase?9:j===0?0:round(9*(j===1?u:1));
      for(let k=0;k<=stop;k++){
        const th=x+offset*sh+k*add*(1-frac);
        arrow(F(0,0),A(th),alpha(k===stop?gold:lilac,.56),2.2);
        dot(A(th),4,teal);
      }
      const final=x+offset*sh+stop*add*(1-frac);
      light(A(final),gold,7.4);
      side(phase?'已消去调制角':'固定发送标签 11',
        [['初相',fmt(sh*55,1)+'°'],['相邻转角',fmt(12.6*(1-frac),2)+'°',lilac],['末箭头角度',fmt((final*180/PI)%360,1)+'°',gold],['示意间隔',String(stop)+' T']]);
      caption(phase?'同向的箭头叠加后幅度最大':'固定 11 重复发送    ·    只显示载波旋转',col)
    }else{
      const k=j===0?min(3,floor(4*u)):j===1?2:min(7,floor(8*u)), th=(2*k+1)*PI/m,p=A(th);
      poly([[X,Y],...span(41,i=>A((k+i/40)*tau/m,1.52))],alpha(gold,.14));
      stroke([F(cos(th),0),p,F(0,sin(th))],gold,1.9,[4,4]);arrow(F(0,0),p,gold,3);light(p,gold,7);
      side('格雷码与圆周下标',[['下标 j',String(k)],['标签',(k^(k>>1)).toString(2).padStart(m===8?3:2,'0'),teal],['角度',fmt(th*180/PI,1)+'°',gold],['坐标',signed(cos(th))+'  '+signed(sin(th))]]);
      caption('每个扇区宽 '+fmt(360/m,0)+'°    ·    边界到中心 '+fmt(180/m,1)+'°');
    }
  }
  function arrayView(){
    const pilot=mode==='pilot', P=cam({wide:945,depth:468,pitch:.62});
    grid(P,16,4);
    const sel=Math.round(v*63);
    for(let k=0;k<64;k++){
      const x=(k%16)/16,z=floor(k/16)/4, c=pilot?(k<5||k>58?muted:blue):k===40?gold:k>40?line:a[floor(k/16)%3];
      const h=pilot?(k<5||k>58?18:53):k>40?11:50;
      prism(P,x+.005,x+.057,h,z+.012,z+.21,c,.76);
      note(pilot?String(k):String(16*k),...P(x+.031,h+6,z+.1),snow,pilot?19:16,52);
      if(k===(pilot?sel:Math.min(40,round(40*ease(t,0,.45)))))light(P(x+.03,h+38,z+.08),gold,7);
    }
    note(pilot?'前导下标 0 至 63    ·    每行连续 16 拍':'每格标首线程号    ·    金色格从 640 开始',635,308,col);
    caption(pilot?'有效下标   5 … 58     ·     54 个复数参与相关':'教学网格含 4 行    ·    645 个输出只需启动前 3 行',gold);
  }
  function timeline(names,rows,end,unit,foot){
    const P=cam({wide:894,depth:528,cy:549,pitch:.65,yaw:.066-.12*t,cx:683});
    grid(P,10,6);
    let pos=0;
    rows.forEach(([lo,hi,label],k)=>{
      const z=.08+k*.366, c=a[k], l=lo/end,r=hi/end;
      note(names[k],...xy(P(0,0,z+.1),-85,-4),c,20,145);
      prism(P,l,r,43,z,z+.159,c,.77);
      note(label,...P(clamp((l+r)/2,.20,.8),101,z+.103),snow,22,420);
      if(k===j)pos=mix(l,r,u);
    });
    stroke([P(pos,69,0),P(pos,69,.99)],gold,2);
    light(P(pos,69,.15+j*.366),gold,8);
    for(let k=0;k<=5;k++)note(fmt(k*end/5,end<10?1:0),...P(k/5,-32,1),muted,20);
    note('0 — '+end+' '+unit,975,301,col,23,370);
    caption(foot,col)
  }
  function rx(){
    switch(mode){
      case 'scatter4':case 'gray':case 'turn':case 'phase':case 'scatter':return scope();
      case 'pilot':case 'threads':return arrayView();
      case 'timeline':return timeline(['锁定估计','前导占用','数据左界'],[[0,131.375,'131.375 ms'],[31.375,351.375,'320 ms'],[0,351.375,'351.375 ms']],400,'ms','原点是发送时刻    ·    开头的 31.375 ms 是估计延迟');
      case 'track':case 'loop':{
        const q=S.point4on,loop=mode==='loop',end=loop?1023:12;
        const rows=loop?[['延迟 − 6T',8,6],['相位误差',7,0]]:[['实部  I',4,0],['虚部  Q',5,0]];
        const k=loop?round(end*v):j===2?round(12*u):0;
        lanes(rows.map(([n,i,b],k)=>[n,q.slice(0,end+1).map(x=>x[i]-b),a[k],undefined,loop?{}:{stems:true}]),{P:cam({cy:566,depth:490,pitch:.57,cx:677,wide:872}),amp:68,u:k/end,ticks:loop?[0,256,512,768,1023]:[0,3,6,9,12],xname:'数据符号下标'});
        note('k = '+k+'     n = '+fmt(q[k][6],3)+'      '+(loop?'延迟 '+fmt(q[k][8],4)+' T':'I = '+signed(q[k][4])+'   Q = '+signed(q[k][5])),648,299,gold,23);
        return;
      }
      case 'ber':{
        const P=cam({depth:430,pitch:.55,cy:620,yaw:.13-.17*t});
        grid(P,6,4);
        S.ber.forEach((vs,k)=>{
          const z=k/3, pts=vs.map((p,i)=>[i/6,-log10(p)*57]);
          ribbon(P,pts,z,a[k],3,.08);
          pts.forEach(([x,y],i)=>dot(P(x,y,z),5,vs[i]<.000366?hold:a[k],a[k],2));
          note([8000,6400,4000,2000][k]+' Hz',...xy(P(0,pts[0][1],z),-60,0),a[k],19,102);
        });
        for(let i=0;i<7;i++)note(String(4*i-8),...P(i/6,-31,1),snow,21);
        const idx=j===0?4:j===1?5:6,z=j===2?Math.round(3*u):0;
        light(P(idx/6,-log10(S.ber[z][idx])*57,z/3),gold,7);
        note('高度 = −log10(p)     ·     横轴 Eb/N0（dB）',542,292,snow,23);
        return;
      }
      case 'tiles':return timeline(['第 0 片','第 1 片','重叠输入'],[[0,53,'输出 0 … 262143'],[53,100,'输出从 262144 开始'],[39,53,'262016 … 262143']],100,'图示刻度','重叠处传的是 128 个旧输入，输出按起点各写一次');
      case 'perf':return bars(['16 位','8192 位','32768 位'],[S.perf.filter((_,i)=>!(i%2)),S.perf.filter((_,i)=>i%2)],['CPU    /    ms','CUDA    /    ms'],'组内较矮的一列耗时更短    ·    基准表取中位数',{all:true,perGroup:true});
      default:return false;
    }
  }
  // Extension renderers
  const tools={V,mode,args,note,caption,cam,bars,col,u,v,chain,timeline};
  if(rx()===false){
    const render=R.part.startsWith('03')?require('./packets.cjs'):R.part.startsWith('04')?require('./media.cjs'):require('./services.cjs');
    if(!render||render(tools)===false)chain();
  }
  cardData(R.steps.map((b,k)=>[b.stat[0],b.stat[1],k<=j?a[k]:muted]));
};
