// Geometric test charts, clocks and queues. No audio or imagery from the user's recordings.
module.exports=({V,mode,note,caption,cam,bars,col,u,v,timeline})=>{
  const {source:S,record:R,step:j,t,grid,prism,stroke,poly,box,arrow,light,span,xy,alpha,teal,blue,gold,lilac,rose,green,snow,muted,line,hold,fmt,ease}=V;
  const {abs,round,floor,sin,cos,min,max,PI}=Math;
  const keys=['360p30','720p60','1080p60','4K60','4K120'], cols=[blue,lilac,teal,gold];
  if(mode==='screen'){
    const P=cam({cy:540,wide:863,depth:464,yaw:.33-.17*t,pitch:.34});
    const orig=R.id==='origin',size=R.id==='encode';
    const texts=orig?['输入    180 帧','解码    180 帧','绘制    116 帧']:size?['原片    2560 × 1394','等比例缩放    640 × 348','压缩    平均 3750 B ／ 帧']:['完整解码    3840 × 2160','GPU 缩放    2560 × 1440','交换链提交    ≠    上屏测量'];
    for(let k=0;k<3;k++){
      const z=k*.39,x=k*.188+.046,w=.55,c=cols[k];
      const pt=(a,b)=>P(x+a*w,142-b*277,z);
      function rect(a,b,r,d,co){poly([pt(a,b),pt(a+r,b),pt(a+r,b+d),pt(a,b+d)],co)}
      rect(0,0,1,1,'#0e2942');
      for(let s=0;s<14;s++)rect(s/14,.11,.069,.11,alpha([teal,green,gold,lilac,blue,rose,snow][s%7],.83));
      for(let n=0;n<26;n++)rect(.01+n*.038,.75,.018,.17,n%2?blue:snow);
      for(let n=0;n<7;n++)stroke([pt(.05,.27+n*.068),pt(.94,.27+n*.068)],alpha(muted,.3),1.3);
      const h=(t*2.1+k*.17)%1;
      const ball=(r,fill)=>poly(span(42,i=>pt(.13+h*.72+r*cos(i*PI/21),.477+.079*sin(2*PI*h)+r*1.77*sin(i*PI/21))),fill);
      ball(.087,c);ball(.045,hold);
      stroke([pt(0,0),pt(1,0),pt(1,1),pt(0,1),pt(0,0)],c,j===k?4:2.3);
      if(k===2)note('PSK   /   '+String(1+floor(v*179)).padStart(3,'0'),...pt(.25,.054),snow,18);
    }
    note(texts[j],635,306,col,27);
    caption('程序绘制的运动测试图     ·     几何关系示意',muted)
  }else if(mode==='cameras'){
    const h=j!==0?1:0;
    const r=S.cam.map(x=>round(x[h]*10)/10);
    bars(keys,[r.slice(0,5),r.slice(5)],['内置摄像头','USB 摄像头'],h?'实测采集帧率    /    fps':'实际采集高度    /    像素',{all:true})
  }else if(mode==='profiles'){
    bars(keys,[S.profiles.map(x=>x[0])],['整片接收解码帧数    ·    源录屏 30 fps'],'扫描五个档位     ·     画面时间覆盖相同，输出帧数不同')
  }else if(mode==='clock'){
    const P=cam({cy:566,depth:486,pitch:.58,wide:883});
    grid(P,15,6);
    [3,5].forEach((n,k)=>{
      const z=.08+.6*k, c=k?teal:blue;
      for(let i=0;i<n;i++){
        prism(P,i/n+.005,(i+1)/n-.005,65,z,z+.21,c,i/n<v?.96:.39);
        note((k?'PCM  ':'画面  ')+i,...P((i+.5)/n,45,z+.2),snow,20);
      }
      note(k?'960 个采样帧   ×   5':'1/30 秒    ×   3',...P(.44,122,z+.1),c,24);
    });
    stroke([P(v,95,.0),P(v,95,1)],gold,3);light(P(v,95,.8),gold,8);
    for(let i=0;i<=5;i++)note(String(i*20),...P(i*.2,-32,1),muted,20);
    caption('同一时刻    '+fmt(v*100,1)+' ms    ·    两条轨道共享时间轴',gold)
  }else if(mode==='slice'){
    const P=cam({cy:575,pitch:.53,depth:390});grid(P,4,4);
    for(let k=0;k<4;k++){
      const x=k*.25,y=k===3?.24*678/1024:.24;
      prism(P,x+.005,x+.245,16,.48,.91,muted,.35);
      prism(P,x+.005,x+.005+y,82,.48,.91,cols[k],.92);
      note(k===3?'678 B':'1024 B',...P(x+.125,117,.65),snow,23);
      note(fmt(k*2.308,3)+' ms',...P(x+.121,-54,.78),cols[k],21);
    }
    prism(P,.005,.005+.24*3750/1024,78,0,.15,blue,.62);
    note('3750 B     ·     假设从空包开始',...P(.5,132,.05),blue,23);
    light(P(.005+.96*v,101,.71),gold,8);
    caption('每包用同样的空口时长    ·    末包未填满的部分也要发送')
  }else if(mode==='queue'||mode==='regulate'){
    const auto=mode==='regulate',P=cam({cy:616,depth:389,pitch:.43});
    grid(P,16,5);
    const n=auto?8-.5*v-5*max(0,v-.56):min(16,v*22);
    for(let k=0;k<16;k++){
      const x=k/16,c=k>=12?rose:k>=8?gold:teal;
      prism(P,x+.005,x+.058,8,.16,.85,muted,.35);
      if(k<n)prism(P,x+.005,x+.058,137*min(1,n-k),.16,.85,c,.98);
    }
    for(const [x,c,lab] of [[.25,lilac,'128 KiB'],[.5,gold,'256 KiB'],[1,rose,'512 KiB']]){
      stroke([P(x,0,.88),P(x,220,.88)],c,2,[4,6]); note(lab,...P(x,252,.88),c,22)
    }
    note(auto?'自动调速示意    ·    下调后排空积压':'恒定净流入    ·    每格 32 KiB',635,313,snow,25);
    caption(auto?'有音轨的候选值    →    5100 kbit/s':'t = '+fmt(n*32768/170875,2)+' s     ·     队列 '+fmt(n*32,1)+' KiB',auto?teal:n>=15?rose:gold)
  }else if(mode==='roll'){
    timeline(['原片','接收 A','接收 B'],[[0,10,'会话从 0 到 10 秒'],[0,4,'A 段 0 到 4 秒'],[4,10,'B 段 0 到 6 秒']],10,'s','整场的 6 秒    →    B 段从零算起的 2 秒')
  }else if(mode==='drops'){
    const P=cam({cy:687,pitch:.35,depth:255});
    grid(P,3,4);
    for(let k=0;k<3;k++){
      const [ok,drop]=S.drops[k],x=(k+.5)/3;
      const y=ease(t,.0,.16)*1.53, h=ok*y;
      if(drop)prism(P,x-.093,x+.093,180*y,.25,.78,gold,.93);
      prism(P,x-.095,x+.095,h,.242,.79,blue,1);
      note(String(ok)+' 次绘制',...P(x,h*.51,.81),snow,23);
      note(drop+' 帧丢弃',...P(x,180*y+51,.5),drop?gold:teal,22);
      note(['原离屏','旧版冷启动','修复后冷启动'][k],...P(x,-84,.45),k===j?teal:muted,22);
    }
    note('三次独立解码结果均为 180 帧',635,300,snow,23);
  }else if(mode==='pixels'){
    const P=cam({cy:561,pitch:.58,depth:465}),buf=[[60,152,106,181],[60,154,106,179]];
    grid(P,4,5);
    buf.forEach((seq,k)=>seq.forEach((n,i)=>{
      const x=i/4,z=k*.54+.12,c=k?teal:blue;
      prism(P,x+.035,x+.205,n*.62,z,z+.19,c,.8);
      note(String(n),...P(x+.12,n*.62+38,z+.12),snow,21);
      if(k)note('差   '+(n-buf[0][i]),...P(x+.12,-51,z+.17),gold,21)
    }));
    note('参考亮度（蓝）    与    解码亮度（青）',635,304,snow,24);
    caption('四个像素演算    ·    误差平方和 8，除以 4 得 2',col)
  }else return false;
  return true;
};
