# PSK Lab · C++ 业务编程实战

[播放 MP4](PSK_Lab_CPP_Workshop.mp4) · [按源码和台词跳转](PSK_Lab_CPP_Workshop.html) · [中文字幕](PSK_Lab_CPP_Workshop.zh-CN.srt) · [完整示例](../../examples/receiver_workshop.cpp)

用两条四位数字消息写一个接收程序。先在空口连续发送 `3199` 和 `0039`，再破坏第一条的编码正文。验收时必须能说明接收机凭什么拒收，何时恢复，以及为什么换一个输入块长仍然得到同一串事件。

全片 20 分钟，含 9 章、44 节、181 段普通话合成旁白。代码动画按工程源文件逐行生成，窗口由 Windows 版 PSK Lab 实际运行后截取。小图中的电压、基带、相关和跟踪值取自示例受损组的 `--trace` 输出。手推数字、预算示例和软件仿真都在片中单独标明。离线检索只需要把 HTML 和 MP4 放在一起。

## 跟写与运行

在项目根目录的 PowerShell 7 中执行。第一次构建需要已配置好的本机 C++ 和 Qt 环境。下列命令指定 D 盘上的构建目录。教学示例链接项目的 `psk_core`，使用连续接收端的 CPU 逐样本实现。

```powershell
Set-Location 'D:\ChatGPT\数字通信系统仿真平台'
.\build.ps1 -BuildDir build/studio -CudaCompiler (Get-Command nvcc.exe).Source -Deploy
.\build\studio\psklab_workshop.exe
ctest --test-dir build/studio -R receiver_workshop --output-on-failure
```

编译完成后，下列命令在 D 盘的临时目录中生成一个新文件。每行是一点接收观测，时间为 `n / 8000` 秒。`rf` 是信道后的实电压，`e` 是带通输出，`f_i` 是混频实部，`g_i` 和 `g_q` 是两路低通输出。`score` 是最近一次搜索相关值，`tracking` 是当前是否在跟踪。

```powershell
$dir = New-Item -ItemType Directory -Path (Join-Path '.local' ('workshop-' + [guid]::NewGuid()))
.\build\studio\psklab_workshop.exe --trace | Set-Content -Encoding utf8 (Join-Path $dir 'receiver.csv')
```

## 验收记录

发送端设频偏 +2 Hz、初相 23°，标称载波 1 kHz，采样率 8 kHz，码元速率 200 Bd，滤波器 128 阶。信道采用默认无附加噪声、无回波配置。故障在编码之后、调制之前注入，翻转首帧正文开头 14 位，保留原校验字段。这个确定性试验用于检查拒收与恢复，不能据此估计随机信道下的误码概率。

| 接收采样号 n | 正常组 | 首帧受损组 |
|---:|---|---|
| 3030 | `candidate` | `candidate` |
| 3080 | `tracking` | `tracking` |
| 11485 | `delivered 3199` | `bad_crc` |
| 13990 | `candidate` | `candidate` |
| 14040 | `tracking` | `reacquired` |
| 22445 | `delivered 0039` | `delivered 0039` |

- 每帧有 64 个前导码元、126 个帧头码元和 84 个正文码元。两次结束事件相差 `22445 − 11485 = 10960` 点，等于 `274 × 40`。事件位置表示程序已经读取到哪里，不能直接当作首码元的采样中心。
- 把同一段受损电压分别按 1、13、257、7919 点分块，程序核对全部事件的类型、采样号和载荷。截到 8000 点应明确报告截断，全零输入应没有事件。
- `bad_crc` 表示正文校验失败。`reacquired` 表示失败后重新捕获。这组故障没有产生 `lost` 事件。不要把 CRC 失败解读成锁相环一定失锁。

## 片尾练习的复测答案

把 [示例第 31 行](../../examples/receiver_workshop.cpp#L31)的 `317` 改成 `318`，重新编译。保留原版，另用一份仅改这一行的源码验证，受损组实测如下。

| 事件 | 空闲 317 点 | 空闲 318 点 |
|---|---:|---:|
| `candidate` | 3030 | 3030 |
| `tracking` | 3080 | 3080 |
| `bad_crc` | 11485 | 11486 |
| `candidate` | 13990 | 13990 |
| `reacquired` | 14040 | 14040 |
| `delivered 0039` | 22445 | 22446 |

对称滤波器的名义总群延迟是 `3 × 128 / 2 = 192` 点，码元中心是 `(40 − 1) / 2 = 19.5` 点。第一码元名义中心从 528.5 移到 529.5。搜索按四分之一码元步进，每次 10 点，本次两次候选仍落在原来的搜索位置。精细定位和逐码元判决保留了这一点位移，两个帧末事件都晚 1 点。其他起点和噪声条件下，候选也可能跨过搜索步长。

## 分节导航

在[离线检索页](PSK_Lab_CPP_Workshop.html)搜索文件名、函数或中文讲解可以直接定位。下方链接对应成片所用源码。后续代码更新可能改变行号。

### 01　从接收结果倒推接口

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 00:00 | 写一个能拒收坏帧的接收机 | 窗口实测 |
| 00:22 | 看懂接收机给业务的回执 | 实跑日志 |
| 00:47 | 先在主函数写下两条路径 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L88-L95) |
| 01:09 | 给接收端划一条清楚的边界 | [`include/psklab/continuous.hpp`](../../include/psklab/continuous.hpp#L97-L114) |

### 02　编写发送业务

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 01:34 | 先构造对象，再输入样本 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L12-L19) |
| 01:57 | 用两层循环把比特变成时间 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L21-L29) |
| 02:23 | 把数字串封装成空口数据 | [`src/continuous.cpp`](../../src/continuous.cpp#L155-L162) |
| 02:47 | 构造紧挨着的两个帧 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L31-L43) |

