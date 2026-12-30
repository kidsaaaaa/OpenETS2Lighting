# OpenETS2Lighting

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20DirectX%2011-blue.svg)](#兼容性)
[![Game](https://img.shields.io/badge/ETS2%20%2F%20ATS-1.62-green.svg)](#兼容性)

**《欧洲卡车模拟 2 / 美国卡车模拟》(ETS2 / ATS 1.62) 的纯 DirectX 11 实时光影增强插件。**

一个 `dxgi.dll` 代理 + `dinput8.dll` 伴生加载器即可接管游戏渲染管线：在 G-Buffer 写入阶段原生增强 43 个引擎着色器，
在游戏抗锯齿之前注入 ReSTIR 路径追踪后段。无需 Visual Studio，无外部运行时依赖。

`V21.0` · 43 个内嵌着色器覆盖 · `73/73` HLSL 全通过 · RTX 4070 `2560×1600` 实测 **5.72 ms/帧**

---

## 功能

**时序全局光照**
- ReSTIR 多反弹间接光 + NVIDIA SVGF 时空降噪，墙面与车灯会向周围真实溢色
- Intel XeGTAO 3D 弯曲法线 + 32 位有限厚度位掩码 AO，车底、轮拱、驾驶室缝隙立体压实
- 双尺度太阳接触阴影，含 **360m 远距离屏幕空间阴影**（补齐原版 60m 外消失的远树/桥梁阴影）
- 地形流动云影，锁定大地坐标，转视角不漂移

**湿路与水体**
- 雨天分层湿路：积水洼强反射 / 湿润粗糙路冠 0 射线吸水变暗 / 标线保护
- 7-Tap 各向异性粗面滤波平面倒影 + 28 步接触硬化湿路 SSR
- **真大地锁定雨滴涟漪直接写入 G-Buffer 法线**，车灯与路灯直射高光能照出水波纹起伏
- 河湖水面物理 Schlick 菲涅尔（`IOR 1.333`）+ 深水吸收

**材质原生增强（G-Buffer 写入阶段）**
- 玩家卡车车漆：曲率高光 AA、清漆层次、保留金属漆片与喷绘
- NPC 车辆：曲面清漆菲涅尔，消除"塑料玩具感"
- 道路/地形：Sobel 碎石微法线 + 缝隙 AO + **混合前逐层润湿**（沥青湿、草地干）
- 真实树叶：球形树冠法线、核暗、背光透射、Toksvig 高光 AA
- 建筑混凝土/灯罩、路面贴花（雨天与湿沥青亮度融合）、玻璃（双 MRT 透射率保留）

**光影与画质**
- 物理大气：UE5 Hillaire 4-LUT 瑞利/米氏/臭氧 + 3D 空气透视体积表，替换原版贴片雾
- 官方 Tony McMapface 48³ 3D LUT 感知色调映射，5 个 `def.tonemap` 变体全覆盖（含湿风挡雨滴折射）
- 驾驶室三窗柔光 + 真皮纹理塑形，中键放大/任意俯仰不丢光泽
- 丁达尔体积光柱、光学耀斑、10 个管线透视调试视图
- 隧道防死黑与暖光反弹、清晨逆光 / 正午强光校准、后视镜与主视角亮度一致
- 夜间反光路牌保留真实车灯逆向反光，不再变黑

**零频闪**
- 后段注入点提前到游戏 SMAA + TAA **之前**，细树叶 / 路灯杆 / 铁丝网不再闪烁
- 关闭游戏抗锯齿时自动回落，两条路径都保留原始 Alpha

---

## 使用的技术

| 类别 | 用到的技术 |
| :--- | :--- |
| 注入方式 | DXGI 代理 + MinHook 钩住 `CreatePixelShader` / `PSSetShader` / `Draw*`，按 DXBC 哈希原地替换引擎着色器 |
| 降噪 | NVIDIA SVGF（时域矩 + 3 级 A-Trous 小波）、ReSTIR 空间复用 |
| 全局光照 | ReSTIR SSPT 路径追踪、Intel XeGTAO 弯曲法线、Therrien 2023 32 位 Visibility Bitmask GI |
| 大气 | UE5 Hillaire (EGSR 2020) 4-LUT 物理大气 + 32³ 3D 空气透视 |
| 反射 | Hi-Z GGX 光线追踪、各向异性双边滤波、材质感知 0 射线早退 |
| 色调映射 | Tony McMapface 48³ 3D LUT（`R9G9B9E5`）、AgX 曲线、AMD CAS 锐化 |
| 抗锯齿 | 复用游戏原生 SMAA + 3D 运动矢量 TAA（Pre-AA 对齐注入） |
| 材质 | Prism3D G-Buffer 位打包协议、`ddx/ddy` 余切空间重建、Toksvig / 几何高光 AA、Oren-Nayar 漫反射 |
| 世界锁定 | 从游戏常量缓冲 `CopyResource` 捕获相机世界坐标，`1024m/256m` 整周期无缝折叠 |
| 工程 | C++17 + HLSL、LLVM-MinGW 交叉编译、ImGui 中文面板、全部着色器硬编码内嵌防旧文件劫持 |

---

## 怎么用

### 1. 安装

从 [Releases](../../releases) 下载最新 `OpenETS2Lighting_Vxx.zip`，把里面两个 DLL 复制到：

```text
<Steam>\steamapps\common\Euro Truck Simulator 2\bin\win_x64\
```

> 覆盖前建议先备份该目录原有的 `dxgi.dll` / `dinput8.dll`。
> 若目录下存在 `open_lighting\overrides\` 里的旧 `.hlsl` 实验文件，建议清掉，避免覆盖内嵌版本。

### 2. 进游戏

启动后进入任意驾驶场景，日志 `open_lighting.log` 应出现：

```text
Loaded embedded HLSL shader override for ...   (共 43 条)
Stage3GI V20.1: Pre-AA Stage-3 injection ACTIVE at a7d091c8
Captured Live Earth World Camera CB0 (...)
```

面板顶栏绿色状态字包含 `注入=Pre-AA(TAA同步)`、`P2材质=43`、`Tony=48^3`、`大地锁=已锁` 即为正常。

### 3. 快捷键

| 键 | 作用 |
| :--- | :--- |
| `Home` / `Insert` | 打开 / 关闭中文配置面板 |
| `F10` | 总开关，原版 ↔ 插件秒级对比 |
| `F9` | 着色器热重载（改完 `.hlsl` 不用重启） |

面板内含全部画质滑块与 10 个调试视图（间接光 / 反射 / AO / 阴影 / 光柱 / SVGF 收敛 / 云影 / 弯曲法线 / 大气 / 最终画面）。

### 4. 调整

全部默认参数写在 `src/config.h`；在面板点「保存配置」会在游戏目录生成 `open_lighting.ini`（**禁止 UTF-8 BOM**）。
嫌暗先调 `s2AmbientFill`，嫌灰调 `s2SunKeyBoost`，天空过曝降 `s2HighlightShoulder`，雨夜倒影太多降 `s3SSRIntensity`。

> `[HDR_Tonemap]` 分组是旧版后处理，Stage-2/3 生效时保持 `enableHDRTonemap=0`。

---

## 从源码构建

依赖：LLVM-MinGW（`clang++`）、Python 3（打包着色器）。**不需要 Visual Studio。**

```powershell
winget install MartinStorsjo.LLVM-MinGW.UCRT
winget install Python.Python.3
git clone https://github.com/kidsaaaaa/OpenETS2Lighting.git
cd OpenETS2Lighting
.\build.ps1
```

产物在 `build\`：`dxgi.dll`、`dinput8.dll`、`test_harness.exe`。

> 想改代码先读 [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)：一帧渲染拓扑、G-Buffer 位打包、常量缓冲合约与 10 条红线。
>
> DXR 的 DXIL 已随仓库提交（`src/embedded_dxr_*.h`），没装 Microsoft DXC 也能完整构建；
> 只有改动 `shaders/dxr_raytrace.hlsl` 时才需要把官方 DXC 放到 `tools\dxc\`。

自动化验证（需本机 GPU）：

```powershell
clang++ -std=c++17 -O2 -Isrc test\test_v14_sspt_svgf.cpp `
        src\stage3_gi.cpp src\config.cpp src\logger.cpp `
        -ld3d11 -ldxgi -ld3dcompiler -o build\test_v14_sspt_svgf.exe
.\build\test_v14_sspt_svgf.exe
```

---

## 目录

```text
src/                  C++17 引擎（DXGI 代理 / 钩子 / Stage-3 调度 / ImGui 面板），默认参数见 src/config.h
shaders/              Stage-3 核心 HLSL
overrides_ets2_162/   43 个引擎着色器替换源码
test/                 实机自动化验证
third_party/          Dear ImGui · MinHook · Tony McMapface LUT
docs/DEVELOPMENT.md   架构 · 寄存器合约 · 开发红线
bugs/                 已知问题、根因分析与修复记录
```

---

## 兼容性

- 仅支持 **ETS2 / ATS 1.62**：以 DXBC 哈希为键，游戏小版本更新可能使个别材质回到原版（不会崩溃）
- 与 ReShade 可链式共存；与 MSI Afterburner 等第三方 DXGI 注入可能冲突
- 标定硬件 RTX 4070 Laptop：`2560×1600` + 200% 缩放，40 帧平均 **5.72 ms/帧**

---

## 第三方组件与致谢

### 代码库

| 组件 | 许可 | 用途 |
| :--- | :--- | :--- |
| [Dear ImGui](https://github.com/ocornut/imgui) | MIT | 游戏内中文配置面板 |
| [MinHook](https://github.com/TsudaKageyu/minhook) | BSD 2-Clause | D3D11 / DXGI 函数钩子 |
| [Tony McMapface](https://github.com/h3r2tic/tony-mc-mapface) | MIT | 48³ 3D LUT 感知色调映射（`tony_mc_mapface.dds`） |
| [stb_image](https://github.com/nothings/stb) | Public Domain / MIT | 天空 HDR 读取 |

各自的许可原文保存在 `third_party/<组件>/` 目录内。

### 算法与论文

本项目的实时渲染管线大量借鉴以下公开研究与工业实践，在此致谢：

| 技术 | 来源 |
| :--- | :--- |
| 物理大气 4-LUT + 3D 空气透视 | Sébastien Hillaire, *A Scalable and Production Ready Sky and Atmosphere Rendering Technique*, EGSR 2020（UE5 实现） |
| 弯曲法线环境光遮蔽 | Intel XeGTAO |
| 32 位有限厚度 Visibility Bitmask GI | Julien Therrien, 2023 |
| 时空方差引导降噪（SVGF） | NVIDIA GameWorks / Schied et al. |
| ReSTIR 重采样与空间复用 | Bitterli et al., *Spatiotemporal Reservoir Resampling*, SIGGRAPH 2020 |
| 几何/曲率高光抗锯齿 | Valve、Frostbite 的 Specular AA 实践；Toksvig 法线方差展宽 |
| 对比度自适应锐化 | AMD FidelityFX CAS |
| 各向异性高光与 Oren-Nayar 漫反射 | 经典微表面与粗糙漫反射模型 |

### 游戏与引擎

- **SCS Software** —— Euro Truck Simulator 2 / American Truck Simulator 与 Prism3D 引擎
- **Steam 创意工坊 Weather 3.x** 天空盒作者 —— 本项目完整保留原版天空贴图，只做大气与光照增强

---

## 许可

代码以 **MIT License** 发布，见 [LICENSE](LICENSE)。

未经书面许可，禁止商业用途（禁止销售或付费套餐）。

本项目与 SCS Software 无关，不包含任何游戏资源文件，使用需自备正版游戏 —— 详见 [DISCLAIMER.md](DISCLAIMER.md)。

---

作者：**kidsa**（[@kidsaaaaa](https://github.com/kidsaaaaa)）  
问题反馈与功能建议请走 [Issues](https://github.com/kidsaaaaa/OpenETS2Lighting/issues)。
