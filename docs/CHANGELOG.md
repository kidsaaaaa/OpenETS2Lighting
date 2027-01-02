# OpenETS2Lighting 更新日志（Changelog）

> 记录项目从 V1 立项至今（V27.6）的完整演进、关键架构切换、实机踩坑修复、历史备份目录映射与 RTX 4070 性能基准。

---

## V27.6 — ARRI REVEAL 电影级感知 DRT + GT7 ICtCp (MIT) + 实拍叶绿素植被生机可调 + 零黑树与零远景频闪（2027-01-02）
- **V27.0 ~ V27.2 洁净室电影级物理感知 DRT 体系 + MIT GT7 ICtCp 引擎（覆盖全部 11 个 `def.tonemap` 变体）**：
  - 新增 **ARRI REVEAL 风格场景线性感知 DRT**（`ARRI_PerceptualDRT_Linear`）：零锁柔光暗部护垫（`0.0 → 0.0` 纯黑不发灰，轮胎与阴影区 `P05` 从 `3..4` 抬升至 `10..19`、死黑率压降过半）、精确解析 Michaelis-Menten `(sHyp, m2)` 18% 中灰锚定、减法色彩密度、平滑高光滚落（全天候 `ClipWht = 0.00%`）；
  - 新增 **Polyphony Digital SIGGRAPH 2025 GT7 感知 ICtCp 混合引擎（MIT）**（`GT7_PerceptualICtCp_Linear`，`blendRatio = 0.6`），金属车漆与车灯零偏色；
  - 完善 5 套高辨识度电影/相机预设：`0: 欧洲深邃电影` / `1: 纯净日光哈苏 (HNCS)` / `2: 柯达 2383 胶片印片` / `3: 北欧纪实徕卡 (Leica)` / `4: ARRI REVEAL 经典自然（默认）`，同步拉齐 `Cinema AgX` 曝光基线；
  - 沉淀色彩美学研究文档 `docs/Color_Aesthetics_Research_Guide.md`（覆盖 ARRI REVEAL、ACES 2.0、Kodak 2383、Fujifilm、Hasselblad HNCS、Leica 与 GT7 SIGGRAPH 2025）。
- **V27.2 ~ V27.4 彻底根治雨天远景湿路频闪与边缘微抖**：
  - **真凶 1（V27.3 逐帧隔离定位）**：主 3D G-Buffer 开启 DLAA/DLSS/TAA 时每帧施加 `±0.49px` Halton 视口抖动 `(jx, jy)`，而全屏延迟合成 `24f840f1` 用未去抖 UV 反算 `viewPos`，在 150~200m 远处放大成 `±18 cm` 高度跳动，导致平面反射 `planarWeight` 每帧狂跳 `±50%`。现于 `d3d11_hooks.cpp` 通过 `ol_p12.xy` 实时传入当帧 `(jx, jy)`，在 `24f840f1` 与远景高度雾 `99d7c8e7` 中做精确去抖 `uvUnjit`，远景湿路频闪从 `27.48%` 彻底归零；
  - **真凶 2（V27.2 / V27.4）**：移除 `24f840f1` 高频 `pebbleGlint` 与未降噪 `IGN` 偏移、移除 Stage-3 重复涟漪并压稳 7 个 P2.5 路面水波波幅，将 **全场景 Stage-3 SSR**（湿路 + 桥拱/护栏/车身清漆）统一改为确定性零随机追踪，全屏微抖腰斩且小幅提帧。
- **V27.4 ~ V27.6 实拍级叶绿素植被色彩 + 彻底根治正午白桦黑树**：
  - 修复高仰角正午阳光下 `eut2.leaves*` 白桦树因 4 层晴天压暗叠加（Stage-3 屏幕空间自阴影 + XeGTAO + `folFloor=0.32` + `pow(albedo, 1.22)`）变黑的问题：基于 G-Buffer 硬件 `leafMeta` 位对半透明树叶放柔自阴影与内芯 AO，地面与卡车阴影保持锐利；
  - 新增专属菜单滑块 **「树木草地生机度 (Foliage Vitality)」**（`0.00 ~ 1.50`，默认 `0.75`，支持 INI 保存、全 4 引擎实时生效），基于真实植物叶绿素 a/b 440nm 吸蓝物理特性滤除树叶灰蓝雾，呈现深翠欲滴的自然植被色调，对蓝天/柏油/红砖/车漆零串色。
- **V26.0 ~ V27.3 湿路清晰积水 SSR + 自动化验证工具链升级**：
  - 升级 Stage-3 Hi-Z 湿路积水倒影（`s3WetPuddleSSR` 滑块，34 步接触硬化追踪），清晰倒映拱桥、卡车与树木；
  - `WeatherCapture` 新增 **一键 8 模式 DRT & 色彩风格同帧矩阵验证**（含像素差 `MAE`）与 **`Ctrl + F7` 一键逐帧频闪诊断**（零跳帧连拍 8 帧 + 3 倍热点放大图 + 7 级模块自动隔离热力图）。

---

## V25.5 — 进出隧道亮度无缝续接 + 商业级 4 档 OKLab 色彩科学 + 远景 AI 挡风去白镜 + 驾驶室提亮 + 全仓体检零警告（2026-12-31）
- **V25.5 彻底根治进出山洞/隧道亮度 1 帧生硬跳变（`src/stage3_gi.h` / `src/stage3_gi.cpp`）**：
  - 实机日志定位根因：晴天隧道内 `6c5eb047` 不绑定 `t12 (g_normDepth)` 且 ETS2 跳过 `99d7c8e7 (MainFog)`，导致 Stage-3 因 `hasGBuf=0 / hasCB=0` 在隧道内整帧熄火、出隧道瞬间重新开启引发亮度跳变。
  - 现于 `Stage3GI` 持久化缓存 `m_cachedFogCB` 与 `m_cachedNormDepthSRV`，并在 `ExecuteBeforeTonemap` 直接从 `def.tonemap` 回收实时 `t12` 深度法线，实现进出隧道 100% 平滑连续过渡。
- **V25.4 ~ V25.4.2 清晨/黄昏精修 + 驾驶室内饰提亮 + 全仓代码体检**：
  - 驾驶室 `occFloor 0.52 -> 0.68`、`depthSculpt 0.30..1.10 -> 0.58..1.26`、`cabinDiffuseFill` ~2.3x，并将 `s3CabinExposure`（默认 `1.22`、上限 `2.20`、`configVersion=29`）移出白天门控实现 24 小时生效；
  - 精修 `6c5eb047` 清晨逆光 `dawnSunOpen` / `dawnGold` 采光与更自然的阴影冷色（`(0.94, 0.98, 1.06)`）；
  - 全仓代码静态审查与修复：`12/12` `src/*.cpp` 在 Clang `-Wall -Wextra` 下 **0 警告**，`51/51` overrides + `44/44` 核心 HLSL 入口全部通过 `D3DCompile -O3 -WX`；修复 `Shutdown()` 顺序、`ResetHistory()` 清理 `m_hasCachedFogCB` 与 `DlssEngine::Init()` 异常回滚清理。
- **V25.3.1 修复远景 AI 卡车挡风玻璃由白色镜面突变为透明**：
  - 为全部 5 个 P2 车辆着色器（`c92c7c22`/`a5577dee`/`0dfea3b9`/`b388f80f`/`36af737f`）的 `isChrome` 加入 `albedoLum` 门控并新增暗色 LOD1 夹层玻璃分支（`F0=0.036, pow(f1,5)`），同步在 Stage-3 加入 `farDarkGlassCalm`。
- **V25.3 商业级 4 档全天候 OKLab 色彩科学（覆盖全部 11 个 `def.tonemap` 变体）**：
  - 升级 `ApplyOKLabColorScienceV25` 为 4 档全天候风格（`0: 欧洲写实电影` / `1: 纯净相机直出` / `2: 黄金胶片质感` / `3: 北欧冷峻电影`），内置 sRGB 色域安全保护，晴/阴/雨/晨昏/夜均即时生效。
- **V23.0 ~ V25.2 核心演进里程碑**：
  - 新增 **真实 ETS2 CSM `g_lightDiff`（t10）快照接入 Stage-3**、**Split-Sum PBR GGX IBL**（`128×128` BRDF LUT + 5-Mip Prefilter + Irradiance）、**11/11 `def.tonemap` 变体全覆盖**、**远景抗频闪几何高光 AA + 双态湿度缓慢干燥曲线**、**`F7` 一键全天候原版 vs 光影自动评测截图套件（`weather_capture.cpp`）**，并解决 200%/300% 缩放锯齿、大雾天透视保护与深色车漆立体感校准。

---

## V21.1 — 彻底根治驾驶室体积光糊脸 + 消除第一视角看室外的“灰色滤镜” + 补全 18/18 全玻璃覆盖（2026-12-19）
**备份基线**：改动前已完整备份 V21.0 至 `backups/v21_0_pre_v21_1/`（86 个文件）。
- **实机第一视角截图三重根因精准根治**：
  1. **重构 `PS_VolumetricSunShafts` 为真物理太阳角锥 + 驾驶室零穿透（[stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl)）**：
     - **原根因**：旧版体积光对**整片天空**（`brightGate = smoothstep(0.14, 0.68, lum)`）无角锥限制地径向拉扯，并带 `0.26` 常数底噪，在第一视角直接把整块前挡风玻璃的亮天空拉成一道覆盖全挡风和方向盘的巨型斜向灰白幕布（叠加 `+0.48` 室外 / `+0.17` 驾驶室内）。
     - **根治**：① 检测当前像素深度，驾驶室内饰（`<2.4m`）直接归零 `0.00000` 并于合成处乘以 `(1.0 - cabinMask) * smoothstep(8.0, 52.0, dist)`，彻底杜绝白条糊在仪表台与方向盘上；② 逐采样点加入 **`~32°` 严格太阳角锥门控**（`solarCone = pow(smoothstep(0.84, 0.992, sCos), 2.4)`）+ 高能亮度门控（`0.42..1.35`）；③ 移除 `0.26` 灰雾底噪，改用零底噪前向 Mie 散射锥 `pow(sunCos, 5.5)*0.68 + pow(sunCos, 22.0)*0.72`；默认 `s3GodRays` 标定为 `0.68f`。
  2. **彻底取消驾驶室对室外的“0.78× 整体压灰与 0.52 高光压扁”（[stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl)）**：
     - **原根因**：V18 遗留的 `inCockpitExt` 只要检测到第一视角（`liveCabRatio > 0.18`）就把透过挡风看到的室外全体打 `0.78x` 折并从 `0.52` 起重度 Reinhard 压平（且天空再打 `0.85x`），导致第一视角比第三视角明显发灰发闷。
     - **根治**：改为**仅极高过曝区（`extL > 1.25` / 天空 `skyL > 1.45`）柔和肩部保护**，正常亮度与色彩 100% 保留 `1.00x` 原汁原味并补 `+6%` 轻度通透度抵消挡风玻璃底色，使第一视角与第三视角色彩鲜活度达成 **`0.97x` 一致性**。
  3. **挡风玻璃内侧去反光雾膜 + 补全 18/18 全玻璃覆盖（[f8ac351d](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/f8ac351d-4440200e-3e8ef573-a3ab0b2d.hlsl) / [871b1663](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/871b1663-d45f3b72-9b875869-7eadf19c.hlsl) / [06a6da24](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/06a6da24-f77e4f3b-aef1546a-63bfe7a0.hlsl)）**：
     - 区分驾驶室内侧玻璃（`dist < 2.8m`）与车外/建筑玻璃（`dist > 3.2m`）：内侧挡风绝不强行抬高 `F0` 至 `0.04`，柔和压净内侧灰尘漫反射与天空反光膜（`0.42x..0.45x`）并温和提亮透射清晰度；车外视角仍保留完整汽车夹层菲涅尔与曲率 AA。同时新增 `871b1663`（`eut2.glass.tsnmap`）与 `06a6da24`（`eut2.glass.tsnmapuv`），全量内嵌 **45 个 Overrides**，达成 **18/18 全部 `eut2.glass*` 100% 覆盖**。
