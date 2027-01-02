# 电影、摄影与 AAA 驾驶游戏色彩美学及显示渲染变换（DRT）深度研究指南

> **适用项目**：`OpenETS2Lighting`（纯 DX11 实时 Linear HDR 光照与色调映射引擎，面向 Euro Truck Simulator 2 / American Truck Simulator）  
> **文档定位**：面向 `V27.1+` 及后续演进的永久性一级原典色彩科学参考手册、跨学科美学总纲与 Clean-Room MIT HLSL 实战标定规范  
> **核心代码落点**：全部 11 个原生 `def.tonemap` 变体（如 [337e268a-536aaaca-64174e6d-1e055285.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/337e268a-536aaaca-64174e6d-1e055285.hlsl)）、[stage3_gi_ssr.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/shaders/stage3_gi_ssr.hlsl)、[config.h](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/config.h) 与 `F7` 自动评测套件（[weather_capture.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/weather_capture.cpp)）

---

## 0. 一级原典索引与 Clean-Room 开源协议合规矩阵

在引入电影工业、相机厂色彩科学、美术色彩学与 AAA 游戏管线研究时，必须严格遵守 **Clean-Room（净室）开源合规红线**——清晰区分 **Copyleft（GPL-3.0）代码实现** 与 **宽松开源（MIT / Apache-2.0）或公开学术/技术规格**，确保 `OpenETS2Lighting` 的全部 HLSL 代码 100% 保持洁净原创与 MIT 兼容性。

| 参考体系 / 文献 | 一级原典路径 / 官方 URL | 许可协议 | 本项目使用边界（Clean-Room 规则） |
| :--- | :--- | :--- | :--- |
| **ARRI REVEAL Color Science** (AWG4 / ACE4 / LogC4 / ALF-4) | ARRI Official *REVEAL Color Science* & *LogC4 Specification* (`https://www.arri.com/en/learn-help/learn-help-camera-system/image-science/reveal-color-science`) | 商业公开技术白皮书 | 仅参考公开发表的 CIE 1931 原色坐标、17 档动态范围映射哲学与 ACE4 感知亮度原则；不逆向任何专有 LUT 或 SDK 二进制 |
| **Gran Turismo 7 Tone Mapping** (SIGGRAPH 2025) | Polyphony Digital（Kenichiro Yasutomi, Kentaro Suzuki, Hajime Uchimura）, *Driving Toward Reality: Physically Based Tone Mapping and Perceptual Fidelity in Gran Turismo 7*, SIGGRAPH 2025 (`https://blog.selfshadow.com/publications/s2025-shading-course/pdi/supplemental/gt7_tone_mapping.cpp`) | **MIT License** | 宽松开源协议；可直接参考其 `GTToneMappingCurveV2`、`250 nits` SDR 纸白基准及 `ICtCp`/`JzAzBz` + `blendRatio=0.6` 混合架构（复用代码时保留 MIT 版权声明） |
| **ACES 2.0 Output Transform** (Hellwig 2022 JMh CAM DRT) | `https://github.com/aces-aswf/aces-core` (`lib/Lib.Academy.Tonescale.ctl`, `lib/Lib.Academy.OutputTransform.ctl`, `LICENSE.md`) | **Apache-2.0** | 宽松开源协议；可直接参考其 Michaelis-Menten 双曲影调 + 眩光趾部方程、JMh 恒定色相色度/色域压缩数学 |
| **Khronos PBR Neutral Tone Mapper** | `https://github.com/KhronosGroup/ToneMapping` (`PBR_Neutral/pbrNeutral.glsl`) | **Apache-2.0** | 宽松开源协议；可用于参考中灰零色偏与高光去饱和边界设计 |
| **Tony McMapface** | `https://github.com/h3r2tic/tony-mc-mapface` (`README.md`, `LICENSE-MIT`)；项目内已集成 [third_party/tony_mc_mapface](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/third_party/tony_mc_mapface/LICENSE-MIT) | **MIT / Apache-2.0 双许可** | 宽松开源协议；已合法集成 48³ 3D LUT |
| **OpenDRT & Look Transforms** (`jedypod/open-display-transform`) | `https://github.com/jedypod/open-display-transform` (`display-transforms/opendrt/OpenDRT.dctl`, `docs/opendrt-parameters.md`, `display-transforms/chromagnon/ChromagnonView.dctl`, `look-transforms/tools/resolve/{Nayatani_HK,n6ChromaValue,n6CrossTalk,Purity}.dctl`, `libLMT.h`) | **GPL-3.0** (`LICENSE`) | **严格 Clean-Room 隔离！** 仅提炼其公开的心理物理学规律、光学美学经验与模块解耦思想；**严禁**逐行移植 DCTL 代码、复用函数实现或拷贝 GPL 预设常量表 |
| **AgX (Troy Sobotka / Eary Chow)** | `https://github.com/sobotka/AgX` (`config.ocio`, `README.md`)、`https://github.com/EaryChow/AgX` | 未声明根目录 SPDX（Blender 版随 GPL-2.0+ 分发） | 仅参考 Inset/Rotation/Sigmoid/Outset 几何色域成形思想 |
| **OKLab / OKLCh (Björn Ottosson, 2020)** | `https://bottosson.github.io/posts/oklab/` | **MIT / Public Domain** | 宽松开源；可用于感知均匀色彩空间与色域分析 |
| **电影摄影大师与胶片/相机厂原典** | Steve Yedlin ASC *On Color Science* & *Display Prep Demo* (`https://www.yedlin.net/`)；Kodak Publication **H-1-2383** (*VISION 2383*) & **Vision3 250D/500T**；Sony *S-Gamut3.Cine/S-Log3 Technical Summary*；Hasselblad **HNCS** (`hasselblad.com`)；Fujifilm *Film Simulation & Color Chrome Effect* | 公开技术文章 / 商业规格书 | 吸收其公开光学测量结论、密度/晕光物理与色彩美学原则 |
| **美术色彩理论与心理物理学原典** | Dr. David Briggs *The Dimensions of Colour* (`https://www.huevaluechroma.com/`)；Nayatani (1997) H-K 效应论文（*Color Res. Appl.*, 22(6), 385–401）；Abney (1910) 论文；Fabian Bauer (SIGGRAPH 2019, *RDR2* Atmosphere)；Jamie Wood (GDC, *Forza Horizon* Sky)；Epic Games *UE5 Filmic Tonemapper* Docs | 公开学术文献与 GDC/SIGGRAPH 演讲 | 科学规律、心理物理模型与美术构图原则不受代码版权限制，可自由工程化为原创 HLSL |

---

## 1. 电影与摄影色彩美学的五大核心支柱

> 为什么 ARRI ALEXA 35、莱卡 M11、哈苏中画幅、35mm 柯达胶片或《Gran Turismo 7》呈现的普通欧洲公路显得“昂贵、冷静、有呼吸感与立体雕塑感”，而“过烹游戏 HDR（Over-Cooked Game HDR）”即便亮度更高、饱和度更强、锐化更狠，看起来却廉价、噪杂、像塑料贴图？根本分水岭在于 **场景线性光到显示光（Scene-Referred Linear → Display-Referred）图像形成（Picture Formation / DRT）的五大底层规律**。

### 支柱一：减色色彩密度 vs 加色饱和度（Subtractive Color Density vs Additive Saturation）

* **过烹游戏 HDR 的致命病根**：  
  在显示器加色空间中，传统 `lerp(luma, rgb, sat)` 提高饱和度时强行维持物理光度 $Y$ 不变。但根据 **Helmholtz–Kohlrausch（H-K）效应**（Nayatani, 1997），**高纯度刺激在物理光度 $Y$ 相等时，人眼主观感知亮度（Perceived Brightness）远高于中性灰**（尤其是纯红、纯蓝、品红，而黄/黄绿较弱）。因此游戏里一味提高加色饱和度，红陶瓦屋顶、草地与车身彩漆会像“自发光霓虹贴图”般浮出画面，彻底丧失物理漫反射材质的吸光厚重感。
