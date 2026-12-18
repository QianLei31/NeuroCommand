<div align="center">

<img src="docs/assets/hero_banner.jpg" alt="NeuroCommand 视觉头图" width="100%" />

# NeuroCommand

**航天指控级 1,024 通道实时脑机接口（BMI）与高密度神经电生理采集分析套件**

*基于 C++17 / Qt 6 原生打造的零丢帧神经信号指挥中心：集高通量实时采集、四相 TDM 解复用、全阵列频谱表征、在线 Spike 检出与留存、芯片级开机自检及双向电刺激控制于一体*

[![Release](https://img.shields.io/badge/Release-v6.0.39-00E5FF?style=for-the-badge&logo=github)](https://github.com/QianLei31/NeuroCommand/releases/latest)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)](CMakeLists.txt)
[![Qt 6](https://img.shields.io/badge/Qt-6.5%2B-41CD52?style=for-the-badge&logo=qt&logoColor=white)](https://www.qt.io/)
[![Channels](https://img.shields.io/badge/Array-256%20%2F%201024%20Ch-6366F1?style=for-the-badge)](#核心能力一览)
[![License: MIT](https://img.shields.io/badge/License-MIT-F59E0B?style=for-the-badge)](LICENSE)

[**English**](README.md) · [**简体中文**](README_CN.md) · [**下载 Win64 预编译版**](https://github.com/QianLei31/NeuroCommand/releases/latest) · [**更新日志**](CHANGELOG.md)

</div>

---

## 为什么选择 NeuroCommand？

高密度植入式脑机接口（BMI）ASIC 芯片与 FPGA 采集系统往往需要在数百至上千个神经通道上持续输出 **20+ MB/s** 的原始电生理流。传统通用示波器或脚本工具无法在不丢帧的前提下，同时完成 **4 相 TDM 实时解复用**、**$\mathrm{nV}/\sqrt{\mathrm{Hz}}$ 物理噪声谱密度评估**、以及 **256 / 1,024 路在线动作电位（Spike）检出与叠加留存**。

**NeuroCommand**（Neural Signal Command Center V6）以单一高性能 **C++17 / Qt 6** 桌面端架构，将 **芯片开机自检、多通道实时监测、全阵列频谱分析、在线 Spike 捕获、缺帧可追踪录制、多分片 BIN 回放及安全受控电刺激** 深度整合至同一条零丢帧数据管线，彻底打通芯片测试（Bring-up）到动物/在体电生理实验的全流程。

| 核心指标 | 实测规格 |
| :--- | :--- |
| **通道规模** | **256** 路直采 ADC 通道 · **1,024** 路四相 TDM 电极（`R0–R3` 相对相位） |
| **持续吞吐能力** | **20+ MB/s**（`73.7 GB/h`）持续 TCP 实时重构，**20 kS/s/路** 全速运行 **0 丢帧** |
| **硬件线缆协议** | `U32 / 20-bit 计数` · 紧凑 `U16 / 4-bit 计数` · `/28 B16 A5D 分组 20-bit 标签`（32 份全校验） |
| **指控工作区** | **7 大专业视图** + 常驻折叠式 **16×16 阵列活动热图** 与 **SPI / 存储控制侧栏** |
| **实时信号处理** | 兼容 Open Ephys 的 MIT Butterworth 带通 + 级联滤波 · SNDR/ENOB/SFDR/FoM · `dBFS` / `dBV/√Hz` / `nV/√Hz` |
| **零硬件开箱体验** | 内置多波形高保真 TCP 神经信号模拟器（`Spike` / `正弦测试音` / `带限背景噪声`） |

---

## 实机效果全景展示

> 以下全部界面均为 **NeuroCommand v6.0.39** 在 **20 kS/s/路（~19.7 MB/s）全速实时流、0 丢帧** 状态下截取的真实运行画面。

### 1. 多通道实时神经波形监测 & 16×16 阵列活动热图
双列自适应堆叠波形渲染（单页最高 32 路同屏高速刷新），左侧常驻 **16×16 电极阵列 AC RMS / 峰峰值热图**，支持单点聚焦、多通道固定对比、饱和/缺帧实时告警与精确到帧的链路吞吐监控。

<p align="center">
  <img src="docs/assets/01_realtime_monitor.png" alt="多通道实时神经波形监测与16x16热图" width="100%" />
</p>

### 2. 全阵列 256 / 1,024 通道在线 Spike 留存（Blackrock 风格网格）
独立工作线程对全阵列实施实时滤波与阈值过零检测，256 路动作电位波形以 **输入等效 µV（支持 60× / 180× 前端增益折合）** 同屏叠加留存；顶部自动聚合高频触发通道快捷入口，支持历史波形渐隐与非模态单通道独立观测窗。

<p align="center">
  <img src="docs/assets/03_spike_retention.png" alt="全阵列256通道在线Spike留存网格" width="100%" />
</p>

### 3. 实验室级频谱分析、扫屏监控、开机自检与 1024 路硬件拓扑
<table>
  <tr>
    <td width="50%">
      <img src="docs/assets/04_unified_analyzer.png" alt="综合时频与SNDR分析器" width="100%" />
      <p align="center"><b>综合信号分析器</b> — 时域波形与对数 FFT 联动，实时计算 <code>SNDR</code>、<code>ENOB</code>、<code>SNR</code>、<code>SFDR</code>、<code>THD</code>、<code>IRN</code> 与 <code>FoM</code> 关键芯片指标。</p>
    </td>
    <td width="50%">
      <img src="docs/assets/05_array_spectrum.png" alt="全阵列256通道频谱叠图" width="100%" />
      <p align="center"><b>全阵列频谱叠图</b> — 256 / 1,024 路 Hann 窗线性功率平均 PSD 一键同屏叠加，支持 <code>dBFS</code>、<code>dBV/√Hz</code>、<code>nV/√Hz</code> 无损瞬时切换。</p>
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="docs/assets/02_spike_sweep.png" alt="实时Spike扫屏与光栅触发" width="100%" />
      <p align="center"><b>实时 Spike 扫屏</b> — 40 Hz 示波器扫屏与橙色阈值越过光栅，支持 Open Ephys Butterworth / 原有级联带通、50/60 Hz 陷波与框选无损放大。</p>
    </td>
    <td width="50%">
      <img src="docs/assets/06_raw_overlay.png" alt="256路原始波形叠图" width="100%" />
      <p align="center"><b>256 路原始波形叠图</b> — 保极值包络渲染全阵列 256 路原始 ADC 电压波形，一秒定位全芯片共模干扰、饱和漂移与尖峰异常。</p>
    </td>
  </tr>
  <tr>
    <td width="50%">
      <img src="docs/assets/07_startup_diagnostics.png" alt="三步法开机自检与噪声ASD谱" width="100%" />
      <p align="center"><b>三步法启动检查</b> — 集成链路/寄存器扫描、全阵列输入等效本底噪声 ASD（<code>nV/√Hz</code> 滤波前后对比）、软件 Spike 注入自测与基线/JSON 报告导出。</p>
    </td>
    <td width="50%">
      <img src="docs/assets/08_channel_map.png" alt="1024通道物理接线图与SPI电刺激控制" width="100%" />
      <p align="center"><b>1024 路拓扑图 &amp; 双向 SPI/电刺激</b> — 可视化 Block/电极选区批量配置 <code>REC / DAC / CT</code> 寄存器，内置 32-bit SPI 直发控制台与带安全确认的双相电刺激器。</p>
    </td>
  </tr>
</table>

### 4. 四套实时皮肤主题（暗室实验 & 明室科研无缝切换）
支持运行时一键切换 **暗夜（Dark）**、**柔暗（Soft-Dark）**、**午夜靛蓝（Midnight-Indigo）** 与 **明亮（Light）** 四套主题，配套高对比度多通道波形色板，兼顾电生理暗室低眩光与论文配图需求。

<table>
  <tr>
    <td width="50%">
      <img src="docs/assets/09_theme_midnight.png" alt="午夜靛蓝主题" width="100%" />
      <p align="center"><b>午夜靛蓝主题（Midnight-Indigo）</b> — 暗室实验低疲劳护眼配色</p>
    </td>
    <td width="50%">
      <img src="docs/assets/10_theme_light.png" alt="明亮主题" width="100%" />
      <p align="center"><b>明亮主题（Light）</b> — 明室办公与学术论文/PPT 高清配图</p>
    </td>
  </tr>
</table>

---

## 系统架构设计

全部 7 个工作区共享同一套 **`SessionHub` 统一会话时间轴**：无论处于 FPGA 实时采集还是多文件 `.bin` 离线回放，切换视图均不中断接收与后台录制，并通过源帧坐标严格保持 TDM 四相电极身份一致。

```mermaid
flowchart LR
    subgraph Sources ["多源数据输入"]
        HW["BMI ASIC / FPGA<br/>(TCP 双端口数据 + SPI 控制)"]
        SIM["内置神经信号模拟器<br/>(Spike / 正弦 / 带限噪声)"]
        BIN["多分片 .bin +<br/>session.json 离线回放"]
    end

    subgraph Ingress ["确定性解包与会话分发"]
        RX["SocketReceiver<br/>U32 · U16 · /28 A5D 标签校验"]
        HUB["SessionHub 统一会话中枢<br/>源帧坐标 · 四相因果 TDM 追踪"]
    end

    subgraph Consumers ["并行实时处理引擎"]
        RT["实时波形 & 原始叠图<br/>+ 16×16 阵列活动热图"]
        SPK["SpikeDetectWorker<br/>Open Ephys DSP + 留存仓库<br/>(256 / 1024 路在线检出)"]
        FFT["SNDR 计算器 &<br/>全阵列 PSD 频谱引擎<br/>(dBFS · dBV/√Hz · nV/√Hz)"]
        DIAG["三步法启动诊断<br/>寄存器校验 · 噪声 ASD"]
        REC["RecordingWorker<br/>帧对齐分片录制 + 缺帧清单<br/>& MATLAB NaN 掩码导出"]
    end

    HW --> RX
    SIM --> RX
    RX --> HUB
    BIN --> HUB

    HUB --> RT
    HUB --> SPK
    HUB --> FFT
    HUB --> DIAG
    HUB --> REC
```

---

## 核心能力一览

- **统一会话管线与无损回放（`SessionHub`）**
  - 一键切换实时 TCP 采集与只读 `.bin` 多分片回放（1× 真实速率播放、进度条缺帧/触发点标注、任意拖拽定位），回放模式下自动锁定硬件写操作防止误发 SPI。
  - 源帧级坐标贯穿整条链路，跨越上游缺帧、队列背压与回放 Seek 依然保持四相 TDM 相对通道严格对齐。
- **多线缆协议与硬件一致性保障**
  - 原生支持 `4 字节 U32 / 20-bit 计数`、`2 字节 U16 / 4-bit 计数` 及 `/28` 板卡专用 `A5D 分组 20-bit 标签`（每帧 32 份副本全校验，异常标签静默拒收防污染）。
  - 通道总览一键下发全局 `直采 / TDM` 模式并执行板端 MUX 回读校验；实时 TDM 自动记录因果四相直流参考与原生留档证据链。
- **科研级数字信号处理与全芯片表征**
  - **Open Ephys 兼容带通**：内置未修改的 MIT 开源 `DspFilters`（`Butterworth::Design::BandPass<2>` DirectFormII）与原有高/低通级联双模式，配备复位瞬态屏蔽保护。
  - **高精度 ADC / 噪声评估**：支持 Hann 等多窗 FFT，实时给出 `SNDR`、`ENOB`、`SNR`、`SFDR`、`THD`、`IRN`、`FoM` 及全阵列物理 `nV/√Hz` 噪声谱密度。
- **缺帧可追踪录制与 MATLAB 生态无缝衔接**
  - 后台异步帧对齐分片录制，自动生成 `session.json` 元数据清单并在 `gaps` 数组中精确标记补零区间（严格区分通信缺帧与真实零码），支持阈值触发录制与低磁盘空间自动保护。
  - 一键导出 **MATLAB 通道数据**，附带有效性字节掩码，支持 `read_adc_channel(folder, ch, true)` 与 `read_tdm_ele(folder, ele, true)` 自动将缺帧区间映射为 `NaN`。
- **双向 SPI 与安全受控电刺激**
  - 支持 32-bit 原始二进制 SPI 指令、可自定义快捷宏（如增益全高/全低）、1024 路拓扑图批量下发 `REC / DAC / CT` 寄存器，以及按端点追踪待关闭目标的安全电刺激控制器。

---

## 30 秒零硬件快速体验

即使手边暂时没有 FPGA / BMI 硬件板卡，也可以立即体验全套 256 通道实时神经信号采集与 Spike 检出：

1. 前往 [**GitHub Releases (v6.0.39)**](https://github.com/QianLei31/NeuroCommand/releases/latest) 下载开箱即用的 Windows x64 压缩包 `NeuroCommand_v6.0.39_Win64.zip`。
2. 解压后直接双击运行 `NL_CommandCenter_v6_qt.exe`（绿色免安装、无激活弹窗、已打包全部 Qt 6 运行库）。
3. 点击右上角 **设置（⚙）** → 开启 **本机测试 / 内置模拟数据源**，按需选择模拟波形：
   - `spike` — 高保真 256 路神经元放电脉冲 + 本底噪声（推荐体验 **实时波形**、**实时 Spike**、**Spike 留存**）。
   - `sine` — 多频点精密测试正弦波（推荐体验 **分析器 SNDR/ENOB** 与 **全通道频谱**）。
   - `noise` — 可调 µVrms 的标定带限本底噪声（推荐体验 **启动检查** 三步法与 `nV/√Hz` 噪声谱）。
4. 点击顶部工具栏 **开始接收（▶）**，即可畅享 20 MB/s 实时多通道神经信号指挥中心！

> 也支持命令行单独启动无界面内置模拟服务端：
> ```powershell
> .\NL_CommandCenter_v6_qt.exe --dummy-server --waveform spike --port 10086
> ```
> 仓库 [`tools/`](tools/) 目录下还附带多套 Python 多通道与 Spike TCP 模拟发生器脚本。

---

## 从源码编译

NeuroCommand 为完全独立的 **CMake + Qt 6** 工程，**无任何闭源 SDK 或 OpenSSL 强制依赖**。

### 环境要求
- **CMake** ≥ 3.20
- **C++17 编译器**（Windows 推荐 MinGW-w64 GCC 11+ / MSVC 2022；Linux 推荐 GCC / Clang）
- **Qt 6**（`Core`、`Gui`、`Widgets`、`Network`、`OpenGL`、`OpenGLWidgets`、`Concurrent`）

### 编译与运行（Windows MinGW + Qt 6）

```powershell
git clone https://github.com/QianLei31/NeuroCommand.git
cd NeuroCommand

cmake -S . -B build -G "MinGW Makefiles" `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_PREFIX_PATH="C:/Qt/6.5.3/mingw_64"

cmake --build build --target NL_CommandCenter_v6_qt -j 8
.\build\NL_CommandCenter_v6_qt.exe
```

### 运行自动化测试套件

工程内置覆盖线缆协议、TDM 时戳对齐、SNDR 基准一致性、Spike 滤波留存、分片录制回放及离屏完整 UI 工作流的 CTest 回归套件：

```powershell
cmake --build build -j 8
ctest --test-dir build --output-on-failure
```

---

## 目录结构

```text
NeuroCommand/
├── CMakeLists.txt                  # 独立 C++17 / Qt 6 构建与 CTest 测试配置
├── NL_CommandCenter_v6_config.ini  # 默认明文用户配置模板
├── src/
│   ├── core/                       # 线缆协议、SPI/电刺激编解码、TDM 与观察组模型
│   ├── network/                    # TCP 接收器、分帧排序、时戳监测与 BIN 离线回放
│   ├── data/                       # 高速环形缓冲区与通道数据仓
│   ├── signal/                     # SNDR/FFT、全阵列频谱、Spike 滤波/留存、DC 追踪
│   ├── service/                    # SessionHub 会话中枢、TDM 证据会话、芯片诊断引擎
│   ├── io/                         # 缺帧可追踪录制器、JSON 清单与 MATLAB 导出器
│   ├── ui/                         # 7 大指控界面、16×16 活动热图与 QSS 主题系统
│   └── third_party/open_ephys/     # 未修改的 MIT 开源 DspFilters（Butterworth 带通）
├── tests/                          # 协议、DSP、录制回放及离屏 UI 全流程自动化测试
├── tools/                          # Python 多通道 / Spike 模拟推流脚本
└── docs/                           # 技术架构文档、第三方滤波器说明与高清效果图集
```

---

## 开源协议与致谢

- **开源协议**：本项目基于 [**MIT License**](LICENSE) 开源，欢迎自由使用、二次开发与学术研究引用。
- **第三方组件致谢**：可选 Open Ephys 兼容带通滤波模块使用 Vincent Falco 基于 MIT 协议发布的 `DspFilters`（源自 Open Ephys GUI v1.0.2），详见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) 与 [`docs/OPEN_EPHYS_FILTER_NOTICE.md`](docs/OPEN_EPHYS_FILTER_NOTICE.md)。
- **图形框架**：基于 [Qt 6](https://www.qt.io/) 构建。

<div align="center">

**为高密度脑机接口与神经工程研究而生**  
如果 NeuroCommand 加速了你的芯片测试或电生理实验流程，欢迎点亮一颗 ⭐ Star！

</div>