- **RTX 4070 实机全链路验证（`test_v14_sspt_svgf.exe`）**：
  - **`75/75` HLSL 全通过**（30 核心 + **45 内嵌覆盖**），`[1]`~`[6T]` + 全 10 调试视图 + `[7]` **100% ALL PASS**，`0 NaN`；
  - **新增 `[6T]` 驾驶室通透度与零体积光穿透守卫**：驾驶室内体积光泄露 **`CabinGodRay = 0.00000 (<0.005)`** | 第一/第三视角室外色彩亮度一致性 **`1P/3P = 0.97x (0.88..1.15)`**，`0 NaN`；
  - 顺带令 `[6D]` 3D 鼠标转角云影漂移从 `0.01757` 进一步降至 **`0.00000`**！

---

## V21.0 — P2.5 全材质拼图收官（新增 15 个覆盖 -> 总计 43 内嵌覆盖 / >2,500 `.rfx`）+ G-Buffer `o0` 真大地雨滴涟漪 + 隧道防死黑与后视镜一致性打磨（2026-12-19）
**备份基线**：改动前已完整备份 V20.3 至 `backups/v20_3_pre_v21_0/`（82 个文件）。
- **三大核心升级一次补齐与 Snowymoon v2 最后三块画质差距**：
  1. **支柱一：补齐 P2.5 全材质最后拼图（新增 15 个原生材质 Override，全量内嵌 **43 个 Overrides** 至 `dxgi.dll`，覆盖 ETS2 1.62 超过 2,500 个 `.rfx`！）**：
     - **新 DLC 视差高度图 / 砖石遮罩 / 混合道路（4 个 `defattr`，覆盖希腊、西巴尔干、德国重制等新地图！）**：
       - `18e8e355`（`heightmap.clodblend`，64 `.rfx`）、`7b1325b0`（`mask.dif.spec.weight` 纹理遮罩砖石/补丁路）、`5491a45a`（双层 `clodblend`，160 `.rfx`）、`0979e750`（`a.clodblend` Alpha 裁切混合路，256 `.rfx`）。全部升级 Sobel 微法线/双层混合前逐层润湿（`wetShin <= 58` 杜绝路灯闪针）+ G-Buffer `o0` 雨滴涟漪。
     - **通用建筑 / 混凝土墙 / 桥梁 / 灯罩 + Oclu 车辆部件 + Alpha 裁切卡车漆（5 个 `defattr`）**：
       - `b67da69f`（`dif.spec` / `.skinned` / `dif.lum.spec.lvcol` / `eut2.lamp`，单文件即覆盖 **507 个 `.rfx`！**）：近景 <38m 纹理锁定微凹凸、边角曲率高光 AA 与雨天多孔墙面吸水暗化；
       - `b388f80f`（`oclu.add.env.tsnmapuv`，32 `.rfx`）与 `36af737f`（`oclu.weight.add.env.tsnmapuv`，8 `.rfx`，精准保留原版 `o3.y = exp5 + 32u`）；
       - `b95f514d`（`truckpaint.tsnmapuv.asafew.a`，4 `.rfx`）与 `bad925c7`（`truckpaint.tsnmapuv.flipflake.asafew.a`，8 `.rfx`）：在 `discard` 之前无条件计算曲率导数与清漆采样，彻底覆盖所有镂空涂装与金属漆配件。
     - **雨天湿化融合路面贴花 / 补丁 / 斑马线（3 个 `decalpost`，覆盖 **416 个 `.rfx`！**）**：
       - `b97c44a3`（`weight.a.decal*`，128 `.rfx`）、`a5aa1c2d`（`asafew.decal*`，144 `.rfx`）、`3cc84c95`（`a.decal*`，144 `.rfx`）。与 Stage-2 环境光自动对齐，且在雨天**智能区分深色沥青补丁（多孔吸水压暗 `0.56x` 融入湿路）与亮白/黄热塑斑马线（保持 `0.88x` 清晰可读并增强湿泽高光）**，彻底消灭“雨天路面贴花浮在湿沥青上发干发白”的违和感。
     - **全欧河湖海真实物理水体（2 个 `defpost`）**：
       - `342baf55`（`eut2.water` & `eut2.water.stream`）与 `7c426dbc`（`eut2.water.stream.tostream` 双水流过渡）。升级真实物理 Schlick 水面菲涅尔（`IOR = 1.333, F0 = 0.02`：俯视呈现深邃通透青碧水体吸收，掠射呈现清晰锐利的天空倒影）+ 能量守恒深水透射 + `t12` 波浪法线曲率高光 AA（消除远水闪烁）。
     - **汽车前挡风 / 侧窗与建筑玻璃（1 个 `transparent` 双目标 MRT，18 `.rfx`）**：
       - `f8ac351d`（`eut2.glass`）。比特无损保留原版双 MRT `o0`（预乘颜色+大气雾）与 `o1`（透射率）及近平面淡出，升级夹层玻璃物理菲涅尔清晰度与窗框曲率高光 AA（消除曲面玻璃锯齿闪边，绝不发雾挡视线）。
  2. **支柱二：真大地锁定双层同心雨滴涟漪直接写入道路 G-Buffer `o0` 原生法线**：
     - 全部 **7 个道路/地形 `defattr` 着色器**（`a459050a` / `97590f0c` / `ce21bcc7` / `18e8e355` / `7b1325b0` / `5491a45a` / `0979e750`）在雨天将程序化双层扩散同心水波法线（`8..28m` 距离淡出、峰值倾角 `<= 0.12`，通过 `b11` `ViewToWorld` + `b12` `camWorldPos` + `ol_p7.y = elapsedSec` 驱动，无矩阵时自动 UV 兜底）**直接写入 G-Buffer `o0`**！
     - 由此 ETS2 原生直射车灯/路灯高光通道（`39305a30`）扫过雨夜湿路时，**大灯和刹车灯光斑直接照出动态起伏的同心雨滴涟漪！**
  3. **支柱三：全时段/六场景实机打磨 + 隧道防死黑与后视镜一致性校准**：
     - **进出隧道防死黑与暖光反弹**（[stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl)）：识别隧道穹顶/内壁与深隧道地面（严格豁免高速近距车底影），抬升隧道 `occFloor` 至 `0.64` 防止隧道壁压成死黑，屏蔽隧道内外部蓝天色调与户外云影穿透，并释放隧道暖钠灯/车灯多反弹 GI（`1.55x`）；
     - **清晨逆光 & 正午强光平衡**：清晨黄金时段暖色严格聚焦直射受光面、阴影面保持冷峻阿尔卑斯青蓝；正午高太阳角对亮白墙面/白挂车施加柔和防爆高光保护（`0.90x`）；
     - **左右后视镜 / 电子镜（`CMS`/F2）亮度与对比度一致性**（[6c5eb047](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/6c5eb047-15da8dc7-70ea3bc8-891d3104.hlsl) / [24f840f1](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl)）：自动检测后视镜视口（`<= 1024px`），在 Stage-3 开启时保留 100% 完整 `pContactAO`（不再被压成 `0.35x`）并施加精准曝光/天光阴影平衡，使后视镜画面与主视角 Stage-3 高度统一。
- **C++ 引擎与中文菜单升级**：
  - [config.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/config.h) / [config.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/config.cpp)：新增 `p2WaterGlassQuality = 1.00f`（含 INI 持久化与默认重置）；
  - [shader_tracker.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.h) / [shader_tracker.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.cpp)：扩容 `kMaxFastOverrides = 96`、`kMaxP2GbufferPS = 48`，注册全部 30 个 P2/P2.5 材质哈希；
  - [stage3_gi.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/stage3_gi.h) / [stage3_gi.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/stage3_gi.cpp)：新增持久化 `m_hasRainComposeCB` 与 `BindComposeCBToSlot(ctx, 11)`；
  - [d3d11_hooks.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/d3d11_hooks.cpp)：填充 `ol_p7 = {p2FoliageVolume, elapsedSec, hasRoadWorldMatrix, p2WaterGlassQuality}`，雨天绘制 P2.5 材质时自动零开销绑定 `b11`/`b12`；
  - [overlay_ui.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/overlay_ui.cpp)：状态栏升级为 `V21.0 P2.5全材质+G-Buffer水波+隧道镜面`，新增滑块「水体/车窗物理菲涅尔与雨路标线融合」。
- **RTX 4070 实机全链路验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`73/73` HLSL 全通过**（30 核心 + **43 内嵌覆盖**，0 错误），`[1]`~`[6S]` + 全 10 调试视图 + `[7]` **100% ALL PASS**，`0 NaN`；
  - **`[6R]` 新增 P2.5 全材质与 G-Buffer 涟漪守卫**：G-Buffer `o0` 雨滴涟漪 `Dry=0.0000`、`Wet=0.0141 (>0.012)` | 路标贴花 `Patch=0.56x (<0.70)` vs `Stripe=0.88x (>0.80)` | 水体物理菲涅尔掠射比 **`20.15x (>=3.0x)`** | 玻璃 MRT `GlassTrans=0.63`，`0 NaN`；
  - **`[6S]` 新增隧道防死黑与后视镜一致性守卫**：隧道壁亮度 `0.0442 (>0.030)`、暖钠灯反弹 `R/B = 1.65x (>1.05x)`（零蓝天渗漏）| 后视镜/主视角亮度比 **`0.90x (0.65..0.96)`**，`0 NaN`；
  - **`[7]`** 40 帧 `2560×1600` GPU 实测 **`5.72 ms/帧`（~175 FPS 预算）**；成品 `dxgi.dll`（3,650,048 B）+ `dinput8.dll`（763,392 B）。

---