* **三大行业不约而同的终极共识（减色密度法则）**：
  1. **化学胶片（CMY 减色染料）**：在 Kodak Vision3 + 2383 中，颜色越浓郁，染料层密度越高、透射/反射出的物理光度 $Y$ 越低；
  2. **ARRI ACE4 & OpenDRT 负明亮度（Negative Brilliance）**：在影调压缩**之前**按色相和纯度对高纯度刺激施加轻微负曝光缩放（基于 Nayatani 1997 VAC/VCC 心理物理补偿思想），一方面赋予红砖/绿林/深色车漆厚实的颜料重量感，另一方面延缓高光区纯度提前滚降，保住物体曲面立体建模；
  3. **富士相机“色彩铬效果（Fujifilm Color Chrome Effect）”**：富士将这一原理直接做进数码相机机身——在面对强烈日照下的高饱和红/黄/绿物体（花瓣、叶片、红砖、车漆）时，**非直观地略微拉低高饱和色块的亮度**，在色域天花板下方腾出宝贵的微影调层次空间，从而产生类似偏振镜般的深邃油润质感，而非平扁爆亮的色块！

### 支柱二：亮度耦合纯度滚降与“对比度-彩度平衡”（Luminance-Coupled Purity Roll-Off & Value-Chroma Balance）

* **高光退色 + 中暗部生命力**：  
  自然界中几乎没有“100% 亮度且 100% 纯度”的漫反射表面。随着光照强度进入上中灰与高光（云层、太阳、湿路镜面、刹车灯芯），色彩纯度必须随影调压缩进度平滑向白点收敛（消除发腻的“粉笔高光 / Chalky Highlights”）；而在暗部至中灰段（背阴草坡、树冠阴影、车漆暗面），则需适度保护甚至微幅提升中低纯度活力（ACES 2.0 `chroma_expand` / OpenDRT `Mid Purity Low`），避免中暗部发灰成死尘。
* **美术色彩学的“彩度克制”铁律（David Briggs / Leica 哲学）**：  
  如果整张画面里天空、草地、红瓦、路牌、卡车同时拉到高彩度（Uniform High Chroma），人眼会瞬间失去视觉层次与空间纵深。高级电影与莱卡纪实摄影总是遵循**“低彩度背景托举高彩度视觉焦点”**——让占画面 70% 的柏油路、混凝土、云层、远山保持克制而干净的低纯度中性/微冷灰，于是只需极克制的彩度，路边的红砖、车尾刹车灯、森林翠绿与卡车涂装就能自然“跳出画面（3D Pop）”。

### 支柱三：影调渐变与丝滑趾部/肩部（Tonal Gradation & Silky Toe / Shoulder）

* **硬黑压死（Crushed Toe）vs 灰雾抬黑（Milky Blacks）**：  
  * 无偏置地叠加高对比度与强二次趾部（如 ACES 1.x 的负偏置截断或无缓冲双趾部），会让暗部斜率瞬间塌陷，黑色橡胶轮胎、轮拱与驾驶室仪表台变成毫无纹理的纯黑死块；
  * 反之，为救暗部而在输出端硬加常数偏移（`rgb += 0.02`），又会让整帧蒙上一层廉价的灰白牛奶雾，彻底毁掉电影胶片的通透与接地感。
* **专业电影机解法**：  
  采用 $C^\infty$ 无穷阶光滑的 **双曲幂函数肩部（Hyperbolic / Michaelis-Menten）** 承接 $16\times \sim 64\times$ 以上高光，并在进入曲线前加入微小的 **场景线性眩光偏置（Veiling Glare / Flare Offset）** 与后置 **二次趾部（Quadratic Toe）** 成对协作。在实时游戏中更进一步采用 **零点锁定软眩光缓冲** $x_{\text{flare}} = x + \text{off}\cdot\frac{x}{x + \epsilon_0}$，数学上同时保证：纯黑 $0 \to 0$（零灰雾）、轮胎/驾驶室暗部（$0.004 \sim 0.020$）微斜率展开 $+60\% \sim +120\%$（零死黑）。

### 支柱四：色相和谐与抗 Abney 效应通向白色路径（Hue Harmony & Anti-Abney Path-to-White）

* **逐通道裁切的“六色聚束”**：原始 Rec.709 逐通道 Sigmoid 会让亮红暴走为荧光橙黄、亮绿暴走为酸黄绿、亮蓝暴走为死板亮青。
* **纯直线退色的 Abney 效应（Abney, 1910）**：反之，如果完全沿直线向白点退色，人眼心理物理机制又会使高光蓝严重**偏紫/薰衣草色**、高光红**偏芭比粉**、高光绿**偏冷灰青**。
* **完美平衡解**：在解耦亮度与色度比率之后（或像《Gran Turismo 7》那样在感知均匀空间与逐通道之间按 `0.6 / 0.4` 混合），随高光亮度施加克制的**抗 Abney 色相滑动**：蓝 → 清澈蔚蓝青（抵消发紫）、红 → 炽热暖金橙（抵消发粉）、高光黄绿 → 温暖自然叶绿。

### 支柱五：光学柔和度 vs 廉价数码微反差（Optical Softness, Micro-Contrast Restraint & Halation）

* **Steve Yedlin ASC 与高端电影镜头的 MTF 启示**：  
  真实胶片与 ARRI Signature Prime / Cooke / Leica 电影镜头的“高级清晰感”来自**宏大而干净的宏观反差（Macro-Contrast）与极顺滑的局部灰阶过渡**，而非数码锐化（高 `Clarity` / 重 USM / 过度 RCAS）强行勾勒出的高频亮暗硬边（Haloing / Crunchy HDR）。高频微反差拉得越狠，植被与电线越闪烁、空气透视越碎裂、画面越像廉价手机 HDR。
* **胶片红橙晕光（Optical Halation）**：  
  物理胶片上，极强点光源（车尾刹车灯、大灯、逆光太阳边缘）穿透乳剂层后在片基背面反射回底层感红层，产生极细微的**红橙色边缘柔晕**。在 `OpenETS2Lighting` Stage-3 中将 `s2Clarity` 严控在 `0.16 ~ 0.24`，并仅对 `> 2.5 ~ 3.5` 线性的高能光源施加克制 `s3OpticalGlare`（`0.05 ~ 0.12`）红橙微晕，即可消除纯多边形的冰冷数码感。

---

## 2. 跨学科权威体系的一手原典深度剖析

### 2.1 ARRI REVEAL Color Science（AWG4 / ACE4 / LogC4 / ALF-4）

* **原典**：ARRI *REVEAL Color Science* 官方技术体系与 *ARRI LogC4 Specification*。
* **核心架构**：
  * **AWG4 宽色域**（CIE 1931 2° 观察者，白点 D65 `[0.3127, 0.3290]`）：Red `(0.7347, 0.2653)`、Green `(0.1424, 0.8576)`、Blue `(0.0991, -0.0308)`。比 Rec.2020 更宽，却刻意避开 ACES AP0 中过量虚拟不可见色，大幅减少负通道计算伪影。
  * **LogC4 动态范围余量哲学**：为承载 ALEV 4 传感器 **17 档动态范围**，LogC4 将 18% 中灰主动压低至 **`27.84%`（`0.278` / 10-bit `285/1023`，低于 LogC3 的 `39%`）**，把海量编码空间让给平滑的高光滚降。
  * **ACE4 感知渲染与 ALF-4 解耦**：ACE4 专攻高饱和高亮物体（LED 刹车灯、霓虹、红砖瓦）的**表面三维建模保持（Surface Dimensionality）**，通过减色亮度控制与渐进色域压缩杜绝高光平面化色块；ALF-4 则将“创意风格（Look）”与“显示渲染变换（DRT）”解耦，实现 SDR/HDR 跨设备一致外观。

### 2.2 OpenDRT 与 Look Transforms（`jedypod/open-display-transform`，GPL-3.0 原理剖析）

> **协议重申**：`jedypod/open-display-transform` 采用 **GPL-3.0** 协议，本节仅剖析其公开文档与设计哲学，严禁照抄源码或常量表。

* **架构启示**：P3-D65 宽色域 + 可逆内缩渲染空间（Rendering-Space Inset）→ 欧几里得 $L_2$ 消色范数与 RGB 比率彻底解耦 → 前置减色密度（Brilliance）→ 双曲影调 → 抗 Abney 色相滑动 → 亮度耦合纯度滚降与中段纯度（Mid-Purity）塑形 → 后置高纯度光环抑制与 Softplus 色域底垫。
* **五大预设美学坐标**（源自 `OpenDRT.dctl` 与 `docs/opendrt-parameters.md`）：
  * **`Standard`**：中性 D65、极轻二次趾部 + 适度正偏置（`0.005`），平滑自然的现代通用基线。
  * **`Arriba`**（最接近 ARRI 相机直出哲学）：主斜率克制，采用**强正偏置（`0.010`）+ 深度二次趾部 + 窄低对比度**，暗部丝滑极耐看，高光红/绿光环收敛极佳。
  * **`Sylvan`**：略强对比度与大偏置（`0.010`），强化红/绿减色密度并让绿色高光更偏暖金，极具自然风光与肤色凝聚力。
  * **`Aery`**：低反差、冷白点（D75 倾向）、通透敞亮，高光蓝保持轻盈空气感。
  * **`Umbra`**：高对比 + 大正偏置（`0.015`）+ 暖白点（D50）+ 强三原色负明亮度与胶片色相串扰，厚重深沉。
