# ETS2 / ATS 原生着色器按哈希热替换指南（Stage 2 深度定制）

如果你希望像 Snowymoon 那样进一步替换游戏内部的某个具体 Pass（例如单独增强车漆、水面、玻璃反射，或提前在 HUD/UI 之前执行后处理）：

1. 在游戏里按 `Insert` 打开 **OpenETS2Lighting** 面板，切换到 **`ETS2 Inspector`** 标签页。
2. 点击 **`Capture Next Frame Passes`**（抓取下一帧 DrawCall），再点击 **`Dump Passes & ASM to Disk`**。
3. 打开游戏目录下的 `open_lighting\dump\frame_passes.txt`，即可看到每一帧按顺序绘制的 Pass 列表（分辨率、RTV 数量、DSV 状态、`VS_DXBC_Hash` 与 `PS_DXBC_Hash`），同目录下还会生成对应着色器的反汇编 `ps_<hash>.asm` / `vs_<hash>.asm`。
4. **避免 UI 受影响（推荐）**：
   - 找到开始绘制 HUD/仪表盘文字/小地图时的第一个 `PS_DXBC_Hash`（通常无深度缓冲 `DSV=0` 且在帧末尾）。
   - 将该哈希填入 `ETS2 Inspector` 的 **`Inject Before PS Hash`** 并点击 `Save INI`。插件就会在游戏画 UI 之前精准注入 PBR/IBL + GTAO + HDR + AA，让 UI 文字和后视镜叠加图标保持 100% 锐利。
5. **替换原生材质着色器**：
   - 将自己改写的 HLSL 保存为 `open_lighting\overrides\<原着色器DXBC哈希>.hlsl`（入口函数名为 `main`，Shader Model 5.0）。
   - 重启游戏后插件在 `CreatePixelShader` / `CreateVertexShader` 阶段会自动编译并用你的着色器无缝替换原版。