## V20.3 — 彻底修复夜间高速绿牌变黑（`1d656a5d`/`a761133a` 回归真实 `eut2.retroreflective`）+ 根治雨夜行车远处路灯倒影过强与频闪（2026-12-19）
**备份基线**：改动前已完整备份 V20.2 至 `backups/v20_2_pre_v20_3/`（80 个文件）。
- **实机夜景雨天反馈双 Bug 精准破案与彻底根治**：
  1. **根治夜间高速绿色指示牌（`ATHINA / VEROIA` 等）背景变黑**：
     - **精确根因**：经实机反汇编 `1d656a5d` / `a761133a`（`eut2.retroreflective` `defpost`）证实，高速龙门指示牌的绿色底板正是通过 `1d656a5d` 在夜间依靠 `vanRetro = Luma((vanLobe * vanMask * v1.w * 0.002501) * cb0[2].xyz)` 实现车灯逆向反光（而黄/白字体为独立 Decal 叠加层）。此前 V19.9 将 `1d656a5d`/`a761133a` 误当作树叶并乘以 `dayFactor`（夜间为 `0.0`）且对绿色施加 `leafMask` 压暗，直接把夜间高速绿牌底板完全归零成死黑！
     - **彻底修复**：重写 [1d656a5d-12cc4e6d-7888e01c-5aef19fe.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/1d656a5d-12cc4e6d-7888e01c-5aef19fe.hlsl) 与 [a761133a-cf396c94-4c52f1ea-a375d132.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/a761133a-cf396c94-4c52f1ea-a375d132.hlsl) 为 100% 原生精准的 `eut2.retroreflective` 着色器——全天候无条件保留完整车灯逆向反光 `vanRetro`（夜间柔和增强 `1.08x` 呈现真实 3M 反光牌质感）、零 `leafMask` 绿牌压暗、继续无损供应 P0 `cb0[0]` 真世界相机坐标；同时在 [6c5eb047](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/6c5eb047-15da8dc7-70ea3bc8-891d3104.hlsl)、[24f840f1](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl) 与 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl) 为植被绿校正加入 `dayFactor` 及 `albedoLum` 上界保护（`>0.16..0.30` 亮绿路牌永不误判为树叶）。
  2. **根治雨夜路面路灯倒影过多 + 行车移动时远处路灯一闪一闪（四重联动根因一次性封堵）**：
     - **修复 A（P2 道路 G-Buffer `shin` 640 -> 58）**：V20.2 在 [a459050a](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/a459050a-de4fdcd9-fa78a174-a7648d7e.hlsl) / [97590f0c](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/97590f0c-06a0bb41-1d0070d4-493d9b2f.hlsl) / [ce21bcc7](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/ce21bcc7-ff36c27d-aab3e2fa-ad64beb4.hlsl) 写入 `shin=640` + `specRGB*2.65` 导致 ETS2 原生 `39305a30` 路灯高光变成 1px 刺眼闪针，并使下游 `ClassifyGroundMaterial`/`ClassifySurfaceMaterial` 将整条雨夜高速误判成车漆清漆 `wClearcoat=1.0`。现回调至真实粗湿柏油 `shin=58`、`specRGB*(1+0.55*wet)`，收紧 Sobel 距离淡出至 `14..52m` 并加入 UV 导数抗混叠与 `wetRoadOverride` 分类器硬保护（湿路永不误判为车漆）。
     - **修复 B（消除 `24f840f1` 夜间 `12.24x` 路灯高光暴走与 7-Tap 平面闪烁）**：将原 `wetShin=460 -> wetSpecGain=12.24x`（同时导致卡车雨夜黑色后挡泥板顶面冒白点！）回调为真实物理 `1.30..2.20` 叠加夜间距离衰减；对 `g_planarRefl` 7-Tap 引入夜间逐 Tap 软压（`ClampPlanarTap` `knee=1.35`，白天保持 `16.0` 不动）、夜间抖动收窄 `0.25x` 与 `26..98m` 远路平滑衰减。
     - **修复 C（根治 Stage-3 `stage3_gi_ssr.hlsl` 移动时远处路灯 1px 频闪）**：夜间湿路 SSR 在 `TraceSingleGGXReflectionRay` 中强制启用预滤波模糊金字塔 `g_tex2`/`g_tex3`（`minNightCone 0.42..0.84`），将夜间湿路反射软膝降至 `1.65`、距离淡出收至 `34..92m`（超过 `96m` 直接早退省算力），并在 `PS_SSPT_GlossyRefl` 消除中远湿路随机 GGX 射线与步进抖动——**即使高速行驶导致 SVGF 历史重置也 100% 稳如泰山不闪**；同时在 `PS_CompositeStage3HDR` 将夜间湿路 SSR 强度柔化至 `0.44x..0.08x`（白天 100% 保持原样）。
- **RTX 4070 实机全链路验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`58/58` HLSL 全通过**，`[1]`~`[6Q]` + `[7]` 全 PASS，`0 NaN`；
  - **`[6K]` 新增夜间绿牌守卫**：纯夜 `dayFactor=0` 下 `1d656a5d` 绿牌输出 **`(0.038, 0.392, 0.113)`、`G/RB = 3.46x (>=2.2x)`**，彻底告别黑牌；
  - **`[6P]`**：干路 Sobel `0.030`、雨天湿路 `WetShin=58 (45..72)`、`2L(Asph=58 Grass=12)`、真树叶 `MacroNY 0.51->0.81 / Trans 69->91`；
  - **`[6Q]` 新增雨夜路灯防闪专项守卫**：110m 远路 `FarRoadSSR < 0.005`（彻底杜绝远处地平线路灯频闪）、24m 中距行车帧间跳变 `MotionDelta < 0.015`，`0 NaN`；
  - **`[7]`** 全 10 调试视图 `0 NaN`，40 帧 `2560×1600` 实测 **`4.52 ms/帧`（~221 FPS 预算）**。

---

## V20.2 — P2 原生 G-Buffer 写入阶段（`defattr`）四大材质管线注入：卡车高阶清漆与边角曲率 AA + 去塑料感 NPC 车辆 + 道路 3×3 Sobel 微法线与真湿地 + 100% 真树叶体积覆盖（2026-12-19）
**备份基线**：改动前已完整备份 V20.1 至 `backups/v20_1_pre_v20_2/`（75 个文件）。
- **ETS2 1.62 `effect.scs` 全量 7,901 个 `eut2.*.rfx` 映射与核心底层发现**：
  - 全量解包并反汇编比对 `effect.scs` 后证实：此前的 `0a1ed38a`/`9c062880` 实际是 `eut2.baked.spec.add.env.day`（16 个烘焙金属/建筑反光件），`1d656a5d`/`a761133a` 实际是 `eut2.retroreflective`（18 个反光路牌/道钉，仍用于 P0 世界坐标捕获）；而**玩家卡车 (`eut2.truckpaint*`)、NPC AI 车辆 (`eut2.dif.spec.add.env*`)、干湿柏油/双层地形 (`eut2.dif.spec.weight*`)、全部真实树叶 (`eut2.leaves*`)** 均直接在 **G-Buffer 写入阶段（`defattr`）** 完成反射、法线、粗糙度与透射位打包！
  - 同时证实 `.sm5x.fso` 文件字节 `4..19` 的小端序解析与 `ShaderTracker::ComputeDXBCHash` **100% 比特一致**（无需离线猜测或二次重签名）。
- **新增 15 个原生 `defattr` G-Buffer 材质 Override（全量内嵌 28 个 Overrides 至 `dxgi.dll`，支持 `Home` 菜单一键毫秒级热切换原版/P2）**：
  1. **玩家卡车车漆质变 + 消除车身边角锯齿（5 个 `eut2.truckpaint*` + 升级 `0a1ed38a`/`9c062880`）**：
     - 覆盖 `6ff10d0c`（`truckpaint`）、`b6fe2e12`（`flipflake`）、`630964a6`（`colormask`）、`58c5a7bf`（`airbrush`）、`1a93bc49`（`airbrush.flipflake`）。
     - **角度速率曲率高光抗锯齿（Curvature Geometric Specular AA）**：在 `defattr` 阶段直接对视空间法线求 `curvVar = saturate(sqrt(dot(dNdx,dNdx)+dot(dNdy,dNdy)) * 2.8 - 0.03)`——引擎盖平坦区域 `curvVar≈0` 保持锐利深邃清漆，驾驶室 A 柱/翼子板/倒角边棱自动抬升 `t7` `envCube` 采样 Mip（`+0..+3.2`）、温和阻尼边缘掠射菲涅尔尖峰，并把写入 `o1.w` 的 Phong 指数 `shininess` 平滑压低，从源头彻底根除卡车边角锯齿与边缘白闪！
     - 同步增强深色漆面清漆深度、金属薄片闪烁细节与 `kD` 能量守恒，并严格保留原版 `o3.xy` RGBE565 + 5-bit 指数打包格式。
  2. **根治 NPC AI 车辆“廉价塑料玩具感”（3 个 `eut2.dif.spec.add.env*`，覆盖 >438 个 `.rfx`）**：
     - 覆盖 `c92c7c22`（`dif.spec.add.env` / `.paint` / `.indenv`，294 `.rfx`）、`a5577dee`（`nofresnel`，48 `.rfx`）、`0dfea3b9`（`tsnmapuv`，96 `.rfx`）。
     - 取代 Prism3D 扁平线性斜坡（`c92c7c22`）及完全无菲涅尔的 `a5577dee`，自动识别车漆/镀铬/金属漆面，注入真实的汽车曲面清漆菲涅尔 `pow(1 - NdotV, 2.5)`、掠射天光映照与能量守恒 `kD` 压实，同时同样享受曲率高光 AA，令路上的 AI 轿车、厢货与镀铬轮毂瞬间具备真实金属漆面层次！
  3. **柏油道路与双层过渡地形微法线 + 真按层湿地（3 个 `eut2.dif.spec.weight*`）**：
     - 覆盖 `a459050a`（单层无贴图道路 `dif.spec.weight`/`.tg0`）、`97590f0c`（带切线法线贴图道路 `tsnmapcalc.tg0`）、`ce21bcc7`（双层过渡地形 `weight.weight`）。
     - 针对 ETS2 绝大多数原版道路缺少 `texture_nmap` 的痛点，在 `a459050a` 中实时通过 `ddx/ddy` 屏幕微积分构造 **3×3 Sobel 碎石骨料微法线 + 微缝隙 AO**，干柏油呈现出真实粗颗粒沥青质感；在雨天结合实时雨量 `ol_p6.y` 与原版湿度掩码 `cb0[2].x` 触发多孔吸水暗底与真高光，且在 `ce21bcc7` 中实现**混合前逐层独立润湿**（路肩沥青吸水泛光，紧邻草地严格维持 `shin=12` 干哑光！）并精确遵循 1× 顶点色倍率。
  4. **真实树叶/灌木 100% 全覆盖（4 个 `eut2.leaves*`，覆盖全部 40/40 种树叶 `.rfx`）**：
     - 覆盖 `a9d39be8`（`leaves`）、`438d1a63`（`leaves.tsnmapcalc`）、`11171dca`（`leaves.recolored`，完整保留 Oklab 四季调色）、`98d79536`（`leaves.recolored.tsnmapcalc`）。
     - 在 `defattr` 写入源头直接把互相穿插的 2D 纸片法线柔化拉向球形大树冠宏法线 `macroN`，加深树冠内部核暗 `o2.w`、放大写入 `o3.w[0..6]` 的原版背光透射强度，并在 `discard` 之前无条件执行硬件导数 Toksvig 叶片高光 AA（零 `X4121` 警告），让中远景森林告别纸片感与星点频闪。
- **C++ 引擎与中文菜单升级**：
  - [config.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/config.h) / [config.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/config.cpp)：新增 `enableP2GbufferMaterials = true`、`p2TruckCoatQuality = 1.15`、`p2RoadMicroNormal = 1.00`、`p2FoliageVolume = 1.00`；
  - [shader_tracker.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.h) / [shader_tracker.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.cpp)：`kMaxFastOverrides` 扩容 `32 -> 64`，新增无锁 `m_p2GbufferPS[32]` 及 15 个 P2 哈希追踪；
  - [d3d11_hooks.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/d3d11_hooks.cpp)：`Stage2Constants (b13)` 扩展至 `p0..p7`（`p5.w = 0.0f` 永久安全；`p6 = {hasWorldCamPos, liveRainLevel, p2TruckCoatQuality, p2RoadMicroNormal}`；`p7.x = p2FoliageVolume`），支持 `enableP2GbufferMaterials` 毫秒级原生旁路并在 `hkDraw`/`hkDrawIndexed`/`hkDrawIndexedInstanced` 保障 `b13` 稳定绑定；
  - [overlay_ui.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/overlay_ui.cpp)：顶栏升级为 `V20.2 P2材质+零频闪 (注入=%s | P2材质=%zu | ...)`，Tab 1 新增 P2 总开关及 3 个实时滑块。