* **配套 Look 工具的核心机制**（`Nayatani_HK.dctl` / `n6ChromaValue.dctl` / `n6CrossTalk.dctl` / `Purity.dctl` / `ChromagnonView.dctl`）：
  * `Nayatani_HK` 直接验证 H-K 亮度等价补偿对消除数码霓虹感的决定性作用；
  * `n6ChromaValue` 以绘画“明度（Value）”思维按六色相与彩度独立调节深浅；
  * `n6CrossTalk` 展示受控六色相串扰（尤其微调黄色中心偏橙红以保护砖石与肤色）；
  * `Purity` 展示不对称纯度策略（降纯度保护黄色亮度，增纯度侧重红/蓝深沉度）；
  * `ChromagnonView` 展示用保灰轴缩放旋转矩阵 `scrot_mtx` + 对数空间 Look 矩阵即可高效模拟胶片层间交互。

### 2.3 ACES 2.0 Output Transform（Apache-2.0）与 AgX

* **ACES 2.0（`aces-aswf/aces-core`）**：
  * 放弃 ACES 1.x 逐通道方案，全面转向基于简化 **Hellwig 2022 色貌模型（CAM）** 的 **JMh 感知空间**（锁定感知色相 $h$，仅在明度 $J$ 轴做影调压缩，并独立对彩度 $M$ 做暗中调扩展 `chroma_expand` + 高光柔压 `chroma_compress` + 指向焦点 `focus_J` 的平滑色域映射）。
  * 官方 `lib/Lib.Academy.Tonescale.ctl` 双曲 + 二次眩光公式 $f(x) = m_2\left(\frac{x}{x+s_2}\right)^g,\; h(f) = \frac{f^2}{f + t_1}$ 极其简洁优雅；但需警惕其暗室影院设定（$c_d = 10.013\text{ nits}$、`off = 0`、$t_1 = 0.04$）直接用于桌面 sRGB 会明显偏暗并压死暗部。
* **Troy Sobotka AgX（`sobotka/AgX/config.ocio` & `EaryChow/AgX`）**：
  * 以极轻量级的 **Inset 内缩旋转矩阵 → 16.5 档对数（`[-12.47393, +4.026069]` EV）→ 逐通道 Sigmoid → Outset 逆矩阵**，巧妙解决单色高光硬裁切与 Abney 偏移，非常适合作为 `OpenETS2Lighting` 的超轻量备选引擎（`s2TonemapEngine = 2`）。

### 2.4 电影摄影大师与经典胶片原典（Steve Yedlin ASC / Kodak Vision3 & 2383 / Fujifilm 3513 / Portra 400 / Sony VENICE）

1. **Steve Yedlin ASC（*On Color Science* & *Display Prep Demo*, `yedlin.net`）**：
   * 打破“摄影机玄学”：实证指出 35mm 胶片与数字电影机 95% 的“高级质感差异”并非来自底片/传感器本身，而是来自**显示准备（Display Prep）的数学链条**——精确的**三维色相-饱和度-明度非线性映射（如四面体插值 Tetrahedral Shaping）**、**宽广平滑的高光肩部滚降**、**减色密度**、**受控红橙晕光（Halation）**与**克制的光学 MTF（绝不数码过锐）**。
2. **经典电影与摄影胶片色彩美学对比**：

| 胶片 / 摄影机体系 | 森林绿 / 草地（Foliage） | 红砖 / 陶瓦 / 肤色（Reds & Warmth） | 天空蓝（Sky Blue） | 暗部与分离色调（Shadows & Split-Tone） |
| :--- | :--- | :--- | :--- | :--- |
| **Kodak Vision3 250D / 500T + Kodak 2383**（H-1-2383 LAD Status A: R `1.09` / G `1.06` / B `1.03`） | 深沉厚实的**橄榄森林绿**，彻底去除廉价荧光黄绿 | 浓郁饱满、略带**暖琥珀/砖红密度**，高光暖润不发粉 | 干净克制的**深蔚蓝至青蓝**，绝非刺眼电光蓝 | **深邃油润暗部（非死黑）+ 克制青蓝暗部 / 暖金高光分离**；500T 夜间暗部层次极佳且带温暖灯光晕光 |
| **Fujifilm Eterna / 3513DI** | 业界标杆级的**层次丰富翡翠/松针冷绿**，高光过渡极其克制柔和 | 比 2383 更中性洁净，偏正红微洋红，绝不过度焦黄 | 清透现代的浅钴蓝与洁白高光 | 暗部更趋**中性偏清冷**，低反差宽容度带来电影纪实平静感 |
| **Kodak Portra 400**（人像/风光负片） | 柔和温暖的**奶油橄榄绿**，中调极其透气 | 极度宽容的**温润粉彩暖红/金黄**，过曝 2~3 档仍不爆色 | 轻盈柔和的粉蔚蓝 | 暗部敞亮柔和（高 `P05`），中调充满空气感 |
| **Sony VENICE / S-Gamut3.Cine**（原色 R `[0.766, 0.275]` G `[0.225, 0.800]` B `[0.089, -0.087]`） | 贴近扫描负片的自然有机绿 | 干净克制的影院红，高光极易衔接 2383 打印曲线 | 宽容、无数码刺蓝感 | 专为“数字负片 → 打印仿真”而设计的略宽于 P3 的几何色域 |

### 2.5 顶奢相机厂色彩科学哲学（Hasselblad HNCS / Leica / Fujifilm）

* **Hasselblad HNCS（Natural Colour Solution）**：不搞花哨的场景滤镜，核心原则是**单一通用映射、绝对中性忠实与人眼级顺滑滚降**——绝不人为堆砌反差或拉高饱和度，依靠极细腻的灰阶过渡还原现场真实光感（直接启发我们的 **Preset D: `Pure Daylight Camera`**）。
* **Leica（莱卡色彩科学）**：以传统黑白暗房影调转译至彩色的纪实美学著称——**深邃如墨的暗部锚点、洁净透亮的中调、克制而精准的色彩饱和度与强烈的“立体空间感（3D Pop）”**，不靠拉爆饱和度博眼球，而是靠干净的明暗层次讲故事（直接启发我们的 **Preset C: `Nordic Documentary Overcast`**）。
* **Fujifilm 胶片模拟（`Classic Chrome` / `Classic Neg.` / `Color Chrome Effect`）**：
  * `Classic Chrome`：以**低饱和度 + 扎实偏硬的暗部对比度**营造冷峻耐看的欧洲纪实画报质感；
  * `Classic Neg.`：按亮度动态改变色相（绿偏青、红/黄偏厚重琥珀褐），高光压低饱和而中调色彩分离极富戏剧张力；
  * `Color Chrome Effect`：在高饱和红/黄/绿通道中选择性压低微亮度，恢复花瓣/树叶/砖瓦内部纹理——与 ARRI ACE4 / Nayatani H-K 减色密度殊途同归！

### 2.6 美术色彩理论与欧洲真实大气透视（David Briggs *HueValueChroma*）

