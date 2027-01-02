# OpenETS2Lighting

[![License: Noncommercial / MIT](https://img.shields.io/badge/License-Noncommercial%20%7C%20MIT-yellow.svg)](#许可)
[![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20DirectX%2011-blue.svg)](#兼容性)
[![Game](https://img.shields.io/badge/ETS2%20%2F%20ATS-1.62-green.svg)](#兼容性)

**《欧洲卡车模拟 2 / 美国卡车模拟》(ETS2 / ATS 1.62) 的纯 DirectX 11 次世代实时光影 + 内置 DLSS 4 / 自研 6-DOF TAA 超分单 DLL 融合引擎。**

一个 `dxgi.dll` 代理即可完整接管游戏渲染管线：在 G-Buffer 写入阶段与延迟合成阶段原生增强 **51 个**引擎着色器（覆盖全部 11 个 `def.tonemap` 变体），在色调映射前注入纯 DX11 ReSTIR 路径追踪 + Split-Sum PBR GGX 环境光照 + SVGF 时空降噪 + UE5 物理大气 + **ARRI REVEAL 电影级感知 DRT / GT7 ICtCp (MIT)**，并在最终缩放 Blit 阶段直接融合 **NVIDIA DLAA / DLSS 4** 与 **自研 6-DOF TAA / TAAU 超分**。无需 Visual Studio，无外部运行时依赖。

`V27.6` · 51 个内嵌着色器覆盖（11/11 `def.tonemap` 全覆盖）· **4 大感知 DRT 引擎 + 5 套电影/相机色彩预设 + 实拍叶绿素植被生机可调** · **10.1 ms** 热启动 DXBC 缓存 · 内置 **`F7` 全天候对比 / `Ctrl+F7` 逐帧频闪隔离 / 8 模式 DRT 矩阵验证**

---

## 核心特性（V27.6）

**电影级物理感知 DRT 引擎 + 实拍叶绿素色彩科学（V26~V27.6）**
- **4 大实时色调映射（DRT）引擎一键热切**（全 11 个 `def.tonemap` 变体一致覆盖）：
  - `0: ARRI REVEAL 物理感知 DRT（V27 推荐默认）` — 零锁柔光暗部护垫（`0.0 → 0.0` 纯黑不发灰、轮胎/驾驶室暗部丝滑不死黑）+ 解析 Michaelis-Menten 中灰锚定 + 减法色彩密度 + 丝滑高光滚落（全天候 `ClipWht = 0.00%`）
  - `1: Tony McMapface 48³ 3D LUT`（经典高对比风格）
  - `2: Cinema AgX`（电影柔和防过曝）
  - `3: GT7 感知 ICtCp 混合引擎`（SIGGRAPH 2025 MIT，Polyphony Digital）— 40% 逐通道曲线 + 60% ITU-T T.302 ICtCp 感知色相保真，金属车漆与车灯零偏色
- **5 套电影/相机色彩风格预设**：`0: 欧洲深邃电影` · `1: 纯净日光哈苏 (HNCS)` · `2: 柯达 2383 胶片印片` · `3: 北欧纪实徕卡 (Leica)` · `4: ARRI REVEAL 经典自然（默认）`
- **物理叶绿素吸蓝校准 + 专属「树木草地生机度 (Foliage Vitality)」滑块**（`0.00 ~ 1.50`，默认 `0.75`，全 4 引擎生效）：基于真实植物叶绿素 a/b 的 440nm 蓝光吸收物理特性滤除树叶灰蓝雾，呈现深翠绒感的新绿（零荧光绿、零串色天空/柏油/车漆），并彻底修复高仰角正午阳光下白桦树自阴影发黑问题
- **雨天真实积水清晰 SSR 倒影（`s3WetPuddleSSR`）+ 全场景确定性抗微抖**：34 步接触硬化 Hi-Z 积水倒影清晰倒映桥梁、AI 卡车与树影，全场景非路面 SSR 同步改为确定性无随机追踪，兼顾画面稳定与提帧
- **根治 DLAA/DLSS/TAA 远景湿路频闪（V27.3）**：将当帧精确 Halton 亚像素抖动 `(jx, jy)` 实时注入 Stage-2 延迟合成（`24f840f1`）与远景高度雾（`99d7c8e7`）进行坐标去抖，消除 100~300m 远景湿路 `planeDist` 随帧高度跳变引起的整片频闪
- **内置三大自动化诊断与评测套件**：
  - `F7`：全天候原版 vs 光影自动对比截图（6~10 组天气 + `SUMMARY_CONTACT_SHEET.jpg` + `report.txt`）
  - `Ctrl + F7`：逐帧频闪诊断（连拍 8 帧 + 3 倍热点逐帧放大图 + 7 模块自动二分隔离热力图）
  - 菜单一键「8 模式 DRT & 色彩风格同帧验证」：同帧连拍 8 套风格并计算精确像素差 `MAE`

**Split-Sum PBR IBL + 隧道无缝续接 + 远景挡风与驾驶室精修（V24~V25）**
- **实时 Split-Sum PBR GGX 环境光**（`128×128` BRDF LUT + 5 级预滤波 GGX 立方体贴图 + 漫反射辐照度贴图）与 **真实 ETS2 CSM 阴影图（`g_lightDiff` t10）接入 Stage-3**
- **进出隧道亮度无缝续接（V25.5）**：持久化缓存 `99d7c8e7` 雾效/太阳 CB 并从 `def.tonemap` 回收实时深度法线，根治进出山洞/隧道 1 帧跳亮跳暗
- **远景 AI 卡车挡风玻璃去白镜跳变（V25.3.1）**与 **驾驶室 24 小时独立亮度标定（`s3CabinExposure` 默认 `1.22`）**

**单 DLL 融合：NVIDIA DLAA / DLSS 4 + 自研 6-DOF TAA / TAAU**
- 内置 **NVIDIA DLAA / DLSS 4**（RTX 显卡，支持 Preset E / K / J / M，零静态 `.lib` 依赖动态加载 `_nvngx.dll`）与 **自研 6-DOF TAA / TAAU**（全品牌显卡通用，67% 超分仅 **0.68 ms**、100% 原生仅 **0.73 ms**）
- **32 对按 VB 去重共识簇 + Huber 截断 Medoid 6-DOF 运动矢量求解器**：高速迎面经过的高面数 AI 卡车无法劫持地面运动矢量，彻底消除地面「流沙拖影」
- **Pre-Discard 硬件深度快照 + NaN 坏洞修补**：拦截 `DiscardResource/DiscardView/DiscardView1` 与 `ClearDepthStencilView`，根治驾驶室暗区移动时闪烁的 8×8 白星噪点
- **官方负纹理 Mip LOD 偏移**：超分时自动对主 3D 场景采样器施加 `log2(render/out)` 负偏移（67% 下自动 `-0.625`），路面与路牌贴图保持原生级锐利
- **防振铃 AMD FidelityFX RCAS 锐化 + 半带宽缓冲**（`R10G10B10A2_UNORM` TAA 历史 + `R16_FLOAT` 线性深度），按 `End` 键实时切换 4 种抗锯齿/超分模式

**极速启动与底层架构优化**
- **原子内容哈希 DXBC 磁盘缓存（`open_lighting\cache\`）**：冷启动 ~17 s → 热启动 **`10.1 ms`**（提速 ~1,680 倍），兼容 Prism3D 多线程着色器创建
- **D3D11.1 256 字节局部 CB0 切片**：从 ETS2 2 MB 环形常量缓冲仅拷贝 256 B（拷贝量降 8,192 倍、省 8 MB 显存），自动检测硬件支持并兼容旧驱动回落
- **移除全部废弃 Stage-1 冗余模块**（旧版后置 IBL / GTAO / TAA / FXAA），保留 **0 MB 按需懒加载 Stage-1 HDR / Bloom / CAS**（关闭时 0 显存、0 着色器编译，开启即用、关闭即释放）
- **双缓冲无锁覆盖表 + DllMain 零 Loader Lock**：杜绝退出卡死与多线程切换竞态

**时序全局光照与阴影**
- ReSTIR 多反弹间接光 + NVIDIA SVGF 抖动补偿 6-DOF 时空降噪，三档性能模式（极致 / 均衡提帧 / 电竞流畅，200% 缩放自动保持正方形像素）
- Intel XeGTAO 3D 弯曲法线（64×64 Hilbert 空间蓝噪声零频闪）+ Therrien 2023 32 位有限厚度位掩码 GI，车底、轮拱、驾驶室缝隙立体压实
- 双尺度太阳接触阴影，含 **360m 远距离屏幕空间阴影**（补齐原版 60m 外消失的远树/桥梁阴影）
- 地形流动云影，基于真实 `ViewToWorld * sunDir` 锁定大地坐标，转向与行驶零漂移

**湿路、水体与 45 个原生材质增强**
- 完整支持平面雨（`24f840f1`）与非平面雨（`747b5579`）合成路径，雨天分层湿路（积水洼强反射 / 湿润路冠吸光 / 标线保护）+ 7-Tap 各向异性平面倒影 + 28 步接触硬化湿路 SSR
- **真大地锁定雨滴涟漪直接写入 G-Buffer 法线**，车灯与路灯直射高光能照出水波纹起伏
- 玩家车漆曲率高光 AA、NPC 车辆清漆菲涅尔、道路/新 DLC 视差路微法线与逐层润湿、树叶 3D 体积厚度与高光 AA、河湖水面物理 Schlick 菲涅尔（`IOR 1.333`）、双 MRT 玻璃、雨路贴花融合

**大气、色调映射与驾驶室**
- UE5 Hillaire (EGSR 2020) 4-LUT 物理大气 + 32³ 3D 空气透视体积表（夜间自动早退零消耗）
- 官方 Tony McMapface 48³ 3D LUT 感知色调映射，5 个 `def.tonemap` 变体全覆盖（含湿风挡雨滴折射）
- 驾驶室三窗柔光 + 真皮纹理塑形、丁达尔体积光柱、光学耀斑、夜间反光路牌保护、10 个管线透视调试视图

---

## RTX 4070 实测性能（2560×1600 · PerfTier 1）

| 渲染模式 | 内部渲染分辨率 | Stage-3 光影 | 抗锯齿 / 超分 + MV + RCAS | 合计耗时 |
| :--- | :---: | :---: | :---: | :---: |
| **67% 真 2D 自研 TAAU（像素 -55%）** | `1706×1066` → `2560×1600` | `1.50 ms` | `0.68 ms` | **`2.17 ms`** |
| **67% 真 2D DLSS Preset E（像素 -55%）** | `1706×1066` → `2560×1600` | `1.60 ms` | `1.02 ms` | **`2.62 ms`** |
| **75% 1D DLSS Preset E（像素 -25%）** | `1920×1600` → `2560×1600` | `2.59 ms` | `1.14 ms` | **`3.73 ms`** |
| **100% 原生自研 6-DOF TAA** | `2560×1600` → `2560×1600` | `3.20 ms` | `0.73 ms` | **`3.93 ms`** |
| **100% 原生 NVIDIA DLAA Preset E** | `2560×1600` → `2560×1600` | `3.14 ms` | `1.31 ms` | **`4.45 ms`** |

> 端到端回归测试同时验证：8/8 sRGB 一致性（`0.502==0.502`）、AI 卡车防流沙劫持（`stripeContrast=157.7/147.8`）、暗驾驶室白星免疫（`whiteStars=0`）、热启动 DXBC 缓存 **`10.1 ms`**。

---

## 怎么用

### 1. 安装

将构建产物 `build\dxgi.dll` 与 `open_lighting.ini` 复制到游戏目录：

```text
<Steam>\steamapps\common\Euro Truck Simulator 2\bin\win_x64\
```

- **如需启用 NVIDIA DLAA / DLSS 4（RTX 显卡）**：请自行获取官方 `nvngx_dlss.dll`（来自 NVIDIA DLSS SDK 或任意已自带该文件的正版游戏）并放到同一目录 `bin\win_x64\` 下；如曾安装独立版 JRDevo `dinput8.dll`，请删除它以免双 NGX 冲突。
- **AMD / Intel 或非 RTX 显卡**：无需 `nvngx_dlss.dll`，直接使用内置「模式 3：自研 6-DOF TAA / TAAU」即可。
- **游戏内设置建议**：关闭游戏自带【抗锯齿（SMAA / TAA）】以解锁完整清晰度与帧率；若想大幅提帧，可在游戏 `config.cfg` 设置 `uset r_scale_x "0.67"` 与 `uset r_scale_y "0.67"`（真 2D 缩放像素直降 55%）。

### 2. 快捷键（仅游戏窗口聚焦时生效）

| 键 | 作用 |
| :--- | :--- |
| `F11` / `Home` / `Insert` | 打开 / 关闭中文配置面板 |
| `F7` | 一键全天候自动化对比截图（自动生成原版 vs 光影对比图 + 体检报告） |
| `Ctrl + F7` | 一键逐帧频闪诊断（连拍 8 帧 + 3 倍热点逐帧图 + 7 模块自动隔离热力图） |
| `End` | 循环切换内置抗锯齿 / 超分模式（关 → DLAA → DLSS 4 → 自研 6-DOF TAA/TAAU） |
| `F10` | 光影总开关，原版 ↔ 插件秒级对比 |
| `F9` | 着色器热重载（修改 `.hlsl` 后无需重启游戏） |

### 3. 调整

全部默认参数位于 `src/config.h`；在面板点击「保存配置」会生成 `open_lighting.ini`（**禁止 UTF-8 BOM**）。
- 嫌暗先调 `s2AmbientFill`，嫌灰调 `s2SunKeyBoost`，天空过曝降 `s2HighlightShoulder`，雨夜倒影过强降 `s3SSRIntensity`。
- 「HDR 后期调色」标签页为按需后置 HDR / Bloom / CAS，默认关闭（0 MB 显存），需要额外胶片调色或泛光时按需开启。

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

- **开箱即编译（无需 NVIDIA SDK）**：直接运行 `.\build.ps1` 即可编译完整的 Stage-2/3 光影 + P2.5 材质 + **自研 6-DOF TAA / TAAU**。
- **开启内置 NVIDIA DLAA / DLSS 4 编译支持**（遵循 NVIDIA RTX SDK 许可，本仓库不携带官方头文件）：将官方 [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS) 仓库中的 `include\` 目录复制到 `third_party\ngx_sdk\include\`，再运行 `.\build.ps1`，构建脚本会自动检测并开启 `-DWITH_DLAA=1`。

产物在 `build\`：`dxgi.dll`、`dinput8.dll`、`test_harness.exe`。

> 架构、G-Buffer 位打包、常量缓冲合约与开发红线见 [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)。
>
> DXR 的 DXIL 已随仓库提交（`src/embedded_dxr_*.h`），没装 Microsoft DXC 也能完整构建；只有改动 `shaders/dxr_raytrace.hlsl` 时才需要把官方 DXC 放到 `tools\dxc\`。

---

## 目录

```text
src/                     C++17 引擎（DXGI 代理 / D3D11 钩子 / Stage-3 / DLSS+TAA 引擎 / DXBC 缓存 / ImGui 面板）
shaders/                 Stage-3、UE5 大气、XeGTAO+VBGI、DLSS/TAA/RCAS、按需 HDR 核心 HLSL
overrides_ets2_162/      45 个 ETS2/ATS 1.62 引擎原生着色器替换源码
third_party/             Dear ImGui · MinHook · Tony McMapface LUT · JRDevo DLAA · 洁净室 NGX 动态加载器
scripts/                 着色器内嵌打包与发布脚本
docs/DEVELOPMENT.md      架构 · 寄存器合约 · 开发红线
bugs/                    已知问题、根因分析与修复记录
```

---

## 兼容性

- 仅支持 **ETS2 / ATS 1.62**：以 DXBC 哈希为键，游戏小版本更新可能使个别材质回到原版（不会崩溃）
- 支持 ReShade 链式共存（放到 `bin\win_x64\reshade\dxgi.dll`）；与部分第三方 DXGI 注入工具可能冲突
- 自研 6-DOF TAA / TAAU 支持 NVIDIA / AMD / Intel 全系 DX11 显卡；DLAA / DLSS 4 需 RTX 显卡并自备 `nvngx_dlss.dll`

---

## 第三方组件与致谢

### 代码库

| 组件 | 许可 | 用途 |
| :--- | :--- | :--- |
| [Dear ImGui](https://github.com/ocornut/imgui) | MIT | 游戏内中文配置面板 |
| [MinHook](https://github.com/TsudaKageyu/minhook) | BSD 2-Clause | D3D11 / DXGI 函数钩子 |
| [Tony McMapface](https://github.com/h3r2tic/tony-mc-mapface) | MIT | 48³ 3D LUT 感知色调映射（`tony_mc_mapface.dds`） |
| [GT7 Tone Mapping (SIGGRAPH 2025)](https://blog.selfshadow.com/publications/s2025-shading-course/) | MIT | GT7 `GTToneMappingCurveV2` + ITU-T T.302 `ICtCp` 混合色调映射（Copyright (c) 2025 Polyphony Digital Inc.） |
| [JRDevo ETS2-ATS-DLAA-DLSS-Injection-Mod](https://github.com/JRDevo/ETS2-ATS-DLAA-DLSS-Injection-Mod) | **PolyForm Noncommercial 1.0.0** | `third_party/jrdevo_dlaa/` 与 6-DOF 裁剪空间 MVP Medoid 运动矢量思路（Copyright (c) 2026 JRDevo，见 [LICENSE_JRDEVO_POLYFORM.md](LICENSE_JRDEVO_POLYFORM.md)） |
| [NVIDIA DLSS / NGX SDK](https://github.com/NVIDIA/DLSS) | NVIDIA RTX SDKs License | 可选编译依赖（本仓库不包含任何 NVIDIA 头文件或二进制文件） |
| [stb_image](https://github.com/nothings/stb) | Public Domain / MIT | 图像读取 |

> This software contains source code provided by NVIDIA Corporation.

### 算法与论文

| 技术 | 来源 |
| :--- | :--- |
| 物理大气 4-LUT + 3D 空气透视 | Sébastien Hillaire, *A Scalable and Production Ready Sky and Atmosphere Rendering Technique*, EGSR 2020（UE5 实现） |
| 弯曲法线环境光遮蔽 | Intel XeGTAO |
| 32 位有限厚度 Visibility Bitmask GI | Olivier Therrien, Yannick Levesque & Guillaume Gilet, 2023 |
| 时空方差引导降噪（SVGF） | NVIDIA GameWorks / Schied et al. |
| ReSTIR 重采样与空间复用 | Bitterli et al., *Spatiotemporal Reservoir Resampling*, SIGGRAPH 2020 |
| 对比度自适应锐化（CAS / RCAS） | AMD FidelityFX Super Resolution 1.0 (MIT) |
| 几何/曲率高光抗锯齿与微表面模型 | Valve / Frostbite Specular AA · Toksvig · GGX · Oren-Nayar |

### 游戏与引擎

- **SCS Software** —— Euro Truck Simulator 2 / American Truck Simulator 与 Prism3D 引擎
- **Steam 创意工坊 Weather 3.x** 天空盒作者 —— 本项目完整保留原版天空贴图，只做大气与光照增强

---

## 许可

本项目自有代码以 **MIT License**（见 [LICENSE](LICENSE)）提供；集成了受 **PolyForm Noncommercial License 1.0.0** 约束的 JRDevo DLAA/DLSS 组件（`Required Notice: Copyright (c) 2026 JRDevo`，详见 [LICENSE_JRDEVO_POLYFORM.md](LICENSE_JRDEVO_POLYFORM.md) 与 [THIRD_PARTY_JRDEVO.md](THIRD_PARTY_JRDEVO.md)），**整体分发仅限非商业用途**。

未经书面许可，禁止商业用途（禁止销售或付费套餐）。

本项目与 SCS Software 无关，不包含任何游戏资源文件，使用需自备正版游戏 —— 详见 [DISCLAIMER.md](DISCLAIMER.md)。

---

作者：**kidsa**（[@kidsaaaaa](https://github.com/kidsaaaaa)）  
问题反馈与功能建议请走 [Issues](https://github.com/kidsaaaaa/OpenETS2Lighting/issues)。