- **RTX 4070 实机全链路验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`58/58` HLSL 全通过**（0 错误、0 警告），`[1]`~`[6P]` + `[7]` 全 PASS，`0 NaN`；
  - **新增 `[6O]` V20.2 P2 卡车曲率 AA & NPC 清漆专项守卫**：`eut2.truckpaint` 真实 6px 驾驶室倒角 `TruckEdgeEnv=0.32x (<0.78x)`、`ShinAA=0.41x (<0.55x)` | NPC `a5577dee (nofresnel)` 清漆掠射比 **`4.58x (>=2.5x)`**、`c92c7c22 (add.env)` **`5.01x (>=2.5x)`** 且 `kD=0.211 < 0.218` 能量守恒，`0 NaN`；
  - **新增 `[6P]` V20.2 P2 道路 Sobel / 双层地形 / 真树叶专项守卫**：干柏油 Sobel 骨料法线偏转 **`0.050 (>0.015)`**、雨天吸水压暗 **`0.38x (<0.55x)`**、高光 **`640`**、`mask=0` 零偏差 **`0.00000`** | 双层地形雨天 `Asph=640` vs `Grass=12` 精准隔离 | 真树叶 `a9d39be8` 球形法线柔化 **`MacroNY 0.51 -> 0.81`**、树冠核暗 **`AO 0.64 -> 0.58`**、原版背光透射 **`Trans 69 -> 91`**，`0 NaN`；
  - **`[6N]`** 1px 铁丝 `Damp=0.48x < 0.72x`、`AlphaErr=0.00000`；**`[7]`** 全 10 调试视图 `0 NaN`，40 帧 `2560×1600` GPU 实测 **`4.11 ms/帧`（~243 FPS GPU 预算！）**。

---

## V20.1 — 彻底根治开启原版 TAA/SMAA 时的植被/路灯/铁丝网频闪（Pre-AA `a7d091c8` 提前注入 + 几何/植物高光 AA + `ol_p6.x` 防旧盘碰撞）（2026-12-19）
**备份基线**：改动前已完整备份 V20.0 至 `backups/v20_0_pre_v20_1/`。
- **实机抓帧 + 原版汇编彻底定位根因（与用户实测“关闭游戏原生抗锯齿即不闪”100% 吻合）**：
  - 当游戏开启原生抗锯齿 `r_aa "6"`（SMAA + Native TAA）时，ETS2 1.62 管线顺序为：`Draw 4957 (a7d091c8 Pre-AA Reinhard 压缩)` -> `Draw 4958..4960 (SMAA)` -> `Draw 4961..4962 (原生 3D 运动矢量 TAA Resolve)` -> `Draw 4963 (62e1d817 锐化+反压缩回 Linear HDR)` -> `Draw 4964 (def.tonemap)`。
  - V20.0 此前将 Stage-3 注入在 `Draw 4964 (def.tonemap)`——此时主画面已被 TAA 去抖动平滑，而 G-Buffer（`g_normDepth` / `g_albedoAO`）仍带有当前帧 `±0.5px` 亚像素 TAA 投影抖动！导致所有 `1px` 细几何（树叶边缘、路灯杆、铁丝网）每帧在“前景金属/树叶”与“背景天空”间来回跳变，且下游已无任何抗锯齿通道可稳定它。