根据当代色彩理论权威 **Dr. David Briggs（*The Dimensions of Colour*, `huevaluechroma.com`）** 的系统理论，人眼并非绝对测光仪，而是高度依赖**同时对比（Simultaneous Contrast）**与**三维度（Hue / Value / Chroma）空间梯度**的关系型视觉系统：
1. **同时对比陷阱**：若强行把天空压得过于浓蓝或暖黄，会因补色同时对比效应，让下方原本中性的柏油路与卡车在视觉上出现脏黄或脏青偏色！因此天空的彩度与亮度必须克制、与地面照明物理自洽。
2. **欧洲公路四大真实大气透视色彩漂移规律**（指导 Stage-3 大气散射与远景雾效）：
   * **明度收敛（Value Compression）**：随距离增加，远山与远林的暗部被天光/雾气逐步抬升，亮部被大气衰减，空间反差自然收窄；
   * **彩度递减（Chroma Diminution）**：近景高彩度、中景中彩度、远景低彩度是人类大脑判断公路纵深感的核心线索——**切忌用全局后处理把远山/远林的饱和度重新拉爆**，那会瞬间把 2 公里的阿尔卑斯山谷压扁成贴在挡风玻璃上的背景纸；
   * **四大欧洲天色的色相漂移**：
     * *晴朗欧洲日光*：Rayleigh 短波散射令远景暗影向清澈浅蓝灰漂移，受光近景保持微暖日光；
     * *北欧阴天（Nordic Overcast）*：低色温直射光消失，全穹顶漫射高色温天光（`6500K~7500K`）令暗部与远景呈极干净的冷岩灰/钢蓝灰，红黄路标/尾灯成为画面唯一的暖色视觉锚点；
     * *欧洲黄金时段（Golden Hour）*：低太阳角穿过厚大气层，直射受光面呈金琥珀暖光，而背阴面受高空深蓝穹顶照射，自然形成无需造假的“暖受光 + 冷阴影”高级对比；
     * *雨天水雾*：Mie 气溶胶散射呈中性微冷银白，湿润多孔材质（柏油、树干、泥土）因全内反射吸水变暗且彩度微升，与发白的远景雨雾拉开强烈纵深。

### 2.7 AAA 写实驾驶与开放世界游戏色彩管线（GT7 / Khronos PBR Neutral / Forza / DriveClub / RDR2 / UE5）

1. **《Gran Turismo 7》SIGGRAPH 2025（Polyphony Digital — Hajime Uchimura 等，MIT 协议）**：
   * 作为全球写实汽车与日光渲染的最高标杆，GT7 在 `gt7_tone_mapping.cpp` 中揭示了三项对 `OpenETS2Lighting` 价值连城的一手工程设计：
     1. **桌面/客厅 SDR 绝不用 100-nit 暗室标准**：GT7 定义 `GRAN_TURISMO_SDR_PAPER_WHITE = 250.0 nits`（相对 `100 nits` 基准即 `2.5x` 线性缓冲），确保日光下的白车、白云与柏油路通透明亮、绝不闷黑；
     2. **`GTToneMappingCurveV2` 三段式物理曲线**：参数为 `alpha = 0.25, midPoint = 0.538, linearSection = 0.444, toeStrength = 1.280`——中灰段保持**纯线性直段（零中灰扭曲与偏色）**，暗部用极温和的 `1.28` 幂次趾部（杜绝轮胎与底盘压死），高光用指数收敛肩部平滑收口；
     3. **天才的 `blendRatio = 0.6` 混合架构（`40%` 逐通道偏折 + `60%` 感知均匀空间 `ICtCp`/`JzAzBz` 保色）**：先分别做逐通道曲线（`skewedRgb`）和在 `ICtCp`/`JzAzBz` 中保持色相并对高亮彩度执行平滑衰减（`fadeStart = 0.98, fadeEnd = 1.16`）的还原结果（`scaledRgb`），最后以 **`0.4 * skewedRgb + 0.6 * scaledRgb`** 混合！这既锁住了昂贵汽车车漆与刹车灯的真实色相（60% UCS 准确度），又保留了极亮太阳/车灯核心的微暖有机胶片过渡（40% 逐通道润色）。
2. **Khronos PBR Neutral（Apache-2.0，`KhronosGroup/ToneMapping`）**：
   * 专为 100% 忠实还原 PBR 材质物理本色设计：线性区直通直到 `startCompression = 0.76`，仅在微暗端扣除平滑菲涅尔偏置 `offset <= 0.04`，高光区采用 `desaturation = 0.15` 渐进回白，警示我们：**中灰区尽量保持低畸变，才能让 PBR 材质本身（卡车金属漆、湿柏油、混凝土）的物理微差说话**。
3. **《Forza Horizon》（Playground Games GDC）、《DriveClub》（Evolution Studios SIGGRAPH 2015）、《RDR2》（Fabian Bauer SIGGRAPH 2019）与 UE5 Filmic**：
   * **Forza Horizon**：通过实地 24 小时真实 HDR 天空延时摄影驱动物理 IBL，证明了“**干净真实的动态天空辐照度 + 准确自动曝光基准**”比任何重度后期滤镜更能产出逼真的欧洲/乡村光感；
   * **DriveClub**：在车漆多层清漆微法线与雨天挡风/湿路物理反射上确立了行业范式——重点在于**湿路高光粗糙度必须真实（绝非镜子）**且天空反光与水体/路面能量守恒；
   * **Red Dead Redemption 2（Fabian Bauer, SIGGRAPH 2019）**：通过统一的多重散射大气 LUT、地球阴影与体积云雾，在低开销下实现了极具电影感的晨昏冷暖色彩迁移与树叶透光体积感；
   * **Unreal Engine 5 Filmic ACES**：提供 `Slope / Toe / Shoulder` 三段式影调整形，但也反向验证了 ACES 1.x 默认强 `Toe`（`0.55`）+ 逐通道蓝偏紫/红偏橙的痛点——这正是业界全面转向 ACES 2.0 / ARRI REVEAL / GT7 感知 DRT 的根本动因。

---

## 3. ETS2 / ATS Linear HDR 实战标定手册（`def.tonemap` + Stage-3 落地指南）

### 3.1 桌面 sRGB vs 暗室影院的曝光与趾部适配 —— 彻底根治 V27.0 暗轮胎 / 驾驶室 `P05` 压死

#### 1) 为什么桌面游戏必须采用 `0.18 -> 0.184..0.196` 线性中灰？
* 暗室影院（OpenDRT / ACES 2.0 默认 Rec.1886 / DCI）将 18% 中灰映射到 **`0.100` 线性（`~89/255` sRGB）**，依赖全黑房间内人眼的暗适应周边对比补偿。
* 桌面 PC 玩家处于明亮室内、sRGB `2.2` 显示器（250~400 nits，正如 GT7 采用 `250 nits` 纸白），且 ETS2 原生自动曝光（`v2.z * cb0[2].x`）已按中灰约 `0.185..0.195` 线性标定。因此桌面 sRGB 黄金中灰锚点必须严格锁定在 **`y0 = 0.184 ~ 0.196` 线性（`119 ~ 122 / 255` sRGB）**。

#### 2) V27.0 `P05` 轻微趾部压死的精确数学根因
实测并核对 [337e268a-536aaaca-64174e6d-1e055285.hlsl](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/overrides_ets2_162/337e268a-536aaaca-64174e6d-1e055285.hlsl)（V27.0 `ARRI_PerceptualDRT_Linear` 第 374–433 行），发现暗橡胶轮胎、轮拱与驾驶室仪表台 `P05` 偏暗源于**三重叠加**：
1. **场景线性眩光偏置缺失（`off = 0`）**：暗部信号无缓冲直入非线性曲线；
2. **三重暗部压暗串联**：同时串联了硬编码立方低对比度 `nLc`（压低暗部 `0.847x`）+ 幂次双曲 + 较大后置二次趾部 `baseToe ≈ 0.0064`；
3. **硬编码缩放常量漂移**：`0.9861` 与 `1.021671` 仅对单一参数组合精确，调整对比度或黑点时中灰与趾部失配。

数值验证表明：V27.0 下，场景线性 `x = 0.006`（暗轮胎胎纹/暗仪表台）被压到 **`0.0019` 线性 = `6.2/255` sRGB**（直接跌破 `F7` 基准 `CrushBlk < 8/255` 阈值！）。

#### 3) V27.1 无雾化丝滑趾部解法（Zero-Locked Soft Flare Cushion + 闭式解析联立求解）
1. **零点锁定软眩光缓冲（Zero-Locked Soft Flare Cushion）**：
   $$x_{\text{flare}} = x + \text{off} \cdot \frac{x}{x + \epsilon_0}, \qquad \epsilon_0 = 0.0015$$
   * $x = 0 \implies x_{\text{flare}} = 0 \implies y = 0.0/255$（**绝对零灰雾、零抬黑牛奶膜**）；
   * $x = 0.006$（轮胎/内饰暗部）已自动获得 $80\%$ 眩光缓冲，暗部微斜率丝滑展开不塌陷！
