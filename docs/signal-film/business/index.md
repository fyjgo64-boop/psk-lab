# PSK Lab 业务动画分章索引

四部共 44 分 33 秒。时间码从各自影片开头起算，向下取到整秒。点击章节标题可读逐句讲解、手算式和对应源码。

[手推练习与解答](README.md) · [五部连播清单](../../../output/video/PSK_Lab_Course.m3u8)

## [02　星座为什么会转，接收机怎样追上它](../../../output/video/PSK_Lab_02_Receiver.mp4)

| 起点 | 问题 | 第一个执行位置 |
|---|---|---|
| 00:00 | [没有加噪声，为什么还会错 1008 位？](receiver.md#s01) | [simulation.cpp 第 61 行](../../../src/simulation.cpp#L61) |
| 00:38 | [为什么二进制 11 指向第三象限？](receiver.md#s02) | [simulation.cpp 第 22 行](../../../src/simulation.cpp#L22) |
| 01:14 | [把失步拆成三个可以单独计算的量](receiver.md#s03) | [simulation.cpp 第 327 行](../../../src/simulation.cpp#L327) |
| 01:50 | [插入导频以后，怎样把未知的转动单独留下？](receiver.md#s04) | [simulation.cpp 第 303 行](../../../src/simulation.cpp#L303) |
| 02:33 | [相邻两拍相乘，为什么能读出 7 赫兹？](receiver.md#s05) | [simulation.cpp 第 96 行](../../../src/simulation.cpp#L96) |
| 03:13 | [131 毫秒锁定，为什么还要发 320 毫秒前导？](receiver.md#s06) | [simulation.cpp 第 125 行](../../../src/simulation.cpp#L125) |
| 03:57 | [第一个数据点，为什么会落在数组下标 2830.5？](receiver.md#s07) | [simulation.cpp 第 157 行](../../../src/simulation.cpp#L157) |
| 04:39 | [下一次为什么没有简单地往后数 40 格？](receiver.md#s08) | [simulation.cpp 第 171 行](../../../src/simulation.cpp#L171) |
| 05:21 | [星座还有厚度，为什么误码已经归零？](receiver.md#s09) | [simulation.cpp 第 164 行](../../../src/simulation.cpp#L164) |
| 06:06 | [把误码图的一行数据从头算出来](receiver.md#s10) | [simulation.cpp 第 437 行](../../../src/simulation.cpp#L437) |
| 06:53 | [把卷积交给显卡，线程 132 具体算哪一个数？](receiver.md#s11) | [cuda_backend.cu 第 143 行](../../../src/cuda_backend.cu#L143) |
| 07:36 | [第 262144 个下标，为什么必须向前多读 128 格？](receiver.md#s12) | [cuda_backend.cu 第 288 行](../../../src/cuda_backend.cu#L288) |
| 08:20 | [两台计算器都错了 440 位，怎样算通过？](receiver.md#s13) | [check.cpp 第 282 行](../../../src/check.cpp#L282) |
| 09:06 | [只有 16 位时，为什么 CPU 反而更快？](receiver.md#s14) | [cuda_backend.cu 第 274 行](../../../src/cuda_backend.cu#L274) |

## [03　最后的 434 字节怎样穿过三条链路](../../../output/video/PSK_Lab_03_Packets.mp4)

| 起点 | 问题 | 第一个执行位置 |
|---|---|---|
| 00:00 | [PDF 只剩 434 字节，为什么还要发满一帧？](packets.md#s01) | [link.cpp 第 74 行](../../../src/link.cpp#L74) |
| 00:47 | [拿出文件头的第一个半字节，手算汉明码](packets.md#s02) | [link.cpp 第 98 行](../../../src/link.cpp#L98) |
| 01:34 | [第一条路，把 14560 位变成单载波波形](packets.md#s03) | [link.cpp 第 232 行](../../../src/link.cpp#L232) |
| 02:20 | [第二条路，为什么 64 个频格只放 36 组数据？](packets.md#s04) | [link.cpp 第 273 行](../../../src/link.cpp#L273) |
| 03:04 | [为什么把块尾的十六点复制到块头？](packets.md#s05) | [link.cpp 第 330 行](../../../src/link.cpp#L330) |
| 03:49 | [第三条路，接收机先量每个频格有多可靠](packets.md#s06) | [link.cpp 第 431 行](../../../src/link.cpp#L431) |
| 04:38 | [同一帧里，为什么有的格子装六位，有的装八位？](packets.md#s07) | [link.cpp 第 450 行](../../../src/link.cpp#L450) |
| 05:26 | [一个复数怎样从偏移位置回到正确的格子？](packets.md#s08) | [link.cpp 第 304 行](../../../src/link.cpp#L304) |
| 06:13 | [自适应要商量分配表，这笔时间算在哪里？](packets.md#s09) | [link.cpp 第 492 行](../../../src/link.cpp#L492) |
| 07:01 | [回看 587 号包，信噪比相同，为什么短包更容易出错？](packets.md#s10) | [link.cpp 第 304 行](../../../src/link.cpp#L304) |
| 07:52 | [显示纠正了 1810 个码字，可以放心保存吗？](packets.md#s11) | [link.cpp 第 126 行](../../../src/link.cpp#L126) |
| 08:38 | [按下接收后，原来的文件什么时候才会改变？](packets.md#s12) | [link.cpp 第 161 行](../../../src/link.cpp#L161) |

## [04　一帧画面怎样按时到达屏幕](../../../output/video/PSK_Lab_04_Media.mp4)

| 起点 | 问题 | 第一个执行位置 |
|---|---|---|
| 00:00 | [解码 180 帧，屏幕为什么只画了 116 帧？](media.md#s01) | [live_page.cpp 第 144 行](../../../src/live_page.cpp#L144) |
| 00:46 | [选录像、粘贴直播间、接入 UDP，机器各自读什么？](media.md#s02) | [media.cpp 第 171 行](../../../src/media.cpp#L171) |
| 01:33 | [菜单写着 360p，接收端为什么是 640 乘 348？](media.md#s03) | [stream.cpp 第 581 行](../../../src/stream.cpp#L581) |
| 02:20 | [换成摄像头，先看设备交付了什么](media.md#s04) | [camera_capture.cpp 第 26 行](../../../src/camera_capture.cpp#L26) |
| 03:09 | [麦克风和摄像头并没有一只共用的钟](media.md#s05) | [stream.cpp 第 992 行](../../../src/stream.cpp#L992) |
| 03:58 | [压缩完的一帧，究竟需要多少个通信帧？](media.md#s06) | [stream.cpp 第 1421 行](../../../src/stream.cpp#L1421) |
| 04:45 | [发 8000，实际只走 6633，缓存能撑多久？](media.md#s07) | [stream.cpp 第 426 行](../../../src/stream.cpp#L426) |
| 05:31 | [把刚才的速率代入程序，应该降到多少？](media.md#s08) | [stream.cpp 第 464 行](../../../src/stream.cpp#L464) |
| 06:16 | [运行时点一下按钮，哪些改动会把录像切成两段？](media.md#s09) | [live_page.cpp 第 1098 行](../../../src/live_page.cpp#L1098) |
| 07:04 | [回到那 64 帧，它们在哪一行被丢掉？](media.md#s10) | [live_page.cpp 第 144 行](../../../src/live_page.cpp#L144) |
| 07:55 | [显示 4K 内容，为什么要分开看解码、提交和上屏？](media.md#s11) | [native_preview.cpp 第 731 行](../../../src/native_preview.cpp#L731) |
| 08:47 | [拖到第六秒，原片和接收片怎样找到同一幅画面？](media.md#s12) | [video_compare.cpp 第 243 行](../../../src/video_compare.cpp#L243) |
| 09:36 | [传输摘要完全一致，画面为什么还有损失？](media.md#s13) | [video_quality.cpp 第 76 行](../../../src/video_quality.cpp#L76) |
| 10:30 | [五档整片跑完，什么结论才站得住？](media.md#s14) | [video_quality.cpp 第 100 行](../../../src/video_quality.cpp#L100) |

## [05　多种业务共用一条信道，故障怎样回放](../../../output/video/PSK_Lab_05_Services.mp4)

| 起点 | 问题 | 第一个执行位置 |
|---|---|---|
| 00:00 | [传感器已经升到 42 度，接收端为什么还没报警？](services.md#s01) | [services.cpp 第 193 行](../../../src/services.cpp#L193) |
| 00:53 | [没有动发射功率，接收幅度为什么会跌进深谷？](services.md#s02) | [radio.cpp 第 42 行](../../../src/radio.cpp#L42) |
| 01:44 | [一帧内的信道会变，机器要为每个点重算 32 次吗？](services.md#s03) | [radio.cpp 第 78 行](../../../src/radio.cpp#L78) |
| 02:32 | [四种业务怎样共用上次的 1024 字节？](services.md#s04) | [services.cpp 第 52 行](../../../src/services.cpp#L52) |
| 03:23 | [收到了 104 个视频分片，为什么只交付 20 张图？](services.md#s05) | [services.cpp 第 43 行](../../../src/services.cpp#L43) |
| 04:13 | [告警只有十二字节，也会在队列里过期吗？](services.md#s06) | [services.cpp 第 485 行](../../../src/services.cpp#L485) |
| 05:02 | [同样的四条队列，三种策略接下来各会发谁？](services.md#s07) | [services.cpp 第 228 行](../../../src/services.cpp#L228) |
| 05:51 | [三种调度放到同一组过载实验里，哪一种更好？](services.md#s08) | [services.cpp 第 677 行](../../../src/services.cpp#L677) |
| 06:44 | [信道变差和调度拥堵，仪器怎样分辨？](services.md#s09) | [services.cpp 第 353 行](../../../src/services.cpp#L353) |
| 07:32 | [点冻结快照时，暂停的是哪一部分？](services.md#s10) | [observation.cpp 第 61 行](../../../src/observation.cpp#L61) |
| 08:24 | [摄像头一开，画面和网络一起卡，先量哪几个量？](services.md#s11) | [system_probe.cpp 第 176 行](../../../src/system_probe.cpp#L176) |
| 09:20 | [第一次拒帧后，程序如何在原地重做一遍？](services.md#s12) | [diagnostics.cpp 第 329 行](../../../src/diagnostics.cpp#L329) |
| 10:11 | [事后只拿到一份日志，能看到完整画面吗？](services.md#s13) | [replay.cpp 第 31 行](../../../src/replay.cpp#L31) |
| 11:03 | [实验归档里，哪些数据值得连续保存？](services.md#s14) | [experiment.cpp 第 561 行](../../../src/experiment.cpp#L561) |
| 11:56 | [把播放头拖到 1.250 秒，怎样找到那幅画面对应的包？](services.md#s15) | [experiment.cpp 第 892 行](../../../src/experiment.cpp#L892) |
| 12:51 | [怎样证明一次回放真的对上了？](services.md#s16) | [experiment_page.cpp 第 201 行](../../../src/experiment_page.cpp#L201) |
