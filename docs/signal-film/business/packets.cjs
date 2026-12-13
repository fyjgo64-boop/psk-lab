// Real packet captures joined to the schematic bit operations.
module.exports=({V,mode,args,note,caption,cam,bars,col,u,v})=>{
  const {source:S,step:j,t,part,grid,prism,stroke,dot,lanes,light,arrow,span,xy,alpha,teal,blue,gold,lilac,rose,green,snow,muted,line,hold,fmt,ease}=V;
  const {abs,round,floor,sqrt,min,max}=Math;
  const cols=[blue,lilac,teal];
  if(mode==='bytes'){
    const P=cam({cy:607,depth:365,pitch:.61});
    grid(P,10,4);
    for(let k=0;k<30;k++){
      const x=(k%10)/10,z=floor(k/10)*.27;
      prism(P,x+.007,x+.093,k===29?40:93,z,z+.19,k===29?gold:blue,k<=29*ease(t,0,.27)?1:.24);
      note(String(k),...P(x+.05,k===29?47:100,z+.09),snow,19)
    }
    const b=[0,.12,.5,.89,1];
    ['标头 12','数据 434','补零 590','CRC 4'].forEach((s,k)=>{
      const c=[lilac,teal,muted,gold][k];
      prism(P,b[k],b[k+1]-.005,52,.87,1,c,.86);
      note(s,...P((b[k]+b[k+1])*.5,13,1),snow,20)
    });
    note('文件流    →    29 个满帧 + 1 个尾帧',635,316,col,27);
    caption('最前排放大最后一帧    ·    标注为字节数，宽度为示意',gold)
  }else if(mode==='hamming'||mode==='error'){
    const err=mode==='error', seq=err?['0100001','0100011','0110011']:['··0·101','0100101','0100101'];
    const P=cam({depth:320,pitch:.42,cy:589});
    grid(P,7,3);
    const n=round(6*u);
    for(let k=0;k<7;k++){
      const x=(k+.5)/7,par=[0,1,3].includes(k), bad=err&&seq[j][k]!=='0100101'[k];
      const c=bad?rose:par?gold:teal;
      const h=seq[j][k]==='1'?128:42;
      prism(P,x-.052,x+.052,h,.27,.72,c,.85);
      note(seq[j][k],...P(x,h+49,.53),c,34);
      note((k+1).toString(2).padStart(3,'0'),...P(x,-60,.72),snow,23);
      if(k===n)light(P(x,h,.63),snow,7);
    }
    note(err?['单错    5 号位翻转','双错    5、6 号位翻转','错误示例    再次翻转第 3 位'][j]:'金色为三个校验位    ·    青色为四个信息位',635,318,col,26);
    caption(err?'红色标出相对原码字 0100101 的不同位':'下排是位置编号的二进制表示    ·    逻辑顺序 1 至 7')
  }else if(mode==='iq'||mode==='cp'){
    const cp=mode==='cp', start=cp?80:98, end=cp?80:90;
    const buf=S['node0'+(cp?'1':'0')].slice(start,start+end);
    const P=cam({cy:567,cx:677,depth:470,pitch:.57});
    lanes([['实部 I',buf.map(x=>x[0]),blue],['虚部 Q',buf.map(x=>x[1]),teal]],
      {P,u:cp?(j===0?.2+.8*u:j===1?.19*u:.2+.8*u):v,amp:76,ticks:cp?[0,16,32,48,64,79]:[98,120,143,165,187],xname:'复采样下标'});
    if(cp)for(const z of [.1,.83]){
      for(const x of [0,64/79])stroke([P(x,0,z),P(x+15/79,0,z)],gold,4);
    }
    note(cp?'金色两段相同     x[0 … 15] = x[64 … 79]':'训练末尾与数据开头    ·    横轴第 116 点起进入数据区',632,302,gold,22)
  }else if(mode==='bins'||mode==='tones'){
    const bins=mode==='bins',P=cam({cy:622,depth:302,pitch:.50,wide:960}), rows=S.tone3;
    grid(P,8,4);
    const n=bins?64:36;
    const idx=bins?round(63*v):j===2?Math.min(35,floor(36*u)):rows.findIndex(r=>r[0]===12);
    for(let i=0;i<n;i++){
      const [k,snr,order]=bins?[i-32,0,0]:rows[i];
      const p=[7,17].includes(abs(k)),active=abs(k)<=20&&k!==0;
      const h=bins?active?p?185:123:18:(snr-28)*18;
      const c=bins?active?p?gold:teal:muted:order===256?teal:blue;
      const x=(i+.5)/n;
      prism(P,x-.39/n,x+.39/n,h,.28,.65,c,.85);
      if(bins?p||[0,20,-20,-32,31].includes(k):i%4===0||i===35)
        note((k>0?'+':'')+k,...P(x,-60,.61),p?gold:snow,18);
      if(i===idx)light(P(x,h+13,.49),gold,6);
    }
    if(!bins)stroke([P(0,162,.64),P(1,162,.64)],gold,2.4,[7,5]);
    note(bins?'64 格  ／  40 占用  ／  4 导频  ／  36 数据':'有效信噪比（基线 28 dB）    ·    金线 37 dB',635,313,snow,25);
    caption(bins?'零频不装载    ·    负频率放在数组后半段':'k = '+rows[idx][0]+'      '+fmt(rows[idx][1],3)+' dB      →      '+rows[idx][2]+' QAM',col)
  }else if(mode==='qam'||mode==='mask'){
    const mask=mode==='mask', p=mask?S.old:S.decision3[0].slice(1);
    const X=414,Y=539,b=mask?1810:153;
    const F=(x,y)=>[X+(x+(mask?1.06:0))*b,Y-(y+(mask?1.06:0))*b];
    for(let i=0;i<16;i++)for(let k=0;k<16;k++){
      const [x,y]=F((2*i-15)/sqrt(170),(2*k-15)/sqrt(170));
      if(x>145&&x<690&&y>290&&y<760)dot([x,y],mask?7:3,alpha(blue,.73));
    }
    if(mask){
      const y=F(0,-14/sqrt(170))[1];
      stroke([[160,y],[667,y]],rose,2.5,[6,6]);
      note('判决边界',399,y-22,rose,21)
    }else{
      stroke([F(-1.45,0),F(1.45,0)],muted);stroke([F(0,-1.45),F(0,1.45)],muted);
    }
    const ij=[F(p[0],p[1]),F(p[2],p[3]),F(p[4],p[5])];
    const k=mask?1:j, tgt=ij[k], prev=ij[max(0,k-1)];
    if(k)arrow(prev,tgt,gold,2.6);
    const r=ij[0];stroke([xy(r,-9),xy(r,9)],teal,3);stroke([xy(r,0,-9),xy(r,0,9)],teal,3);
    light([prev[0]+(tgt[0]-prev[0])*u,prev[1]+(tgt[1]-prev[1])*u],gold,7);
    const lines=mask?['第 9 块     k = −16','发射 Q     −1.15045','边界 Q     −1.07375','接收 Q     −1.06564','标签    0  →  1']:['256 QAM     I 与 Q','发射    0.690，−0.383','均衡前    0.997，−0.549','均衡后    0.694，−0.387','最近电平    9，−5'];
    lines.forEach((s,i)=>note(s,926,361+i*81,i===k+1?gold:snow,24,438));
    caption(mask?'旧版局部放大    ·    纵轴越过最近邻判决中点':'小点为 256 个理想位置    ·    金色标出本次读数',col)
  }else if(mode==='cost'){
    bars(['单载波','固定四相','自适应','自适应＋回波'],[[14696,16320,4616,5096]],['每帧复采样点数'],'空口时长 = 总点数 ÷ 每秒复采样数')
  }else return false;
  return true;
};