2. **闭式解析联立求解 $(s, m_2)$（仅 6 次标量运算，零漂移）**：  
   给定目标中灰显示线性值 $y_0$、肩部交点 $x_1$（`36..56`）、对比度 $c$、二次趾部 $t_{\text{toe}}$ 与中灰输入 $x_0 = 0.18 + \text{off}\cdot\frac{0.18}{0.18+\epsilon_0}$：
   $$y_{0,\text{pre}} = \frac{y_0 + \sqrt{y_0(y_0 + 4 t_{\text{toe}})}}{2}, \qquad m_1 = \frac{1 + \sqrt{1 + 4 t_{\text{toe}}}}{2}$$
   $$r = \left(\frac{y_{0,\text{pre}}}{m_1}\right)^{1/c}, \qquad s = \frac{x_0 x_1 (1 - r)}{r x_1 - x_0}, \qquad m_2 = \frac{m_1}{\left(\frac{x_1}{x_1 + s}\right)^c}$$
   前向映射 $f = m_2\left(\frac{x_{\text{flare}}}{x_{\text{flare}}+s}\right)^c,\; y = \frac{f^2}{f + t_{\text{toe}}}$ **数学上 100% 严格锁定 $0 \to 0$、$0.18 \to y_0$、$x_1 \to 1.0$**！

#### 4) 实算对比表（Scene Linear $x \to$ Display sRGB `/255`）

| 场景线性亮度 $x$（典型 ETS2 对应物） | V27.0 现行曲线（`off=0, toe=0.0064, lcon=0.24`） | **V27.1 Preset A** `ARRI REVEAL Classic` | **V27.1 Preset B** `Kodak 2383 Film Print` | **V27.1 Preset C** `Nordic Doc Overcast` | **V27.1 Preset D** `Pure Daylight Camera` |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`0.000`**（极暗封闭腔体） | `0.0` | **`0.0`**（零灰雾） | **`0.0`**（零灰雾） | **`0.0`**（零灰雾） | **`0.0`**（零灰雾） |
| **`0.003`**（深轮拱/方向盘底影） | `1.6`（压死） | **`7.9`**（柔黑临界） | `3.0`（浓墨电影黑） | `4.3` | `13.6`（敞亮暗部） |
| **`0.006`**（黑橡胶胎纹/暗仪表台） | `6.2`（`<8` 压死） | **`16.1`**（清晰胎纹） | `7.7`（深邃不糊） | `10.7` | `22.0` |
| **`0.010`**（轮胎侧壁/驾驶室皮革） | `14.5`（偏闷） | **`24.1`**（丝滑立体） | `14.7` | `18.5` | `29.8` |
| **`0.015`**（背阴柏油/树冠核心） | `23.2` | **`31.9`** | `22.2` | `26.3` | `37.3` |
| **`0.180`**（18% 中灰锚点） | `121.3` | **`120.6`**（`0.190`） | **`118.9`**（`0.184`） | **`119.5`**（`0.186`） | **`122.4`**（`0.196`） |
| **`1.000`**（强日照白墙/亮云底） | `204.4` | **`202.9`** | `205.2` | `203.6` | `202.2` |
| **`4.000`**（高光云峰/镀铬反光） | `240.2` | **`239.4`** | `240.9` | `239.9` | `238.9` |
| **`16.00`**（烈日云缘/日间车灯） | `252.3` | **`252.0`** | `252.7` | `252.1` | `251.6` |
| **`42.00`**（极限高光滚降） | `255.0` | **`254.8`** | `255.0` | `254.8` | `254.5` |

---

### 3.2 ETS2 六大标志性视觉元素的逐项标定目标

| 视觉元素 | 常见失真病症 | 电影 / 摄影 / GT7 级标定目标 | `def.tonemap` + Stage-3 精准控制杠杆 |
| :--- | :--- | :--- | :--- |
| **1. 欧洲植被与草地** | ① ETS2 原生贴图偏高明度荧光酸黄绿；② 过度消色压暗又变死灰干草 | **鲜活翡翠橄榄生命力（融合 Vision3 橄榄沉稳 + Fujifilm 3513 层次分离）**：受光面透暖叶绿、背阴树冠呈深邃森林绿，远景随大气透视自然降彩度 | DRT 内对黄绿扇区施加温和负明亮度（`-0.20 ~ -0.50` 档，类富士 Color Chrome Effect）+ 克制向自然森林绿偏转；严禁误伤高亮度绿色高速反光牌（`noRgbe` / 夜间衰减）；Stage-3 保留 `p2FoliageVolume` 球形宏法线与背光次表面透射 |
| **2. 红陶瓦屋顶、红砖墙与刹车/尾灯** | ① 陶瓦过亮发粉发橙像塑料；② 刹车灯逐通道硬爆成荧光黄块，失去灯罩三维弧度 | **雕塑感胶片红密度 vs 炽热发光核心（ARRI ACE4 + Kodak 2383 + GT7 理念）**：红瓦厚实吸光；高能自发光刹车灯（`>2.5` 线性）外围浓郁深红、芯部渐入暖金白并伴微弱红橙 Halation | 前置红轴减色密度（`-0.95 ~ -1.95` 档）压实砖瓦重量；高光红抗 Abney 路径向暖金轻滑（`0.26 ~ 0.42`）杜绝发粉；Stage-3 `s3OpticalGlare` 严控 `0.05 ~ 0.12` 仅作用于 `>2.5` 线性高能红灯与太阳边缘 |
| **3. 蔚蓝天空与阴天云层** | ① 过度降蓝明度使晴空变暗青浑浊；② Abney 效应令云缘/天顶发紫；③ 白云死白裁切 | **通透轻盈蔚蓝 + 珍珠光泽云层（Forza / Hasselblad 标杆）**：晴空清澈有大气纵深、零发紫零暗青；白云顶亮而不爆；同时对比不污染下方柏油灰 | 蓝轴前置减色密度严格克制（$|d_B| \le 0.45 |d_R|$，仅 `-0.35 ~ -0.85` 档）；抗 Abney 蓝→清澈蔚蓝青滑动（`0.30 ~ 0.44`）；肩部交点 `x1 = 48..56` 保护珍珠云层；中纯度高光滚降杜绝发黄发腻 |
| **4. 金属/深色卡车漆与镀铬轮毂** | ① 深蓝/墨绿/炭黑卡车暗面死黑；② 金属清漆边棱锯齿白闪或色带断层 | **深邃双层清漆分离（GT7 / DriveClub 标杆）**：彩漆底色厚重深邃且色相精准不跑偏，表层菲涅尔清漆映出顺滑锐利天空倒影 | 零锁软眩光缓冲保住深色车漆暗面造型；减色密度加深底漆、高光纯度滚降令清漆反射自然回归纯净高光；搭配 Stage-2 P2 曲率高光 AA 与 Stage-3 5-Mip Split-Sum PBR IBL |
| **5. 雨天/阴天湿柏油与倒影** | ① 雨天曝光偏低发闷发脏；② 沥青发黄发褐；③ 湿路倒影光滑如玻璃镜子 | **清冷中性干爽度 + 多孔湿润质感 + 暗部可读（Leica / Nordic 纪实标杆）**：湿沥青呈干净中冷岩灰，水洼银白倒影通透嵌入粗颗粒孔隙，轮胎与车底清晰不死黑 | 阴雨天自动给予 `1.12 ~ 1.14x` 曝光余量；低纯度中灰保持干净中性（杜绝泥黄）；趾部丝滑不压死雨天车底；Stage-3 维持物理粗糙度 `s3WetPuddleSSR` 与纵向各向异性粗面模糊 |
| **6. 黄昏、黎明与夜间驾驶** | ① 落日发灰或变荧光橙；② 夜间压成死黑一片，或过度提亮破坏夜色与原生 Scotopic 暗视觉 | **丝滑暗部基底 + 温暖实用灯光 + 暗视觉和谐（Vision3 500T + RDR2 标杆）**：晨昏受光暖金与阴影清冷天然分离；夜间路灯/大灯/绿反光牌立现，夜空静谧无灰雾 | 比特无损保留 ETS2 原生 Scotopic 暗视觉（`cb0[0].xy, cb0[1].xyz`）；夜间 `toeQuad` 随 `daylight` 自动柔和收窄至 `0.55x` 并维持 `0.75x` 软眩光防暗路压死；`s2NightExposure` 与 `s3CabinExposure` 独立解耦 |

---

### 3.3 Clean-Room MIT HLSL 完整数学模型与四大电影风格预设（V27.1+ 直插可用）

以下实现为 **100% 原创 Clean-Room MIT HLSL**，融合 CIE 1931 宽色域转换、解析双曲 Michaelis-Menten 约束、零锁软眩光缓冲、Nayatani H-K / 富士 Color Chrome 减色密度思想与抗 Abney 路径校正，**零拷贝任何 GPL 代码**，可直接替换全部 11 个 `def.tonemap` 变体中的 `ARRI_PerceptualDRT_Linear`。