### 03　从 C++ 循环手推波形

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 03:19 | 一行乘加怎样实现因果卷积 | [`src/continuous.cpp`](../../src/continuous.cpp#L86-L99) |
| 03:42 | 停下来手推三个抽头 | 手算 |
| 04:09 | 滤波之后，乘上谁的载波 | [`src/continuous.cpp`](../../src/continuous.cpp#L175-L187) |
| 04:32 | 算出群延迟，再加上起点 | 手算 |

### 04　拆开信道与接收时钟

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 04:58 | 让信道按接收时钟交付电压 | [`src/continuous.cpp`](../../src/continuous.cpp#L208-L222) |
| 05:31 | 分块读取的三处容易写错的地方 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L46-L59) |
| 06:05 | 从实信号恢复两路基带 | [`src/continuous.cpp`](../../src/continuous.cpp#L416-L427) |
| 06:35 | 在噪声里辨认训练序列 | [`src/continuous.cpp`](../../src/continuous.cpp#L270-L282) |
| 07:03 | 捕获只等待一个局部峰值 | [`src/continuous.cpp`](../../src/continuous.cpp#L305-L319) |

### 05　判决与环路怎样协作

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 07:26 | 同一串样本，三种判决 | [`src/continuous.cpp`](../../src/continuous.cpp#L358-L373) |
| 07:55 | 相位校正之后才看正负 | [`src/continuous.cpp`](../../src/continuous.cpp#L375-L390) |
| 08:22 | 把误差写回下一次取样 | [`src/continuous.cpp`](../../src/continuous.cpp#L404-L414) |
| 08:56 | 用退化工况检查接收机 | 窗口实测 |

### 06　注入故障，验证恢复

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 09:21 | 写一个能稳定复现的错误 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L31-L42) |
| 09:46 | 帧头告诉接收机还要等多久 | [`src/continuous.cpp`](../../src/continuous.cpp#L393-L403) |
| 10:11 | 把诊断日志和业务结果分开 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L61-L69) |
| 10:36 | 把预期写成可执行的测试 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L103-L115) |
| 11:04 | 再写两条负向测试 | [`examples/receiver_workshop.cpp`](../../examples/receiver_workshop.cpp#L117-L123) |
| 11:28 | 编译运行，逐点核对日志 | 实跑日志 |

### 07　写测量代码，区分误码和未判

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 11:56 | 错了多少位，漏了多少位 | [`src/continuous_lab.cpp`](../../src/continuous_lab.cpp#L100-L113) |
| 12:24 | 零误码的实验能证明什么 | [`src/continuous_lab.cpp`](../../src/continuous_lab.cpp#L117-L119) |
| 12:54 | 把真实接收性能与事后拟合分开 | [`src/continuous.cpp`](../../src/continuous.cpp#L455-L469) |
| 13:21 | 回到工程页验证独立接收 | 窗口实测 |

### 08　把判决结果交给文件和视频

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 13:51 | 从数字串扩展到文件业务 | [`src/media.cpp`](../../src/media.cpp#L324-L335) |
| 14:20 | 读到文件末尾，还差一次提交 | [`src/media.cpp`](../../src/media.cpp#L424-L445) |
| 14:49 | 把信道质量变成每个子载波的位数 | [`src/link.cpp`](../../src/link.cpp#L506-L514) |
| 15:18 | 为什么同一帧能用不同的星座 | [`src/link.cpp`](../../src/link.cpp#L708-L718) |
| 15:46 | 用空口净吞吐预算视频码率 | [`src/stream.cpp`](../../src/stream.cpp#L517-L522) |
| 16:14 | 缓冲快满时怎样降码率 | [`src/stream.cpp`](../../src/stream.cpp#L1742-L1757) |

### 09　多业务、复现与计算后端

| 起点 | 内容 | 对应位置 |
|---|---|---|
| 16:41 | 同一条无线链路上排四个队 | 窗口实测 |
| 17:09 | 把过期分片从队首移走 | [`src/services.cpp`](../../src/services.cpp#L517-L527) |
| 17:35 | M8 怎样把画面追到分组 | [`src/experiment_page.cpp`](../../src/experiment_page.cpp#L837-L849) |
| 18:05 | 声音和画面怎样共用播放时钟 | [`src/experiment_page.cpp`](../../src/experiment_page.cpp#L557-L571) |
| 18:32 | 把卷积交给并行线程 | [`src/cuda_backend.cu`](../../src/cuda_backend.cu#L140-L157) |
| 19:01 | 主题切换也有业务边界 | [`src/lab_theme.cpp`](../../src/lab_theme.cpp#L252-L260) |
| 19:29 | 轮到你改一行代码 | 窗口实测 |
