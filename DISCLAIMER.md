# 免责声明 / Disclaimer

## 本项目与 SCS Software 无关

OpenETS2Lighting 是独立的社区开源图形项目，**不隶属于、也未获得 SCS Software 的授权、认可或赞助**。
"Euro Truck Simulator 2"、"American Truck Simulator"、"SCS Software" 及其相关名称、标识与商标
归 SCS Software s.r.o. 所有。

## 不包含任何游戏资源

本仓库**不包含**任何来自游戏的文件或其衍生数据，包括但不限于：

- `*.scs` 归档包及其解包内容
- `effect.scs` 中的 `*.rfx` / `*.fso` / `*.vso` 字节码
- 模型、贴图、材质、地图、配置文件等游戏资产
- 游戏可执行文件、DLL 或任何破解/绕过组件

仓库中的全部着色器（`shaders/`、`overrides_ets2_162/`）均为本项目**自行编写的 HLSL 源码**，
通过公开的 Direct3D 11 接口在运行时注入，不复制、不重分发任何 SCS 二进制内容。

## 使用前提

使用本项目需要你**自行合法持有** Euro Truck Simulator 2 / American Truck Simulator 的正版授权。
本项目仅修改你本机上的渲染输出，不提供、不绕过、不影响任何版权保护或授权校验机制。

## 第三方组件

`third_party/` 下的组件各自遵循其原始许可：

- **Dear ImGui** — MIT（见 `third_party/imgui/LICENSE.txt`）
- **MinHook** — BSD 2-Clause（见 `third_party/minhook/LICENSE.txt`）
- **Tony McMapface LUT** — MIT（见 `third_party/tony_mc_mapface/LICENSE-MIT`）
- **stb_image.h** — 公有领域 / MIT 双许可
- **JRDevo ETS2/ATS DLAA-DLSS Injection (`third_party/jrdevo_dlaa/`)** — **PolyForm Noncommercial License 1.0.0**（`Required Notice: Copyright (c) 2026 JRDevo`，仅限非商业用途，见 [LICENSE_JRDEVO_POLYFORM.md](LICENSE_JRDEVO_POLYFORM.md) 与 [THIRD_PARTY_JRDEVO.md](THIRD_PARTY_JRDEVO.md)）
- **NVIDIA DLSS / NGX SDK** — 专有许可（NVIDIA RTX SDKs License）。本仓库**不包含、不重分发**任何 NVIDIA SDK 头文件或 `nvngx_dlss.dll` 二进制文件；如需从源码编译 DLSS 4 支持，请自行从官方 [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS) 获取头文件，并在运行时自备 `nvngx_dlss.dll`。
  > This software contains source code provided by NVIDIA Corporation.

## 无担保

本项目按 "AS IS" 提供，不附带任何明示或暗示担保。使用本项目的风险由使用者自行承担，
包括但不限于游戏崩溃、存档异常、画面异常或性能下降。

## 与商业模组的关系

本项目为独立实现，未使用、未反编译、未复制任何第三方闭源付费模组的代码或资源。