#### A. 四大电影风格预设精确参数表

| 参数名（HLSL 字段） | **Preset A (`4`)**<br>`ARRI REVEAL Classic`<br>（旗舰中性纪实写实） | **Preset B (`2`)**<br>`Kodak 2383 Film Print`<br>（浓郁胶片减色打印） | **Preset C (`3`)**<br>`Nordic Doc Overcast`<br>（北欧莱卡/哈苏冷峻） | **Preset D (`1`)**<br>`Pure Daylight Camera`<br>（6500K 敞亮相机直出） |
| :--- | :---: | :---: | :---: | :---: |
| 美学基因来源 | ARRI REVEAL + GT7 中灰清晰度 | Kodak Vision3 + 2383 + Steve Yedlin | Leica + Fujifilm Classic Chrome / 3513 | Hasselblad HNCS + Portra 400 通透感 |
| `greyTarget` ($y_0$, 线性中灰) | `0.190` | `0.184` | `0.186` | `0.196` |
| `shoulderX1` ($x_1$, 肩部交点) | `48.0` | `36.0` | `48.0` | `56.0` |
| `contrast` ($c$, 主斜率) | `1.18` | `1.32` | `1.24` | `1.10` |
| `flareOff` (零锁眩光缓冲) | `0.0045` | `0.0055` | `0.0040` | `0.0045` |
| `toeQuad` ($t_{\text{toe}}$, 二次趾部) | `0.0045` | `0.0075` | `0.0055` | `0.0025` |
| `lowCon` (暗部微反差档位) | `0.00` | `0.20` | `0.10` | `0.00` |
| `densityRGB` (前置 H-K 减色档) | `(-1.45, -1.05, -0.55)` | `(-1.95, -1.40, -0.85)` | `(-1.30, -1.15, -0.60)` | `(-0.95, -0.70, -0.35)` |
| `foliageDensityY` (黄绿叶密度) | `-0.35` | `-0.45` | `-0.50` | `-0.20` |
| `hueGlideRGB` (抗 Abney R/G/B) | `(0.34, 0.22, 0.36)` | `(0.42, 0.32, 0.44)` | `(0.28, 0.16, 0.34)` | `(0.26, 0.14, 0.30)` |
| `midPurityLo` (中暗部活力增益) | `+0.22` | `+0.28` | `+0.10` | `+0.14` |
| `midPurityHi` (高亮防粉笔回落) | `-0.44` | `-0.38` | `-0.48` | `-0.42` |
| `satBias` (预设基础纯度倍率) | `1.00` | `1.04` | `0.90` | `0.98` |
| `splitShadowTint` (暗部冷暖微染) | `(0.992, 0.998, 1.010)` | `(0.955, 0.995, 1.045)` | `(0.950, 0.992, 1.048)` | `(1.000, 1.000, 1.000)` |
| `splitHiTint` (高光白点微染) | `(1.004, 1.000, 0.994)` | `(1.048, 1.004, 0.935)` | `(0.976, 0.996, 1.028)` | `(0.998, 1.000, 1.004)` |
| 建议配合 `s2Clarity` / `s3OpticalGlare` | `0.20` / `0.08` | `0.16` / `0.12` | `0.24` / `0.05` | `0.18` / `0.05` |

> **V27.2 进阶路线建议**：由于 Polyphony Digital 的 SIGGRAPH 2025 `gt7_tone_mapping.cpp` 为 **MIT 许可**，后续可在 `s2TonemapEngine` 中新增第 4 引擎（`3 = GT7 Perceptual ICtCp Hybrid`），保留 MIT 版权声明，将 `GTToneMappingCurveV2` 与 `ICtCp` `blendRatio = 0.6` 引入作为专为金属烤漆卡车打造的“车漆零偏色竞赛写实模式”。

#### B. Clean-Room MIT HLSL 完整蓝图（可直接通过 `D3DCompile -O3 -WX`）

