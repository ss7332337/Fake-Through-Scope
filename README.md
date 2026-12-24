# FakeThroughScope (FTS)

**FakeThroughScope** 是一个面向《辐射4》(Fallout 4) 的原生 F4SE + Direct3D 11 瞄准镜插件。

不同于双摄像机完整重绘世界场景的方案（参见姊妹项目 `TrueThroughScope`），FakeThroughScope 采用**单摄像机伪 3D 画中画（Pseudo-3D Picture-in-Picture）**路线：在 D3D11 `DrawIndexed` 阶段识别并拦截瞄准镜镜片网格绘制，捕获顶点变换与常量缓冲，并在 TAA 后处理完成时截取渲染目标画面进行局部放大、3D 骨骼跟随、视差阴影形变、准星叠加与夜视增强。该方案在提供拟真动态镜内观感的同时，具备极低的帧率开销与广泛的武器补丁兼容性。

---

## 核心特性

- **伪 3D 镜内跟随与视差（Parallax）**：结合第一人称相机与武器 `FTS:CenterPoint` 骨骼节点的实时世界/局部变换，计算镜内画面偏移、边缘暗角（Eyebox Shadow）与呼吸/移动视差。
- **免 ESP JSON 配置与数据持久化**：
  - 直接基于 `modFileName + localFormID`（武器 `WEAP` 与瞄具 `OMOD` 附件组合）匹配与保存配置，无需制作 ESP 注入 `FTS_*` Keyword，支持在游戏内为手持武器实时创建、调参与持久化配置，同时保留旧版 `FTS_*` 补丁的只读兼容与一键升级。
- **多种渲染输出模式与 3D 挖孔**：
  - **内置 3D 镜片模式（默认推荐）**：在瞄具目镜处生成平面圆形镜片与可选中空目镜环，配合 3D 选面/圆柱挖孔剔除遮挡几何，规避原版镜片 UV 畸变。
  - **原模玻璃载体模式**：捕获原镜片 DrawCall 的顶点缓冲与变换矩阵，将镜内画面重投影至 3D 镜片网格（支持圆形与矩形裁剪）。
  - **全屏合成模式（Legacy）**：基于屏幕空间坐标绘制，用于兼容旧版 FTS 武器补丁。
- **动态倍率与光学功能**：支持鼠标滚轮无级变倍（`minZoom` ~ `maxZoom`）、自定义 DDS 准星缩放（FFP）与偏移、夜视与热成像（5 种调色板、传感器栅格、NUC 校准）、拉栓动作期间自动暂停镜面效果，以及多通道侧瞄（45°）/ 顶镜 / 翻倍镜自动切换。
- **高倍率静止防闪烁**。普通镜和夜视镜的实际数字倍率超过 2 倍时，FTS 会在放大前对镜内中心区域做时域滤波。转动视角时停止累积，换镜和变倍后重新取样。准星独立叠加，热成像保留原有传感器效果。更新时请同时替换 DLL 和全部八个 CSO。
- **游戏内实时工作台（ImGui）**：支持在游戏内按快捷键呼出可视化面板（含 17 国语言包与可停靠 3D 瞄具选择器），实时调整并保存当前武器的 `zoomData`、视差参数、挖孔规则与附件匹配条件。

---

## 运行环境要求

- **支持游戏版本**（单二进制支持三版本）：
  - Fallout 4 OG (`1.10.163.0`)
  - Fallout 4 Next-Gen (`1.10.984.0`)
  - Fallout 4 Anniversary Edition (`1.11.240.0`)
- **前置依赖**：
  - 对应游戏版本的 [F4SE (Fallout 4 Script Extender)](https://f4se.silverlock.org/)
  - [Address Library for F4SE Plugins](https://www.nexusmods.com/fallout4/mods/47327)

---

## 运行时目录结构

```text
Data/
├── F4SE/
│   └── Plugins/
│       ├── FakeThroughScope.dll          # 插件本体
│       ├── FTSConfig.json                # 全局配置（菜单键、夜视热键、渲染通道选项）
│       └── FTS/
│           ├── Languages/*.json          # 工作台语言包
│           └── *.json                    # v2 按 WEAP / OMOD 身份匹配，v1 兼容 FTS_* 关键字
├── Shaders/
│   └── XiFeiLi/
│       ├── ScopeLens_VS.cso, ScopeLens_PS.cso
│       ├── ScopeCarrier_PS.cso, ScopeCarrierUV_PS.cso
│       ├── ScopeFullscreen_VS.cso, ScopeLegacy_PS.cso
│       └── ScopeTemporal_PS.cso, ScopeReconstruct_PS.cso
└── Textures/
    └── FTS/
        └── *.dds                         # 准星贴图与默认占位贴图
```

---

## v2 匹配示例

以下片段仅演示狩猎步枪短镜的匹配条件。实际补丁还需要配置网格隐藏、镜孔与眼位，并在最低倍率检查完整镜面。

```json
{
  "schemaVersion": 2,
  "target": { "modFileName": "Fallout4.esm", "localFormID": "0004F47E" },
  "match": {
    "weapon": { "modFileName": "Fallout4.esm", "localFormID": "0004F46A" },
    "requiredMods": []
  }
}
```

通用 OMOD 规则可省略整个 `match`。表单身份采用定义该表单的插件和本地 ID。配置升级到 v2 后，保留的旧关键字仅用于旧网格兼容。新建时遇到同键补丁会拒绝覆盖，请打开原补丁编辑。

## 构建说明

### 构建环境
- Windows 10/11 x64
- Visual Studio 2022 / 2026（含 C++ 桌面开发工作负载）
- CMake 3.22+
- Python 3（用于维护源码清单与构建脚本）
- vcpkg（需设置环境变量 `VCPKG_ROOT`，目标 Triplet 为 `x64-windows-static-md`）

### 常用开发命令
```powershell
# 1. 首次检出与校验锁定的 CommonLibF4-AIO 及最新版 Dear ImGui (docking)
python scripts/prepare_dependencies.py

# 2. 增删 src/ 下源码文件后同步并校验 CMake 清单
python scripts/cmake_generate.py
python scripts/cmake_generate.py --check

# 3. 配置、编译 Release
cmake --preset vs2026-x64
cmake --build --preset vs2026-x64-release
```