- **核心修复与画质稳定升级**：
  1. **Pre-AA Stage-3 提前注入（`a7d091c8`，SMAA + TAA 之前！）**：
     - 在 [shader_tracker.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.h) / [shader_tracker.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.cpp)、[stage3_gi.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/stage3_gi.h) / [stage3_gi.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/stage3_gi.cpp) 与 [d3d11_hooks.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/d3d11_hooks.cpp) 中注册并拦截 ETS2 1.62 Pre-AA 准备通道 **`a7d091c8-9f069c86-2f1d45b6-973271c1`**（`PSRole::PreAAPrepare`），在 `hkDraw` / `hkDrawIndexed` 执行 `a7d091c8` 前将 Stage-3 注入 `t0`（原始 Linear HDR），并在 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl) 的 `PS_CompositeStage3HDR` 所有返回分支**比特无损保留 `origAlpha = origHDRRaw4.a`**（保障下游 `a7d091c8` / `62e1d817` / DOF CoC 掩码完整）。
     - **双重收益**：① G-Buffer 与输入 HDR 达成 **100% 亚像素抖动精确对齐**；② ETS2 自带的 **SMAA + 3D 运动矢量 TAA 自动对 Stage-3 全部 GI / 反射 / 接触影 / 植被 / 路灯 / 铁丝网做完整时域抗锯齿**（即使保留 `r_aa "6"` 也能丝滑零频闪！）；若玩家手动关闭游戏原生 AA（`r_aa "0"`），自动无缝回落至 `def.tonemap` 注入点；同时不挑任何 `def.tonemap` 变体（含全部 5 个 DOF+ColorCorr 变体）。
  2. **几何高光抗锯齿（Valve/Frostbite Geometric Specular AA）+ 植物学 Toksvig 高光 AA**：
     - 在 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl) 室外第 2C/3 节复用一次 4 邻域 `g_normDepth` 采样，统一计算法线方差 `nGrad2` 与细轮廓边掩码 `thinEdge`：`ggxR = sqrt(saturate(baseGgxR^2 + specAAVar))` + 亚像素覆盖衰减 `edgeSpecCov = lerp(1.0, 0.32, thinEdge)`，同时在细铁丝/树叶轮廓抑制 `albedoDetail`/`microGrad` 锐化与 `thinRimCalm` 掠射跳变，并对远景植被天空包裹做 `42m..130m` 距离淡出；
     - 在 [1d656a5d-12cc4e6d-7888e01c-5aef19fe.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/1d656a5d-12cc4e6d-7888e01c-5aef19fe.hlsl) 与 [a761133a-cf396c94-4c52f1ea-a375d132.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/a761133a-cf396c94-4c52f1ea-a375d132.hlsl) 为叶片蜡质高光加入 `ddx(N)`/`ddy(N)` Toksvig 高光 AA 及 `32..120m` 距离衰减，彻底消除中远景针叶/阔叶树冠“白点星闪”。
  3. **消除 `ol_p5.w` 与磁盘残留 Override 的寄存器碰撞 + 菜单状态提示**：
     - 实机日志发现游戏目录 `bin\win_x64\open_lighting\overrides\` 遗留有 6 个 DeepSeek 分支测试文件（其中 `a459050a`/`97590f0c` 将 `ol_p5.w` 读作雨量），V20.1 将 `hasWorldCamPos` 迁移至新槽位 **`ol_p6.x`** 并永久清零 **`ol_p5.w = 0.0f`**（同步更新 [24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl)）；
     - [overlay_ui.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/overlay_ui.cpp) 顶栏实时显示 `V20.1 零频闪引擎 (注入=Pre-AA(TAA同步) / Tonemap回退 | ...)`。
- **RTX 4070 实机验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`43/43` HLSL 全通过**，`[1]`~`[6N]` + `[7]` 全 PASS，`0 NaN`；
  - **新增 `[6N]` V20.1 零频闪专项守卫**：最恶劣半程向量对齐下的 1px 裸金属铁丝/路灯杆高光尖峰 **`1.315` vs 平滑宽铬面 `2.090`（抑制比 `0.63x < 0.72x`）** | Pre-AA 原始 HDR Alpha (`0.375`) 全屏误差 **`0.00000 (<0.005)`**，`0 NaN`；
  - **`[6L]`** 升级为 2.6km 阿尔卑斯全谷场景：`1024mWrapDiff=0.000000`、`DrivePuddleShift=0.0814`、`Stage3WorldCam=1 CloudShift=0.3618`；**`[6M]`** `FarCasterVis=0.30`、`CompDarken=0.65x`、`FgPoleGuardVis=1.00`；
  - **`[7]`** 全 10 调试视图 `0 NaN`（即使后台同步运行欧卡 2 实机游戏下压测仍仅 `6.92 ms/帧`，独享 GPU 约 `~5.0 ms/帧`）。

---

## V20.0 — P0 零依赖真大地世界坐标锁定（水洼/双层雨滴涟漪/云影）+ P1 360m 双尺度远距离屏幕空间接触阴影（2026-12-19）
**备份基线**：改动前已完整备份 V19.9 至 `backups/v19_9_pre_v20_0/`。
- **核心架构升级（100% 原创纯 DX11，无外部 Telemetry SDK 依赖）**：
  1. **P0：实时真大地世界坐标捕获与无缝平铺（`Stage3GI` + `d3d11_hooks.cpp` + `24f840f1` + `stage3_gi_ssr.hlsl`）**：
     - 在 [stage3_gi.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/stage3_gi.h) / [stage3_gi.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/stage3_gi.cpp) 新增独立 GPU-to-GPU 常量缓冲 `m_capturedCamPosCB`（彻底避免与 `b2` 雾效太阳 CB 冲突），在 [d3d11_hooks.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/d3d11_hooks.cpp) 的 `hkDrawIndexed` / `hkDraw` / `hkDrawIndexedInstanced` 三个绘制入口捕获 `1d656a5d` / `a761133a`（植被透射）由引擎每帧传入的真实 3D 相机世界坐标 `cb0[0].xyz` 与世界太阳方向 `cb0[1].xyz`（内置后视镜分辨率防冲刷保护，捕获一次即布尔短路零开销），分别通过 D3D11.1 环偏移精确绑定至 Stage-2 `24f840f1` 的 **`b12`**（`ol_p5.w` 有效位）与 Stage-3 的 **`b3`**（`s3_worldFlags.w` 有效位）；
     - 在 [24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl) 中引入 **1024m / 256m 精确整周期无缝折叠平铺**（`ValueNoise2D_Tiled` 周期 `128/384`，双层 `g_rippleTex` 采样尺度 `0.375/0.25` 周期 `96/64`，带 `18m..46m` 距离淡出消除远路摩尔纹闪烁），同时替换掉此前平面反射随视角漂移的 `viewPos.xy` 涟漪——开车驶过公路时有机水洼与雨滴涟漪 100% 钉死在真实柏油大地上，且跨越整个欧洲地图零接缝、零 FP32 精度劣化；
     - 在 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl) 中同步将 `EvalRaindropRipples`（双层同心水波 + `18..46m` 淡出）、`EvalRoadMacroBreakup`（水洼轮辙）以及 `EvalCloudShadowEarth`（借助世界太阳方向构造 `(W_r, W_f)` 水平基，连晴天 `99d7c8e7` 也能精确平移锁定！）全部升级为真大地世界坐标锁定。
  2. **P1：双尺度接触 + 360m 远距离屏幕空间太阳阴影（Distance Screen Space Shadows）**：
     - 升级 `PS_SoftPenumbraShadows` 为双尺度结构（新增独立菜单滑块与 INI 参数 **`s3DistanceShadows`**，默认 `1.05`）：
       - **Scale A（近景微接触阴影，10 步，`0.02m..4.4m`）**：紧锚轮胎、车底、路缘石与驾驶室按钮缝隙；
       - **Scale B（远距屏幕空间阴影，12 步双级 Hi-Z `t13/t14` 加速，射线最远 `42m`，有效覆盖 `26m..360m`）**：严格跳过 `<=26m` 近景（避免与欧卡原版 3D CSM Cascade 0/1 冲突重叠并节省近景 GPU 算力），在原版阴影贴图开始虚化消失的 `26m..68m..360m` 平滑接力，为远景森林、桥墩、建筑与 AI 货车补回立体接地阴影；采用自适应深度差厚度包络（`minD_far` 防斜坡自遮挡，`maxThick_far` 封顶 `1.5..22m` 根绝近景电线杆误投假影到远山），并在 `PS_CompositeStage3HDR` 将阴影采样距离从旧 `125m` 拓展至 **`365m`**，辅以远景空气透视微抬升。
  3. **中文菜单状态与独立控制（[overlay_ui.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/overlay_ui.cpp)）**：顶栏实时显示 `大地锁坐标=已锁定/旋转锁`，新增「远距离屏幕空间阴影 (360m 树林/建筑/桥梁)」滑块。
- **RTX 4070 实机验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`43/43` HLSL 全通过**，`[1]`~`[6M]` + `[7]` 全 PASS，`0 NaN`；
  - **`[6L]` V20.0 P0 专项验证**：`24f840f1` 1024m 跨界无缝差 **`0.000000 (<0.0005)`** | 行驶水洼真实大地平移 **`0.0814 (>0.002)`** | Stage-3 `Stage3WorldCam=1` 云影大地平移 **`0.4667 (>0.01)`**，`0 NaN`；
  - **`[6M]` V20.0 P1 专项验证（180m 远距）**：180m 远桥/树冠阴影可见度 **`0.30 (<0.55)`** | 最终 HDR 压暗 **`0.65x (<0.82x)`** | 15m 近景电线杆防误影守卫 **`1.00 (>0.88)`**，`0 NaN`；
  - **`[6G]`~`[6K]` 全线守卫保持**：`DampCrown=0.0000`、`DarkScania=0.0202`、`24f840f1` 7-Tap 绿牌 `2.83x`、Stage-3 湿路 SSR `13.86x`、驾驶室零格纹 `0.00049`、`337e268a` 零差 `0.000000`、立体植被 `5.53x`；
  - **`[7]`** 全 10 调试视图 `0 NaN`，40 帧 `2560×1600` GPU 实测 **`4.96 ms/帧`（~202 FPS GPU 预算，较 V19.9 反而提速 0.77 ms！）**。

---

## V19.9 — 物理漫散射粗颗粒湿柏油（告别“镜面玻璃路”）+ 五维 AAA 立体体积植被重构（告别“纸片树”）（2026-12-19）
**备份基线**：改动前已完整备份 V19.8 至 `backups/v19_8_pre_v19_9/`。
- **核心画质重构**：
  1. **物理漫散射粗颗粒湿柏油重构（`24f840f1` + `stage3_gi_ssr.hlsl`）**：
     - 根治此前湿路面单点 mip-0 `g_planarRefl` 采样与 `0.02..0.11` 镜面粗糙度导致“像平静湖面/玻璃镜子”的问题：
     - 在 [24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl) 中将单点 `g_planarRefl` 升级为 **7-Tap 蓝噪声抖动各向异性纵向拉伸粗面滤波核**（纵向跨度 ≈ 横向 `3.2x`，由沥青真实粗糙度 `surfRough 0.15..0.65` 与 `roadGrain` 动态控制扩散半径），并叠加碎石微孔破裂 `poreBreak`，令倒影自然嵌入多孔沥青颗粒肌理中；环境立方体贴图同步抬升至真实粗面 Mip（`1.05..3.65`）。
     - 在 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl) 中将湿柏油 SSR 粗糙度回调至物理值 `0.16..0.42`（`ggxRough 0.10..0.24`），在 `TraceSingleGGXReflectionRay` 中引入**距离接触硬化粗圆锥采样**（紧贴轮胎/护栏底部清晰接地，远处高架牌与树影自动散入模糊 `m_halfHDR[1]/[2]` 金字塔），并升级双边滤波为横向 `1.55x` + 纵向 `3.15x` 各向异性散射，同时收弱对 `base.scs` 启发式硬阈值的依赖（全改软权重防误杀 DLC 路面）。
  2. **五维 AAA 立体体积植被重构（彻底改善“十字纸片树”）**：
     - 原生植被通道 [1d656a5d-12cc4e6d-7888e01c-5aef19fe.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/1d656a5d-12cc4e6d-7888e01c-5aef19fe.hlsl) 与 [a761133a-cf396c94-4c52f1ea-a375d132.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/a761133a-cf396c94-4c52f1ea-a375d132.hlsl)：
       1. 替换几乎不可见的原版 `pow(backDot, 65)` 激光窄瓣为**双瓣植物学次表面透射（宽瓣 `pow 3.4` + 窄瓣 `pow 16`）+ 交叉面片包裹过渡（`wrapBridge`）**，显著抹平“X 形纸片硬折痕”；
       2. **3D 球形树冠内外体积明暗**：加深树冠核心遮蔽 `coreAO = pow(bakedAO, 1.48)` + 天顶冷天光/树底暖绿半球渐变；
       3. **真 3D 世界坐标 `worldPosW` 有机叶簇微色相/明度起伏**（零视角漂移，打破克隆贴图感）；
       4. **叶片蜡质角质层微高光（`F0=0.036`）**：为外层受光/朝天叶片补回自然植物光泽，告别干纸板质感。
     - Stage-3 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl)（新增第 2C 节，覆盖全图乔木/灌木/草丛）：
       5. 以已算好的 **Intel XeGTAO 3D 弯曲法线 `bentN`** 替代互相冲突的十字纸片几何法线，将扁平面片重塑为圆润饱满的 3D 体积树冠；增加树冠中层暖绿自反弹、雨天湿叶自然吸水（`0.84x`）与细腻露水微泽，并对紧贴亮天空的 `1px` 树叶轮廓注入**背光剪影天空柔化包裹**，软化硬裁切 Alpha 锯齿边。
- **RTX 4070 实机验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`43/43` HLSL 全通过**，`[1]`~`[7]` 全 PASS，`0 NaN`；
  - **`[6K]` 新增 AAA 立体体积植被专项验证**：`1d656a5d` 外层透射壳 `0.0437` vs 树冠核心 `0.0079`（**体积深度比 `5.53x >= 1.80x`**）；Stage-3 天空剪影边 `0.2947 > 内部 0.2617`（`+12.6%` 柔和透光轮廓）；
  - **`[6C]`** 雨天 NPC 车底影深化至 **`5.30x`**；**`[6G]`** `DryAsphalt=0.0000` | `ModPuddle=3.3913` | `CityPuddle=1.9932` | `DampCrown=0.2046` | `WetConc/Grass/Yellow=0.0000` | `DarkScania=0.0202` | 绿树水洼 **`G/R=1.36x`**；
  - **`[6H]`** 7-Tap 漫散射 `24f840f1` 绿牌倒影：`G/R = 2.83x`；**`[6I]`** 接触硬化湿路 SSR：`compG/R = 13.96x`；**`[6J]`** 驾驶室零格纹 `0.00049` | `337e268a` 零差 `0.000000`；
  - **`[7]`** 全 10 调试视图 `0 NaN`，帧耗时 **`5.73 ms/帧`（~175 FPS GPU 预算）**。

---

## V19.8 — 满血修复雨天柏油路 28 步纵向物体倒影、根除驾驶室视角移动网格波纹 & 覆盖 F2 后视镜开关一致 Tonemap（`337e268a`）（2026-12-19）
**备份基线**：改动前已完整备份 V19.7 至 `backups/v19_7_pre_v19_8/`。
- **实机测试反馈三大 Bug 全部定位并根治**：
  1. **根除驾驶室真皮内饰“视角移动网格波纹”（`shaders/stage3_gi_ssr.hlsl`）**：
     - 根因：Section 2B 原第 2183 行使用视空间程序化正余弦干涉网格 `pebble = sin(dot(viewPos * 290, ...)) * cos(dot(viewPos * 265, ...))`，随镜头俯仰/转动在方向盘、仪表台、门板上呈现明显的移动斜纹格，且 `upRefC` (`abs(viewN.z) < 0.90`) 在圆弧轮缘处会产生切线翻转接缝。
     - 修复：彻底删除 `pebble` 干涉项与 `upRefC` 跳变分支，改用平滑无接缝的屏幕对齐切向量 `scrR` / `scrD` 与纯贴图锁定屏幕梯度 `texGrad`（`1.85 * bumpAmt`）保留自然颗粒感且视角转动 **0 移动格纹**。
  2. **修复第三人称视角开关 F2 虚拟后视镜时亮度与局部光影突变（新增第 5 个主 Tonemap 变体 `337e268a`）**：
     - 实机 `open_lighting.log` 抓因：ETS2 1.62 在 `2560×3200` 主场景会切换至第 5 个 `def.tonemap` 简化变体 **`337e268a-536aaaca-64174e6d-1e055285`**（`CB0[8]`、`s0/s1`、`t0/t1`、无 `t12`、曝光 = `uv7.z * cb0[2].x`、暗视觉 = `cb0[0..1]`）。此前因未配置专用 Override，命中该着色器时直接跳过 Stage-2 Tonemap 与 Tony McMapface 48³ LUT，引发明显的开关 F2 明暗差。
     - 修复：新增 [337e268a-536aaaca-64174e6d-1e055285.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/337e268a-536aaaca-64174e6d-1e055285.hlsl)（`t15/s15` Tony LUT + 精确 `CB0[8]` 合约，与 `79a2a2f2` 保持完全一致的白平衡/对比度/饱和度算法），并在 [shader_tracker.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.h) / [shader_tracker.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/shader_tracker.cpp) 注册 `m_mainTonemapSimplePS`；全 13 个 Overrides 已内嵌进最新 DLL。
  3. **恢复并升级雨天柏油路面物体倒影（原生 `24f840f1` 平面 + Stage-3 28 步纵向 SSR + `planarT0` 实时遥测）**：
     - 在 [24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl) 中移除 `gtao` 对原生 `vanillaReflStr`（`g_planarRefl` `t0`）的误伤压暗（改用温和 `npcShadowGate` 保护车底接触影而不抹除空旷路面 `planarCol`），加深湿滑积水暗底（`0.38..0.66`）并将 `wetEnvCol` 回落系数放宽至 `1.0 - planarWeight * 0.45`，防止 `planarWeight≈1` 时平直湿路失去立体水光；
     - 在 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl) 的 `PS_SSPT_GlossyRefl` 与 `TraceSingleGGXReflectionRay` 中对所有雨天积水区及平滑湿柏油（`puddleFrac >= 0.04 || (wAsphalt > 0.25 && microGrad < 0.45)`，严格保留粗糙碎石路冠 `0` 射线）开启 **28 步纵向延伸 SSR + 仅细粒度 Hi-Z 0 级保守剔除 + 3 步二分精修**（晴天保持 14 步零额外开销），确保高架路牌、树木与来车倒影不被粗粒度 Hi-Z 误跳过；并将湿路面雨天 `rainGiAtten` 下调至 `0.22..0.50`、放高 `wetSSRScale (2.25)` 与 `puddleSkyW (0.28)` 对比度；
     - 在 [stage3_gi.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/stage3_gi.cpp) 提升天气切换日志上限并在捕捉 `24f840f1` 时打印实机 `planarT0` 分辨率与格式供定位。
- **RTX 4070 实机验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`43/43` HLSL 全通过**（含 `337e268a`）；`[1]`~`[7]` 全 PASS；
  - **`[6I]` 新增雨天 28 步纵向高架绿牌 SSR 专项测试**：`ssrRGB=(0.169, 3.916, 0.296, conf=1.00)`，成片绿牌倒影 **`compG/R = 16.81x`**（门槛 `>=1.45x`），`0 NaN`；
  - **`[6J]` 新增驾驶室零格纹平滑度 + `337e268a` 像素一致性守卫**：均一皮革方向盘相邻像素最大亮度差 **`0.00049`**（`<0.002`），`337e268a` vs `79a2a2f2` 最大 RGB 差值 **`0.000000`**（零误差，`<0.002`）；
  - **`[6G]`**：`DryAsphalt=0.0000` | `ModPuddle=3.4173` | `CityPuddle=2.0593` | `DampCrown=0.0602` | `WetConc/Grass/Yellow=0.0000` | `DarkScania=0.0202` | `TreePuddle G/R=1.26x`；
  - **`[6H]`** `24f840f1` 绿牌平面倒影：`G/R = 3.01x`；全 10 调试视图 `0 NaN`；帧耗时 **`5.55 ms/帧`（~180 FPS GPU 预算）**。

---

## V19.7 — 彻底修复雨天路面平面倒影消失（`t9.xy` 历史 Swizzle Bug + 灰雾遮罩）& 接入雨滴湿风挡 `def.tonemap` (`fafa556a` + `t15/s15`)（2026-12-19）
**备份基线**：改动前已完整备份 V19.6 至 `backups/v19_6_pre_v19_7_rain_refl/`。
- **实机抓帧 + 原版 DXBC 反汇编彻底破案（修复 3 项深层 Bug）**：
  1. **修复 `24f840f1` 采样法线涟漪贴图 `t9.zx -> t9.xy` 的历史级 Bug（自 V10 起完全抹掉 `g_planarRefl` 高速路牌/树木/栏杆倒影）**：
     - 核对 ETS2 1.62 原版 `24f840f1` DXBC 反汇编第 128 行 `sample_l_indexable r0.yz, ..., t9.zxyw, s0, 0`（目标掩码 `.yz` 取 `.zxyw` 槽位 1/2 = **`t9.x, t9.y`**）。
     - 此前所有分支的 `24f840f1` 错写成 `.zx`，把法线贴图恒接近 `1.0` 的 Z 分量送进 `ripple.x`，导致 `reflUV.x = min(ripple.x * cb0[8].z + i.uv0.x, cb0[1].z)` 把全屏每像素几乎全钳死到最右边缘 `u = 1.0`，直接把 `g_planarRefl`（`t0`）里的高速路绿牌、树木、来车倒影全部抹为 `0.0%`！现已同时在 `ripN`（[24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/24f840f1-e1e252f6-55862bd2-9b53d1c9.hlsl)）修正为 `.xy`。
  2. **清理平直湿地上的模糊灰雾层 & 修正高光泽 DLC 柏油路面误判**：
     - 在 `24f840f1` 中提前计算 `planarWeight`，当路面对齐反射平面（`planarWeight ≈ 1.0`）时用 `(1.0 - planarWeight * 0.92)` 抑制模糊 `wetEnvCol` 灰蒙层，并保持原版 `wetGrazingDim` 掠射压暗，让真实 `g_planarRefl` 绿牌/树影清晰浮出；斜坡公路（`planarWeight -> 0`）仍保留完整立方体环境反射与碎石微闪；
     - 在 `ClassifyGroundMaterial` 与 [stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl) 的 `ClassifySurfaceMaterial` 中为人行道地砖 `wTile / paverTile` 增加亮度门槛（`lum 0.22..0.34`）并放宽 `lowGlossMineral` 高光门槛，防止较高反光的高速路深色沥青被误拒跟踪；对真实积水 `nativePlanar` 抬高 Stage-3 防压暗（`0.72..0.92`）与零灰雾抑制（`0.08`）。
  3. **覆盖第 4 个雨天湿风挡 `def.tonemap` 变体 `fafa556a` + 将 Tony McMapface 48³ LUT 整体迁至 `t15 / s15`**：
     - 实机日志证实雨天开启时引擎切换为未覆盖变体 **`fafa556a-5e4a7458-c6e8b2bd-0e7c5f7c`**（雨滴折射 + 8-tap Karis 湿玻璃模糊），导致高速绿牌泛白发淡。新增 [fafa556a-5e4a7458-c6e8b2bd-0e7c5f7c.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/fafa556a-5e4a7458-c6e8b2bd-0e7c5f7c.hlsl) 完整还原湿风挡折射/8-Tap Karis 模糊与 `cb0[12].w` AA 并接入 Tony 48³ LUT；
     - 因 `fafa556a` 原生占用了 `t14`（`g_albedoAO`），在 [d3d11_hooks.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/d3d11_hooks.cpp) 与全部 4 个 `def.tonemap` Override（`79a2a2f2` / `4b560ac1` / `9fcad288` / `fafa556a`）统一将 Tony LUT 迁移至 **`t15 / s15`**；同时柔和抑制阴雨天室外 `giAdd`（`0.56x`）与 `overcastBoost` 底亮（`0.82 -> 0.72`），还原深沉自然的公路绿牌与雨林色彩。
  - **额外排查记录**：检查游戏目录日志发现此前实机截图加载的是旧版 V19.4-DS `dxgi.dll`（`3,398,144 B`），本次全部 12 个 Overrides 已重新内嵌至最新 `build\dxgi.dll`（`3,434,496 B`）。
- **RTX 4070 实机验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`42/42` HLSL 全通过**（含新增 `fafa556a`）；`[1]`~`[7]` 全 PASS；
  - 新增 **`[6H]` 实机 `24f840f1` 绿牌平面倒影专项测试**：`RGB=(0.0760, 0.2166, 0.0866)`，**`G/R = 2.85x`**（`PASS >= 1.80x`，`NaNs = 0`），彻底验证 `t9.xy` 取样与去灰雾生效；
  - `[6C]` 车底接触影 **`6.29x`**；`[6F]` 放大低头驾驶室反差 **`7.57x`**；`[6G]` `DryAsphalt=0.0000` / `ModPuddle=2.8022` / `CityPuddle=1.1885` / 绿树水洼 **`G/R=1.35x`** / 深紫 Scania **`0.0202`**；全 10 调试视图 `0 NaN`；帧耗时 **`4.67 ms/帧`（~214 FPS 预算）**。

---

## V19.6 — 修复中键放大/转视角内饰光泽丢失 + 满血雨天积水倒影 + 全量 Overrides 内嵌防旧盘劫持（2026-12-18）
**备份基线**：改动前已完整备份 V19.5 至 `backups/v19_5_pre_v19_6_zoom_puddles/`（58 个文件）。
- **实机日志抓因与 3 项关键修复**：
  1. **修复中键放大/转视角后驾驶室真皮光泽消失 + 锁定新增缩放 Tonemap 变体 `9fcad288`**：
     - 抓因确认 `open_lighting.log`：在驾驶室按鼠标中键放大/低头看地板与座椅时（`worldUp.z ≈ +0.53`），① ETS2 1.62 切到了未覆盖的新 `def.tonemap` 变体 **`9fcad288-3169f75e-c958c31b-ee8db8c5`**（带 `g_glareMask` `t3 * cb0[12].yzw`）；② 无天空入镜导致 `actualAvgLum` 骤降（`1.44 -> 0.208`），使 `daylightMask` 坍塌、`normScale` 暴涨反压 `screenProtect`，并令未按 `normScale` 缩放的 `cabinSpec` 被末尾 `invNormScale` 等比压扁，同时长程 `SSGI` `shapedSkyVis` 因窗户出画而掉落。
     - 修复：新增 [9fcad288-3169f75e-c958c31b-ee8db8c5.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/9fcad288-3169f75e-c958c31b-ee8db8c5.hlsl)（保留原版耀斑并接入 Tony 48³ LUT）与 `m_mainTonemapZoomPS` 注册；改用太阳高度角锚定 `sunDayMask`、`cabNormMul = clamp(normScale, 0.45, 4.5)` 曝光补偿、`localCabVis` 局部 XeGTAO 弯曲法线、`UE5` 天空亮度兜底以及正交世界水平三窗基底。
  2. **全量 `overrides_ets2_162/*.hlsl` 内嵌进 DLL + 编译时间戳防旧盘文件劫持**：
     - 修复此前游戏目录遗留旧版 `.hlsl` 会静默覆盖新版 DLL 逻辑的问题：`gen_embedded_shaders.py` 现同步生成带 UTC `kEmbeddedBuildFileTime` 的 `src/embedded_overrides.h`（共 11 个 Override），`ShaderTracker` 与 `Stage3GI` 仅当磁盘 `.hlsl` **严格晚于 DLL 编译时间（> 2 秒，保留 `F9` 实时热改工作流）** 时才读取磁盘文件，否则强制使用 DLL 内最新代码。
  3. **满血升级雨天原生 + 有机积水倒影与斜坡路面镜面反光（`24f840f1` + `stage3_gi_ssr.hlsl`）**：
     - 放宽白标线/水泥亮面门限（`0.24 -> 0.36/0.30`），防止浅灰市区沥青路面（`lum 0.22..0.34`）被误剔除 `gAsphalt` 与 `g_planarRefl`；
     - 在世界水平坐标 `worldXZ` 注入有机宏观车辙水洼（深度 CHARCOAL `0.38x` 吸光托起锐利 `planarCol` 倒影）并恢复斜坡道路 `g_envCube` 镜面反光（`0.28 -> 0.85`, mip `0.35`）；粗石子路冠保持 0 SSR 颗粒质感。
- **RTX 4070 实机验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - **`41/41` HLSL 全通过**（含新增 `9fcad288`）；`[1]`~`[7]` 全 PASS；
  - `[6F]` 正常视角 `+Z` 真皮方向盘 `0.0776`（`5.39x`）；新增**无天空低头 `+32°` 放大驾驶室**守卫实测 `+Z` 方向盘 `0.1289` vs 缝隙 `0.0170`（立体反差 **`7.57x`**）；
  - `[6G]` 干柏油 / 粗潮路冠 / 湿水泥 / 湿草地 / 黄标线 SSR 全 **`0.0000`**；中等积水(`0.27`) **`2.8030`**、浅灰市区路面水洼(`0.17`) **`1.1840`**；深紫 Scania `0.0202 <= 0.10`；绿树水洼 `G/R = 1.32x`；全 10 调试视图 `0 NaN`。

---

## V19.5 — 彻底根治“纸盒子”发灰误判 + 满血恢复雨天原生树影水洼 + 深邃车底接触影（2026-12-18）
**备份基线**：改动前已完整备份 V19.4 至 `backups/v19_4_pre_v19_5_fix/`。
- **实机对比抓因与根治（修复 V19.4 的 3 项严重退化）**：
  1. **彻底根治深色车漆变“纸盒子”与轮毂发闷（`ClassifySurfaceMaterial` + `PS_CompositeStage3HDR`）**：
     - 根因：V19.4 使用线性空间**绝对色差** `albChroma = max - min < 0.04` 判别金属，把深紫色 Scania 驾驶室/挡泥板（线性反射率仅 `~0.025, 0.010, 0.035`）误判为 `wMetal = 1.0`，向正面灌入大量平淡天光 `analIBL`（`metalFres ~ 0.62`）并用 `energySub` 抹掉了 ETS2 原生清晰的贴图明暗与银色钢圈环境高光；`paintBaseSheen` 也对正面漆面加了平淡散射。
     - 修复：改用色度比例 `relChroma = (albMax - albMin) / max(albMax, 1e-4)` 与高亮中性白底门槛（`albedoLum > 0.15 && relChroma < 0.20`），深色有色车漆 `wMetal` 恒为 `0`；彻底删除 `paintBaseSheen`，并且**禁止向车身/轮毂正视角（`N·V≈1`）注入解析 `analIBL`**，仅保留高次掠射边缘（`pow(f1, 4.4)` / `pow(f1, 3.2)`），100% 保留 ETS2 Stage-2 清晰车漆反差与真实 SSR 反射。
  2. **满血恢复雨天路边水洼树影与实测地面门控（`24f840f1` + `stage3_gi_ssr.hlsl`）**：
     - 吸收 DeepSeek 兄弟分支 V19.4-DS 对 1.62 `base.scs` 的实测（`ClassifyGroundMaterial`）：线性草地 `g/(r+b)` 归一化绿度门控、白/黄路面标线抗压暗/零反射保护、人行道地砖 (`shininess ~ 65`) 保护、世界对齐 `ViewToWorld(viewPos).xz` 雨滴水波（转视角纹理不漂移）。
     - 修复 `24f840f1` 中 `shadowOccl` 与 `wetDarken` 对开放路面原生 `g_planarRefl` 树影水洼的过度削弱，以及 Stage-3 `0.58x` 二次压暗+灰雾 `wetSkyCol` 覆盖原生倒影的问题（新增 `nativePlanar` 识别，保持水洼内树影鲜活，同时以 `smoothstep(0.14, 0.50, bakedAO)` 严格保护 NPC 车底 `6.24x` 接触暗影不漏光）。
     - 放宽真实水洼 `realPuddle = smoothstep(0.04, 0.40, puddleRaw)` 触发灵敏度，同时将无水洼微潮路冠控制在 `<= 0.11`（不跨越 `0.16` SSR 早退线，继续保持 0 射线粗糙湿颗粒感）。
  3. **恢复晴天卡车车底与轮胎深邃接触影**：
     - 收紧 `occFloor`（车底 `0.15`），并引入 `contactProtect = 1.0 - underCarTight * 0.72` 与 `bakedAO / shapedSkyVis` 衰减约束，防止 `giAdd` 与 `hemiBounce` 把紧贴地面的黑色接触影灌灰。
- **RTX 4070 实机验证（`2560×1600`，`test_v14_sspt_svgf.exe`）**：
  - `40/40` 着色器全绿；`[1]`~`[7]` 全 PASS；
  - `[6G]` 升级守卫：`DryAsphalt SSR = 0.0000`、`WetConc = 0.0000`、`WetGrass = 0.0000`、`WetYellow = 0.0000`、`ModPuddle(0.27) = 2.9732`（且绿树水洼 `G/R = 1.35x` 鲜活保留）、`Dark Purple Scania Lum = 0.0203 <= 0.10`（彻底杜绝纸盒子）；
  - `[6C]` 雨天车底阴影深度 `6.24x`；全 10 调试视图 `0 NaN`；帧耗时 **`3.86 ms/帧`（~259 FPS GPU 预算）**。

---

## V19.4 — 基于物理的多材质 PBR 分类器 + 零带宽 L1 微表面细节合成 + 材质感知 SSR 零射线早退（2026-12-18）
**备份基线**：改动前已完整备份 V19.3 至 `backups/v19_3_pre_pbr_materials/`。
- **核心理念与性能优化**：不再对所有路面/材质一刀切加反光；利用欧卡现有 G-Buffer（法线 `worldNY` + 线性 `albedo` 色度/亮度 + `specColor` + `shininess` + 积水 `wetRaw`）与零额外贴图的 **75m 门控 L1 邻域微表面细节合成 + 世界 XZ 宏观磨损破裂场（`EvalRoadMacroBreakup`）**，区分六类物理材质并精准裁掉无效光线预算：
  1. **干燥柏油路面 (`wAsphalt`)**：**0 条 SSR 射线早退** + `roughness 0.85..0.96` 粗骨料消光底子 + Oren-Nayar 散射 + 宏观车辙破裂弱天光掠射 + 72m 内孤立阳光碎石微闪，彻底告别“干路像玻璃”。
  2. **雨天分层湿路（3 区分级）**：深水坑（`puddleFrac` -> 同心圆水波 + 纵拉 SSR + IOR 1.333 菲涅尔，且车底受 `bakedAO^2.2 * skyVis^1.8` 严格护影）vs 湿润粗糙路冠（**0 条 SSR 射线**，改用多孔炭黑吸水 + 湿石子微闪 + 粗面高散射天光）。
  3. **水泥/混凝土/隔离墩 (`wConcrete`)**：75m 内 Oren-Nayar 矿物颗粒空腔微反差；晴雨皆不追 SSR 射线（仅多孔吸水变暗 `0.78~0.88x`，绝不变玻璃）。
  4. **裸露镀铬/拉丝金属 (`wMetal`)**：高正视导电体菲涅尔 `F0`（正对相机视角也有强烈金属镜面反射，拉丝表面受微表面梯度调制）vs **汽车漆面清漆 (`wClearcoat`)**：保留无色绝缘体双层清漆 + 深色底漆色彩。
  5. **植被 (`wFoliage`)**：`0` 条 SSR 射线早退。
- **RTX 4070 实机验证（`2560×1600`）**：`40/40` 着色器全绿；新增 `[6G]` 验证 `Dry Asphalt SSR = 0.0000`、`Rainy Puddle = 1.8393` vs `Damp Crown = 0.0760`（仅 4.1%）、`Wet Concrete = 0.0000`、`Head-On Bare Chrome / Matte Concrete Wall = 2.03x`；全 10 调试视图 `0 NaN`；帧耗时 **`4.58 ms/帧`（~218 FPS 预算）**。

---

## V19.3 — 通用湿风挡/多变体 `def.tonemap` 自动挂钩 + 驾驶室三窗真皮立体光影修复（2026-12-15）
**备份基线**：改动前已备份 V19.2 至 `backups/v19_2_pre_wet_tonemap/`。
- **实机抓帧根因破案**：结合实机日志与 5,033 Pass 帧转储确认：① 挡风玻璃干燥时（`14:00`），ETS2 走标准 `79a2a2f2` (`2560×3200 fmt=29`)，Intel XeGTAO 3D 弯曲法线已能精准雕刻方向盘、沃尔沃车标、按键缝隙与电子镜框；② 当挡风玻璃残留雨滴时，欧卡 1.62 会切至未硬编码的额外 `def.tonemap` 变体哈希，导致绕过 Stage-3；③ 驾驶室此前 `sideWinDir` 的 Z 分量为 `-0.35`（背离朝向 `+Z` 驾驶员的方向盘正面），令方向盘真皮与中控几乎吃不到侧窗柔光。
- **架构修复**：
  1. **通用 `def.tonemap` 目标自动检测与零盲区挂钩**：在 `OMSetRenderTargets` 零开销窗口检测与主场景同尺寸的 SDR/sRGB 输出目标（全帧 5,033 Draw 中唯一命中），自动扫描 `t0..t3` 线性 HDR 输入槽位执行 Stage-3 V19，并在首次命中未知变体时自动晋升为无锁快路径且导出 `auto_tonemap_ps_*.asm`；同步纳入 `747b5579` 合成通道防漏捕。
  2. **真实三窗驾驶室柔光箱 + XeGTAO 弯曲法线塑形**：修复左/右车窗方向至 `+Z` 侧后方（`sideWinDir=(-0.78,+0.46,+0.42)`、`passWinDir=(+0.72,+0.46,+0.52)`），使半程向量精准掠过深炭灰真皮方向盘弧面与镀铬车标，同时按键缝隙与脚坑保持 `4.23x` 深邃丝绒立体反差。
- **RTX 4070 实机验证（`2560×1600`）**：`40/40` 着色器全绿，新增 `[6F]` 验证 `+Z` 真皮方向盘亮度 `0.0626`（原 `0.023`）vs 缝隙 `0.0148`（立体反差 **`4.23x`**），全 10 调试视图 `0 NaN`，帧耗时 **`4.23 ms/帧`（~236 FPS 预算）**。

---

## V19.2 — 根治第一视角驾驶室 Stage-3 被电子后视镜与雨天双通道冲掉的世纪大 Bug（2026-12-14）
**备份基线**：改动前已备份 V19.1 至 `backups/v19_1_pre_cabin_fix/`。
- **核心发现**：在沃尔沃 FH Aero 第一视角直视前方时，ETS2 1.62 会同时渲染：① `>=1024` 分辨率的电子后视镜 Pass，② 雨天车外湿合成 `24f840f1` + 车内干合成 `6c5eb047` 双通道。旧版 `CaptureGBufferAtMainCompose` 会被小尺寸电子后视镜覆盖 `m_capW/m_capH`，或被车内 `6c5eb047` 清空 `m_hasCapturedCB`，导致第一视角整帧跳过 Stage-3（只有探出头时电子后视镜出视野才生效！）。
- **修复**：新增最大主场景分辨率锁（拒绝小于主画面的电子后视镜覆写），并在同分辨率 `6c5eb047` 车内干合成通道保留 `24f840f1` 捕获的 CB0 与环境贴图、同时刷新含驾驶室几何的 G-Buffer；同步修复深炭灰真皮线性空间 `albedoLum` 阈值（`0.006..0.026`）释放 XeGTAO 弯曲法线驾驶室立体塑形。
- **RTX 4070 回归新增 `[6E]`**：模拟 `2560×1600` 雨天车外 + 车内干合成 + `1024×1024` 电子后视镜，实测 `mirrorSkipped=1 | mainCabinExecuted=1` 全绿通过。

---

## V19 — 三大开源 AAA 实时渲染新技术落地：Tony McMapface 48³ 3D LUT + UE5 物理大气 4-LUT + Intel XeGTAO 弯曲法线 & Therrien 2023 32位位掩码 GI（2026-12-14）
**备份基线**：改动前已完整备份 V18 至 `backups/v18_cb0_fixed/`。

### 真正接入的 3 项 MIT 开源 AAA 图形新技术（100% 原生 DX11 Compute Shader + 3D Texture）
1. **官方 MIT Tony McMapface `48×48×48` 3D LUT 感知色调映射（`h3r2tic/tony-mc-mapface`）**：
   - 完整集成官方 `tony_mc_mapface.dds`（`DXGI_FORMAT_R9G9B9E5_SHAREDEXP`，内嵌至 `src/embedded_tony_lut.h`），以 `ID3D11Texture3D` 绑定至 `def.tonemap` (`4b560ac1` & `79a2a2f2`) 的 `register(t14)` + `s14`。
   - 取代手写 AgX 曲线（菜单支持一键实时切换 Tony 3D LUT / 电影 AgX 对比），以人眼 Helmholtz–Kohlrausch 与 Bezold–Brücke 感知模型实现高光自然柔顺退饱和与实拍相机色彩保真。
2. **UE5 Hillaire（EGSR 2020）物理大气 4-LUT + `32×32×32` 3D 体积空气透视表（`shaders/ue5_atmosphere.hlsl`, `cs_5_0`）**：
   - GPU 端零延迟驱动 4 张真实物理查找表：`256×64` 弯曲地球瑞利+米氏+臭氧透射率 LUT（启动预计算一次）、`32×32` 64 方向斐波那契球面无限阶多重散射 LUT（启动预计算一次）、`192×108` 非线性纬度实时天空视图 LUT、`32×32×32` 视锥对齐 `RWTexture3D` 空气透视体积表。
   - 彻底替代手写距离雾公式，PASS 8 单次硬件三线性 `Texture3D.SampleLevel`（`t16`）即可输出晴天高山物理空气层次与雨天银白水汽山雾，同时驱动车外阴影与驾驶室天光色彩。
3. **Intel XeGTAO 弯曲法线（Bent Normals）+ Therrien 2023 32 位有限厚度 Visibility Bitmask GI（`shaders/xegtao_vbgi.hlsl`, `cs_5_0`）**：
   - 采用 Intel XeGTAO `64×64` 希尔伯特空间填充曲线 + R2 时空低差异噪声，并将每条切片半球划分为 `uint` 32 位有限厚度可见性位掩码（驾驶室内 `0.14m` 精细厚度、室外 `1.35m` 有限厚度 + `NdotL > 0.04` 切平面共面防自遮蔽）。
   - 消除电线杆/护栏/后视镜的无限厚度脏黑光晕，同时输出经边保持双边降噪的 **3D 弯曲法线（`m_bentNormal`, `t13`）**，驱动驾驶室真皮内饰方向性天光锥遮蔽与车外半球间接光照。
- **Home 菜单新增**：V19 三大开源技术一键实时对比开关，以及 Debug View `8: XeGTAO 3D 弯曲法线`、`9: UE5 32³ 3D 物理大气`。

### RTX 4070 实机硬核验证（`2560×1600`）
- `40/40` 着色器编译通过（含全部 6 个新 `cs_5_0` 计算着色器）
- **硬件就绪状态**：`Tony48^3=1 | UE5_4LUT=1 | XeGTAO_VBGI=1`，2MB 环形 CB0 `extFrustumOK=1, cabFrustumOK=1`
- **质量与稳定性**：VBGI 红墙溢色 `10.51x`、XeGTAO 弯曲法线长度 `0.997`、高速运动频闪降至 **`0.00048`**（较 V18 再稳 3 倍）、轻雨车底阴影 `3.60x`、全 10 个调试视图（0~9）`0 NaN`
- **显卡实测耗时**：**`3.73 ms/帧`（~268 FPS 预算，上齐三大 AAA 技术反而比 V18 的 `3.89 ms` 更快！）**

---

## V18 — 彻底修复 Stage-3 失灵 + 真皮内饰重构 + 动态同心雨滴水波（2026-12-14）
**备份基线**：改动前已完整备份 V17 至 `backups/v17_weather3x/`。

### 重大根因修复
- **修复 V16.2/V17 导致整个 Stage-3 在游戏内 100% 失效的致命 D3D11 Bug**：
  - 根因：V16.2 引入的 `CopySubresourceRegion` 带 `pSrcBox` 拷贝欧卡 2 MB `D3D11_USAGE_DYNAMIC` 环形 CB0 被 D3D11 驱动静默丢弃，导致 `ets_cb0` 全 0、`HasValidETS2Frustum()` 恒为 `false`，整个 Stage-3 被跳过。
  - 修复：恢复完整 `CopyResource` + `PSSetConstantBuffers1` 原偏移绑定（4070 仅 ~8 μs）；并在自动化测试中升级为真实 **2 MB 动态环形缓冲（`FirstConst=256`）** 回归守卫。
- **新增 Dual-CB 双重捕获（`b1` + `b2`）**：当晴天同时触发 `24f840f1` 与 `99d7c8e7` 时，同时保留实时雨量与实时太阳方向，防止太阳软影、丁达尔光柱和云影被误关。
- **新增菜单与日志实时自检**：Home 菜单直接显示 `路径追踪已锁定 | 实时雨量 | 驾驶室占比`，日志按天气/视角切换输出 `frustumOK / rain / cabin / dualCB`。

### 画质重构
- **第一视角汽车真皮内饰重构**：
  - 新增 `CabinRatio` 自动检测与**挡风玻璃外抗过曝动态范围压肩**，解决进入驾驶室后欧卡自带自动曝光把窗外路面拉成惨白的问题。
  - 结束 V14.1 以来“车内高光一刀切归零导致的死板灰塑料感”，实装**深缝隙明暗塑形 + 双车窗柔光箱 + `roughness=0.46` 半哑光荔枝纹真皮 GGX 包络光 + 车标/镀铬金属高光恢复**（同时 100% RGBE 掩码保护仪表与导航屏）。
- **雨天同心圆雨滴水波与即时湿路面**：
  - 新增按真实秒数驱动的**双层世界朝向锁定同心圆雨滴溅射涟漪**（`EvalRaindropRipples`），同时折射 SSR 倒影与天空反射。
  - 放宽雨量响应阈值，轻/中雨即可即时呈现车辙湿带、2.55× 纵向拉长路牌/来车倒影、粗石子微闪与 4.01× 车底接触影。

### RTX 4070 实测（`2560×1600`）
- `34/34` 着色器编译通过 | 2MB 环形缓冲 `extFrustumOK=1, cabFrustumOK=1` | 轻雨 SSR=`0.5141`、车底暗度 `4.01x` | GPU 耗时 **`3.89 ms/帧`（~257 FPS 预算）**。

---

## V17 — Weather 3.x 实拍色彩校准 + 纵向湿路倒影 + 天气自适应山雾（2026-12-14）
**备份**：`backups/v17_weather3x/`（改前备份 `backups/v16_2_high_fps/`）。
- 引入对标实拍行车记录仪 / 索尼 FX6 的 6000K–6200K 中性冷白日光、选择性绿/黄降饱和（将荧光草坪拉回欧式低饱和橄榄绿）与 `-11.35..+4.45 EV` AgX 窗口。
- 降低人为蓝天染色，92% 尊重 Weather 3.x 8K 实拍天空盒，并抬亮远山背后地平线空气感。
- 在 `PS_DenoiseBilateralV` 实现雨天 2.55× 各向异性纵向拉伸湿路面倒影，并新增离散邻像素沥青粗石子微闪（替换分支内 `ddx/ddy`）。
- 区分晴天淡蓝远山雾与雨天银白水汽山雾，并封堵湿路 SSR 向 NPC 车底的漏光（车底暗度由 `2.22x` 提至 `4.00x`）。
- *已知遗留问题（已于 V18 修复）*：继承了 V16.2 的 `CopySubresourceRegion` CB0 静默失败 Bug，导致游戏内 Stage-3 未生效。

---

## V16.2 — 全管线 Bug 审计与高帧率极致优化（2026-12-14）
**备份**：`backups/v16_2_high_fps/`。
- 修复 5 项实机 Bug：接通晴天 `6c5eb047` 未生效的 `s2ContactAO`、为雨天 `24f840f1` 补全分屏对比、删除未使用的死渲染目标（`m_hiZDepth[2]`/`m_halfSpecGloss`/`m_volClouds`）、按天气/开关在 CPU 端跳过无效 SSR/阴影/光柱 Pass、跳过干柏油路面无效 SSR 光线。
- 7 项 GPU 性能优化：默认关闭 `enableCAS` 消除 Stage-1 Present 全屏拷贝、SSPT 调整为 `6×9` 步 + 1-tap 多反弹、SVGF 精简为 2 级 A-Trous（`step=1,3`）、PASS 8 复用 PASS 0 缓存天空球省去每帧 2460 万次纹理采样、4-tap 晕光。
- RTX 4070 耗时由 `4.15 ms` 降至 `3.46 ms/帧`（但引入了 CB0 `CopySubresourceRegion` 兼容性退化，已于 V18 修复）。

---

## V16 / V16.1 — 物理光比重构与抗黑死修复（2026-12-14）
**备份**：`backups/v16_dark_overhaul/`、`backups/v16_1_luminous_daylight/`。
- **V16**：首次尝试大幅拉开白天晴天日光反差与 `-9.50 EV` AgX；实机反馈 5 层暗化叠加导致深紫沃尔沃车头、天空和干路面严重黑死。
- **V16.1**：紧急回校全部 5 处过暗层（`-11.30 EV` AgX、保亮度蓝天 `1.17x`、`s2AmbientFill=0.62`、车漆底光 `>=0.68`、自然云影 `0.61x..1.12x`），并在 GPU 自动化测试中加入**抗黑死守卫与明亮天空盒守卫**。

---

## V15 / V15.1 — 地球锁定流动云影与原版天空盒保留（2026-12-14）
**备份**：`backups/v15_volumetric_clouds/`、`backups/v15_1_earth_cloud_shadows/`。
- **V15**：初版 3D 体积云叠加在天空并投射云影；实机发现覆盖原版天空贴图且因依赖 `1d656a5d` 树木局部 CB 导致转视角云影乱飘。
- **V15.1**：彻底移除假天空云层（100% 保留原版/Mod 天空盒），改用严格视角旋转不变的 `(worldUp, sunDir)` 地球锁定坐标系投射地形云影；RTX 4070 实测同时 `Yaw +35° + Pitch -14°` 漂移 **`0.00000`**。

---

## V14 ~ V14.3 — 纯 DX11 时域路径追踪（ReSTIR SSPT + SVGF）与雨天反光阴影演进（2026-12-14）
**备份**：`backups/v14.1/`、`backups/v14_2_sspt_svgf_rain/`、`backups/v14_3_wet_rain_shadows/`。
- **V14**：放弃不稳定的 DX11->DX12 跨桥硬件光追，全面转向**纯 DX11 ReSTIR SSPT 多反弹间接光 + NVIDIA SVGF 时空降噪 + Hi-Z 深度金字塔**。
- **V14.1**：消除高速移动红蓝频闪与内饰抹油感（引入精确 RGBE 仪表屏保护）。
- **V14.2**：打通白天雨天 `24f840f1` 湿路面识别、天空倒影与微涟漪。
- **V14.3**：解决雨天路面像“五面蓝玻璃”和 NPC 车辆阴影消失的问题，建立 `pow(bakedAO, 2.2) * pow(shapedSkyVis, 1.8)` 车底强阴影保护。

---

## V10 ~ V13 — 实验性跨桥硬件光追 DXR 1.1 探索（已弃用）
**备份**：`backups/v10_true_pbr/`、`backups/v12_dxr_gold/`。
- 通过拦截 ETS2 几何顶点并在 DX12 侧构建 BLAS/TLAS 与 Inline RayQuery（`dxr_raytrace.hlsl`）实现了原型硬件光追。
- 实机长途驾驶切换城市时因 DX11/DX12 跨桥同步与动态几何重建导致严重掉帧（10 FPS）及卡死；最终在 V14 决策回归稳定高效的纯 DX11 路线（代码保留于 `src/dxr_engine.cpp`，默认关闭）。

---

## V1 ~ V8.1 — 项目立项、ETS2 1.62 管线逆向与三阶段雏形
**备份**：`backups/v4_exterior_gold/`、`backups/v5_cabin_dry_fix/`、`backups/v6_godrays/`、`backups/v7_1_verified/`、`backups/v8_1_legend/`。
- 完成零 Visual Studio 的 LLVM-MinGW `dxgi.dll` + `dinput8.dll` 构建体系与 Dear ImGui 简体中文交互菜单（修复重复开关失灵、鼠标接管、Alt+F4 进程残留问题）。
- 完成 ETS2 1.62 渲染 Pass 抓帧逆向，定位并替换全部 10 个核心延迟光照/大气雾/植被/Tonemap 着色器。
- 初版接入 Stage-3 帧中段 Linear HDR 屏幕空间 GI、SSR、丁达尔体积光、24 小时自动光影曲线及多氛围预设（含血月等主题）。