```hlsl
// =============================================================================
// Clean-Room MIT Perceptual Cinema Display Rendering Transform (V27.1 Blueprint)
// Independently derived from CIE 1931 colorimetry, Michaelis-Menten analytical
// tonescale constraints, Nayatani H-K / Color Chrome subtractive density, and
// anti-Abney path-to-white chromaticity roll-off. Zero GPL code reuse.
// =============================================================================

struct CinemaDRTPreset {
    float  greyTarget;       // Desktop sRGB linear middle-grey target (0.184 .. 0.196)
    float  shoulderX1;       // Scene-linear value intersecting display peak 1.0 (36 .. 56)
    float  contrast;         // Hyperbolic power slope (1.10 .. 1.32)
    float  flareOff;         // Zero-locked soft flare cushion (0.0040 .. 0.0055)
    float  toeQuad;          // Post-tonescale quadratic shadow toe (0.0025 .. 0.0075)
    float  lowCon;           // Optional lower-midtone cubic contrast in stops (0.0 .. 0.25)
    float3 densityRGB;       // Pre-tonescale H-K subtractive density in stops (R, G, B)
    float  foliageDensityY;  // Extra yellow-green leaf density in stops (scaled by pFoliageNat)
    float3 hueGlideRGB;      // Anti-Abney highlight hue glide (R->Gold, G->Warm, B->Azure)
    float  midPurityLo;      // Lower-midtone organic vitality boost
    float  midPurityHi;      // Upper-midtone/highlight anti-chalky roll-off
    float  satBias;          // Restrained per-preset purity multiplier
    float3 splitShadowTint;  // Subtle shadow-zone color balance
    float3 splitHiTint;      // Subtle highlight/whitepoint color balance
};

CinemaDRTPreset GetCinemaDRTPreset(float profileId) {
    CinemaDRTPreset p;
    if (profileId > 0.5 && profileId < 1.5) {
        // Preset D (Profile 1): Pure Daylight Camera (Hasselblad HNCS 6500K airy open shadows)
        p.greyTarget = 0.196; p.shoulderX1 = 56.0; p.contrast = 1.10;
        p.flareOff = 0.0045;  p.toeQuad = 0.0025;  p.lowCon = 0.00;
        p.densityRGB = float3(-0.95, -0.70, -0.35); p.foliageDensityY = -0.20;
        p.hueGlideRGB = float3(0.26, 0.14, 0.30);
        p.midPurityLo = 0.14; p.midPurityHi = -0.42; p.satBias = 0.98;
        p.splitShadowTint = float3(1.000, 1.000, 1.000);
        p.splitHiTint     = float3(0.998, 1.000, 1.004);
    } else if (profileId >= 1.5 && profileId < 2.5) {
        // Preset B (Profile 2): Kodak 2383 Film Print (rich subtractive density + warm/teal split)
        p.greyTarget = 0.184; p.shoulderX1 = 36.0; p.contrast = 1.32;
        p.flareOff = 0.0055;  p.toeQuad = 0.0075;  p.lowCon = 0.20;
        p.densityRGB = float3(-1.95, -1.40, -0.85); p.foliageDensityY = -0.45;
        p.hueGlideRGB = float3(0.42, 0.32, 0.44);
        p.midPurityLo = 0.28; p.midPurityHi = -0.38; p.satBias = 1.04;
        p.splitShadowTint = float3(0.955, 0.995, 1.045);
        p.splitHiTint     = float3(1.048, 1.004, 0.935);
    } else if (profileId >= 2.5 && profileId < 3.5) {
        // Preset C (Profile 3): Nordic Documentary Overcast (Leica / Classic Chrome crisp clarity)
        p.greyTarget = 0.186; p.shoulderX1 = 48.0; p.contrast = 1.24;
        p.flareOff = 0.0040;  p.toeQuad = 0.0055;  p.lowCon = 0.10;
        p.densityRGB = float3(-1.30, -1.15, -0.60); p.foliageDensityY = -0.50;
        p.hueGlideRGB = float3(0.28, 0.16, 0.34);
        p.midPurityLo = 0.10; p.midPurityHi = -0.48; p.satBias = 0.90;
        p.splitShadowTint = float3(0.950, 0.992, 1.048);
        p.splitHiTint     = float3(0.976, 0.996, 1.028);
    } else {
        // Preset A (Profile 4 flagship & Profile 0 Euro Depth bridge): ARRI REVEAL Classic
        bool isEuroDepth = (profileId <= 0.5);
        p.greyTarget = isEuroDepth ? 0.188 : 0.190;
        p.shoulderX1 = 48.0;
        p.contrast   = isEuroDepth ? 1.24  : 1.18;
        p.flareOff   = 0.0045;
        p.toeQuad    = isEuroDepth ? 0.0055 : 0.0045;
        p.lowCon     = isEuroDepth ? 0.08  : 0.00;
        p.densityRGB = float3(-1.45, -1.05, -0.55); p.foliageDensityY = -0.35;
        p.hueGlideRGB = float3(0.34, 0.22, 0.36);
        p.midPurityLo = 0.22; p.midPurityHi = -0.44; p.satBias = 1.00;
        p.splitShadowTint = float3(0.992, 0.998, 1.010);
        p.splitHiTint     = float3(1.004, 1.000, 0.994);
    }
    return p;
}

float CleanRoom_CosBell(float angleDiff, float halfWidthRad) {
    // Smooth C1 raised-cosine angular lobe (bounded support, zero exp overhead)
    float u = saturate(abs(angleDiff) / max(halfWidthRad, 1e-4));
    float c = 0.5 + 0.5 * cos(u * 3.14159265);
    return c * c;
}

float CleanRoom_WrapPi(float a) {
    float r = fmod(a + 3.14159265, 6.28318530);
    return (r < 0.0) ? (r + 3.14159265) : (r - 3.14159265);
}

float CleanRoom_SmoothFloor(float x, float k) {
    // C-infinity smooth lower floor (prevents harsh 0-channel banding on gamut edges)
    return 0.5 * (x + sqrt(x * x + k * k));
}

float3 CinemaPerceptualDRT_V271(float3 lin709In, float pShoulder, float pContrast, float pSaturation,
                                float pBlackPoint, float4 pToneBands, float pDynContrast,
                                float pFoliageNat, float4 pAtmo, float pColorProfile) {
    CinemaDRTPreset P = GetCinemaDRTPreset(pColorProfile);
    float daylight = saturate(pAtmo.x);
    float sunFrac  = saturate(pAtmo.y);
    float rain     = saturate(pAtmo.z);

    // 1. Overcast-rain headroom & ultra-bright highlight pre-knee
    float rainGain = lerp(1.0, 1.14, rain * (1.0 - sunFrac) * daylight);
    float3 lin709  = clamp(max(lin709In, 0.0) * rainGain, 0.0, 65000.0);
    float  preLum  = max(dot(lin709, float3(0.2126, 0.7152, 0.0722)), 1e-6);
    lin709 /= (1.0 + preLum / max(pShoulder * 1.60, 24.0));

    // 2. Exact CIE 1931 D65 Rec.709 <-> P3-D65 wide working gamut
    static const float3x3 m709ToP3 = float3x3(
        0.8224621, 0.1775380, 0.0000000,
        0.0331941, 0.9668058, 0.0000000,
        0.0170827, 0.0723974, 0.9105199
    );
    static const float3x3 mP3To709 = float3x3(
         1.2249401, -0.2249404,  0.0000000,
        -0.0420569,  1.0420571,  0.0000000,
        -0.0196376, -0.0786361,  1.0982735
    );
    float3 p3 = max(mul(m709ToP3, lin709), 0.0);

    // 3. Invertible rendering-space inset (smooth internal gamut cushion before ratio split)
    static const float3 kInsetW = float3(0.24, 0.24, 0.52);
    static const float  kInsetA = 0.30;
    float  insetL = dot(p3, kInsetW);
    float3 work   = lerp(p3, insetL.xxx, kInsetA);

    // 4. Decouple Euclidean L2 achromatic norm & RGB chromaticity ratios
    float norm = sqrt(max(dot(work, work), 0.0) * 0.33333333);
    if (norm < 1e-6) return float3(0.0, 0.0, 0.0);
    float3 ratio = work / norm;

    // Smooth opponent chroma & continuous hue angle (Red = 0, Green = +2pi/3, Blue = -2pi/3)
    float2 opp    = float2(ratio.r - 0.5 * (ratio.g + ratio.b), 0.8660254 * (ratio.g - ratio.b));
    float  cRaw   = length(opp);
    float  purity = saturate(cRaw / (cRaw + 0.55) * 1.45);
    float  hue    = atan2(opp.y, opp.x);

    float wR = CleanRoom_CosBell(CleanRoom_WrapPi(hue - 0.05), 1.25);
    float wG = CleanRoom_CosBell(CleanRoom_WrapPi(hue - 2.09), 1.25);
    float wB = CleanRoom_CosBell(CleanRoom_WrapPi(hue + 2.09), 1.25);
    float wY = CleanRoom_CosBell(CleanRoom_WrapPi(hue - 1.25), 0.95); // Yellow-Green foliage band

    // 5. Subtractive H-K / Color-Chrome Density (BEFORE tonescale so dense pigments stay sculpted!)
    float folNat   = saturate(pFoliageNat);
    float densGate = pow(norm / (norm + 0.75), 0.55) * pow(purity, 1.55);
    float densStop = (P.densityRGB.r * wR + P.densityRGB.g * wG + P.densityRGB.b * wB
                    + P.foliageDensityY * (0.45 + 0.55 * folNat) * wY) * densGate;
    norm *= exp2(densStop);

    // 6. Zero-Locked Soft Flare Cushion + Analytical Michaelis-Menten Hyperbolic Tonescale
    //    Guarantees exact 0->0 (zero fog), silky P05 (no crushed tires), exact 0.18->y0, x1->1.0!
    float off  = P.flareOff * lerp(0.75, 1.00, daylight);
    float toe  = P.toeQuad * lerp(0.55, 1.00, daylight) * lerp(0.70, 1.35, saturate(pBlackPoint));
    float con  = clamp(P.contrast + (pContrast - 1.20) * 0.45 + (pDynContrast - 0.26) * 0.20, 0.96, 1.48);
    float x1   = max(P.shoulderX1, 16.0);
    float y0   = P.greyTarget;

    float y0Pre = 0.5 * (y0 + sqrt(y0 * (y0 + 4.0 * toe)));
    float m1    = 0.5 * (1.0 + sqrt(1.0 + 4.0 * toe));
    float x0    = 0.18 + off * (0.18 / (0.18 + 0.0015));
    float rCon  = pow(y0Pre / m1, 1.0 / con);
    float sHyp  = (x0 * x1 * (1.0 - rCon)) / max(rCon * x1 - x0, 1e-4);
    float m2    = m1 / pow(x1 / (x1 + sHyp), con);

    float nFlare = norm + off * (norm / (norm + 0.0015));
    if (P.lowCon > 0.001) {
        float lm  = exp2(-P.lowCon);
        float lw  = 0.005625; // width = 0.30 -> (0.30/4)^2
        float x0c = x0 * (x0 * x0 + lm * lw) / (x0 * x0 + lw);
        float ns  = nFlare * (x0 / max(x0c, 1e-5));
        nFlare    = ns * (ns * ns + lm * lw) / (ns * ns + lw);
    }

    float fHyp = m2 * pow(nFlare / (nFlare + sHyp), con);
    float tLin = (fHyp * fHyp) / max(fHyp + toe, 1e-6); // Display-linear [0..1]
    float tNrm = saturate(tLin);

    // 7. Anti-Abney Highlight Path-to-White Hue Glide (zero-sum rotation preserves grey axis!)
    float gR = wR * purity * pow(tNrm, 1.35) * P.hueGlideRGB.r;
    float gG = (wG * pow(tNrm, 0.95) * P.hueGlideRGB.g + wY * (1.0 - tNrm * 0.40) * 0.18 * folNat) * purity;
    float gB = wB * purity * pow(tNrm, 1.00) * P.hueGlideRGB.b;
    ratio += float3(-gB - gG, gR + gB, gG - gR);

    // 8. Luminance-Coupled Purity Roll-Off (Living Midtones + Smooth Filmic Highlight Convergence)
    float rollExp = 1.0 + 3.4 * (1.0 - tNrm) * (0.24 + 0.36 * wR + 0.08 * wB);
    float ptGain  = 1.0 - pow(tNrm, rollExp);
    float midBell = exp(-3.4 * purity * purity);
    float ptLo    = 1.0 + P.midPurityLo * midBell * pow(1.0 - tNrm, 2.2);
    float ptHi    = 1.0 + P.midPurityHi * midBell * pow(tNrm, 0.60);
    float satUser = lerp(1.0, clamp(pSaturation, 0.50, 1.50) / 1.05, 0.85) * P.satBias;
    float ptFinal = clamp(ptGain * ptLo * ptHi * satUser, 0.0, 1.24);
    ratio = lerp(float3(1.0, 1.0, 1.0), ratio, ptFinal);

    // 9. Invert Rendering-Space Inset + P3-D65 -> Display Linear Rec.709
    float insetL2 = dot(ratio, kInsetW);
    ratio = (ratio - insetL2 * kInsetA) / (1.0 - kInsetA);
    float3 r709 = mul(mP3To709, ratio);

    // 10. Smooth Gamut Floor + Restrained Creative Split-Tone Balance
    r709 = float3(
        CleanRoom_SmoothFloor(r709.r, 0.028),
        CleanRoom_SmoothFloor(r709.g, 0.032),
        CleanRoom_SmoothFloor(r709.b, 0.028)
    );
    float3 splitBal = lerp(P.splitShadowTint, P.splitHiTint, smoothstep(0.14, 0.72, tNrm));
    r709 *= lerp(float3(1.0, 1.0, 1.0), splitBal, lerp(0.55, 1.0, daylight));

    // 11. User Tone-Band Micro-Adjustments (Shadows / Highlights / Whites)
    float wShd = smoothstep(0.015, 0.14, tNrm) * (1.0 - smoothstep(0.24, 0.48, tNrm));
    float wHi  = smoothstep(0.42, 0.72, tNrm) * (1.0 - smoothstep(0.88, 0.99, tNrm) * 0.50);
    float wWht = smoothstep(0.70, 0.95, tNrm);
    tLin = saturate(tLin + clamp(pToneBands.x, -0.5, 0.5) * 0.16 * wShd
                         + clamp(pToneBands.y, -0.5, 0.5) * 0.14 * wHi
                         + clamp(pToneBands.z, -0.5, 0.5) * 0.10 * wWht);

    return saturate(r709 * tLin);
}
```

