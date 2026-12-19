# 开发文档

面向想修改本项目或移植到新游戏版本的人。只讲**架构、寄存器合约与红线**；安装与调参见 [README](../README.md)。

---

## 1. 概览

- **形态**：`dxgi.dll`（DXGI 代理 + D3D11 钩子）+ `dinput8.dll`（伴生加载器），纯 DirectX 11
- **标定环境**：ETS2 1.62 / `2560×1600` / 200% 缩放 → G-Buffer 内部 `2560×3200`，半分辨率 GI 为 `640×800`
- **依赖**：LLVM-MinGW（`clang++`）、Python 3；DXC 可选（DXIL 已随仓库提交）
- **全部 43 个引擎着色器与 Tony LUT 硬编码内嵌** 进 `dxgi.dll`，磁盘上的 `.hlsl` 仅在"比 DLL 更新"时才覆盖内嵌版（热重载）

---

## 2. 一帧渲染拓扑

开启游戏原生抗锯齿时，主场景相关顺序如下（`r_aa "6"` = SMAA + TAA）：

```text
[1] 阴影贴图 / 环境立方体预处理
[2] 后视镜与电子镜（CMS）独立通道      ← 分辨率常 <= 1024px，必须按像素面积拒绝其覆盖主场景
[3] 主 3D 几何 G-Buffer 填充（MRT×4 + DSV）
[4] 直接光照累积
[5] 延迟合成  6c5eb047（晴/干驾驶室）  24f840f1（雨/平面反射）
[6] 半透明植被、车漆、玻璃、贴花
[7] 全屏距离大气雾  99d7c8e7
[8] 水体 defattrcu / 贴花 decalpost
[9] a7d091c8  Pre-AA Reinhard 压缩     ← Stage-3 注入点
[10] SMAA 边缘/权重/混合
[11] 1f2a4a6c 运动矢量 Prepass → 6b3e199e TAA Resolve → 62e1d817 锐化回 HDR
[12] def.tonemap 色调映射              ← 关闭原生 AA 时的回退注入点
[13] 降采样 + HUD + Present
```

**为什么注入点在 [9] 而不是 [12]**：`a7d091c8` 的输入是原始线性 HDR，此时 G-Buffer 与 HDR 处于同一套亚像素抖动坐标系；
若等到 [12]，HDR 已被 TAA 平滑而 G-Buffer 仍带当前帧抖动，1px 细几何会每帧跳变且下游再无 AA 可收敛。

---

## 3. G-Buffer 布局与位打包

| 槽位 | 内容 |
| :--- | :--- |
| `t10` | 直接光漫反射累积 `rgb` + 遮蔽因子 `a` |
| `t11` | 直接光高光累积 |
| `t12` | `xyz` 视空间单位法线；`w` 视空间线性深度（负值；`0` 或 `dot(N,N) < 0.08` 视为天空） |
| `t13` | `rgb` 高光反射率；`w` Phong 指数 `shininess` |
| `t14` | `rgb` 线性反照率；`w` 烘焙 AO |
| `t15` | **必须声明为 `Texture2D<uint4>`**，用 `Load` 读取 |

`t15` 解包：

```hlsl
uint hiBits = (packed.y & 0x1Fu) << 16;
uint rgbe   = packed.x | hiBits;
int  expVal = int((rgbe >> 16) & 0xFFu) - 15;
float expMul = exp2((float)expVal);
float3 emissive = float3((rgbe & 0x1Fu) * 0.032258064,
                         ((rgbe >> 5) & 0x3Fu) * 0.015873016,
                         ((rgbe >> 11) & 0x1Fu) * 0.032258064) * expMul;

uint  wetRaw  = (packed.z >> 2) & 0x3FFFu;      // 14-bit 反射/湿度
float wetness = float(wetRaw) * 0.000244140625;
uint  flags   = ((packed.z & 0x03u) << 3) + ((packed.w >> 13) & 0x07u);
```

`roughness` 由 Phong 指数换算：`clamp(sqrt(2 / (max(shininess,1) + 2)), 0.04, 0.94)`。

### 视空间约定

- 右手系，相机朝 **`-Z`**，**`+Z` 指向驾驶员**，`+X` 右、`+Y` 上
- 方向盘、气囊、中控正面法线朝 `+Z`；写侧窗柔光向量时 Z 分量必须为正，否则驾驶室完全吃不到光
- 世界向上向量不要硬编码 `(0,1,0)`，用 `99d7c8e7` 的 `cb0[8].xyz`

### 位置重建

```hlsl
float2 gbufScale = ets_cb0[1].xy / max(ets_cb0[1].zw, 1e-5);
float2 etsUV     = (texUV * s3_fullSize.xy) / max(gbufScale, 1e-5);
float2 rayXY     = etsUV * (ets_cb0[0].zw * ets_cb0[3].zw) + ets_cb0[3].xy;
float3 viewPos   = float3(rayXY, 1.0) * viewZ;
```

