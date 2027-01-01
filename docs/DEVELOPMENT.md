# OpenETS2Lighting V21.0 技术开发圣经与 AI 交接全书（DeepSeek 直通版）

> **给后续开发者 / DeepSeek 的核心定位说明**：
> 本文档是一份**零前置逆向成本**的完整技术交接手册。所有关于 **《欧洲卡车模拟 2 / 美卡》（ETS2 / ATS v1.62，Prism3D 引擎 DX11 管线）** 的抓帧拓扑、`effect.scs` 全量 7,901 个 `eut2.*.rfx` 材质与 `.sm5x.fso` 小端序哈希映射、G-Buffer 位打包协议、2 MB 动态环形常量缓冲偏移规律、全量 **43 个内嵌原生着色器哈希**（13 个延迟合成/大气雾/真实 `eut2.retroreflective` 反光路牌/Tonemap + **30 个 V20.2~V21.0 P2/P2.5 原生材质管线，覆盖 >2,500 `.rfx`：卡车/NPC/建筑/新 DLC 视差路/G-Buffer 水波法线/路标贴花/水体/玻璃/树叶**），以及 **OpenETS2Lighting（当前 V21.0）** 的全部 C++/HLSL 架构、**Pre-AA (`a7d091c8`) 零频闪提前注入架构**、隧道防死黑与后视镜一致性校准、雨夜路灯倒影防闪与预滤波金字塔管线、零依赖实时大地世界坐标捕获（`b11`/`b12`/`b3`、`ol_p6.x`/`ol_p7`）、双尺度 360m 远距离屏幕空间接触阴影（`s3DistanceShadows`）、GPU 寄存器合约、全量参数含义与实战坑点均已在此核实并锁定。
> **阅读完本文档即可直接开发 V21.x / V22 或调试任意画质需求，无需再重新抓帧逆向游戏或参考任何第三方闭源插件。**

---

