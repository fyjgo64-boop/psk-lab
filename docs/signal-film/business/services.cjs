// Mobile channel, four service queues, instrument captures and the replay timeline.
module.exports=({V,mode,note,caption,cam,bars,col,u,v,timeline})=>{
  const {source:S,step:j,t,grid,prism,stroke,dot,lanes,light,span,alpha,teal,blue,gold,lilac,rose,
    snow,muted,line,hold,fmt,ease,arrow,poly,xy,record:R}=V;
  const {abs,round,floor,sin,cos,min,max,hypot,PI}=Math;
  const names=['遥测','音频','视频','后台'],cols=[blue,lilac,teal,gold];
  const keys=['360p30','720p60','1080p60','4K60','4K120'];
  if(mode==='rays'){
    const P=cam({cy:554,wide:804,depth:550,pitch:.74});
    grid(P,8,6);
    const x=.37+.26*t;
    for(let i=0;i<32;i++){
      const angle=i*PI/16, c=cos(angle)<0?blue:teal;
      const p=P(.5+.47*cos(angle),47,.5+.49*sin(angle)),q=P(x,58,.5);
      stroke([p,q],alpha(c,.39),1.6);
      const l=(t*4+i*.32)%1;
      dot(p,4.5,c);dot([p[0]+l*(q[0]-p[0]),p[1]+l*(q[1]-p[1])],3.4,c)
    }
    prism(P,x-.026,x+.026,73,.45,.55,gold,.95);
    arrow(P(x,86,.5),P(x+.20,86,.5),gold,4,14);
    note('角度示意     ·     沿行进方向的投影决定频移',635,304,col,24);
    caption('32 个方向分区    ·    蓝色和青色表示投影符号不同',gold)
  }else if(mode==='fading'||mode==='knots'){
    const knot=mode==='knots',k=round(400*v),q=S.mobile;
    const c=cam({depth:499,pitch:.59,cx:678,cy:568});
    const d=knot?[['实部',q.map(r=>r[1]),blue],['虚部',q.map(r=>r[2]),lilac]]:
      [['瑞利',q.map(r=>hypot(r[1],r[2])),blue,2.4],['莱斯',q.map(r=>hypot(r[3],r[4])),teal,2.4]];
    lanes(d,{P:c,amp:knot?77:120,ticks:[0,20,40,60,80,100],xname:'仿真时间  /  ms',u:v,spectral:!knot});
    note('t = '+fmt(q[k][0],2)+' ms     '+d.map(([name,data])=>name+' '+fmt(data[k])).join('      '),655,305,gold,23)
  }else if(mode==='noise'){
    if(j===0){
      lanes([['实部',S.noise.map(r=>r[0]),blue,.032],['虚部',S.noise.map(r=>r[1]),teal,.032]],
        {P:cam({cy:567,pitch:.57,cx:678}),u,amp:67,ticks:[0,41,82,122,163],xname:'噪声样点下标'});
      note('复噪声的前 164 个样点    ·    同一尺度',635,306,col,23);
    }else{
      const P=cam({cy:653,depth:254,pitch:.47,yaw:.1-.15*t}), hist=j===1;
      grid(P,8,4);const values=hist?S.hist:S.psd, n=values.length;
      const pts=values.map((p,i)=>P((i+.5)/n,hist?p*546:(p+105)*36,.53));
      if(hist)values.forEach((p,i)=>prism(P,(i+.04)/n,(i+.96)/n,p*546,.28,.72,blue,.8));
      else{
        const ref=P(0,180,.53);
        stroke([ref,P(1,180,.53)],gold,2,[8,6]);
        stroke(pts,teal,2.5)
      }
      for(let i=0;i<=4;i++)note(hist?String(2*i-4):fmt(i*.5-1,1),...P(i/4,-52,.81),snow,21);
      const k=round(u*(n-1));
      light(pts[k],gold,7);
      note(hist?'标准化 I    ·    箱宽 0.25    ·    当前密度 '+fmt(values[k],4):
        '双边 Welch 谱    ·    当前 '+fmt(values[k],2)+' dB/Hz    ·    金线 −100',635,313,col,25);
      caption(hist?'横轴为 I 除以理论标准差':'横轴为频率（MHz）    ·    31 段平均，纵轴从 −105 dB/Hz 起')
    }
  }else if(mode==='scope'){
    const x=j===2?.68:v, samples=S.node.slice(0,100);
    lanes([['发射 I',samples.map(p=>p[0]),blue],['发射 Q',samples.map(p=>p[1]),teal]],
      {P:cam({cy:568,pitch:.57,cx:678}),u:x,amp:74,ticks:[0,25,50,75,99],xname:'实际采样下标'});
    note((j===2?'冻结读数    ':'查看波形    ')+'n = '+round(99*x)+'    ·    取前 100 个复采样',635,302,col,23)
  }else if(mode==='policies'){
    const a=[8,12,16].map(i=>S.service[i]);
    const vals=j===0?a.map(r=>+r[8]):j===1?a.map(r=>+r[17]):[8,12,16].map(i=>+S.service[i+2][13]);
    bars(['按到达顺序','轮询','实时优先'],[vals],[[ '成功交付的遥测条数','遥测时延 P95   /   ms','重组成功的图片数'][j]],
      ['共 30 条遥测    ·    其余 29 条去哪里了？','第一组只有一条成功    ·    时延短不等于服务好','优先照顾语音和遥测，也要检查完整图像数'][j])
  }else if(mode==='order'||mode==='deadlines'||mode==='mux'){
    const P=cam({cy:552,depth:506,pitch:.67,cx:692,wide:854});
    grid(P,9,4);
    const ix=[3,2,0][j], order=mode==='order',dead=mode==='deadlines';
    for(let k=0;k<4;k++){
      const z=.028+k*.258,c=cols[k];
      note(names[k],...xy(P(0,18,z+.09),-59,0),c,21);
      if(order){
        const nums=[1,2,4,7],x=k===ix?.145*ease(u):0;
        for(let q=0;q<nums[k];q++){
          const b=.755-.094*q+(q===0?x:0);
          prism(P,b,b+.076,38,z,z+.14,c,k===ix?1:.52)
        }
        note([20,15,10,0][k]+' ms',...P(.87,81,z+.09),c,21);
        if(k===ix)light(P(.789+x,59,z+.065),gold,6)
      }else{
        const info=dead?[100,120,350,1000]:[12,320,1000,1000],x=info[k]/1000;
        prism(P,0,1,7,z,z+.14,muted,.22);
        prism(P,0,x,39,z,z+.14,c,.88);
        note(String(info[k])+(dead?' ms':' B'),...P(max(.09,x*.5),74,z+.09),snow,20);
        light(P(min(x,v),41,z+.075),gold,5.2)
      }
    }
    note(order?'队首在右    ·    数值为队首产生时刻':dead?'各队列允许的等待时间':'一片能放的正文    ·    视频和文件取满片举例',645,292,snow,22);
    caption(order?'当前选择    →    '+names[ix]:dead?'排队上限依次为 12、12、96、160 包':'业务头另占 24 字节    ·    小消息也占一个物理帧',col)
  }else if(mode==='pieces'||mode==='shots'||mode==='events'){
    const frames=mode==='shots',ev=mode==='events',n=ev?5:frames?12:5;
    const P=cam({cy:577,pitch:.48,depth:400,wide:947});
    grid(P,n,3);
    for(let i=0;i<n;i++){
      const x=(i+.5)/n,limit=frames?.43:.38, c=ev?cols[i%4]:!frames&&j===1&&i===2?rose:cols[i%3];
      prism(P,x-limit/n,x+limit/n,frames?94:85,.22,.68,c,i<=round((n-1)*u)?1:.37);
      if(frames)for(let b=0;b<3;b++)stroke([P(x-.029,22+b*20,.69),P(x+.028,22+b*20,.69)],snow,1.6);
      note(ev?'第 '+2**i+' 次':frames?fmt(i*.25,2):'分片 '+i,...P(x,142,.53),c,frames?18:23);
      note(ev?(i===0?'原地复算':'抽样记录'):frames?'#'+(i+1):i===2&&j===1?'缺口':i===4?'995 B':'1000 B',...P(x,-65,.57),c,22);
    }
    note(ev?'拒帧累计值    ·    记下 1、2、4、8、16 …':frames?'接收端预览采样    ·    间隔单位为秒':'同一图像编号    ·    按分片序号重新装配',635,312,snow,25);
    caption(ev?'只复算首次拒帧    ·    不会重新交付':frames?'示意    ·    不用插值伪造采样之间的画面':j===1?'缺少一片，整图无法完成':'合计 4995 字节，分 5 片发送',col);
  }else if(mode==='archive'){
    timeline(['媒体参考','接收预览','原始 I/Q'],[[0,1000,'连续记录示意'],[0,1000,'按提交时间保存'],[400,600,'事件前后各 100 ms']],1000,'ms','示例事件位于 500 ms    ·    长时同步模式')
  }else if(mode==='playhead'){
    timeline(['直播源帧','接收画面','音频采样'],[[0,33,'1233 ms'],[0,50,'1250 ms'],[40,50,'块内前进 480 帧']],100,'ms','图示起点为 1200 ms    ·    接收帧仍用自己的时间戳')
  }else if(mode==='audit'){
    const P=cam({cy:658,pitch:.52,depth:350,wide:866,cx:675,yaw:.11-.2*t});
    grid(P,5,3);
    for(let k=0;k<3;k++){
      const z=.01+.33*k;
      note(['内置','USB','B 站'][k],...xy(P(0,48,z+.1),-69,0),cols[k],22);
      for(let i=0;i<5;i++){
        const x=(i+.5)/5,h=S.sync[i+k*5]*5.4;
        prism(P,x-.048,x+.048,h,z,z+.14,cols[k],k===j?.97:.56);
        if(k===j)note(String(S.sync[i+k*5]),...P(x,h+36,z+.11),snow,21)
      }
    }
    for(let i=0;i<5;i++)note(keys[i],...P((i+.5)/5,-49,1),muted,20);
    note('各组回放偏差 P95    /    ms    ·    最大 40.625 ms',640,299,snow,24)
  }else return false;
  return true;
};