---

## 4. 常量缓冲合约

### 4.1 `OLStage2 : register(b13)`（C++ 每帧写入，供所有原生覆盖着色器读取）

| 槽 | 内容 |
| :--- | :--- |
| `p0` | `s2SunKeyBoost, s2AmbientFill, s2SkyIBLStrength, s2AlbedoDepth` |
| `p1` | `s2ContactAO, s2SpecIBL, s2Clearcoat, s2WetRoadDarken` |
| `p2` | `s2Exposure, s2BloomScale, s2HighlightShoulder, s2Contrast` |
| `p3` | `s2Saturation, s2Temperature, s2Tint, s2FoliageNatural` |
| `p4` | `s3FogClear, s3SunScatter, Stage3 是否就绪, splitPos` |
| `p5` | `useTony, useUE5Atmo, useVBGI, 0.0`（`p5.w` 永久为 0，历史兼容槽位） |
| `p6` | `hasWorldCamPos, liveRainLevel, p2TruckCoatQuality, p2RoadMicroNormal` |
| `p7` | `p2FoliageVolume, elapsedSec, hasRoadWorldMatrix, p2WaterGlassQuality` |

新增参数请从 `p8` 往后加，不要复用 `p5.w`。

### 4.2 `Stage3CB : register(b0)`（Stage-3 主常量，256 字节 / 16×float4 对齐）

| 槽 | 内容 |
| :--- | :--- |
| `c0`/`c1`/`c2` | `fullSize` / `halfSize` / `passSize`（`xy` 尺寸，`zw` 倒数） |
| `c3` | `s3SSGIIntensity, s3SSGIOcclusion, s3SSGIRadius, s3SSRIntensity` |
| `c4` | `s3SSRRoadGloss, s3SkyVividness, s3DebugView, cbIsFogLayout` |
| `c5` | `splitPos, frameIndex, s2Clearcoat, s2SkyIBLStrength` |
| `c6` | `s3CabinLight, s3GodRays, s3Auto24h, s3NightBounce` |
| `c7` | `s3ContactShadows, s3OpticalGlare, s3AtmoMood, pipelineMode` |
| `c8` | `s3SVGFTemporal, s3MultiBounce, atrousStep, hasValidHistory` |
| `c9` | `s3VolumetricClouds, s3CloudShadows, s3CloudCoverage, elapsedSec` |
| `c10` | `hasWorldCB, useUE5Atmo, useVBGI, reserved` |

### 4.3 引擎侧常量缓冲

- 引擎把每帧常量打包进 **2 MB 动态环形缓冲**，通过 `PSSetConstantBuffers1` 带 `FirstConstant` 传入
- 我们另存一份同尺寸镜像缓冲，用**完整 `CopyResource`** 复制后按原偏移绑定
- 合成着色器的 `cb0[4..6]` = `ViewToWorld` 三行；`99d7c8e7` 的 `cb0[7].xyz` = 太阳方向、`cb0[8].xyz` = 世界向上
- 世界坐标来源：反光路牌着色器每帧带入的相机世界位置，通过独立 CB 绑到 `b11` / `b12`

---

## 5. 着色器覆盖清单

`overrides_ets2_162/<hash>.hlsl`，文件名即运行期 DXBC 头校验和
（读取 `.fso` 中 `DXBC` 标记后第 4~19 字节按小端 4×uint32 格式化）。

| 分类 | 数量 | 说明 |
| :--- | :---: | :--- |
| 延迟合成 / 大气雾 / 反光牌 | 5 | 光比、湿路吸水、7-Tap 倒影、距离雾、夜间反光绿牌 |
| 色调映射 | 5 | Tony LUT、云层压肩、中键缩放、湿风挡雨滴、F2 镜切换 |
| 玩家卡车车漆 | 5 | 曲率高光 AA、清漆层次、保留 Flip-Flake 与喷绘 |
| NPC 车辆 | 3 | 曲面清漆菲涅尔 |
| 道路 / 双层地形 | 7 | Sobel 微法线、逐层润湿、G-Buffer 涟漪 |
| 真实树叶 | 4 | 球形冠法线、核暗、背光透射、Toksvig AA |
| 路面贴花 | 3 | 雨天与湿沥青亮度融合 |
| 水体 | 2 | Schlick 菲涅尔 + 深水吸收 |
| 玻璃 | 1 | 双 MRT 透射率保留 |
| 建筑 / 混凝土 / 灯罩 | 1 | 微凹凸 + 缝隙 AO |
| 烘焙金属 / 遮蔽部件 | 7 | 曲率高光 AA、Alpha 车漆 |

### 材质语义只在 `defattr` 里可信