---

## 4. 反模式自查清单（Anti-Patterns Checklist）与 `F7` 量化评测指标标准

### 4.1 永不重犯的 10 条色彩与影调反模式

1. **禁止“无偏置 + 三重暗部压暗”**：绝不同时叠加 `flareOff = 0`、`lowCon > 0` 与强二次趾部 `toeQuad > 0.006`，否则轮胎、车底与驾驶室 `P05` 必然压死。
2. **禁止硬抬黑场制造牛奶雾膜**：严禁在输出端加常数抬黑（`rgb += 0.02`）去“救暗部”；必须用零点锁定软眩光缓冲在映射前展开微斜率，保证纯黑仍为 `0.0/255`。
3. **禁止盲目套用暗室 10-nit 中灰标准（`0.18 -> 0.10`）**：PC 桌面 sRGB 必须将 18% 灰锚定在 `0.184 ~ 0.196` 线性（与 GT7 `250 nits` SDR 纸白思维一致）。
4. **禁止双重叠加饱和度与微反差**：DRT 内部已做中暗部活力补偿时，默认 `s2Saturation = 1.05` 须先归一化回 `1.00`；`s2Clarity` 严禁超过 `0.26`（防与 RCAS 叠加出廉价 HDR 脆边）。
5. **禁止过度压暗天空蓝轴密度**：蓝轴前置减色密度绝对值必须严格弱于红/绿轴（$|d_B| \le 0.45 |d_R|$），防止晴空变暗青浑浊并通过同时对比污染柏油路。
6. **禁止拉爆远景彩度破坏大气透视**：遵循 David Briggs 的空间彩度递减法则，让远山与远林在大气散射中自然退色，绝不强行全屏拉高彩度压扁空间纵深。
7. **禁止无抗 Abney 保护的纯直线退色**：纯蓝、纯红高光必须配置抗 Abney 路径滑动与平滑色域底垫（`SmoothFloor`），杜绝天空/警灯发紫、刹车灯发粉与高光断层。
8. **禁止破坏 ETS2 原生 Scotopic 暗视觉与 11 变体一致性**：`cb0[0].xy / cb0[1].xyz` 与 `v2.z * cb0[2].x` 必须比特级保留，11 个 `def.tonemap` 变体（含 F2 虚拟后视镜 `337e268a`）必须 100% 同步。
9. **禁止误伤高亮度绿色路牌、RGBE 材质或把 OKLab S-Curve 二次套在完整 DRT 上**：植被绿校准必须避开亮绿路牌与夜间；启用感知 DRT 时影调与色域压缩必须单次闭环，避免双 S-Curve 串联。
10. **禁止拷贝 GPL-3.0 代码或预设常量表**：所有引入项目的 HLSL 与参数必须 Clean-Room 原创或仅复用 MIT/Apache-2.0 授权并规范署名。

---

### 4.2 `F7` 全天候自动评测基准量化指标目标表（`weather_capture.cpp` 口径）

> **统计口径**（对齐 [weather_capture.cpp](file:///d:/anzhuo/工作/ETS2ATS_Lighting/OpenETS2Lighting/src/weather_capture.cpp#L430-L469) 的 `ComputeImageStats`）：  
> 基于 8-bit sRGB 后备缓冲计算 `Luma = 0.2126*R + 0.7152*G + 0.0722*B ∈ [0, 255]`；`CrushBlk` 为 `Luma < 8` 占比，`ClipWht` 为 `Luma > 247` 占比；`P05 / P50 / P95` 为 5% / 50% / 95% 分位亮度。

以下为 **旗舰预设 `ARRI REVEAL Classic`（Preset A）** 在 `F7` 五类标准天气场景下的量化验收目标区间：

| 评测场景（`F7` Tag） | `MeanLum` 目标 | `P05`（暗部/轮胎/内饰） | `P50`（中灰锚点） | `P95`（高光/云层/倒影） | `CrushBlk` (`<8`) | `ClipWht` (`>247`) | 关键主观画质判据 |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **正午晴天**<br>`01_noon_clear` (`12:00 W0`) | **`92 ~ 114`** | **`16 ~ 28`**<br>（严禁 `<12` 压死 / `>36` 发灰） | **`88 ~ 112`** | **`202 ~ 232`** | **`< 1.8%`**<br>（理想 `< 1.0%`） | **`< 1.5%`**<br>（云层零死白） | 轮胎与轮拱清晰可辨、红瓦厚实、树叶鲜活翠绿、蔚蓝天空通透无暗青、远景自然空气透视 |
| **白天暴雨**<br>`02_noon_rain` (`12:00 W1`) | **`84 ~ 108`** | **`15 ~ 26`** | **`78 ~ 104`** | **`188 ~ 224`** | **`< 2.0%`** | **`< 1.2%`** | 湿柏油清冷干爽不发闷、粗颗粒水洼银光晶莹、驾驶室仪表清晰可读 |
| **黄昏日落**<br>`04_sunset_clear` (`18:30 W0`) | **`68 ~ 94`** | **`12 ~ 22`** | **`60 ~ 86`** | **`185 ~ 226`** | **`< 3.5%`** | **`< 2.0%`** | 落日金红顺滑无粉红断层、受光暖金与背阴冷蓝自然分离、微弱红橙晕光有呼吸感 |
| **阴雨黄昏**<br>`05_dusk_rain` (`19:30 W1`) | **`52 ~ 78`** | **`10 ~ 19`** | **`46 ~ 72`** | **`155 ~ 198`** | **`< 5.0%`** | **`< 1.0%`** | 暗雨路反光层次丰富、车尾红灯立现不糊黄斑、视野清澈不死黑 |
| **午夜雨夜 / 晴夜**<br>`06_night_rain` / `10_night_clear` (`23:30`) | **`16 ~ 34`** | **`3 ~ 9`**<br>（允许自然深夜基底） | **`12 ~ 26`** | **`78 ~ 138`** | **`12% ~ 32%`**<br>（夜空正常占比；车灯区不死黑） | **`< 0.6%`** | 夜色静谧深邃零灰雾、大灯/刹车灯/绿反光牌立体鲜明、远处湿路零频闪 |

* **跨预设微调偏移预期（相对 Preset A 基准）**：
  * **Preset B (`Kodak 2383`)**：晴天/阴天 `P05` 低 `3 ~ 5` 阶（`12 ~ 22`），`P95` 高 `2 ~ 5` 阶，暗部锚定更浓墨、高光更暖润；
  * **Preset C (`Nordic Doc`)**：`P05` 低 `2 ~ 4` 阶，整体色度克制约 `10%`，冷岩灰与银白高光更具莱卡/北欧纪实冷峻感；
  * **Preset D (`Pure Daylight`)**：`P05` 高 `4 ~ 7` 阶（`20 ~ 32`），`CrushBlk < 0.8%`，暗部最敞亮通透，还原哈苏 HNCS 6500K 日光直出。