## 目录
1. [项目总览、目录结构与核心约束](#1-项目总览目录结构与核心约束)
2. [欧卡 2（ETS2 1.62 / Prism3D）光影渲染底层原理（免逆向全解析）](#2-欧卡-2ets2-162--prism3d光影渲染底层原理免逆向全解析)
3. [OpenETS2Lighting V19.3 三级混合管线与 GPU 寄存器合约](#3-openets2lighting-v193-三级混合管线与-gpu-寄存器合约)
4. [全量参数词典（INI / config.h / 菜单滑块 / 寄存器逐项详解）](#4-全量参数词典ini--configh--菜单滑块--寄存器逐项详解)
5. [实战血泪坑点与开发红线（10 条必读）](#5-实战血泪坑点与开发红线10-条必读)
6. [编译构建、RTX 4070 自动化验证与游戏内调试指南](#6-编译构建rtx-4070-自动化验证与游戏内调试指南)
7. [下一代（V20 / V21）直接可开工技术路线图](#7-下一代v20--v21直接可开工技术路线图)

---

## 1. 项目总览、目录结构与核心约束

### 1.1 基本信息
- **项目定位**：100% 原创、开源许可（MIT / Apache-2.0）、纯 **DirectX 11**（`dxgi.dll` 主代理 + `dinput8.dll` 伴生加载器）的 ETS2 / ATS v1.62 次时代光影引擎。
- **编译器要求**：**无需 Visual Studio**，使用 WinGet 安装的 **LLVM-MinGW UCRT (`clang++` / `clang`) + Python (`py`) + 官方 `dxc.exe`** 通过 `.\build.ps1` 一键编译。
- **标定硬件与环境**：
  - GPU：NVIDIA GeForce **RTX 4070 Laptop GPU（7.8 GB VRAM，Feature Level `0xB000`）**
  - 游戏设置：ETS2 1.62，`2560×1600` 分辨率，**`200%` 缩放**（因此主 3D 渲染 G-Buffer 与 Linear HDR 内部分辨率为 **`2560×3200`**，半分辨率 GI/SSR 为 `640×800`）
  - 兼容环境：已适配 Steam 创意工坊 **Weather 3.x** 8K 真实摄影天空盒（保留原版天空盒贴图，绝不以程序化假云覆盖）。
- **已落地的 V21.0 核心开源技术栈**：
  1. **官方 MIT Tony McMapface `48×48×48` 3D LUT**（`h3r2tic/tony-mc-mapface`，`DXGI_FORMAT_R9G9B9E5_SHAREDEXP`）感知色调映射（全量覆盖 `79a2a2f2` / `4b560ac1`、中键缩放 `9fcad288`、湿风挡雨滴折射 `fafa556a` 及 F2 镜切换简化版 `337e268a`，统一绑定于 **`t15 / s15`**）。
  2. **UE5 Hillaire（EGSR 2020）物理大气 4-LUT + `32×32×32` 3D 空气透视体积表**（纯 DX11 `cs_5_0` Compute Shader）。
  3. **Intel XeGTAO 3D 弯曲法线（Bent Normals）+ Therrien 2023 32 位有限厚度 Visibility Bitmask GI**（纯 DX11 `cs_5_0` Compute Shader + Hilbert 曲线时空蓝噪声）。
  4. **V20.2~V21.0 P2/P2.5 原生全材质管线注入（30 个原生材质 Overrides，总计 **43 个内嵌 Overrides**，覆盖 >2,500 `.rfx`）**：
     - **玩家卡车 (`eut2.truckpaint*`, 7 变体含 `asafew.a` 镂空/金属漆)** + **NPC & Oclu 车辆 (`eut2.dif.spec.*add.env*`, 5 变体)** + **通用建筑/混凝土/灯罩 (`b67da69f`, 507 `.rfx`)**：角度速率曲率高光 AA、双层清漆菲涅尔、镀铬分离与近景微凹凸；
     - **全部 7 类主干道与新 DLC 视差/高度图/砖石遮罩/双层混合路（`a459050a`/`97590f0c`/`ce21bcc7`/`18e8e355`/`7b1325b0`/`5491a45a`/`0979e750`）**：3×3 Sobel 碎石微法线、逐层润湿（`wetShin <= 58` 严防路灯闪针）+ **V21.0 真大地锁定双层同心雨滴涟漪直接写入 G-Buffer `o0`**（经 `b11` `ViewToWorld` + `b12` `camWorldPos` + `ol_p7.y = elapsedSec` 驱动，原生大灯/路灯直射高光直接照出涟漪起伏！）；
     - **100% 真树叶覆盖 (`eut2.leaves*`, 4 变体覆盖 40/40 `.rfx`)** + **湿化融合路面贴花 (`b97c44a3`/`a5aa1c2d`/`3cc84c95`, 416 `.rfx`)** + **欧卡河湖水体 (`342baf55`/`7c426dbc` 物理 Schlick `F0=0.02`)** + **汽车/建筑双 MRT 玻璃 (`f8ac351d`, 18 `.rfx`)**。
  5. **V20.0~V21.0 零频闪 Pre-AA 注入 + 真大地世界坐标 + 360m 远距阴影 + 隧道/六场景/后视镜一致性**：
     - **Pre-AA 注入点（`a7d091c8`）**：抢在 SMAA + 原生 TAA 之前执行 Stage-3（比特无损保留 `origAlpha`）；
     - **P0 零依赖真大地世界坐标锁定**（`1d656a5d/a761133a` -> `b12`/`b3`、`ol_p6.x`）+ **P1 360m 远距离阴影**（`s3DistanceShadows`）；
     - **V21.0 隧道防死黑与暖钠灯多反弹 GI**（`tunnelMask` 豁免高速近距车底影）、清晨冷影/暖阳分离、正午亮白墙保护，以及 **`6c5eb047`/`24f840f1` 后视镜（`<=1024px`）完整 `pContactAO` 与亮度校准**。
  6. **ReSTIR + SVGF 时空降噪 + 全量 43 个 Overrides 内嵌防旧盘劫持 + 7-Tap 各向异性湿路 & 夜间路灯防闪金字塔**。
  - **RTX 4070 实测 `2560×1600` 耗时**：独享 GPU **`5.72 ms/帧`（~175 FPS GPU 预算）**（`73/73` 着色器全通过，`[1]`~`[6S]` + `[7]` 全 PASS，`0 NaN`）。

### 1.2 工程目录结构

```text
OpenETS2Lighting/
├── build.ps1                          # 一键构建脚本（生成内嵌 Shader/LUT -> 编译 C++/DXIL -> build/）
├── open_lighting.ini                  # 运行时配置模板（注意：实际游戏激活 Stage-2/3 默认全靠 config.h 默认值）
├── docs/
│   ├── DEVELOPMENT.md                 # 本文档：系统架构、Prism3D 逆向结果、全参数词典、V20/V21 路线图
│   ├── CHANGELOG.md                   # V1 ~ V19.3 完整版本历史与已修复 Bug 清单
│   └── DEEPSEEK_PROMPT.md             # 给 DeepSeek 的开箱即用项目交接提示词
├── scripts/
│   └── gen_embedded_shaders.py        # 将 shaders/*.hlsl & tony_mc_mapface.dds 转成 C++ 头文件
├── src/
│   ├── dxgi_proxy.cpp / .def          # dxgi.dll 代理，转发系统 dxgi 并拦截 CreateSwapChain
│   ├── dinput8_proxy.cpp / .def       # dinput8.dll 伴生加载器（确保 Steam 覆盖层下必加载）
│   ├── d3d11_hooks.cpp / .h           # MinHook 挂钩 PSSetShader/OMSetRT/Draw/DrawIndexed/ClearDSV/Present
│   ├── shader_tracker.cpp / .h        # DXBC MD5 哈希识别、fast lookup 表、热重载(F9)、抓帧导出、AutoTonemap
│   ├── stage3_gi.cpp / .h             # Stage-3 核心 C++ 调度器（UE5 4-LUT CS + XeGTAO VBGI CS + SVGF + SSR）
│   ├── config.cpp / .h                # LightingConfig 定义、预设与 INI 无 BOM 读写
│   ├── overlay_ui.cpp / .h            # Dear ImGui 中文界面（Home/Insert，完全隔离的 Win32 鼠标接管）
│   ├── render_pipeline.cpp / .h       # Stage-1 后置管线（兼容旧版，默认仅作直通 + CAS）
│   ├── depth_capture.cpp / .h         # Stage-1 深度缓冲 Heuristic 抓取（Stage-2/3 激活时零开销跳过）
│   ├── ibl_generator.cpp / .h         # Stage-1 程序化/.hdr 立方体贴图 IBL 生成器
│   ├── dxr_engine.cpp / .h            # 实验性 DX11->DX12 跨桥 DXR 模块（默认关闭，见红线）
│   ├── logger.cpp / .h                # 线程安全日志 -> open_lighting.log
│   ├── embedded_shaders.h             # 自动生成：stage3_gi_ssr / ue5_atmosphere / xegtao_vbgi 等源码
│   └── embedded_tony_lut.h            # 自动生成：Tony McMapface 48^3 R9G9B9E5 二进制数组 (442,516 B)
├── shaders/
│   ├── stage3_gi_ssr.hlsl             # Stage-3 核心 18 PS + 1 VS（SSPT/SVGF/SSR/云影/雨波/驾驶室/HDR合成）
│   ├── ue5_atmosphere.hlsl            # V19 UE5 Hillaire 2020 4-LUT 物理大气计算着色器 (cs_5_0)
│   ├── xegtao_vbgi.hlsl               # V19 Intel XeGTAO + 32-bit Visibility Bitmask GI 计算着色器 (cs_5_0)
│   ├── aa_cas.hlsl / gtao.hlsl / lighting_ibl.hlsl / hdr_bloom_tonemap.hlsl / pbr_ibl_precompute.hlsl
│   └── dxr_raytrace.hlsl / dxr_inst_builder.hlsl
├── overrides_ets2_162/                # 替换 ETS2 1.62 原生引擎着色器的 10 个核心 .hlsl（运行时自动复制到 build/）
├── third_party/
│   ├── tony_mc_mapface/               # 官方 MIT tony_mc_mapface.dds + LICENSE-MIT
│   ├── imgui/                         # Dear ImGui
│   └── minhook/                       # MinHook
├── test/
│   ├── test_v14_sspt_svgf.cpp         # ★ RTX 4070 真卡全链路自动化验证与基准测试（每次改代码必跑！）
│   └── test_harness.cpp               # SwapChain 注入与 Resize 冒烟测试
└── backups/                           # 历代里程碑完整快照（v4 ~ v19_3_pre_pbr_materials）
```

### 1.3 双分支协同与成果同步目录
本项目采用双 AI 分支平行协作机制，核心互通规则如下：
- **Gemini 分支工作区**：`D:\anzhuo\工作\ETS2ATS_Lighting\OpenETS2Lighting\`
  - 从 [deepseekdocs/](file:///D:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/deepseekdocs/) 读取 DeepSeek 产出的逆向分析、解包数据或架构成果；
  - 将本地重大成果、版本文档及技术交接同步发布至 `E:\kaifa\OpenETS2Lighting\geminidocs\`。
- **DeepSeek 分支工作区**：`E:\kaifa\OpenETS2Lighting\`
  - 从 `E:\kaifa\OpenETS2Lighting\geminidocs\` 读取 Gemini 的开发圣经、版本总结与源码规范；
  - 将 DeepSeek 产出的技术文档与成果输出至 `D:\anzhuo\工作\ETS2ATS_Lighting\OpenETS2Lighting\deepseekdocs\`。

---

## 2. 欧卡 2（ETS2 1.62 / Prism3D）光影渲染底层原理（免逆向全解析）

### 2.1 为什么原版欧卡 2 看起来“发灰、塑料感、像十年前游戏”？（以及真实感差在哪）
通过对 ETS2 1.62 反汇编着色器（`dump/ps_*.asm`）与实机 G-Buffer 的系统分析，原版画面发灰、不真实的 **6 个物理根因** 如下（也是任何高画质光影引擎——包括 Snowymoon 与本项目——必须重构的核心）：

1. **天光与直射阳光光比过平（Key-to-Fill Ratio 太低）**：
   - 原版光照公式本质上是：`vanillaCol = (cb0[2].xyz * bakedAO + directDiff) * rawAlbedo + directSpec * specColor + emissive`。
   - 原版晴天环境光 `cb0[2].xyz` 偏高且缺乏空间朝向区分，导致建筑物背阴面、车底、树荫呈现平坦的灰白雾状，缺乏真实白天的 **4.5:1 明暗光比** 与立体体积感。
2. **Albedos（反照率）与植被颜色偏高饱和/卡通化**：
   - 欧卡 2 的 `g_albedoAO`（`t14`）位于**线性空间**，其中浅灰道路和亮绿草地（`albedo.g` 远高于 `r/b`）在线性光照下极易发飘、泛荧光绿，丢失欧洲实拍的深沉柏油颗粒感与橄榄苔藓色调。
3. **缺少基于物理的有限厚度 AO 与多反弹全局光照（GI）**：
   - 原版只有简单的逐像素光照累积，没有实时空间颜色溢色（Color Bleeding）、没有半影太阳接触阴影，且车内驾驶室（尤其是深炭灰真皮内饰 `albedo ≈ 0.02..0.07`）缺乏来自挡风玻璃和左右侧窗的方向性天光包络，因此看起来像死板的灰色硬塑料。
4. **原版自适应曝光（`def.adapt`）压扁反差 & 车内严重过曝**：
   - 第一视角坐在较暗的驾驶室（屏幕 `44%~50%` 被仪表台占据）时，引擎自动把全局曝光拉高 `+1.2 ~ +1.8 EV`，直接把挡风玻璃外的阳光路面与天空云朵烧成一片白纸。
5. **雨天湿路面机制滞后且物理反射弱**：
   - 原版降雨初期路面干燥感重，需等 `packed.z` 中的湿度位慢慢积水，且缺少随时间动态扩散的**同心圆雨滴溅射涟漪**、车辙水带吸水变暗（Porous Absorption）以及雨天路面垂直拉长的高光倒影；反之如果粗暴在湿地上加反射又会冲掉 NPC 车辆底部的接触阴影（令车轮像飘在玻璃上）。
6. **传统距离雾与基础色调映射失真**：
   - 原版 `99d7c8e7` 采用线性/指数青灰贴片雾公式，缺乏曲线地球大气的瑞利（Rayleigh）与米氏（Mie）物理分层和雨天银白水汽雾感；原版简单 Reinhard 压肩会让高光云层和夜间车灯发粉/发黄/脏灰。

> **重要方法论原则（为何 ReShade 永远比不上中段引擎挂钩）**：
> 在 `Present` 阶段后处理（ReShade 模式）只能拿到经过 `def.tonemap` 压缩过、且混合了 HUD/小地图/电子后视镜 UI 的 **8-bit LDR 图像**，无法区分车底阴影和 UI 文字，也会在视野旋转时产生严重 AO 鬼影。
> OpenETS2Lighting 将全部 GI、SSR、物理大气和驾驶室塑形**注入到 `def.tonemap` 之前的 16-bit `R16G16B16A16_FLOAT` Linear HDR 中段管线**，既保留了完整物理动态范围与 G-Buffer 法线/深度/湿度/自发光掩码，又彻底避免污染 HUD 与后视镜 UI。

---

### 2.2 ETS2 1.62 完整一帧 DX11 渲染图（实测 5,033 DrawCalls 解构）

以下直接源自 `E:\SteamLibrary\steamapps\common\Euro Truck Simulator 2\bin\win_x64\open_lighting\dump\frame_passes.txt`（实机第一视角共 **5,033 个 Draw Call**，配置为 `2560×1600` + `200%` 渲染缩放）：

```text
[1] 阴影贴图与反射立方体贴图预处理 (Draws ~0000 - 0600)
    └─ 输出 512x512 / 1024x1024 shadowmaps & env cube (fmt=26/29)

[2] 后视镜 / 电子后视镜 CMS 独立渲染通道 (Draws ~0600 - 3685)
    ├─ 4 个实体/电子镜视角，分别渲染于 512x512 与 512x1024 (fmt=10 R16G16B16A16_FLOAT)
    ├─ 高画质/电子镜设置下可达 1024x1024，甚至同样走 6c5eb047 / 747b5579 / 99d7c8e7!
    └─ ⚠️ 注意：电子后视镜通道在主场景之前运行，或具有更小分辨率，必须按最大像素面积保护主场景!

[3] 主场景 3D 几何 G-Buffer 填充 (2560x3200, MRT x4 + DSV)
    └─ 输出全分辨率 G-Buffer: t12(normDepth), t13(specGloss), t14(albedoAO), t15(packedMeta)

[4] 主场景光照累积 (Draws ~4694 - 4695, 2560x3200)
    ├─ Draw 4694: PS=3ebc221a (光照累积准备 / Shadow / Ambient)
    └─ Draw 4695: PS=39305a30 (直接光漫反射 t10 + 直接光高光 t11)

[5] ★ 主场景延迟光照合成 (Deferred Compose, 2560x3200 fmt=10)
    ├─ Draw 4705: PS=6c5eb047-15da8dc7-70ea3bc8-891d3104 (晴天/干地面/第一视角干驾驶室)
    ├─ 阴雨天室外路面/物体: PS=24f840f1-e1e252f6-55862bd2-9b53d1c9 (含实时雨量 cb0[10].z)
    └─ ⚠️ V19.2 关键实测发现：
        在雨天第一视角驾驶室中，ETS2 会先用 24f840f1 画车外湿路面，紧接着同一帧再调用 6c5eb047 画干燥的车内驾驶室！
        因此必须在同分辨率的 6c5eb047 通道保留 24f840f1 捕获的 CB0（含实时雨量），只刷新 G-Buffer SRV！

[6] ★ 半透明植被、车漆清漆与天空盒绘制 (Draws ~4706 - 4921, 2560x3200)
    ├─ PS=68ad6bcb / a5aa1c2d / 8430facf: 天空、云层、半透明玻璃与贴花
    ├─ PS=1d656a5d / a761133a: 植被叶片透射合成（自带世界相机位置 cb0[0] 与太阳向量）
    └─ PS=0a1ed38a / 9c062880: 车漆金属漆片 + 双层清漆 + 镀铬反射材质

[7] ★ 全屏物理距离大气雾 (Draw 4922, 2560x3200 fmt=10, 3 verts)
    └─ PS=99d7c8e7-4e11513a-92b2d1a8-6a6cd104
       (其 cb0[7].xyz 恒为实时视空间太阳方向，cb0[8].xyz 恒为世界朝上方向 worldUp!)

[8] 透明水渍、雨水雨滴、车灯粒子与 Bloom 金字塔 (Draws ~4923 - 4956)
    └─ 640x800 (29c52046) -> 320x400 (84ee1fa2) 多级 HDR Bloom

[9] ★★★ V20.1 首选 Stage-3 注入点 + 原生 SMAA + 原生 TAA 管线 (Draws ~4957 - 4963, 2560x3200)
    ├─ ★★★ Draw 4957 (fmt=10): PS=a7d091c8-9f069c86-2f1d45b6-973271c1 — Pre-AA Reinhard 压缩 (t0=原始 Linear HDR, o0.w=t0.w)
    │      └─ OpenETS2Lighting V20.1 在此 Draw 前拦截：执行 Stage-3 -> 替换 t0 为 m_hdrEnhanced（保留原 Alpha）-> 100% 亚像素抖动对齐并由下游 SMAA+TAA 抗锯齿！
    ├─ Draw 4958-4960: SMAA 边缘检测/权重/混合 (a3bc67f5 / 92e50de7 / cdeaf248)
    ├─ ★ Draw 4961 (fmt=36 DXGI_FORMAT_R16G16_FLOAT): PS=1f2a4a6c — 引擎自带的深度膨胀/屏幕运动矢量 Prepass!
    ├─ Draw 4962 (RTV x2 fmt=10): PS=6b3e199e — 引擎原生 TAA Resolve
    └─ Draw 4963 (fmt=10): PS=62e1d817 — 原生 TAA 锐化 + Inverse Reinhard 反压缩回 Linear HDR

[10] ★ def.tonemap 色调映射 & 无 AA 回退注入点 (Draw 4964, 2560x3200 fmt=29 R8G8B8A8_UNORM_SRGB, 3 verts, DSV=0x0)
    ├─ VS=5795f535-2b38f088-cc708016-aea2885c
    ├─ 晴天/无雨滴标准 PS=79a2a2f2 / 4b560ac1 / 9fcad288 / fafa556a / 337e268a（绑定 Tony McMapface 48^3 LUT 于 t15/s15）
    └─ 若玩家关闭游戏原生 AA (r_aa "0"，跳过 a7d091c8)，V20.1 自动回落在此 Draw 前执行 Stage-3（已运行 Pre-AA 时此处仅绑 t15/s15 零重复开销）！

[11] 后备缓冲降采样与 UI 绘制 (Draws 4965 - 5032)
    ├─ Draw 4968: PS=ef1e816c 从 2560x3200(fmt=29) 降采样到 2560x1600(fmt=87 B8G8R8A8_UNORM)
    ├─ Draw 4969+: 导航小地图、仪表叠加层、后视镜画中画贴图 (PS=3230edeb)
    └─ IDXGISwapChain::Present: Stage-1 可选 CAS 锐化 + Dear ImGui 中文配置菜单
```

---

### 2.3 Prism3D 核心 G-Buffer 纹理与 bit 位打包合约（精确到 Bit）

所有主场景延迟通道共享以下纹理槽位（以 `overrides_ets2_162/24f840f1` 与 `stage3_gi_ssr.hlsl` 实测为准）：

| 寄存器 | 引擎名称 | 格式 | 物理内容与解码细节 |
| :--- | :--- | :--- | :--- |
| **`t10`** | `g_lightDiff` | `float4` (`R16G16B16A16_FLOAT`) | `rgb` = 实时直接光照漫反射累积；`a` = `occFactor`（实时阴影/环境遮蔽因子 `[0..1]`） |
| **`t11`** | `g_lightSpec` | `float4` (`R16G16B16A16_FLOAT`) | `rgb` = 实时直接光照高光反射累积 |
| **`t12`** | `g_normDepth` | `float4` (`R16G16B16A16_FLOAT` 或 `R32G32B32A32_FLOAT`) | `xyz` = **视空间单位法线**；`w` = **视空间线性深度 `viewZ`（负值！`0` 表示前向深度无效，天空像素 `dot(viewN,viewN) < 0.08` 或 `abs(viewZ) > 4500` 或 `< 0.04`）** |
| **`t13`** | `g_specGloss` | `float4` | `rgb` = 镜面高光反射率 `specColor`；`w` = **Phong 指数 `shininess`**。<br>转为 PBR GGX 粗糙度公式：`roughness = clamp(sqrt(2.0 / (max(shininess, 1.0) + 2.0)), 0.04, 0.94)` |
| **`t14`** | `g_albedoAO` | `float4` | `rgb` = **线性空间**反照率 `rawAlbedo`（⚠️ 深炭灰真皮仅 `0.02~0.07`；实测 `base.scs` 换算线性均值：`road/asphalt ≈ 0.064~0.073`、`terrain/asphalt ≈ 0.113~0.129`、`grass ≈ 0.030~0.045`，且 73/73 条道路材质均无 `texture_nmap`，`shininess = 8..15`）；`w` = 烘焙环境光遮蔽 `bakedAO` `[0..1]` |
| **`t15`** | `g_packedMeta` | **`Texture2D<uint4>`** (`UINT4 ONLY!`) | 必须以 `uint4` 采样（不可按 `float4` 绑定！否则损坏）：<br>**1) 自发光 RGBE 精确解包**：<br>`uint hiBits = (packed.y & 0x1Fu) << 16;`<br>`uint rgbe = packed.x \| hiBits;`<br>`int expVal = int((rgbe >> 16) & 0xFFu) - 15;`<br>`float expMul = exp2((float)expVal);`<br>`emissive = float3((rgbe & 0x1Fu) * 0.032258064, ((rgbe >> 5) & 0x3Fu) * 0.015873016, ((rgbe >> 11) & 0x1Fu) * 0.032258064) * expMul;`<br>**2) 路面积水湿度 `wetness`**：<br>`uint wetRaw = (packed.z >> 2) & 0x3FFFu; float wetness = float(wetRaw) * 0.000244140625;`<br>**3) 像素标志位 `flags`**：<br>`uint flags = ((packed.z & 0x03u) << 3) + ((packed.w >> 13) & 0x07u);`<br>- `(flags & 4u)`：控制自发光是否受 `occFactor` 调暗；<br>- `(flags & 16u)`：用于 `99d7c8e7` 棋盘格交错深度采样标志 |

#### 视空间坐标系约定（极重要，V19.3 修复驾驶室方向盘实锤教训！）
- ETS2 Prism3D 视空间为**右手系**：
  - 相机朝向前方为 **`-Z`**（因此物体深度 `viewZ < 0`，驾驶室仪表/方向盘在 `viewZ ≈ -0.45 ~ -2.4m`，车外路面 `-4m ~ -4000m`）；
  - **`+Z` 朝向驾驶员 / 相机背后**！因此方向盘正面、安全气囊、沃尔沃车标、中控台面板法线全部朝向 **`+Z`**！任何给驾驶室打侧窗柔光的向量若写成 `-Z` 都会背离方向盘正面（这正是 V19.3 修正 `sideWinDir.z = +0.42` 才让方向盘立体感爆发的原因）；
  - **`+X`** 向右，**`+Y`** 向上（受鼠标俯仰/滚转影响后的真实垂直世界向上向量须通过 `worldUp` 读取，不能硬编码 `(0,1,0)`）。
- **视空间位置重建与逆投影精确 HLSL 公式**（`Stage3` & `overrides` 通用）：
```hlsl
// 纹理 UV (0..1) + 负线性深度 viewZ -> 精确视空间 3D 坐标
float2 gbufScale = ets_cb0[1].xy / max(ets_cb0[1].zw, 1e-5);
float2 etsUV     = (texUV * s3_fullSize.xy) / max(gbufScale, 1e-5);
float2 rayXY     = etsUV * (ets_cb0[0].zw * ets_cb0[3].zw) + ets_cb0[3].xy;
float3 viewPos   = float3(rayXY, 1.0) * viewZ;

// 视空间 3D 坐标 -> 屏幕纹理 UV (0..1)
float2 rayXY2    = viewPos.xy / min(viewPos.z, -1e-4);
float2 etsUV2    = (rayXY2 - ets_cb0[3].xy) / (ets_cb0[0].zw * ets_cb0[3].zw);
float2 outTexUV  = (etsUV2 * gbufScale) * s3_fullSize.zw;
```

---

### 2.4 ETS2 1.62 `CB0`（2 MB 动态环形缓冲）寄存器精确映射表

ETS2 将每帧常量打包进一块 **2,097,152 字节（2 MB）** 的 `D3D11_USAGE_DYNAMIC` 环形常量缓冲，并通过 `PSSetConstantBuffers1(0, 1, &cb0, &FirstConstant, &NumConstants)` 传入偏移指针。各关键着色器的 `cb0` 槽位如下：

#### A. 雨天/平面反射合成 `24f840f1`（与 `747b5579`、`6c5eb047` 前段共享）
- `cb0[0].zw`：投影视锥缩放因子 `uvToViewScaleA`
- `cb0[1].xyzw`：`.xy` = G-Buffer 像素尺寸，`zw` = 渲染目标逆尺寸 / 缩放系数（验证视锥：`abs(uvScale) > 1e-6 && cb0[1].x > 16 && cb0[1].y > 16`）
- `cb0[2].xyz`：引擎原生环境天光颜色（用于判断昼夜 `ambLum` 与实时天光基色）
- `cb0[3].xyzw`：`.xy` = 视锥中心偏移（含 TAA 抖动偏移！），`.zw` = 投影视锥缩放因子 `uvToViewScaleB`
- `cb0[4].xyz`, `cb0[5].xyz`, `cb0[6].xyz`：**`ViewToWorld` 3×3 旋转矩阵三行**！（即 `ViewToWorld(v) = float3(dot(cb0[4].xyz, v), dot(cb0[5].xyz, v), dot(cb0[6].xyz, v))`，其中 `cb0[5].xyz` 为相机空间下的世界向上基，但注意有时在特定矩阵格式下 `99d7c8e7` 的 `cb0[8]` 更精准）
- `cb0[8].xyzw`, `cb0[9].xyzw`：平面水面反射 UV 变换与反射平面方程 `dot(cb0[9], float4(viewPos, 1))`
- **`cb0[10].z`**：**实时全局降雨量 `globalRain`**（`0.0` 晴天，`>0` 降雨，代码中 `saturate(cb0[10].z * 6.0)` 为 `[0..1]` 归一化雨强）

#### B. 全屏大气雾 `99d7c8e7`（`ETS2FogCB b2` 或晴天主 `b1`）
- `cb0[0]`, `cb0[1]`, `cb0[3]`：**与 `24f840f1` 视锥重建槽位完全一致！**
- `cb0[4].xw`：雾起始距离 `cb0[4].w` 与浓度因子 `cb0[4].x`
- `cb0[5].xyz`, `cb0[6].xyz`：原生瑞利底色与米氏太阳散射雾色
- **`cb0[7].xyz`**：**实时视空间太阳单位方向 `sunDir`**（`dot(rawSun, rawSun) > 0.25` 表示太阳有效 `hasSun = true`）；`cb0[7].w` = 高度雾衰减系数
- **`cb0[8].xyz`**：**精确视空间世界朝上方向 `worldUp`**；`cb0[8].w` = 相机相对地面高度偏移
- `cb0[9].xy`：奇偶帧/棋盘格交错偏移（`(pxU.x + pxU.y + (uint)cb0[9].x) & 1u`）

#### C. 色调映射 `79a2a2f2` (`CB0[13]`) / `4b560ac1` (`CB0[14]`)
- `i.uv7.z`（Vertex Shader `5795f535` 通过 `ld t0` 读取后传入 PS）：**引擎 `def.adapt` 实时人眼自适应曝光值**，乘以 `cb0[6].x` 即为实际线性 HDR 曝光系数 `exposure`
- `i.uv7.xy`：Karis Specular AA 亚像素偏移量，`cb0[12].x` = Specular AA 强度权重
- `cb0[4].xy`, `cb0[5].xyz`：暗视觉（Scotopic Night Vision）蓝移去饱和阈值与夜间偏色向量

#### D. 植被透射 `1d656a5d` / `a761133a` (`CB0[15]`)
- `cb0[0].xyz`：渲染当前树叶群的相机世界参考位置；`cb0[1].xyz`：太阳反向量；`cb0[2].xyz`：树叶 SSS 颜色；`cb0[14].xyz`：环境光
- ⚠️ **注意**：`1d656a5d` 的 `cb0` 在局部绘制时每棵树可能更新局部坐标系，**禁止当作全局相机世界坐标来驱动全屏云影**，只能依靠 `(worldUp, sunDir)` 正交基或 V20 引入 SCS Telemetry 64 位真实坐标。

---

### 2.5 已替换的 28 个核心原生着色器哈希（13 个延迟后段 + 15 个 V20.2 P2 `defattr` 材质管线）

所有文件位于 `overrides_ets2_162/<hash>.hlsl` 并全量内嵌进 `src/embedded_overrides.h`（编译进 `dxgi.dll`），由 `ShaderTracker`（`kMaxFastOverrides = 64`）在 `CreatePixelShader` 时同时编译原版和替换版并构建无锁快表 `m_fastOverrides`（`F10` 可毫秒级无缝切换原版与魔改版，`Home` 菜单支持独立关闭 P2 材质注入，`F9` 支持热重载）。

> **V20.2 `effect.scs` 实锤勘误（极重要！）**：
> 解包比对 ETS2 1.62 `effect.scs` 全量 7,901 个 `eut2.*.rfx` 与 1,718 个 `.sm5x.fso` 证实：
> 1. **小端序哈希等价**：`.sm5x.fso` 文件字节 `4..19` 按小端 `uint32_t[4]` 读取与 `ShaderTracker::ComputeDXBCHash` **100% 比特一致**（此前误判为运行时重签名，实为大小端字节序差异）。
> 2. **真实职责界定**：`0a1ed38a`/`9c062880` 实为 `eut2.baked.spec.add.env.day`（16 个烘焙金属/建筑件）；`1d656a5d`/`a761133a` 实为 `eut2.retroreflective`（18 个反光路牌/道钉，仍负责 P0 `cb0[0]` 真世界相机坐标捕获）；真正的玩家卡车、NPC 车辆、道路/地形与全部 40 种树叶均运行在 **G-Buffer 写入阶段（`defattr`）**！

#### A. 13 个延迟合成 / 大气雾 / 烘焙反光 / Tonemap 阶段 Overrides

| 哈希 (`DXBC MD5`) | 角色 (`effect.scs` 真身) | CB0 长度 | 备注 |
| :--- | :--- | :---: | :--- |
| `6c5eb047-15da8dc7-70ea3bc8-891d3104` | `MainComposeSunny` | `cb0[3]` | 晴天主场景 / 雨天车内干合成，驱动 PBR 去灰、6000K 日光、草地校色 |
| `24f840f1-e1e252f6-55862bd2-9b53d1c9` | `MainComposeRainy` | `cb0[11]` | 雨天/带平面反射合成，含实时雨量、`b12` 大地坐标水洼/涟漪、7-Tap 粗柏油倒影、NPC 车底护影 |
| `747b5579-2f94fb3e-e7dec3b2-fceefdfd` | `MainComposeAlt` | `cb0[9]` | 非平面/部分视角合成变体 |
| `0a1ed38a-c9b6c781-2cf79f54-7b8028c2` | `eut2.baked.spec.add.env.day` A | `cb0[9]` | 烘焙金属/建筑反光件（V20.2 同步升级角度速率曲率高光 AA） |
| `9c062880-d52ad14b-af899637-fd6cd6ff` | `eut2.baked.spec.add.env.day` B | `cb0[9]` | 同上变体 B（V20.2 同步升级曲率高光 AA） |
| `1d656a5d-12cc4e6d-7888e01c-5aef19fe` | `eut2.retroreflective` A（反光路牌 + P0 世界坐标源） | `cb0[15]` | V20.3 回归真实 3M 反光高速路牌（全天候保留 `vanRetro` 车灯逆向反光，永不发黑）+ P0 `cb0[0]` 捕获 |
| `a761133a-cf396c94-4c52f1ea-a375d132` | `eut2.retroreflective` B（反光道钉 + P0 世界坐标源） | `cb0[15]` | 同上无向变体 B（保留全天候 `vanRetro`） |
| `99d7c8e7-4e11513a-92b2d1a8-6a6cd104` | `MainFog`（距离大气雾） | `cb0[10]` | 瑞利/米氏通透大气雾，并被 Stage-3 双重捕获提供 `sunDir` 与 `worldUp` |
| `4b560ac1-f93ee82e-fb6a77c8-74c683b7` | `MainTonemap`（色彩校正开） | `cb0[14]` | 官方 MIT Tony McMapface 48³ LUT（`t15`/`s15`）+ Karis AA |
| `79a2a2f2-8c74cd3a-d72e855d-773f8625` | `MainTonemap`（标准版） | `cb0[13]` | 主流 Tonemap 变体（无原生 AA 时的 Stage-3 回退触发点，`t15`/`s15`） |
| `9fcad288-3169f75e-c958c31b-ee8db8c5` | `MainTonemap`（中键缩放/耀斑版） | `cb0[13]` | 保留 `g_glareMask`（`t3 * cb0[12].yzw`）与 Tony LUT（`t15`/`s15`） |
| `fafa556a-5e4a7458-c6e8b2bd-0e7c5f7c` | `MainTonemap`（雨天湿风挡雨滴版） | `cb0[23]` | 雨滴 UV 折射 + 8-Tap Karis 湿玻璃模糊 + `t14` 天空放行 + Tony LUT（`t15`/`s15`） |
| `337e268a-536aaaca-64174e6d-1e055285` | `MainTonemap`（简化/F2镜切换版） | `cb0[8]` | 曝光 `uv7.z * cb0[2].x` + 暗视觉 `cb0[0..1]` + Tony LUT（`t15`/`s15`），与 `79a2a2f2` 零差 |

#### B. 15 个 V20.2 P2 G-Buffer 写入阶段（`defattr`）核心材质 Overrides（受 `enableP2GbufferMaterials` 独立控制）

| 类别 | 哈希 (`DXBC MD5`) | `eut2.*` 材质路径 | 核心 P2 物理增强机制 |
| :--- | :--- | :--- | :--- |
| **玩家卡车 (5)** | `6ff10d0c-05678a80-84261808-afa71def` | `eut2.truckpaint` | 角度速率曲率高光 AA（`t7` 动态升 Mip + `o1.w` shininess AA 根除边角锯齿）+ 清漆深度 + `kD` 能量守恒 |
| | `b6fe2e12-d6150d17-a9bd773b-48227389` | `eut2.truckpaint.flipflake` | 同上 + 保留金属漆片变色龙（Flip-Flake）双色微闪 |
| | `630964a6-92a248b8-843722a3-16385e09` | `eut2.truckpaint.colormask` | 同上 + 保留 3 通道涂装遮罩混合 |
| | `58c5a7bf-b94d96af-b3c28071-396a9735` | `eut2.truckpaint.airbrush` | 同上 + 保留原版喷绘 UV 叠加层 |
| | `1a93bc49-cff85a28-ca63e870-0f23869f` | `eut2.truckpaint.airbrush.flipflake` | 同上 + 喷绘 + 金属漆片完整保留 |
| **NPC 车辆 (3)** | `c92c7c22-f70cb3c9-d2d02d6d-9760efe9` | `eut2.dif.spec.add.env` / `.paint` / `.indenv` (294 `.rfx`) | 汽车曲面清漆菲涅尔 `pow(1-NdotV, 2.5)` + 漆面/镀铬分离 + `kD` 能量守恒 + 曲率高光 AA（根除塑料感） |
| | `a5577dee-2174eaca-0198eb19-60b5feaa` | `eut2.dif.spec.add.env.nofresnel` (48 `.rfx`) | 补回真实曲面清漆菲涅尔（原版 `1.0x` 平光 -> `4.58x` 真实车门反差）+ 曲率 AA |
| | `0dfea3b9-00aa8561-54893bce-4988110a` | `eut2.dif.spec.add.env.tsnmapuv` (96 `.rfx`) | 切线法线贴图版 NPC/货柜/轮毂清漆菲涅尔 + 曲率 AA |
| **道路/地形 (3)** | `a459050a-de4fdcd9-fa78a174-a7648d7e` | `eut2.dif.spec.weight` / `.tg0` | 针对无 `nmap` 道路实时合成 **3×3 Sobel 碎石微法线 + 缝隙 AO**；雨天 `ol_p6.y` + `cb0[2].x` 吸水暗底与真光泽 |
| | `97590f0c-06a0bb41-1d0070d4-493d9b2f` | `eut2.dif.spec.weight.tsnmapcalc.tg0` | 屏幕导数余切空间法线清晰化 + 缝隙 AO + 雨天多孔润湿 |
| | `ce21bcc7-ff36c27d-aab3e2fa-ad64beb4` | `eut2.dif.spec.weight.weight.dif.spec.weight` | **混合前逐层独立润湿**（`cb0[2].x` 沥青润湿 `shin=640`，`cb0[2].y=0` 草地保干 `shin=12`）+ 精确 1× 顶点色 |
| **真实树叶 (4)** | `a9d39be8-36e81145-ea37a2fc-9e5a8bad` | `eut2.leaves` | 球形大树冠法线柔化（`macroN`）、核暗 `o2.w`、放大原版背光透射 `o3.w[0..6]` + 无条件 Toksvig 高光 AA |
| | `438d1a63-447e789a-21aea10a-407feace` | `eut2.leaves.tsnmapcalc` | 同上 + 完整保留叶片切线法线贴图 |
| | `11171dca-81aac5f6-1a9f9ab2-4cf93fd8` | `eut2.leaves.recolored` | 同上 + 完整保留 Prism3D Oklab 四季色彩重映射 |
| | `98d79536-36df965d-63a2af0d-fb0deb1c` | `eut2.leaves.recolored.tsnmapcalc` | 同上 + Oklab 四季调色 + 切线法线贴图（4 者合计覆盖 **40/40 = 100%** 真实树叶） |

#### V19.3 通用 `def.tonemap` 湿风挡 / 多变体零盲区自动挂钩（`d3d11_hooks.cpp`）
当第一视角挡风玻璃上存在雨滴、或开启特定特效时，ETS2 会改用第 3 个未硬编码哈希的 `def.tonemap` 着色器。V19.3 通过以下逻辑彻底杜绝漏捕：
1. 在 `hkOMSetRenderTargets` 中，仅在**已捕获主场景 G-Buffer 且本帧尚未运行 Stage-3** 的 ~8 个 Draw 窗口内检查：当前 RTV 是否为单视图（`NumViews==1`）、无 MSAA、尺寸严格等于 `m_capW × m_capH`，且格式为 `_SRGB`（`fmt=29/91`）或无 DSV 的 8-bit SDR 格式；
2. 命中后在 `hkDraw`/`hkDrawIndexed`（顶点/索引数为 3/4/6）调用 `FindMainHDRInputSRV` 自动扫描 `t0..t3` 查找与主场景同尺寸的 HDR 输入贴图（`R16G16B16A16_FLOAT` / `R11G11B10_FLOAT` / `R32G32B32A32_FLOAT`），立刻执行完整 Stage-3 并替换输出；
3. 首次命中未知 `def.tonemap` PS 时调用 `ShaderTracker::RegisterAutoTonemapPS` 将其晋升至无锁快表，并自动反汇编导出为 `open_lighting\dump\auto_tonemap_ps_<hash>.asm` 供后续加装 Tony McMapface `t14` LUT。

---

## 3. OpenETS2Lighting V19.3 三级混合管线与 GPU 寄存器合约

### 3.1 总体渲染流程图

```mermaid
flowchart TD
    A["ETS2 G-Buffer 与光照明度合成 (2560x3200)<br/>24f840f1(雨天) / 6c5eb047(晴天&干驾驶室) + 99d7c8e7(大气雾)"] --> B["Mirror/CMS 分辨率锁 (V19.2):<br/>拒绝小尺寸后视镜覆写主场景，并在雨天双通道中保留 rainLevel"]
    B --> C{"V19.3 通用 def.tonemap 拦截<br/>(79a2a2f2 / 4b560ac1 / 自动检测湿风挡变体)"}
    C --> P0["PASS 0 (8x1): 车外几何均值曝光 + sunDir/worldUp/CabinRatio 自检 -> m_histMeta[cur]"]
    P0 --> P1["PASS 1A~1D: HDR 3级金字塔 + 半分辨率 DepthNorm/Albedo + 2级 Hi-Z"]
    P1 --> P2["PASS 2: 16步多尺度软半影太阳阴影 -> m_contactShadow"]
    P2 --> P25["PASS 2.5 [V19 CS]: UE5 Hillaire 2020 SkyView(192x108) + AerialVolume(32^3)"]
    P25 --> P3["PASS 3 [V19 CS]: Intel XeGTAO 3D 弯曲法线 + Therrien 2023 32位位掩码 GI (t13/t2)"]
    P3 --> P4["PASS 4 & 5: ReSTIR 4邻域复用 + 旋转重投影 SVGF 时空积累 + 2级 A-Trous 小波"]
    P4 --> P6["PASS 6: Hi-Z GGX 反射 + SVGF 时域积累 + 湿路 2.55x 纵向双边滤波"]
    P6 --> P7["PASS 7: 1/4分辨率 丁达尔体积光柱"]
    P7 --> P8["PASS 8: 全分辨率 Linear HDR 合成 (云影/水波/3窗真皮内饰/挡风防过曝) -> m_hdrEnhanced"]
    P8 --> D["绑定 m_hdrEnhanced -> t0, Tony McMapface 48^3 LUT -> t14/s14<br/>执行 ETS2 def.tonemap 输出线性 sRGB"]
    D --> E["ETS2 原生 SMAA/TAA -> HUD/UI/后视镜 -> Present (ImGui 菜单)"]
```

### 3.2 `PASS 0` 8×1 场景元数据纹理 `m_histMeta`（`R32G32B32A32_FLOAT`）精确内存布局

`m_histMeta[2]` 采用双缓冲用于下一帧旋转重投影，并由 GPU Staging Texture 每 30 帧回读一次输出日志遥测：

| 像素 X (`col`) | `.r` (x) | `.g` (y) | `.b` (z) | `.a` (w) |
| :---: | :--- | :--- | :--- | :--- |
| **`0`** | `avgLum`（纯车外几何均值亮度，剔除 3.8m 内驾驶室防曝光跳变） | — | — | — |
| **`1`** | `worldUp.x` | `worldUp.y` | `worldUp.z` | `sunElev = dot(sunDir, worldUp)` |
| **`2`** | `ets_cb0[3].x` | `ets_cb0[3].y` | `ets_cb0[3].z` | `ets_cb0[3].w` |
| **`3`** | `sunUV.x`（投影屏幕 U） | `sunUV.y` | `hasSun`（`1.0` / `0.0`） | `cbIsFogLayout`（`0`=Compose, `1`=Fog） |
| **`4`** | `ets_cb0[0].x` | `ets_cb0[0].y` | `ets_cb0[0].z` | `ets_cb0[0].w` |
| **`5`** | `ets_cb0[1].x` | `ets_cb0[1].y` | `ets_cb0[1].z` | `ets_cb0[1].w` |
| **`6`** | 归一化顶部天空盒均值 `normSky.r` | `normSky.g` | `normSky.b` | `rainLevel` `[0..1]` |
| **`7`** | `cabinRatio`（`8×8` 采样点中 `dist<3.6m` 占比） | `frustumOK` (`1`/`0`) | `rainLevel` `[0..1]` | `dualFogCB`（`1`/`0`） |

### 3.3 全部 GPU 常量缓冲布局（精确到 Float4 槽位）

#### 1) Stage-2 原生着色器实时调参块 `OLStage2 : register(b13)`（由 `d3d11_hooks.cpp` 注入）
- `ol_p0` = `(s2SunKeyBoost, s2AmbientFill, s2SkyIBLStrength, s2AlbedoDepth)`
- `ol_p1` = `(s2ContactAO, s2SpecIBL, s2Clearcoat, s2WetRoadDarken)`
- `ol_p2` = `(s2Exposure, s2BloomScale, s2HighlightShoulder, s2Contrast)`
- `ol_p3` = `(s2Saturation, s2Temperature, s2Tint, s2FoliageNatural)`
- `ol_p4` = `(s3FogClear, s3SunScatter, enableStage3GI && Ready ? 1 : 0, splitPos)`
- `ol_p5` = `(s2UseTonyMcMapface ? 1 : 0, s3UseUE5Atmo ? 1 : 0, s3UseVBGI ? 1 : 0, 0.0f)`（`ol_p5.w` 永久保持 `0.0f`，杜绝与残留磁盘 Override 把 `ol_p5.w` 误读作雨量冲突！）
- `ol_p6` = `(hasWorldCamPos ? 1 : 0, liveRainLevel, p2TruckCoatQuality, p2RoadMicroNormal)`（V20.1/V20.2：`.x` 供 `24f840f1` 搭配 `b12` 读取大地坐标，`.yzw` 实时驱动全部 15 个 P2 `defattr` 材质着色器！）
- `ol_p7` = `(p2FoliageVolume, 0, 0, 0)`（V20.2 P2 真树叶球形树冠体积与透射强度，关闭 `enableP2GbufferMaterials` 时自动清零并触发原版 PS 直通）

#### 2) Stage-3 主常量缓冲 `Stage3CB : register(b0)`（256 字节，16×`float4`，对齐 `PSSetConstantBuffers1`）
- `c0` `s3_fullSize` = `(fullW, fullH, 1/fullW, 1/fullH)`
- `c1` `s3_halfSize` = `(halfW, halfH, 1/halfW, 1/halfH)`
- `c2` `s3_passSize` = `(passW, passH, 1/passW, 1/passH)`
- `c3` `s3_giParams` = `(s3SSGIIntensity, s3SSGIOcclusion, s3SSGIRadius, s3SSRIntensity)`
- `c4` `s3_atmoParams` = `(s3SSRRoadGloss, s3SkyVividness, s3DebugView, m_cbIsFogLayout ? 1 : 0)`
- `c5` `s3_splitParams` = `(splitPos, frameIndex, s2Clearcoat, s2SkyIBLStrength)`
- `c6` `s3_cabinParams` = `(s3CabinLight, s3GodRays, s3Auto24h ? 1 : 0, s3NightBounce)`
- `c7` `s3_v8Params` = `(s3ContactShadows, s3OpticalGlare, s3AtmoMood, 2.0)`（`2.0` 标志 V14+ SVGF 管线）
- `c8` `s3_svgfParams` = `(s3SVGFTemporal, s3MultiBounce, atrousStepOrHiZMode, hasValidHistory)`
- `c9` `s3_cloudParams` = `(s3VolumetricClouds, s3CloudShadows, s3CloudCoverage, elapsedSec)`
- `c10` `s3_worldFlags` = `(m_worldCapturedThisFrame ? 1 : 0, useUE5Atmo ? 1 : 0, useVBGI ? 1 : 0, 0)`
- `c11..c15`：Padding 补齐至 **16 个 float4（256 字节）**。

#### 3) V19 Compute Shaders 常量与纹理槽位
- **UE5 大气 `ue5_atmosphere.hlsl`（`UE5AtmoCB : b0` 补齐 256 字节 + `ETS2FrustumCB : b1`）**：
  - `t0` = 256×64 弯曲地球透射率 LUT，`t1` = 32×32 多重散射 LUT，`t2` = PASS 0 `m_histMeta[curIdx]`（GPU 零延迟直读太阳方向与雨量！）
  - 输出：`m_ue5SkyView` (`192×108`, PASS 8 绑定于 **`t14`**)，`m_ue5AerialVolume` (`32×32×32 RWTexture3D`, PASS 8 绑定于 **`t16`**)。
- **XeGTAO + VBGI `xegtao_vbgi.hlsl`（`VBGI_CB : b0` 补齐 256 字节 + `ETS2ComposeCB : b1`）**：
  - `v_flags` = `(0.14m 驾驶室有限厚度, 1.35m 车外有限厚度, cbIsFogLayout, 0)`
  - 输入：`t0` halfDepthNorm, `t1..t3` 3级 HDR 金字塔, `t4` halfAlbedoAO, `t5` 上帧已收敛 `m_ssgiDenoised`（实现无限多反弹能量回流）
  - 输出：`u0` -> `m_ssgiRaw` (`rgb`=VBGI 漫反射光, `a`=有限厚度 AO)，`u1` -> `m_bentNormalRaw` 经双边降噪输出 `m_bentNormal`（PASS 8 绑定于 **`t13`**）。

#### 4) Stage-3 最终合成 `PASS 8 (PS_CompositeStage3HDR)` 完整贴图绑定
`t0` = 原版 HDR 输入 | `t1` = `m_histDepthNorm[cur]` | `t2` = `m_ssgiDenoised` (VBGI+SVGF) | `t3` = `m_ssrDenoised` (SSR+SVGF) | `t4` = `envCube` | `t5` = `activeNormDepth` (全分辨率 `t12`) | `t6` = `capSpecGloss` | `t7` = `capAlbedoAO` | `t8` = `capPackedMeta (uint4)` | `t9` = `m_histMeta[cur]` | `t10` = `m_halfHDR[2]` (1/8 HDR 柔光箱输入) | `t11` = `m_godRays` | `t12` = `m_histMoments[cur]` (`.a`=太阳软影, `.b`=历史帧长/32) | **`t13` = `m_bentNormal`** | **`t14` = `m_ue5SkyView`** | **`t16` = `m_ue5AerialVolume` (3D)**。

---

## 4. 全量参数词典（INI / `config.h` / 菜单滑块 / 寄存器逐项详解）

> **注意**：`LightingConfig`（[src/config.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/config.h)）拥有两部分参数：
> - **当前核心引擎（Stage-2 + Stage-3 V19.3）**：`[Stage2_Photorealistic]` 与 `[Stage3_SSGI_SSR]` —— **日常全部画质调整与新特性开发只操作这两组！**
> - **旧版兼容后期（Stage-1）**：`[PBR_IBL]`、`[GTAO]`、`[HDR_Tonemap]`、`[AA_CAS]` 在 `Present` 阶段后执行（在 `config.h` 构造函数默认值中除 `enableCAS` 外，通常无需与 Stage-2/3 叠用；菜单提示当 Stage-2 激活时应关闭旧版屏幕 GTAO/IBL 防止叠在 UI 上并降帧）。

### 4.1 全局与引擎注入开关 (`[General]`, `[ETS2_Pipeline]`)

| 参数名 | 默认值 (`config.h`) | 类型 | 含义与作用 |
| :--- | :---: | :---: | :--- |
| `enabled` | `true` | bool | 全局总开关（`F10` 热键实时切换，关=100% 恢复欧卡原版未改着色器）。 |
| `splitScreenCompare` | `false` | bool | 左右分屏对比（左侧 100% 原版合成+雾+Reinhard，右侧 OpenETS2Lighting；跳过 `<1024` 后视镜）。 |
| `splitPosition` | `0.5f` | float | 分屏黄线水平比例位置（UI 范围 `0.05..0.95`）。 |
| `inputIsSRGB` | `true` | bool | 指示 Stage-1 后备缓冲是否为 sRGB（Stage-2/3 在 Linear HDR 运行，不受影响）。 |
| `toggleMenuKey` | `0x2D` (45) | int | 呼出菜单按键虚拟键码（UI 同时硬编码支持 `VK_HOME` 与 `VK_INSERT`）。 |
| `reversedZ` | `true` | bool | Stage-1 深度抓取用：ETS2 1.50+ 多数深度为 Reversed-Z。 |
| `depthPassOverride` | `-1` | int | Stage-1 深度通道手动指定（`-1` 自动选主场景）。 |
| `cameraNear` / `cameraFar` / `cameraFovY` | `0.2 / 1600.0 / 65.0` | float | Stage-1 重建参考参数（Stage-3 直接使用游戏真 `ets_cb0` 视锥，无需手填）。 |
| `debugView` | `0` | int | **旧版 Stage-1** 调试视图 `0..5`（非 V19 透视，V19 请改 `s3DebugView`）。 |
| `injectBeforePSHash` | `""` | string | 可选：指定在某个 PS 哈希前执行 Stage-1 后期。 |
| `enableShaderOverrides` | `true` | bool | 是否允许替换 10 个 ETS2 原生着色器（Stage-2 必须保持 `true`）。 |

---

### 4.2 `[Stage2_Photorealistic]` — 原生光照、材质、清漆与色调映射参数

全部通过 `b13`（`OLStage2`）零拷贝实时传入 ETS2 原生延迟合成与 `def.tonemap`：

| 参数名 | 默认值 | UI 范围 | 寄存器位置 | 物理含义与调参效果 / 注意事项 |
| :--- | :---: | :---: | :---: | :--- |
| `s2SunKeyBoost` | `2.15` | `0.70..3.00` | `ol_p0.x` | **阳光直射强度 (Key Light)**：放大 `g_lightDiff` / `g_lightSpec` 并赋予 6000K 日光色。过高会使高反光墙面过曝；夜间会自动衰减权重保护夜景。 |
| `s2AmbientFill` | `0.66` | `0.20..1.30` | `ol_p0.y` | **日间阴影环境亮度 (Fill)**：控制建筑/车身背阴面环境光底亮。**不能过低（<0.35 会使深紫沃尔沃车漆死黑）**，雨阴天着色器有 `max(pAmbFill, 0.82)` 保底。 |
| `s2SkyIBLStrength` | `0.90` | `0.00..1.00` | `ol_p0.z` `s3_splitParams.w` | **天空半球 IBL 权重**：控制 `g_envCube` 与世界法线向上冷蓝天光染色强度，同时驱动 Stage-3 柏油路面天光反光与阴影拱门色调。 |
| `s2AlbedoDepth` | `1.06` | `0.95..1.50` | `ol_p0.w` | **柏油/树林去发灰深度**：对线性 `rawAlbedo` 做幂函数 `pow(rawAlbedo, pAlbedoExp)`。`>1.25` 虽去发灰但会把深色物体拉黑，实拍写实标定 `1.06`。 |
| `s2ContactAO` | `1.28` | `0.00..2.00` | `ol_p1.x` | **车底/轮胎近景接触 AO**：对烘焙 `bakedAO` 施加幂指数并放大 6-Tap Vogel 接触 AO（Stage-3 开启时雨天合成会自动乘 `0.35` 防双重黑死）。 |
| `s2SpecIBL` | `0.96` | `0.00..2.00` | `ol_p1.y` | **环境镜面反射 IBL 权重**：控制雨天路面与金属体表面对 `g_envCube` 镜面采样的反射强度（在 INI/Preset 中可调，主 UI 折叠于清漆协同）。 |
| `s2Clearcoat` | `2.10` | `0.30..3.00` | `ol_p1.z` `s3_splitParams.z` | **汽车清漆环境反光**：增强 `0a1ed38a`/`9c062880` 车漆双层菲涅尔清漆高光，并驱动 Stage-3 车漆轮眉菲涅尔镜面与太阳 GGX 强度。 |
| `s2WetRoadDarken` | `1.18` | `0.00..1.60` | `ol_p1.w` | **雨天湿路面深色吸光**：控制降雨时 `24f840f1` 多孔沥青吸水变暗幅度（最高压暗 42%~58%），令白色车道线与路面颗粒纹理对比锐利。 |
| `s2Exposure` | `1.16` | `0.45..1.80` | `ol_p2.x` | **HDR 全局曝光倍率**：直接缩放 `def.tonemap` 的 `exposedHDR`，与引擎 `def.adapt` 相乘生效。 |
| `s2BloomScale` | `0.36` | `0.00..1.50` | `ol_p2.y` | **原生 HDR 泛光强度 (Bloom)**：缩放 `g_hdrBloom (t1)` 混合量。原版易产生奶白雾霾，实拍压低至 `0.36`。 |
| `s2HighlightShoulder` | `44.0` | `4.0..50.0` | `ol_p2.z` | **云层防过曝肩部压缩**：Tony / AgX 前置高亮压缩膝点 `L / (1 + L / pShoulder)`。值越高越保留高动态云层亮部细节（针对 Weather 3.x 8K 天空盒标定 `44.0`）。 |
| `s2Contrast` | `1.05` | `0.85..1.50` | `ol_p2.w` | **电影反差力度**：在色调映射后对暗部与中间调施加自适应指数反差（高光 `>0.58` 平滑豁免以保护天空不死白）。 |
| `s2Saturation` | `0.94` | `0.50..1.60` | `ol_p3.x` | **自然色彩饱和度**：Sony FX6/行车记录仪写实去卡通色彩饱和度，同时在 Tony/AgX 内嵌了局部酸绿草地降饱和与蓝天保护。 |
| `s2Temperature` | `-0.04` | `-0.40..0.40` | `ol_p3.y` | **白平衡色温**：负值偏 6200K 清爽欧陆冷白，正值偏暖阳黄金光。 |
| `s2Tint` | `0.00` | `-0.30..0.30` | `ol_p3.z` | **白平衡色调（Tint）**：负偏绿、正偏洋红。 |
| `s2FoliageNatural` | `0.88` | `0.00..1.00` | `ol_p3.w` | **植被去荧光绿校正**：识别 `albedo.g > max(r,b)` 的草地/树冠，向橄榄苔藓与北欧深松木色调纠偏。 |
| `s2UseTonyMcMapface` | `true` | checkbox | `ol_p5.x` | **Tony McMapface 48³ 3D LUT 开关**：`true` 使用官方 MIT `48³ R9G9B9E5` 感知 LUT；`false` 切回 15.8 档电影 AgX 曲线实时对比。 |
| `enableP2GbufferMaterials` | `true` | checkbox | CPU 旁路 + `ol_p6/7` | **V20.2 P2 原生 G-Buffer 材质管线总开关**：控制全部 15 个 `defattr` 材质 Override 毫秒级热开关，关闭时 100% 绑定原版 PS。 |
| `p2TruckCoatQuality` | `1.15` | `0.00..2.00` | `ol_p6.z` | **卡车/NPC 清漆与边角曲率 AA 强度**：驱动 5 个 `eut2.truckpaint*` 边角曲率高光 AA 与 3 个 NPC `dif.spec.add.env*` 曲面清漆菲涅尔。 |
| `p2RoadMicroNormal` | `1.00` | `0.00..2.00` | `ol_p6.w` | **柏油道路 Sobel 微法线与按层润湿强度**：控制 `a459050a`/`97590f0c`/`ce21bcc7` 干沥青骨料微起伏与雨天按层吸水光泽。 |
| `p2FoliageVolume` | `1.00` | `0.00..2.00` | `ol_p7.x` | **真树叶球形树冠体积与透射强度**：驱动全部 4 个 `eut2.leaves*` 的球形宏法线柔化、核暗 `o2.w`、背光透射与 Toksvig AA。 |

---

### 4.3 `[Stage3_SSGI_SSR]` — V19.3 次时代路径追踪、UE5 大气、XeGTAO 与驾驶室参数

| 参数名 | 默认值 | UI 范围 | 寄存器/位置 | 物理含义与作用机制 / 注意事项 |
| :--- | :---: | :---: | :---: | :--- |
| `enableStage3GI` | `true` | checkbox | `ol_p4.z` / CPU | **Stage-3 总开关**：控制 `PASS 0..8` 及 V19 Compute Shaders 是否在 `def.tonemap` 前运行。 |
| `s3UseUE5Atmo` | `true` | checkbox | `s3_worldFlags.y` | **UE5 4-LUT 物理大气开关**：启用 `ue5_atmosphere.hlsl` 计算 `192×108` SkyView + `32³` AerialVolume；关则回落 V17 手写双模式山雾。 |
| `s3UseVBGI` | `true` | checkbox | `s3_worldFlags.z` | **XeGTAO + VBGI Compute Shader 开关**：启用 `xegtao_vbgi.hlsl`（Hilbert 噪声 + 3D 弯曲法线 + 32-bit 位掩码 GI）；关则回落 V18 Pixel Shader SSPT。 |
| `s3SSGIIntensity` | `1.90` | `0.00..3.00` | `s3_giParams.x` | **多反弹全局光照强度**：控制 VBGI/SSPT 间接漫反射溢色亮度；车内自动缩放为 `0.24x` 防把深色内饰染花，夜间高光弹射另有 `s3NightBounce`。 |
| `s3MultiBounce` | `0.85` | `0.00..1.35` | `s3_svgfParams.y` | **无限多弹射反馈增益**：将上一帧已降噪收敛的 `m_ssgiDenoised` 喂回本帧命中采样（`t5`），`0`=单次反弹，`1.35`=强二次颜色弹射。 |
| `s3SVGFTemporal` | `0.86` | `0.00..0.94` | `s3_svgfParams.x` | **SVGF 时空降噪收敛稳定度**：历史帧最大融合权重（限制上限 `0.94`；高速行驶若不匹配运动矢量会在离散跳变时触发 AABB 裁剪防止鬼影）。 |
| `s3SSGIOcclusion` | `1.12` | `0.00..1.60` | `s3_giParams.y` | **大尺度天光遮蔽深度**：结合有限厚度位掩码 AO 与弯曲法线 AO，强烈压实车底与轮胎接缝接触阴影。 |
| `s3SSGIRadius` | `22.0` | `4.0..36.0` (m) | `s3_giParams.z` | **视空间追踪最大距离（米）**：控制 VBGI / Hi-Z 光线最大步进范围。 |
| `s3ContactShadows` | `1.08` | `0.00..1.50` | `s3_v8Params.x` | **16 步太阳软半影接触阴影**：`PASS 2` 在 `125m` 内沿 `sunDir` 追踪精细地形/轮胎/护栏接触影（无太阳时 CPU 自动跳过省帧率）。 |
| `s3SSRIntensity` | `2.05` | `0.00..2.50` | `s3_giParams.w` | **SVGF 实时 GGX 车漆/水面反射**：同时驱动 `PASS 6` GPU 开销门控（`<=0.005` 跳过整个 SSR 通道），雨天湿路面配合 `2.55×` 纵向拉伸反射路牌/来车。 |
| `s3SSRRoadGloss` | `0.14` | `0.00..1.50` | `s3_atmoParams.x` | **干燥柏油路面微光泽**：仅作用于干燥晴天极掠射角路面（`roadFresnel`），保持干沥青粗糙颗粒感，切勿设太高（>0.5 会像湿路）。 |
| `s3CabinLight` | `1.15` | `0.00..2.00` | `s3_cabinParams.x` | **驾驶室内饰自然天光补光与皮革质感**：控制 V19.3 **三窗柔光箱 + XeGTAO 弯曲法线 `4.23x` 立体缝隙塑形 + 炭灰真皮 `roughness=0.40` GGX 包络光 + 镀铬车标高光**。 |
| `s3NightBounce` | `1.55` | `0.00..2.50` | `s3_cabinParams.w` | **夜间车灯/霓虹灯实时弹射**：随 `1 - daylightMask` 与 `twilightFactor` 自动生效，强化夜晚车灯/尾灯对路面的彩色 GI 溢色。 |
| `s3OpticalGlare` | `0.36` | `0.00..1.50` | `s3_v8Params.y` | **光学镜头晕光 (Halation)**：从 `1/8` 降采样 HDR 提取高光泛晕，严格限制在极亮太阳/LED/车灯上。 |
| `s3GodRays` | `0.82` | `0.00..2.00` | `s3_cabinParams.y` | **实时体积光 / 丁达尔光柱**：驱动 `PASS 7` (`1/4` 分辨率)，当 CPU 判定太阳在视野前方（`m_liveSunForward > -0.35`）且有太阳时自动渲染，背光/雨天自动跳过省性能。 |
| `s3Auto24h` | `true` | checkbox | `s3_cabinParams.z` | **24 小时太阳高度自适应光影**：根据 `dot(sunDir, worldUp)` 自动计算黄昏落日金光 `goldenFactor`、凌晨蓝调与正午通透白光。 |
| `s3VolumetricClouds` | `0.48` | `0.00..1.60` | `s3_cloudParams.x` | **原版天空云层立体雕刻**：基于原版天空盒亮度梯度向太阳方向求高光/暗底立体浮雕感，**绝不遮挡 Weather 3.x 天空贴图**。 |
| `s3CloudShadows` | `0.85` | `0.00..1.60` | `s3_cloudParams.y` | **地形流动云影强度**：仅在车外阳光直射像素评估（`V16.2` 门控省 60% 算力），输出约 `0.64x~1.10x` 破云阴晴光斑；V19.3 锁定视角旋转零漂移。 |
| `s3CloudCoverage` | `0.48` | `0.15..0.85` | `s3_cloudParams.z` | **地面云影覆盖率**：`0.15` 稀疏碎云，`0.50` 半晴破云光斑，`0.85` 大面积云影。 |
| `s3SkyVividness` | `0.62` | `0.00..1.80` | `s3_atmoParams.y` | **瑞利深蓝天空与云层立体感**：调节仅对蓝天像素生效的瑞利天顶深蓝增强与地平线通透提亮，保护白/灰云不被染蓝。 |
| `s3FogClear` | `0.42` | `0.20..1.20` | `ol_p4.x` / `ue5.z` | **远景雾浓度系数**：同时喂给 `99d7c8e7` 与 UE5 物理大气；**值越小远山越通透**。 |
| `s3SunScatter` | `0.78` | `0.00..1.50` | `ol_p4.y` / `ue5.w` | **阳光大气米氏暖散射光晕**：控制太阳周围向前散射晕光与黄昏暖霾密度。 |

#### 枚举表 1：`s3AtmoMood`（实时大气氛围主题）
- **`0` — 真实实拍全天候（默认推荐）**：中性透明大气 + 自动 24h 日照色调
- **`1` — 电影级黄金时刻**：强制抬高 `goldenFactor`，强化暖金落日云与丁达尔金光
- **`2` — 北欧冷峻阴雨大片**：强化冷钢蓝中性低饱和空气感
- **`3` — 血月赤红异象（Blood Moon）**：天顶深绯红、地平线赤红、高光红月光晕与全场景血色映射
- **`4` — 赛博霓虹雨夜**：暗部染冷靛蓝紫，突出车灯与霓虹反射对比

#### 枚举表 2：`s3DebugView`（V19 AAA 渲染管线透视检查，`0..9`）
- **`0`**：最终融合渲染画面
- **`1`**：仅查看 32 位 Visibility Bitmask 多反弹漫反射 GI (`m_ssgiDenoised.rgb`)
- **`2`**：仅查看 SVGF 时域 GGX 反射与湿路倒影 (`m_ssrDenoised.rgb * conf`)
- **`3`**：仅查看有限厚度天光可见度 / XeGTAO AO (`skyVis`)
- **`4`**：仅查看 16 步太阳柔化接触阴影 (`sunContactVis`)
- **`5`**：仅查看实时丁达尔体积光柱 (`godRayHDR`)
- **`6`**：SVGF 时域历史帧长热力图（**红** = 第1帧运动重置，**绿** = 中期收敛，**蓝** = 18+帧稳定收敛）
- **`7`**：地形流动云影遮罩视图（验证鼠标 360° 旋转零漂移用）
- **`8`**：**[V19]** Intel XeGTAO 3D 弯曲法线（Bent Normals）视空间法线编码（检验驾驶室方向盘/按键塑形）
- **`9`**：**[V19]** UE5 Hillaire `32³` 3D 物理大气空气透视体积表

---

### 4.4 预设模式 (`PresetMode`) 与旧版 Stage-1 / 实验 Stage-4 参数全表
- **`PresetMode`**：`0=RealisticDay` (`ResetStage2Defaults()` 全部写入上述 V19.3 写实默认值)、`1=GoldenHour`、`2=OvercastNordic`、`3=CrispNight`、`4=Custom`。
- **Stage-1 旧版后期参数**：在 `Present` 阶段后备缓冲上运行；当 Stage-2/3 激活时，建议仅按需开启 `enableCAS`，其余开关在实机运行时关闭以避免叠在 UI 上并降帧。以下列出 `src/config.h` 全部残留/旧版字段，供 DeepSeek 维护向后兼容性：

| 所属节 | 参数名 | `config.h` 默认值 | 含义说明（Stage-1 后备缓冲后期 / Stage-4 废弃实验） |
| :--- | :--- | :---: | :--- |
| `[PBR_IBL]` | `enableIBL` / `iblDiffuseStrength` / `iblSpecularStrength` | `true` / `0.20` / `0.24` | 旧版后置屏幕 IBL 开关及漫/镜面反射补光强度 |
| `[PBR_IBL]` | `skySunElevation` / `skySunAzimuth` / `skyTurbidity` | `28.0°` / `135.0°` / `2.8` | 旧版程序化天空太阳高度角、方位角与浑浊度 |
| `[PBR_IBL]` | `sunLightBoost` / `shadowLift` / `wetnessBoost` | `0.10` / `0.015` / `0.0` | 旧版屏幕直射提亮、暗部抬升与额外湿地反光 |
| `[PBR_IBL]` | `aerialFogStrength` / `aerialFogStart` / `aerialFogDensity` | `0.0` / `180.0` / `0.0012` | 旧版后置距离雾强度、起雾距离与指数密度 |
| `[PBR_IBL]` | `customSkyHdrPath` | `""` | 可选：加载 `open_lighting/sky/*.hdr` 等距柱状天球路径 |
| `[GTAO]` | `enableGTAO` / `aoSamples` / `aoTemporalBlend` | `true` / `6` / `0.0` | 旧版后置屏幕 GTAO 开关、采样步数与时域混帧（`0`=纯空间零鬼影） |
| `[GTAO]` | `aoExteriorRadius` / `aoExteriorIntensity` | `1.45` / `1.05` | 旧版车外 AO 半径与强度 |
| `[GTAO]` | `aoCabinDistance` / `aoCabinRadius` / `aoCabinIntensity` | `3.2` / `0.28` / `1.05` | 旧版驾驶室近景判定距离（米）、半径与强度 |
| `[HDR_Tonemap]` | `enableHDRTonemap` / `tonemapMode` | `true` / `2 (PBRNeutral)` | 旧版后置 HDR 调色开关与曲线模式（`0=ACES,1=AgX,2=PBRNeutral,3=Reinhard`） |
| `[HDR_Tonemap]` | `enableAutoExposure` / `exposureBias` | `false` / `0.0` | 旧版自动曝光开关与曝光补偿 EV |
| `[HDR_Tonemap]` | `autoExposureMin` / `autoExposureMax` / `autoExposureSpeed` | `0.85` / `1.20` / `1.5` | 旧版自动曝光上下限与适应速度 |
| `[HDR_Tonemap]` | `enableBloom` / `bloomThreshold` / `bloomKnee` / `bloomIntensity` / `bloomRadius` | `true` / `1.25` / `0.20` / `0.18` / `1.10` | 旧版后置 Bloom 开关、阈值、软膝、强度与扩散半径 |
| `[HDR_Tonemap]` | `contrast` / `saturation` / `temperature` / `tint` | `1.03` / `1.04` / `0.01` / `0.0` | 旧版后置对比度、饱和度、色温与色调 |
| `[AA_CAS]` | `enableTAA` / `taaFeedback` / `taaVarianceClamp` | `true` / `0.82` / `1.15` | 旧版后置时域 AA 开关、历史混合权重与方差防拖影限幅 |
| `[AA_CAS]` | `enableFXAA` / `fxaaQuality` | `true` / `0.75` | 旧版 FXAA 3.11 开关与质量系数 |
| `[AA_CAS]` | `enableCAS` / `casSharpness` | `false` / `0.45` | AMD FidelityFX CAS 后置清晰锐化开关与锐度 |
| `[Stage4_Hardware_DXR]` | `enableHardwareDXR` / `dxrShadowSoftness` / `dxrReflMaxDist` | `false` / `1.05` / `180.0` | **已冻结禁用**：曾实验 DX11->DX12 跨桥构建 BLAS/TLAS 做硬件光追，但 ETS2 每帧动态提交大量网格导致跨桥卡死（10 FPS），永久保持 `false` |

---

## 5. 实战血泪坑点与开发红线（10 条必读）

1. **【死线】禁止对 `D3D11_BIND_CONSTANT_BUFFER` 调用带 `pSrcBox` 的 `CopySubresourceRegion`**
   - ETS2 1.62 使用 2 MB（`2,097,152` 字节）动态环形 CB0，必须分配等大 `2,097,152 B` 默认池镜像并用完整 `CopyResource`（实测 4070 仅 ~8 μs）+ `PSSetConstantBuffers1` 原偏移绑定。自动化测试 `test_v14_sspt_svgf.cpp` 测试 `[6]` 专门构造了前 `4096 B` 全为 `0`、`FirstConst=256` 的 2 MB 环形 CB0 进行回归守卫。
2. **【死线】D3D11.1 `CSSetConstantBuffers1` / `PSSetConstantBuffers1` 的 `NumConstants` 必须为 16 的倍数**
   - 曾因只传 `NumConstants = 4` 被 D3D11 运行时静默拒绝绑定，导致 `CS_XeGTAO_VBGI_Main` 全输出 `0.0`。C++ 侧所有传入 `*SetConstantBuffers1` 的自建 CB 结构体都必须用 `pad` 补齐至 **256 字节（16 个 float4）** 并传入 `nArr[0] = 16`。
3. **【死线】`Texture2D<uint4> g_packedMeta` 必须绑定在 `uint4` 槽位且保留 `UINT4` 格式**
   - `m_dummyUintTex` 为 `DXGI_FORMAT_R32G32B32A32_UINT`。不可直接做 `Sample()` 滤波，必须 `Load(int3(px, 0))`。
4. **【光影防黑死】Therrien 2023 位掩码 GI 的近距离共面防自遮蔽**
   - 在平直道路和紫红/紫色车漆上，当采样距离 `dLen < thickness` 时 `diff - V * thickness` 会反向穿过接收点背侧，将 32 位全部置 1 造成全黑 Crush！必须保留 `if (NdotL <= 0.04) continue;`、`effThick = min(thickness, dLen * 0.85)` 以及 `hBack = max(..., hFront + 0.045)`（`shaders/xegtao_vbgi.hlsl`）。
5. **【驾驶室坐标系】线性 Albedo 极低 & `+Z` 朝向驾驶员**
   - 欧卡深炭灰真皮内饰线性 `albedoLum` 只有 `0.02..0.07`（旧 `0.028..0.095` 阈值曾误杀 97% 皮革光泽，已降至 `smoothstep(0.006, 0.026, albedoLum)`）；
   - 方向盘、气囊、中控正面朝向 **`+Z`**，`sideWinDir` 与 `passWinDir` 的 Z 分量必须为正，才能让半程向量自然掠过真皮轮圈形成 `4.23x` 立体对比（已纳入测试 `[6F]`）。
6. **【后视镜与雨天双通道保护】绝不可被小尺寸电子镜或车内干合成冲掉 G-Buffer / CB0**
   - 第一视角下 `CaptureGBufferAtMainCompose` 与 `CaptureFrustumAtMainFog` 必须拒绝小于主画面（`capArea` / `fullArea`）的电子后视镜 Pass；并在同尺寸 `6c5eb047`（车内干合成）接在 `24f840f1`（车外湿合成）之后时，保留前者的 `m_capturedComposeCB` 与 `m_capEnvCube`（测试 `[6E]`）。
7. **【HLSL 警告即致命】分支后禁止调用 `ddx` / `ddy`**
   - 会触发 `X4121` 梯度歧义警告与边缘像素黑点，统一使用 `Load(int3(min(px + int2(1,0), maxPx), 0))` 离散像素差分。
8. **【HLSL 优化】避免在全屏 Pixel Shader 里硬采样多次模糊贴图**
   - `2560×3200`（8.2M 像素）每增加 3 次多余贴图采样就会多出 2,460 万次 Fetch。所有全局不变信息（如顶部天光均色 `g_sceneLum[6,0]`、曝光均值、SunUV）全部放在 `PASS 0 (8×1)` 一次算出。
9. **【配置文件】`open_lighting.ini` 严格禁止 UTF-8 BOM**
   - BOM 的 `0xEF 0xBB 0xBF` 会导致 `[General]` 解析失败。`SaveToFile` 使用 `fopen("wb")` 纯 ASCII/UTF-8 写入。
10. **【工程纪律】每次大改前备份至 `backups/`，绝不直接覆盖用户游戏目录**
    - 编译产物只放在 `OpenETS2Lighting\build\`，由用户复制或明确指令再覆盖 `E:\SteamLibrary\...\bin\win_x64\`；`git`/备份快照优先。

---

## 6. 编译构建、RTX 4070 自动化验证与游戏内调试指南

### 6.1 一键构建（LLVM-MinGW UCRT，无需 VS）
```powershell
$mingw = 'C:\Users\ccy\AppData\Local\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\llvm-mingw-20261202-ucrt-x86_64\bin'
$env:PATH = "$mingw;$env:PATH"
cd d:\anzhuo\工作\ETS2ATS_Lighting\OpenETS2Lighting
.\build.ps1
```
- 脚本自动执行：`py scripts\gen_embedded_shaders.py`（内嵌全部 `.hlsl` 与 `tony_mc_mapface.dds`）-> `dxc.exe` 编译 DXIL -> `clang/clang++` 链接生成 `build\dxgi.dll`、`build\dinput8.dll`、`build\test_harness.exe`，并将源码着色器与 `overrides_ets2_162\` 同步到 `build\open_lighting\`。

### 6.2 RTX 4070 真卡全链路 GPU 自动化验证（每次改 Shader/C++ 必跑！）
```powershell
clang++ -std=c++17 -O2 -Isrc test\test_v14_sspt_svgf.cpp src\stage3_gi.cpp src\config.cpp src\logger.cpp -ld3d11 -ldxgi -ld3dcompiler -o C:\Users\ccy\AppData\Local\Temp\test_v19.exe
& C:\Users\ccy\AppData\Local\Temp\test_v19.exe
```
测试套件实时在本地 RTX 4070 GPU 上构建 `2560×1600` G-Buffer 并验证：
- **`[1]`** 全部 **58 个** HLSL Entry Point（含 15 个 V20.2 P2 `defattr` 材质、5 个 `def.tonemap` 及 `ue5_atmosphere.hlsl` & `xegtao_vbgi.hlsl` 6 个 `cs_5_0`）编译 0 错误、0 警告；
- **`[3]`~`[5]`** ReSTIR VBGI 红墙溢色（`~10.51x`）、16 帧 SVGF 收敛、移动卡车消失瞬时重置（`histLen=1.00` 零鬼影）、0 NaN / 0 负数；
- **`[6]`~`[6B]`** 真实 **2 MB 动态环形 CB0（`FirstConst=256`，低位全 0）** 视锥锁定 + 高速运动零红蓝频闪（`|d(R-B)| < 0.02`）；
- **`[6C]`** 轻雨湿路面水波、SSR 信号与 NPC 车底 `6.24x` 接触影防渗漏；
- **`[6D]`** Weather 3.x 天空盒亮度保护、高山云影调制、**Yaw +35° / Pitch -14° 3D 鼠标旋转云影零漂移（`drift == 0.00000`）**、`Tony48^3=1 | UE5_4LUT=1 | XeGTAO_VBGI=1`、XeGTAO 弯曲法线长度校验；
- **`[6E]`** 雨天车外 + 车内干合成 + `1024×1024` 电子后视镜抗冲刷保护；
- **`[6F]`** V19.6 三窗驾驶室 `+Z` 炭灰真皮方向盘柔光光泽（`5.39x`）与**无天空低头 `+32°` 放大驾驶室防塌陷守卫（`0.1289 / 0.0170 = 7.57x`）**；
- **`[6G]`** V19.6 多材质物理分类与反退化守卫（干柏油/粗潮路冠/湿草地/黄标线/湿水泥 SSR 全 `0.0000`、中等积水 `0.27` 触发 `2.80`、浅灰市区路面水洼 `0.17` 触发 `1.18` 且绿树水洼 `G/R=1.35x` 鲜活保留、斜角裸金属真 SSR 反射、深紫色 Scania 漆面 `Lum=0.0202 <= 0.10` 绝不变“纸盒子”）；
- **`[6H]`** V19.9 雨天 `24f840f1` 7-Tap 漫散射平面绿牌倒影回归守卫（`RGB=(0.0747, 0.2117, 0.0852)`，`G/R = 2.83x >= 1.80x`、`0 NaN`）；
- **`[6I]`** V19.9 Stage-3 雨天 28 步接触硬化粗面湿路 SSR 守卫（`ssrRGB=(0.169, 3.915, 0.296, conf=1.00)`、`compG/R = 13.96x >= 1.45x`、`0 NaN`）；
- **`[6J]`** V19.8/V19.9 驾驶室无网格平滑度（`MaxAdjDelta = 0.00049 < 0.002`）+ 第 5 个 `def.tonemap` (`337e268a` vs `79a2a2f2`) 像素一致性守卫（`MaxRGBDiff = 0.000000 < 0.002`、`0 NaN`）；
- **`[6K]`** V20.3 夜间反光高速绿牌 & 树叶天空剪影专项守卫（纯夜 `dayFactor=0` 下 `1d656a5d` 绿牌输出 **`(0.038, 0.392, 0.113)`、`G/RB = 3.46x >= 2.2x`** 绝不变黑；Stage-3 天空剪影边 `0.2922 > 内部 0.2617`、`0 NaN`）；
- **`[6L]`** V20.0/V20.1 P0 零依赖真大地世界坐标锁定守卫（`24f840f1` 1024m 跨界无缝差 **`0.000000 < 0.0005`**、行驶水洼平移 **`0.0814 > 0.002`**、Stage-3 `CaptureWorldCameraAtFoliage -> b3` 2.6km 山谷云影平移 **`0.3618 > 0.01`**、`0 NaN`）；
- **`[6M]`** V20.0 P1 360m 远距离屏幕空间接触阴影守卫（`180m` 远桥/树冠阴影可见度 **`0.30 < 0.55`**、最终 HDR 压暗 **`0.65x < 0.82x`**、15m 近景电线杆厚度防误影守卫 **`1.00 > 0.88`**、`0 NaN`）；
- **`[6N]`** V20.1 零频闪几何高光 AA & Pre-AA Alpha 比特保留守卫（最恶劣半程向量对齐下 1px 裸金属铁丝 **`1.555` vs 平滑宽铬面 `3.240`，抑制比 `0.48x < 0.72x`**；Pre-AA 原始 HDR Alpha `0.375` 全屏误差 **`0.00000 < 0.005`**、`0 NaN`）；
- **`[6O]`** V20.2 P2 卡车曲率高光 AA & NPC 清漆菲涅尔专项守卫（`6ff10d0c` 6px 驾驶室倒角 `TruckEdgeEnv=0.32x < 0.78x`、`ShinAA=0.41x < 0.55x`；NPC `a5577dee (nofresnel)` 掠射比 **`4.58x >= 2.5x`**、`c92c7c22 (add.env)` **`5.01x >= 2.5x`** 且 `kD=0.211 < 0.218`、`0 NaN`）；
- **`[6P]`** V20.3 P2 道路 Sobel 微法线 / 双层地形按层润湿 / 真树叶专项守卫（干路 `DrySobelTilt=0.030 > 0.015`、雨天吸水 `WetDark=0.38x < 0.55x`、真实湿柏油 `WetShin=58 (45..72)` 防路灯闪针与车漆误判、`Mask0Diff=0.00000`；双层地形 `ce21bcc7` `Asph=58` vs `Grass=12`；真树叶 `a9d39be8` `MacroNY 0.51->0.81`、`AO 0.64->0.58`、`Trans 69->91`、`0 NaN`）；
- **`[6Q]`** V20.3 雨夜高速路灯倒影防闪与远距柔和衰减守卫（110m 远路 `FarRoadSSR < 0.005` 零远处地平线路灯频闪；24m 中距强制重置历史模拟高速行驶 `MotionDelta < 0.015`、`0 NaN`）；
- **`[7]`** 全部 10 个 `s3DebugView (0..9)` `0 NaN` + 40 帧 `2560×1600` GPU 时间戳压测（实测 **`4.52 ms/帧`，~221 FPS GPU 预算**）。

### 6.3 游戏内实机调试工作流
1. 复制 `build\dxgi.dll` 与 `build\dinput8.dll` 至游戏 `bin\win_x64\`（Shader 与 Tony LUT 均已硬编码内嵌在 DLL 中；若需热改不重编 DLL，将修改后的 `.hlsl` 放入 `bin\win_x64\open_lighting\shaders\` 或 `overrides\` 按 **`F9`** 即可毫秒重载）。
2. **`Home` / `Insert`**：呼出中文面板（自动解锁游戏视角与鼠标）；**`F10`**：原版/插件一键对比。
3. **`ETS2 引擎探测` 标签页 -> 抓取下一帧 -> 导出 Pass**：输出完整帧流水线 `dump\frame_passes.txt` 与全部反汇编 `dump\ps_*.asm` / `vs_*.asm`。
4. **日志健康检查**：查看 `open_lighting.log`，确认出现：
   - `Stage3GI V19: Official MIT Tony McMapface 48x48x48 ...`
   - `Stage3GI V19: Pure DX11 Engine compiled OK (18 PS + 1 VS | UE5 4-LUT CS=1 | XeGTAO+VBGI CS=1 | Tony 48^3 LUT=1)`
   - `Stage3GI V18 Telemetry: frustumOK=1 avgLum=... hasSun=... rain=... cabin=...%`
   - 若遇到新的湿风挡 `tonemap` 变体，日志会打印 `Stage3GI V19.3: Auto-discovered & locked extra def.tonemap PS=...`！

---

## 7. 下一代（V20 / V21）直接可开工技术路线图

以下两条演进路线**完全基于本次实机抓帧已经验证的可行入口**，DeepSeek 可直接照此施工：

### 里程碑 V20：真实世界状态遥测 + 逐像素 3D 运动矢量 + `160×90×64` 3D Froxel 体积雾与真实车灯体积光锥
1. **利用已发现的 ETS2 1.62 原生 TAA 运动矢量通道（零矩阵逆向成本）**：
   - 在本次 5,033 Pass 抓帧 `Draw 4961` 已实锤发现：
     `4961 | 3 | 1 | 2560x3200 | fmt= 36 (DXGI_FORMAT_R16G16_FLOAT) | VS=9e181dbf | PS=1f2a4a6c-bc2b2434-55030a94-9cdf5c39`
     紧接着 `Draw 4962` (`PS=6b3e199e`) 即为 ETS2 自带 TAA Resolve！
   - 反汇编文件 `dump/ps_1f2a4a6c-*.asm` 与 `dump/ps_6b3e199e-*.asm` 显示游戏极可能已在管线中计算或膨胀逐像素速度场/历史深度。即使引擎未直接输出完整速度，也可直接配合 `PASS 0` + 相机前后帧矩阵差分实现全像素（含平移运动）重投影！
   - **收益**：彻底消灭 100 km/h 高速行车时的 SVGF 重影与历史重置（测试 `[6B]` 收敛质量再次飞跃）。
2. **SCS 官方 Telemetry Companion 插件（`open_lighting_telemetry.dll`）**：
   - 接入免费开源的 SCS SDK，通过 Named Shared Memory 零 GPU 开销向 `dxgi.dll` 实时传入：卡车 64 位精确世界坐标 `(X, Y, Z)`、车速、实时雨刮器角度、近光灯 / 远光灯 / 示廓灯 / 危险报警灯开关、精确 24 小时游戏时间。
   - **解锁三大功能**：① 驶过 100 公里地面水洼与漂移云影 100% 钉死在地球大地坐标系；② 雨刮器扫过挡风玻璃时实时刮除玻璃水膜与折射；③ 根据近光/远光灯真实状态开关物理体积光锥！
3. **Compute Shader `160×90×64` 视锥 Froxel 3D 体积光与真实远近光灯锥体**：
   - 参考 `Unity-Technologies/VolumetricLighting`（MIT）用 DX11 `cs_5_0` 建立 `160×90×64` 视锥体素 `RWTexture3D`，向体素注入阳光太阳体积散射 + 卡车真实前大灯双光束近光/远光非对称切线光锥，雨夜与清晨浓雾中将产生真正可穿透树枝与护栏的电影级立体光柱。

### 里程碑 V21：NVIDIA NRD（DX11 原生 REBLUR/RELAX）+ AMD FidelityFX-SSSR / FSR 2 DX11 评估
1. 接入官方支持 DX11 的 **[NVIDIA-RTX/NRD](https://github.com/NVIDIA-RTX/NRD)**（MIT/Apache-2.0），以 V20 的精确 3D 运动矢量 + 法线/线性深度喂入 **REBLUR / RELAX**，以工业级 Hit-Distance 降噪取代手写 `PASS 4~6` 滤波，消除高速湿路面 SSR 与粗糙漫反射残余抖动。
2. 评估结合 **FidelityFX-SSSR** 分层 Hi-Z 反射追踪与 **FSR 2/3 DX11** 时域抗锯齿，解决欧卡高架电线与远景护栏锯齿闪烁。