| Pass | `cb0[0..3]` | 材质参数位置 | `cb0[2].x` 含义 |
| :--- | :--- | :--- | :--- |
| `defattr` / `decalattr` | 材质 | `cb0[0..3]` | **反射 / 雨量掩码** |
| `decal` / `decalpost` / `fwdopaque` | 光照 / 环境色 | `cb0[4..6]` | **环境光颜色，不可当掩码** |

`o3` 也不是通用元数据：水体的 `o3` 是常量，贴花根本没有 `o3`。

---

## 6. Stage-3 渲染管线

| PASS | 内容 |
| :--- | :--- |
| 0 | `8×1` 场景元数据（车外几何均值曝光、`sunDir`、`worldUp`、`rainLevel`、驾驶室占比） |
| 1A~1D | HDR 三级金字塔 + 半分辨率法线/反照率 + 两级 Hi-Z |
| 2 | 16 步多尺度软半影阴影（含 360m 远距双尺度） |
| 2.5 | Compute：UE5 Hillaire `192×108` SkyView + `32³` AerialVolume |
| 3 | Compute：XeGTAO 弯曲法线 + 32 位位掩码 GI |
| 4~5 | ReSTIR 空间复用 + SVGF 时域积累 + 2 级 A-Trous |
| 6 | Hi-Z GGX 反射 + SVGF + 各向异性双边滤波 |
| 7 | 1/4 分辨率体积光柱 |
| 8 | 全分辨率线性 HDR 合成（云影 / 水波 / 驾驶室 / 防过曝） |

调试视图 `s3DebugView 0..9` 依次为：最终画面、GI、SSR、AO、阴影、光柱、SVGF 收敛热力图、云影遮罩、弯曲法线、3D 大气。

---

## 7. 开发红线

1. **不要对常量缓冲使用带 `pSrcBox` 的 `CopySubresourceRegion`** —— 驱动会静默丢弃，导致视锥全 0、Stage-3 整体被跳过。
2. **`*SetConstantBuffers1` 的 `NumConstants` 必须是 16 的倍数**，自建 CB 补齐到 256 字节。
3. **`g_packedMeta` 必须 `Texture2D<uint4>` + `Load`**，不可按 `float4` 采样。
4. **分支之后禁止 `ddx` / `ddy`** —— 需要导数就提到 `main` 顶部无条件计算，或用离散邻域 `Load`。
5. **道路写 `o1.w` 的 `shininess` 不要超过 ~70** —— 过高会让原生直射灯变 1px 闪针，并让下游材质分类把湿路误判为车漆清漆。
6. **不要动 `OLStage2.p5.w`**，新参数从 `p8` 往后加。
7. **`open_lighting.ini` 严禁 UTF-8 BOM**，否则整份配置被忽略。
8. **后视镜 / 电子镜的小尺寸通道必须按像素面积拒绝**，否则会覆盖主场景 G-Buffer 与常量缓冲。
9. **GI 位掩码采样要防近距共面自遮蔽**：保留 `NdotL <= 0.04` 早退、`effThick = min(thickness, dLen * 0.85)`、`hBack = max(hFront + 0.045, hBack)`。
10. **改动前先备份、只交付 `build/` 产物**，不要直接写游戏安装目录。

---

## 8. 构建与验证

```powershell
.\build.ps1
```

自动执行：`scripts/gen_embedded_shaders.py`（生成内嵌头）→ `dxc.exe`（DXIL，缺失则复用仓库内已提交版本）→ `clang++` 链接。

改完 `shaders/`、`overrides_ets2_162/` 或 `src/` 后必须跑实机验证：

```powershell
clang++ -std=c++17 -O2 -Isrc test\test_v14_sspt_svgf.cpp `
        src\stage3_gi.cpp src\config.cpp src\logger.cpp `
        -ld3d11 -ldxgi -ld3dcompiler -o build\test_v14_sspt_svgf.exe
.\build\test_v14_sspt_svgf.exe
```

覆盖 `73` 个 HLSL Entry 与 `[1]`~`[6S]` 守卫（GI 溢色、SVGF 收敛、湿路 SSR、天空保护、驾驶室、
材质分类、平面倒影、夜间绿牌、大地坐标、远距阴影、抗闪、P2/P2.5 材质、隧道、后视镜、10 个调试视图）。
全部 PASS 出现 `=== ALL ... CHECKS PASSED! ===` 才可交付。

---

## 9. 目录

```text
src/                  C++17 引擎；默认参数在 config.h
shaders/              Stage-3 核心 HLSL（stage3_gi_ssr / ue5_atmosphere / xegtao_vbgi）
overrides_ets2_162/   43 个引擎着色器覆盖，文件名即 DXBC 哈希
test/                 实机自动化验证
scripts/              内嵌头生成
third_party/          Dear ImGui · MinHook · Tony McMapface
```

自定义天空 HDR 放 `open_lighting\sky\`；热改着色器放 `open_lighting\shaders\` 或 `open_lighting\overrides\`，
仅当文件修改时间晚于 `dxgi.dll` 时生效，按 `F9` 热重载。
