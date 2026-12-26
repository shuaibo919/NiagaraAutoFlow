# VisualEffectAutoFlow 2.0.0-rc.2

优化项目中已有的 Niagara 与 Cascade 特效。插件运行在 UE Editor，支持离屏操作。CLI 只写独立候选和评审数据，画面由 VFX Artist 验收。无需 MCP 服务或内嵌 Python 插件。

| 能力 | Niagara | Cascade |
|---|---|---|
| 分析 | 系统、模块、图、HLSL 与性能 | 发射器、LOD、模块、材质引用、发射与寿命分布 |
| 修改范围 | 见下方图与算法操作 | 发射率、Burst、寿命、绘制上限、排序、LOD 距离 |
| 配对评测 | CPU、GPU、适用时的场景回放 | 自包含 CPU Sprite / Mesh 的 LOD 0 同步模拟 |
| 评审 | 候选面板、差异图、人工确认 | A/B 临时预览、意见、批准后独立发布或拒绝 |

## 安装与升级

本分支仅包含插件源码和配套 CLI。将仓库根目录放在项目的 `Plugins/VisualEffectAutoFlow`，确认描述文件为 `Plugins/VisualEffectAutoFlow/VisualEffectAutoFlow.uplugin`。启用引擎自带的 Niagara 和 Cascade，重新生成工程并编译项目 Editor。不同引擎不共用 Binaries 和 Intermediate。已在 UE 5.8.3 和 UE 5.9.0 的 Win64 Development Editor 上验证。

CLI 使用 Python 3.8+ 标准库。Windows 下，数字版本的 `EngineAssociation` 从 Epic Launcher 安装清单定位。自定义安装可传 `--project` 和 `--editor` 指定项目和编辑器。

原生引擎可直接使用。离线 `capabilities` 中的 `conditionalOperations` 列出有条件的操作。根据 `prepare` 返回的可写目标决定是否提交。缺少可选写入接口时，跳过受管脚本写入、`InsertModule` 和 `RewriteScratch`。没有逐 Draw 探针时保留可用的渲染区间数据，不推断单次 Draw 成本。本分支不包含引擎补丁。

从 `NiagaraAutoFlow` 升级时只保留一份插件。若项目显式引用旧插件或 C++ 模块名，改为 `VisualEffectAutoFlow`。命令改为 `-run=VisualEffectAutoFlow`，脚本改为 `Tools/visual_effect_autoflow.py`。需要沿用项目策略时，将原有设置迁至 `Config/DefaultVisualEffectAutoFlow.ini` 的 `[/Script/VisualEffectAutoFlow.VisualEffectAutoFlowSettings]`。旧版 Saved 记录保留作历史参考。新候选使用新的包名和标记，请从正式资产重新生成，避免混用。

## CLI 与外部工具

```powershell
$cli = '.\Plugins\VisualEffectAutoFlow\Tools\visual_effect_autoflow.py'
python $cli capabilities
```

外部 Agent 或 MCP 适配器可以先读取 `capabilities` 返回的 `schemaVersion`、后端和动作，再以参数数组调用 CLI。通过标准输出读取单个 JSON 对象，进度走标准错误。退出码 0 表示请求成功，1 表示执行或部分候选失败，2 表示参数或进程错误，124 表示超时。用 `status <运行目录>` 重读已有结果。适配器自行负责工具注册、认证和路径授权。编辑器路径、项目路径以及本地 Agent 进程参数应由可信宿主提供。

## Cascade 快速开始

下面使用引擎教程中的 CPU 粒子系统。其他项目资产需要按本次导出的 `targets` 选择操作和下标。

```powershell
$cli = '.\Plugins\VisualEffectAutoFlow\Tools\visual_effect_autoflow.py'
$asset = '/Engine/Tutorial/SubEditors/TutorialAssets/TutorialParticleSystem.TutorialParticleSystem'
$ctx = python $cli prepare --backend cascade --system $asset | ConvertFrom-Json
if (!$ctx.ok) { throw $ctx.error }
(Get-Content -LiteralPath $ctx.contextFile -Raw -Encoding UTF8 | ConvertFrom-Json).targets
$plan = @{
    schemaVersion = 1
    backend = 'Cascade'
    system = $asset
    baseRevision = $ctx.baseRevision
    proposals = @(@{
        id = 'Rate70'
        reason = 'Reduce the sustained particle count by 30 percent'
        check = 'Compare density and motion over the full lifetime'
        operations = @(@{op='ScaleSpawnRate'; emitterIndex=0; lodIndex=0; value=0.7})
    })
}
$planFile = Join-Path (Split-Path $ctx.contextFile) 'rate.json'
$plan | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $planFile -Encoding UTF8
python $cli dry-run --backend cascade --plan $planFile
python $cli run --backend cascade --plan $planFile --frames 300
```

- `prepare` 输出可编辑目标。每份计划包含 1–8 个独立提案，每个提案有 1–64 步，索引从 0 开始。基础版本和依赖变化后需要重新准备。
- `ScaleSpawnRate` 乘以持续发射倍率，`ScaleBurstCount` 调整 Burst 数量，`ScaleLifetime` 缩放寿命。缩放系数大于 0 且不超过 1，操作必须产生实际变化。`SetMaxDrawCount` 设置正整数，`SetSortMode` 从目标的 `choices` 中选取。`SetLODDistance` 只写 `lodIndex` 和厘米值，省略 `emitterIndex`，保持距离递增。材质引用仅供分析。
- `prepare`、`dry-run` 和 `generate` 使用 Commandlet。预演只在内存副本上重放，生成时保存并重新加载独立候选。`run` 由 CLI 启动离屏 Editor，生成候选后执行 300–600 帧 A/B。检查 `manifest.json` 中每项的 `ok`、`error`、`after`、`patchFile` 和 `measurement`。
- 测量交替运行 A/B 和 B/A。读取两侧 `cpuTickMs`、粒子数量、`pairedMedianSavedMs` 和 `pairedMadMs`。单次正差值不能证明稳定收益。CPU 计时不含 GPU 绘制、材质、过绘或场景 LOD 切换。GPU 或场景依赖型效果可先做分析及适用的候选生成。计时失败时检查 `measurementError`，不要按零耗时处理。下一轮可根据清单提交新计划。

### Cascade 交给 VFX Artist 验收

1. 退出 PIE，打开 **Tools → Visual Effect AutoFlow → Review Cascade candidates...**。选择候选或定位到对应的 `patch.json`。核对提案、操作、验收要点与 CPU 实测。仅生成、计时失败和没有绑定实测记录的旧候选都可以预览。
2. 分别打开原版 A 和候选 B，反复播放，检查密度、节奏、轮廓及 LOD 切换。随机 Spawn、运动和材质采样可能造成错位。画面由美术判断。预览在临时副本上进行，预览里的手动编辑不会发布。
3. 可填写意见，再确认批准或拒绝。批准时复核补丁、评测记录、源资产和依赖版本，在 `/Game/VisualEffectAutoFlow/Approved/` 保存独立粒子系统，可在内容浏览器定位。原件、引用和材质不变。拒绝只记结论。已决定的候选无法改判，需重新生成。

每个候选的 `Reviews/<ReviewId>/` 目录保存 `patch.json`、`Candidate.uasset`、`evidence.json` 和决定后的 `decision.json`。决定只允许交互编辑器提交。不要把测试发布结果当作美术验收。

## Niagara Agent 多轮优化

在聊天中可以直接要求 Agent 对指定 System 做静态分析、设计多种算法并完成离屏评测。准备阶段导出 `context.json`，Agent 依据源码、引脚、编译和审计信息设计 2 到 8 种独立算法。每个方案从同一已保存的原件单独生成候选。逐个与原件做配对评测，结果进入 VFX Artist 评审。命令行不能批准或保存正式资产。

在项目根目录使用 PowerShell。要求对应项目的 Editor 已构建，Python 3.8+ 只用标准库。路径无法自动发现时显式传入 `--project` 和 `--editor`。

```powershell
$cli = '.\Plugins\VisualEffectAutoFlow\Tools\visual_effect_autoflow.py'
$system = '/Game/Autoflow/Systems/NS_AF_EnergyVortex.NS_AF_EnergyVortex'
$module = '/Game/Autoflow/Modules/NM_AF_DoubleHelix.NM_AF_DoubleHelix'
python $cli prepare --system $system --preview-module $module
# 聊天 Agent 按 Tools/visual_effect_autoflow_agent.md 读取上一步 contextFile，输出 plan.json
$runs = '.\Saved\VisualEffectAutoFlow\Runs'
python $cli run --plan .\plan.json --preview-module $module --frames 300 --out "$runs\R1"
# Agent 读取 R1\feedback.json，根据实测收益及画面误差输出 plan2.json，或说明停止理由
python $cli iterate --previous "$runs\R1" --plan .\plan2.json --preview-module $module --frames 300 --out "$runs\R2"
```

已有可从标准输入接收任务的本地 Agent 时，可改用一条命令。将可信启动程序和参数写入 `agent.json`，例如 `["python", "D:/Agents/niagara.py"]`。进程会收到所选资产源码，按项目的数据使用要求选择程序。

```powershell
python $cli optimize --system $system --preview-module $module --agent-argv '@agent.json' --rounds 2 --goal '降低 GPU 模拟 P95，保持双螺旋的轨迹、脉动和渐隐效果'
```

- Agent 通过 stdin 读 UTF-8 JSON `{task, goal, context, round, maxRounds, feedback}`，通过 stdout 返回单个计划对象。日志走 stderr。算法设计和输出格式见 [设计任务](Tools/visual_effect_autoflow_agent.md)。插件没有内置模型或外发服务。
- `--preview-module` 只授权本次、指定 System 和模块的临时副本，允许重复传入。已有项目策略时可省略。正式合入仍要通过项目白名单和人工确认。不要让模型自行决定权限。
- `generate --plan ...` 仅生成独立候选。`evaluate --system ... --review-id ...` 复测磁盘候选，可重复提供 ID。每组默认 300 帧，最高 600 帧。`status <运行目录>` 读取已完成的结果。
- 默认目录为 `Saved/VisualEffectAutoFlow/Runs/<id>`。查看 `summary.md`，根据检查项和各候选的图文评测，在编辑器里按 ReviewId 打开独立候选。运行成功表示处理完成，是否保留和采用取决于性能证据及美术评审。出现局部失败时返回非零，`manifest.json` 中保留成功的候选和失败原因。使用新目录重试。

### 优化已有 Niagara 特效

从已保存的 System 开始。先执行 `prepare --preview-graph`，读取 `context.json` 中的 `niagaraGraph`。后续沿用 `generate`、`run`、`iterate` 或 `optimize`。所有改动进入独立候选，CLI 不发布资产。已有项目的模块与材质仍由原工作流管理。

| 当前瓶颈 | 可查询的上下文 | 候选支持的操作 |
|---|---|---|
| 模块重复运算、分支和动态输入 | `moduleInputs.modules` | `SetModuleInput` 调整枚举、静态开关、嵌套参数、输入表达式、链接和动态输入脚本。动态输入必须类型相符，依赖校验涵盖引用脚本。 |
| 每帧重复计算跨生命周期不变量 | `attributes`、`managedScratch`、`stack` | 在已有粒子栈插入局部优化模块，用 `Particles.AF_*` 传递中间结果。可按 `beforeGuid` 放到使用者前。用 `RewriteScratch` 改写已有受管局部算法。 |
| 粒子数据、分配及更新时间 | `tuning.system`、`tuning.emitters[].properties` | `OptimizeSystem`、`OptimizeEmitter` 修改实际列出的参数，包括属性精度、固定步长、插值、预分配和边界。 |
| 多次迭代及事件放大 | `stageTuning.stages`、`stageTuning.events` | `OptimizeStage` 调整已有阶段的启用状态、局部迭代次数或 CPU 事件生成量。变量绑定的迭代次数不覆盖。 |
| 绘制与透明负载 | `tuning.emitters[].renderers[].properties` | `OptimizeRenderer` 调整对应类型实际支持的参数，如 Ribbon 曲面细分、Mesh 剔除、Sprite 覆盖、灯光半径。材质槽保持不变。 |

只使用当前资产导出的字段。切换模拟目标导致两侧 CPU/GPU 模式不同的候选可以单独生成，配对计时要求模式一致。提交已有 System 的修改仍需编辑器确认及项目权限。`EditableGraphSystems` 是整个 System 的图编辑授权，范围包含局部代码和输入表达式，勿当作旧的标量模块白名单。

### 图改写与评测

`--preview-graph` 为当前 System 开放图实验，可以单独使用。读取 `context.json` 的 `niagaraGraph`，从 `stack.modules` 获取模块 GUID、所属阶段、输入、当前值和可链接属性，从 `renderer.renderers` 与 `renderer.choices` 获取渲染器参数、模式和兼容属性。用 `attributes[emitterId]` 查询编译数据集。图 ID 用 32 位十六进制，渲染器下标从 0 开始。

```powershell
$scene = '.\Plugins\VisualEffectAutoFlow\Tools\replay.motion.json'
python $cli prepare --system $system --preview-graph --out "$runs\GraphContext"
python $cli run --plan .\graph.json --preview-graph --replay $scene --frames 300 --out "$runs\Graph1"
python $cli iterate --previous "$runs\Graph1" --plan .\graph2.json --preview-graph --frames 300 --out "$runs\Graph2"
# 已配置本地 Agent 时也可以让 CLI 自动运行多轮
python $cli optimize --system $system --preview-graph --replay $scene --agent-argv '@agent.json' --rounds 2 --goal '针对实测热点调整粒子生成、更新和绘制，保留原材质，复核密度及运动节奏'
```

纯图提案使用 `targetId: "NiagaraGraph"` 并省略顶层 `hlsl`。将有序的 `niagaraGraph` 附在原有 HLSL 提案上即可联合改写，两种预演权限独立。每份计划包含 2 至 8 个方案，每个图方案包含 1 至 64 个动作。每个动作带 `op`，除 `OptimizeSystem` 外还要提供 `emitterId`。完整参数见 [Agent 协议](Tools/visual_effect_autoflow_agent.md)。

| 动作 | 适用范围 |
|---|---|
| SetInput、LinkInput | 修改栈内可编辑的本地数值、向量或颜色，将模块输入连接到可用的同类型粒子属性。可通过 Emitter Update 的 Spawn Rate 调整生成密度。 |
| SetModuleEnabled、MoveModule | 启停模块，在同一阶段内将模块和输入连线整体移到指定模块前或末尾。 |
| InsertModule | 在 Particle Spawn 或 Particle Update 中插入自定义 Scratch Pad 模块。使用带类型的粒子输入和输出，支持自主编写数值 HLSL。需要 Niagara 脚本创作接口。 |
| SetRenderer、BindAttribute | 修改 Sprite 或 Mesh 的允许属性，例如排序、距离裁剪和 Sprite 像素覆盖，或重绑定同类型粒子属性。 |

按顺序在独立副本执行，不重复写同一目标。图动作作为一次原子补丁保存。编译后及从磁盘重新载入后核对图操作、绑定和原有材质。纯图模式可附加临时材质实验，取第一项具有 emitterId 的图操作对应的发射器，并要求 `--preview-material` 与回放。材质实验的收益单列，不参与交付排名。复测已有候选时使用原材质。

评审优先比较 `comparison_overview.md` 中的配对耗时、片元与动态关键帧，使用 `feedback.json` 中的渲染阶段和同帧背景差定位瓶颈。单帧 Draw 样本只用于诊断。正式应用需要项目设置 `EditableGraphSystems` 允许该 System，联合 HLSL 改写还需原有模块权限。VFX Artist 通过编辑器确认整组改动，支持一次撤销。命令行不会转正。

### 第十阶段 · 渲染瓶颈、材质图实验与 Niagara 交付

**最终候选始终保留原材质。** 调用者通过 `--preview-material` 指定允许临时试验的源材质，提案自身不授予权限。含材质的提案须在 `run`、`iterate` 或 `optimize` 中使用场景回放，单独 `generate` 不接受这类提案。

1. 从原始 System 仅生成 Niagara 修改并保存。原版与该候选的主评测只使用原材质，排名和采纳以这一组为准。
2. 固定候选的 Niagara，在第二组回放中比较原材质和临时改写。使用独立的模拟副本、相同相机轨迹、实例种子和遮挡动画。实验结束后释放临时副本，核对原材质路径与版本。纯材质方案只生成只读对照，无法转正。
3. `comparison_overview.md` 单列材质建议、性能和画面代价。材质可能被其他内容共享，有收益时交由 VFX Artist 与材质负责人评估。材质图和 HLSL 配方只保留在实验输入中，不写入最终 Patch、候选包或应用事务。旧版包含材质的补丁与候选禁止转正。

```powershell
$mat = '/Niagara/DefaultAssets/DefaultSpriteMaterial.DefaultSpriteMaterial'
$scene = '.\Plugins\VisualEffectAutoFlow\Tools\replay.motion.json'
python $cli prepare --system $system --preview-module $module --preview-material $mat
# 聊天 Agent 读取 context.json 的 targets 和 materials.materials[].graph 后写出计划
python $cli run --plan .\plan.json --preview-module $module --preview-material $mat --replay $scene --out "$runs\M1"
python $cli iterate --previous "$runs\M1" --plan .\plan2.json --preview-module $module --preview-material $mat --out "$runs\M2"
# 已配置本地 Agent 时，可以让一个命令驱动全部轮次
python $cli optimize --system $system --preview-module $module --preview-material $mat --replay $scene --agent-argv '@agent.json' --rounds 2 --goal '先做材质单变量对照，再根据 Draw、透明窗口、遮挡和画面误差改进 Niagara，交付时保留原材质。'
```

材质可选 `graph` 或 `hlsl`。图模式可复用 `context.json` 中已有节点的数字编号，按顺序增加最多 64 个节点，再连到自发光和透明度。数字为旧节点，字符串为前面定义的新节点，默认输出端口为 0。实例仅适用当前 DefaultSpriteMaterial 快照，使用前核对节点与端口。图操作及字段见 [Agent 协议](Tools/visual_effect_autoflow_agent.md)。

```json
{
  "material": {
    "path": "/Niagara/DefaultAssets/DefaultSpriteMaterial.DefaultSpriteMaterial",
    "graph": {
      "nodes": [
        {"id":"gain","op":"constant","value":1.05},
        {"id":"lit","op":"multiply","inputs":[{"node":0},{"node":"gain"}]}
      ],
      "outputs":{"emissive":{"node":"lit"},"opacity":{"node":1}}
    }
  }
}
```

在提案中加入可选的 `material` 对象。下例演示一个径向衰减函数，输入为 UV0 和粒子颜色，输出 RGB 接自发光，A 接透明度。材质单变量实验必须保留顶层 `targetId` 和原始 Niagara `hlsl` 全文。

```json
{
  "material": {
    "path": "/Niagara/DefaultAssets/DefaultSpriteMaterial.DefaultSpriteMaterial",
    "hlsl": "float2 q = UV * 2.0 - 1.0; float w = saturate(1.0 - dot(q, q)); OutColor = float4(ParticleColor.rgb, ParticleColor.a * w);"
  }
}
```

- 支持目标发射器上唯一匹配的固定 Sprite 材质，直接引用 Unlit Additive 或 Translucent 的普通表面材质。带动态覆盖、材质实例、WPO、像素深度偏移、自定义顶点 UV 等超出当前范围。仅 Niagara 采纳使用项目白名单 `EditableHlslSystems` 和 `EditableHlslModules`。本次移除了旧的材质转正开关。
- `replay.{baseline,candidate,background}.passGpuMs` 按原版、候选及背景分别记录。每次地图捕获用 GPU 时间戳分成前置工作、Base Pass 窗口、不透明后续工作、透明窗口和输出收尾。各窗口包括相邻的队列工作，透明窗口包含畸变、速度和合成等。诊断优先查看相对同帧背景增量和噪声，不能把所有时间归给单个材质。
- `replay.baseline.drawGpu` 和 `replay.candidate.drawGpu` 是独立诊断。D3D12 编辑器在计时后固定末帧，按场景代理匹配 Mesh Draw Command，围绕直接或间接 Draw 记录 GPU 时间戳。微秒量化、插桩和合批会影响单次结果，实际场景收益只使用主评测。无匹配、接口缺失或超出采样容量时显示原因。需要可选 Renderer 补丁，没有补丁可继续评估场景和 Pass。
- `materialExperiment.replay` 单独记录临时材质与原材质的比较。`rolledBack` 表示已核对原材质。`materialProbe/` 保存第二组关键帧及热图。任何材质改写带来的提升均不计入交付版本。
- [动态回放示例](Tools/replay.motion.json) 的 `motion.actor` 指定地图内唯一的静态网格名称或标签。关键帧从 0 到 `frames-1`，`offsetCm` 为相对初始位置的世界空间位移，`rotationDeg` 依次为 Pitch、Yaw、Roll。平移做线性插值，旋转走四元数最短弧。每帧仅推进一次，原版、候选和背景使用同一真实位姿。结束后恢复变换和移动性。不启动完整游戏逻辑。
- `rasterOverdraw` 在计时结束后冻结末帧，在回放副本上使用单位加法计数材质。统计通过场景深度测试的单采样 Sprite 几何覆盖次数，包含粒子内部重叠和透明区域。热图和逐像素 `.u16le` 文件与报告同目录，分别对应两侧的计数。若不支持材质或读回无法确定整数层，显示缺测原因。中间帧的 `overdraw` 仍为跨组可见重叠估算，两者采样时刻及含义不同。
- 几何片元数无法直接换算成像素着色器调用次数。对照同机位背景、材质图与指令估计，优先看单变量实验的场景 GPU 配对差，再结合模拟与画面质量评价联合改写。最终由 VFX Artist 验收。

### 多实例 GPU 评测与场景回放

`run`、`evaluate`、`optimize` 可以加 `--replay`。下例在项目展示地图中放置 32 个实例。用上文的 `$cli`、`$system`、`$module` 和本地 Agent 配置执行。

```powershell
$replay = '.\Plugins\VisualEffectAutoFlow\Tools\replay.example.json'
python $cli optimize --system $system --preview-module $module --agent-argv '@agent.json' --rounds 2 --frames 300 --replay $replay --goal '同时检查模拟和场景 GPU 时间，保留轮廓、亮度和节奏。根据实测判断优化计算还是减少透明重叠。'
```

聊天 Agent 可用 `run --plan ... --replay ...` 提交首轮，再用 `iterate --previous ... --plan ...` 继续。每轮将回放参数保存为 `replay.json`，续轮沿用原配置和模拟帧数。变更负载或机位需开启独立评测。仅支持可独立运行、持续发射的普通 GPU 粒子。流体及 CPU 资产继续使用原流程。

[配置示例](Tools/replay.example.json) 中 `map` 为已保存的 /Game 地图长包名，`instances` 为 2 到 128，`spacingCm` 控制网格间距，`origin` 为网格中心，`camera` 沿直线移动至 `cameraEnd` 并朝向 `lookAt`。所有位置使用世界厘米，`fov` 为水平角度，`frames` 为 24 到 240 个回放机位。实际空间分布还取决于特效的局部或世界坐标写法。

| 证据 | 采集与解释 |
|---|---|
| GPU 模拟 | 两个独立预览世界以 60 Hz 运行，实例序号作为配对种子偏移。每一帧都需达到指定实例数。主报告采集 300 到 600 帧，独立预览图只显示第一个实例。 |
| 场景 GPU | 独立离屏编辑器加载项目地图，排除预置 Niagara，保留静态环境、光照和遮挡。每帧先做一次不计时的背景绘制，再在同一机位轮换原版、候选和无测试特效的背景，逐帧用 RHI 时间戳测 512×512 线性 HDR 场景捕获。关闭后处理、自动曝光和抗锯齿。采集区间包含场景与队列等待，和模拟时间不可直接相加。 |
| 材质与重叠 | `materials` 记录渲染器、材质路径、混合模式以及可取得的纹理采样估算和 Niagara 着色器指令上限。缺失为 null。中间机位分最多 8 组对照背景，报告可见区域中有多组覆盖的比例和平均可见组数。组内重叠、被遮挡片元和实际 Pixel Shader 调用次数无法从该代理值确定。 |
| 画面 | 首、中、末机位保存带场景的原图。画面指标先扣除同机位背景，分别核对变亮与变暗区域，避免背景稀释误差。随机效果结合分布和能量判断，触边、空图或缺失帧留给人工复核。 |

在 `feedback.json` 中分别看 `screening` 和 `replay.screening`。场景比较结合配对耗时差中位数、P95 节省和波动门槛（项目噪声下限与 1.4826 倍配对差值 MAD 的较大者）。两项都超过门槛才标为 Gain。单项超过时按潜在收益处理，方向冲突需复测。整帧游戏表现、动态材质覆盖、关卡逻辑和正式镜头仍需在目标运行环境确认。只有场景和透明窗口都为 Gain，才把临时材质实验记为已确认的性能机会，仍需评估画质。

### 如何使用反馈和验收

- `optimize` 默认最多 2 轮，可指定 1 到 5 轮。Agent 收到各轮 HLSL、实测结果、失败原因和画面路径后，可提出新算法、沿用 `parentReviewId` 改进某个候选、用 `parentId` 修复未生成候选的失败提案，或返回 `{"stop":true,"reason":"停止依据"}`。每轮依然从原件建立独立副本，父子关系只用于追溯。复用历史 HLSL、变更基线和引用其他调用的父候选会被拦截。
- 聊天中可直接读取最后一轮的 `feedback.json`。用 `feedback <运行目录>` 可从计划、UE 清单及配对报告重建反馈，旧版单轮记录需补 `--plan <原计划>`。迭代时保留前面各轮目录。中断后可对已评测的轮次继续执行 `iterate`。
- `comparison_overview.md` 分别列出模拟和场景的同组性能排名。核对基线与依赖、设备、RHI、画质和采集条件后，只对计时完整、基线稳定且收益确认的候选排名。原版 P95 极差超过该组最大噪声时暂缓排名。报告保留候选、失败原因、父子方案的收益变化和可用的画面差异。
- **最终画面验收由 VFX Artist 决定。** 随机 Spawn、运行时 Random、材质采样或随机逻辑都可能造成逐帧差异，即使 Niagara 种子相同也可能无法对齐。画面超出提示阈值、缺图或缺少分布指标均不影响有效的性能排名。按 ReviewId 打开独立候选，结合原版、候选和差异图，在目标场景多次播放，核对亮度分布、能量、覆盖、形态与运动节奏。

### 引擎接口与移植

插件已移除 ToolsetRegistry、NiagaraToolsets 和内嵌 Python 注册依赖。保留原有 C++ 服务和编辑器评审菜单。命令行入口共享同一套计划校验、DryRun、持久化和筛选逻辑。更换引擎时先核对 Niagara 编译数据、图节点、GPU 计时与预览世界接口。创作桥可选，缺失时受管模块创作不可用。创作接口改用插件自有的 `FVisualEffectAutoFlowModuleDefinition` 和 `FVisualEffectAutoFlowModulePin`，原来直接传引擎补丁结构的调用需换类型。

| 阶段 | UE 入口 | 产物 |
|---|---|---|
| 准备 | `-run=VisualEffectAutoFlow -AllowCommandletRendering -FlowAction=Prepare` | context.json |
| 仅生成 | 同一 Commandlet，`-FlowAction=Generate -PlanFile=<绝对路径>` | 独立候选、清单 |
| 生成与评测 | `/Engine/Maps/Entry -AutoFlowBatch -FlowAction=Run -PlanFile=<绝对路径> -Frames=300` | 候选、配对数据和评审报告 |
| 复测 | `/Engine/Maps/Entry -AutoFlowBatch -FlowAction=Evaluate -ReviewIds=<ID1>+<ID2>` | 新一轮配对数据 |

共用 `-System=<对象路径> -FlowDir=<绝对路径> -unattended -RenderOffscreen -nop4 -nosound -NoLiveCoding`，一次性预演授权用 `-PreviewModules=<模块路径>`。两种评测入口由 UnrealEditor-Cmd 的正常帧循环驱动，保证粒子统计和 GPU 时间戳获得真实帧回调。均无需打开工具窗口。命令行支持独立预览世界可运行的 CPU 特效、常规 GPU 粒子和 MeshVertexInput 流体样本。场景依赖型特效请在目标场景另测。

CLI 仅在其启动的 UE 进程中请求禁用 ModelContextProtocol、MCPClientToolset、AllToolsets、ToolsetRegistry 和相关工具插件，不修改项目配置。项目中独立启用的其他插件仍可能间接加载工具集。验证隔离时应核对 UE 日志中的插件挂载和模块加载记录。通过外部适配器接入时，无需在 UE 进程内注册工具。

## 静态分析和算法提案

下文保留服务函数名，方便定位 C++ 实现。命令行工作流使用上面的子命令和计划文件。

选中一个 System，打开 **Tools → Visual Effect AutoFlow → Static analysis...**。可以切换资产，查看规则命中、Custom HLSL 和缓存中的 VM / GPU 翻译结果。无需运行场景或配置改写权限。分析结果默认保存在 `Saved/VisualEffectAutoFlow/StaticAnalysis/`。

1. `AnalyzeSystemHlsl(System)` 由 C++ 扫描脚本和所引用的函数图。需要读取手写代码时传入 `bIncludeCustomSource=true`。同一逻辑可能同时出现在图和编译结果里，两者分别看。图中也可能有未执行的节点。缺少翻译结果时可按需调用 `RecompileSystem`。
2. `AnalyzeHlsl(Hlsl, Baseline)` 可以直接比较任意两段源码。看 `staticCounts`、按可推断循环次数展开的 `expandedCounts`、热点行和 `candidateMinusBaseline`。动态循环影响的项显示为未知。ALU 估算包含特殊数学函数、除法和取模。纹理采样、Load/Store、DI 调用和分支分别计数。源码计数无法预测分支命中率、编译器消除或真机指令周期。
3. Agent 结合引脚、调用位置和实测热点自行设计算法。例如将 192 次顶点读取改为每对序号固定选一个，比较投影边缘、稀疏区和前景深度。将完整函数体、收益假设及美术检查项交给 `ProposeHlslAlgorithm(System, TargetId, Hlsl, Reason, AcceptanceCheck)`。没有内置建议时也能提交。插件只在副本执行预演，`review.json` 的 `hlslAnalysis` 保存前后对照。
4. 算法补丁使用 `OptimizeHlsl` 的 `mode=Algorithm`，必须含 `reason` 和 `check`。可以调整数学模型、分支、采样顺序和既有 DI 读取。递增 int/uint 循环使用非负常量边界与正步长，单循环最多 4096 次，累计展开上限 65536。保持引脚和 DI 写入契约，不引入新资源、预处理指令、原子操作或屏障。词法检查与编译都无法证明画面等价。

## GPU Stage 计时与 AI 改写 HLSL

**先定位，再预演。** 对真实场景调用 `CaptureSystemPerformance(System, 120, true)`。需开启 `fx.ParticlePerfStats.Enabled` 和 `fx.Niagara.GpuProfiling.Enabled`，并使用支持时间戳的渲染 RHI。返回报告里的 `dispatchStatus` 说明采集状态，`dispatchWindow` 给出回调覆盖、上下文数和所有匹配派发的耗时，`dispatchGroups` 按发射器和阶段分组。

- `dispatchMs` 统计单次派发，`gpuFrameMs` 在同一 GPU 上下文的一次回调中先加总该组派发，再计算 P50/P95。两者单位均为毫秒。这里只计算模拟，不能与绘制开销混用。
- UE 5.8 事件提供发射器、阶段名和延迟回读的微秒数。只对唯一匹配的已编译阶段附加 `usageId`，再与 `emitterHandleId` 一起关联 HLSL 调用。重名、未识别、DI 候选和内置粒子阶段分别标记。一个 Stage 的多个模块共享该阶段耗时，无法从一次回调获知单个模块的份额。
- `gpuSimulationMs` 保留旧版渲染线程回读统计。时间戳可能延迟或缺失，无法逐帧对应 GT。采集会为查询留出预热和回读时间，运行场景需持续到异步结果返回。非实时、无匹配、回读失败及全零计时都不能作为零成本依据。

### 提交一个候选

1. 调用 `GetHlslOptimizationTargets(System)`，或查看 `-IncludeTargets` 快照中的 `hlslTargets`。支持启用的受管模块、AutoFlow 流体 DI 模块和只含一个 Custom HLSL 节点的手写模块。限已保存的非版本化 /Game 模块，手写模块使用算法入口。从 **Project Settings → Plugins → Visual Effect AutoFlow → Patch Policy** 分别把 System 和源模块的完整对象路径加入 `EditableHlslSystems` 和 `EditableHlslModules`。重新读取目标，确认 `allowed=true`。
2. 调用 `GetHlslOptimizationTargets(System, TargetId)` 获取原始 Custom HLSL 和可选建议。目标 ID 绑定基线、模块修订、发射器、节点和代码。任一项变化后要重新定位。
3. 保守改写可调用 `OptimizeModuleHlsl(System, TargetId)` 尝试顶点索引递推或局部三角函数复用，也可调用 `OptimizeModuleHlsl(System, TargetId, OptimizedHlsl, Reason)` 提交完整函数体及理由。该路径会检查控制头、DI 调用顺序和实参。需要调整算法时请在 CLI 计划里提交完整候选。
4. 每份补丁仅允许一个 `OptimizeHlsl`。工具复制 System，并把单个调用重定向到其局部 Scratch Pad。查看 `Reviews/<id>/` 中的 `before.hlsl`、`candidate.hlsl`、`patch.json` 和 `review.json`。出错后从最新基线重新预演。人工采用后，该调用将独立于原来的共享模块，后续共享模块更新不会自动同步。
5. 项目的独立静态网格流体样本可调用 `CompareGpuStagePreview(System, ReviewId, 120)`。先关闭同一特效的其他活动预览。要求 MeshVertexInput 和可替换的 `User.OutputTexture`，帧数为 30 至 600。两个预览世界各有独立输出，固定步长 1/60 秒，共用编辑器帧，每帧交换派发顺序。预热 60 帧后同步采集。回读结束再检查输出是否有限、有效区域、密度总和及峰值速度。结果写到同一目录的 `comparison.json`。场景深度、动态骨骼、相机或后处理依赖另用真实场景实测。

示例提示词

> 通过 VisualEffectAutoFlow CLI 分析 NS_AF_MeshProjection。本次只授权 NM_AF_MeshVertexInput 的独立预演。设计两种不同算法，至少一种保留完整采样。分别与原版做 300 帧 A/B，报告目标阶段、整体模拟 P95 和视觉风险。保留非确定性候选给 VFX Artist，勿修改项目权限、共享脚本或正式资产。

## 只读扫描

以下以包含 `/Game/Autoflow` 资产的 S1Game 为例。在项目根目录运行 PowerShell，根据本机环境修改引擎路径和扫描目录。

```powershell
$ue = 'D:\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
$py = 'D:\UE_5.8\Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$project = (Resolve-Path '.\S1Game.uproject').Path
$common = @('-unattended','-nop4','-nosound','-NoLiveCoding','-RenderOffscreen','-d3d12','-DisablePlugins=RenderDocPlugin,PixWinPlugin,GPUReshape')
& $ue $project @common -run=VisualEffectAutoFlow -AllowCommandletRendering -PackagePath=/Game/Autoflow -IncludeTargets -RequireReady
if ($LASTEXITCODE -ne 0) { throw '检查日志与 manifest.json 中的 error' }
$run = Get-ChildItem .\Saved\VisualEffectAutoFlow\Snapshots -Directory | Sort-Object LastWriteTime -Descending | Select-Object -First 1
$compare = '.\Plugins\VisualEffectAutoFlow\Tools\fx_compare.py'
& $py $compare --manifest "$run\manifest.json" --out "$run\report.md"
```

用 `'-System=/Game/Autoflow/Systems/NS_AF_HelixColumn.NS_AF_HelixColumn'` 替代 `-PackagePath` 可只查一个资产。在 PowerShell 中给整个参数加引号，防止点号后的对象名被拆开。无显卡的静态任务可以用 `-NullRHI` 替换渲染参数并移除 `-RequireReady`，未验证的 GPU 脚本不会显示为就绪。加载失败、编译错误、空目录和补丁拒绝均返回非零。审计规则命中本身不阻塞导出。

每次生成一份清单和每个 System 一份 JSON。编辑器工具 `GetSystemSnapshot` 返回相同的核心数据。先看 `compilation`、`activeScalability`、`emitters`、`audit`。跨画质的 `qualityMaskPreview` 仅按掩码推演。缓存中的 HLSL、指令数和读依赖可能不完整，按需调用 `RecompileSystem` 和 `GetScriptSource`。粒子布局不含额外缓冲、纹理和 DI 分配。

## 受限 Operation 和 DryRun

1. 在 **Project Settings → Plugins → Visual Effect AutoFlow → Patch Policy** 配置允许的完整对象路径。`ApprovedEffectTypes` 仅允许引用既有预设。下调局部浮点值要求同时列入 `EditableScalarSystems` 和 `EditableScalarModules`，可用 `EditableScalarTargetIds` 进一步限定目标（非空时只允许所列 ID，System 保存后需刷新 ID）。建议先只开放指定系统的 `/Niagara/Modules/Emitter/SpawnRate.SpawnRate`。默认下限为原值的 50%，同时遵守输入范围。链接、动态输入、静态开关及非正数不能修改。
2. 调用 `DescribePatchTargets`，或查看 `-IncludeTargets` 快照中的 `patchTargets`。从 `allowed=true` 的条目原样复制 `targetId`、`op`、`expect` 和根级 `asset`、`baseRevision`。以下例子需要换成当前导出值。

```json
{
  "schema": 1,
  "asset": "/Game/Autoflow/Systems/NS_AF_HelixColumn.NS_AF_HelixColumn",
  "baseRevision": "<saved package revision>",
  "operations": [
    {
      "id": "step1", "op": "SetLocalScalar", "targetId": "<targetId>",
      "expect": {"type": "float", "mode": "Local", "value": 240},
      "value": 180, "dependsOn": []
    }
  ]
}
```

3. `AssignEffectType` 只能把 System 指向批准的预设。目标为 `effectType`，`expect.value` 为旧路径或空字符串，新值取自 `approvedEffectTypes`。一个列表最多 64 步，ID 和目标分别唯一，`dependsOn` 只能指向前序步骤。`OptimizeHlsl` 必须单独预演。
4. 调用 `DryRunPatch(System, PatchJson)`，或在 **Tools → Visual Effect AutoFlow → Preview Niagara patch file...** 选择文件。命令行给前文的单资产命令加 `'-PatchFile=D:\FX\patch.json'`。执行器检查基线、目标、期望旧值和策略，逐步在隔离副本上修改、读回、编译和验证。失败不会产生可选候选。源 System 或所检查的直接依赖有未保存改动时，先处理改动再重新获取目标。

## Patch List 和独立候选

每次成功预演生成新的 ReviewId。默认目录为 `Saved/VisualEffectAutoFlow/Reviews/<ReviewId>/`，含规范化的 `patch.json`、含 `receipt.stepResults` 的 `review.json`、独立的 `Candidate.uasset` 及最后发布的 `index.json`。命令行的 `manifest.json` 记录候选位置。历史记录保存在本机，清理 Saved 前需备份评审目录。候选仍引用原项目的共享依赖，使用评审窗口加载。

- 打开 **Tools → Visual Effect AutoFlow → Patch lists and candidates...**，选择候选查看各步差异。上移、下移或移除步骤后，从原始 System 重放，成功后另存子候选。删除会同时移除直接和间接依赖该步的操作，最后一步删除后只剩空草稿，不能执行。
- AI 可调用 `EditPatchList(System, PatchJson, Action, StepId, OperationJson)`。初始 PatchJson 传空串，`Append` 或 `Replace` 只传一个操作对象的 JSON。`MoveBefore` 最后一个参数传目标步骤 ID 原文，空串表示末尾。`Remove` 与 `Validate` 无需操作正文。返回的 `PatchJson` 是草稿，`ChangesJson` 给出 `removedIds`、`invalidatedIds` 和 `order`。结构合法后仍须 DryRun。
- 用 `ListPatchCandidates(System)` 和 `GetCandidatePatch(System, ReviewId)` 查询。对已通过预演的记录调用 `ReviseCandidate(System, ReviewId, Action, StepId, OperationJson)`，自动编辑并再次预演，保留父 ID 和改动记录。例如 `ReviseCandidate(System, ReviewId, "Remove", "assignment", "")` 会连带移除依赖 assignment 的步骤。
- 重新打开会核对源包修订、受检依赖、候选文件及执行结果。预演绑定的 `dependencyRevision` 涵盖 System、注册表中的项目及 Niagara 直接依赖、直接引用的外部脚本与补丁涉及的预设或模块。上限 512 包、合计 256 MiB，超限拒绝预演。跨进程可用以下命令复核，复用前文 PowerShell 变量。

```powershell
$id = '<32 位 ReviewId>'
& $ue $project @common -run=VisualEffectAutoFlow -AllowCommandletRendering -RequireReady '-System=/Game/Autoflow/Systems/NS_AF_HelixColumn.NS_AF_HelixColumn' "-VerifyCandidate=$id"
```

在评审窗口打开原件和候选，核对画面、预算和性能。**Review and apply Niagara patch...** 需要人工确认，按当前策略复核后，只将已审补丁重放到原件。原件保持未保存，可通过一次 Undo 撤回整组改动。**Discard Niagara patch** 仅清除当前选择，磁盘历史保留。请勿通过替换原文件合入候选。

S1Game 的第三阶段样本仅在测试进程临时放行 HelixColumn 和指定预设，生成三步候选和撤回预设后的子候选。

```powershell
& $ue $project @common /Engine/Maps/Entry -AutoFlowCandidatePilot '-ExecCmds=Automation RunTests VisualEffectAutoFlow.Phase3' '-TestExit=Automation Test Queue Empty'
```

## 候选评测与美术验收

每份报告分别给出 `performanceStatus` 和 `visualStatus`。主指标有收益或潜在收益、且其他通道无显著回退时，`retainForArtist=true`。即使画面超差、缺图或随机种子无法对齐，也会保留候选交给 VFX Artist。请多次播放，检查分布、密度、节奏及关键形态。判为 `PotentialGain` 时只超过噪声和其中一条收益线，需要在目标负载下复测。历史 1.4 评测读取时按当前门槛重筛，原结论保留在 `archivedScreening`，不改写磁盘文件。

在 **Tools → Visual Effect AutoFlow → Patch lists and candidates...** 选中一份已经完成的候选，退出 PIE，关闭同一 System 的其他活动预览，点 **运行 A/B**。完成后刷新列表查看指标、原因和三个时刻的原版、候选、差异图。可以直接选择上次启动前的候选，评测不会切换当前待合入的补丁。

- AI 在拿到最终候选后调用一次 `EvaluateCandidate(System, ReviewId, 300)`。异步结果含 `screening`、`visualSamples`、`summaryFile` 和 `comparisonFile`。已有结果用 `GetCandidateEvaluation(System, ReviewId)` 读取。数据依赖源资产和直接依赖的原始修订，发生漂移须重新预演。保留原有 GPU 快速入口 `CompareGpuStagePreview`。
- 每次测量的文件落在 `Reviews/<ReviewId>/Evaluations/<PairId>/`。直接打开 `summary.md` 查看图文报告。`Reviews/<ReviewId>/comparison.json` 保存最近一次发布的数据，含本轮失败原因。不要拿上一次通过结果代替失败的测量。
- 启用 `fx.ParticlePerfStats.Enabled`，GPU 试点还需 `fx.Niagara.GpuProfiling.Enabled` 和可用时间戳。两个隔离世界以 60 Hz 前进，关闭可伸缩性剔除，每帧交换执行顺序。普通预览采用单实例、种子偏移为零。回放模式按配置建立相同规模的实例网格。预热 60 帧，同一窗口采集 30–600 帧。第 15、45 及采集回读结束后各取一对关键帧。工具保留资产原有的确定性设置。非确定性系统和 Effect Type 变更需人工复核。
- CPU 适用于可独立执行的持续特效，主指标是含并行任务的 GT 时间。固定机位捕获 512² 线性场景颜色，关闭自动曝光和后处理。HelixColumn 使用固定机位，其他 CPU 特效根据基线首次有效包围盒确定机位。
- GPU 主指标为每帧匹配模拟派发的总耗时 P95，不包含材质绘制和整帧开销。普通粒子走 `GpuParticles`，无需输出纹理。若能唯一匹配，附带目标 Simulation Stage 或合并的 `ParticleSpawnUpdate` 耗时，后者涵盖整段生成与更新。流体走 `GpuStage`，仍要求目标阶段完整。流体 PNG 显示私有纹理密度，误差同时计算深度和速度。场景深度、骨骼输入、外部写入及其他不支持的 DI 请在匹配场景中验证。
- 误差在可见区域并集内，按通道计算绝对差之和与两侧较大绝对值之和的比值，再取最大值。覆盖率差使用绝对占比。差异图放大 4 倍，仅用于定位。空图、裁边、非有限值和编译未就绪的关键帧无法证明画面质量，需人工复核。

**Project Settings → Plugins → Visual Effect AutoFlow → Comparison** 中可调整试点门槛。默认要求不少于 300 个负载一致的完整帧样本，P95 节省同时超过 5%、0.05 ms 和噪声初值 0.01 ms。噪声需按目标机器校准。归一化画面误差 0.03 和覆盖率变化 0.01（1 个百分点）仅用作复核提示。`savedMs` 为正表示节省，旧字段 `stageP95DeltaMs` 和 `windowP95DeltaMs` 则为候选减原版。

| 初筛结果 | 评审动作 |
|---|---|
| `RecommendReview` | 进入人工评审，复核实际负载、整帧、内存、事件契约和关键视角 |
| `Regression` | 存在显著回退，检查 GT、RT、目标阶段和模拟总量 |
| `NoBenefit` | 主指标没有足够收益，暂缓采用 |
| `VisualReview` | 保留收益或潜在收益候选，按提示复测并交给 VFX Artist |
| `Inconclusive` | 性能证据不足，按报告说明处理 |

以下离屏用例复用前文 PowerShell 变量，适用于能持续激活并产生三个有效关键帧的试点。可传一个 ID 或用 `+` 串联多个，按顺序运行。

```powershell
$ids = '<CPU 候选 ReviewId>+<GPU 候选 ReviewId>'
& $ue $project @common /Engine/Maps/Entry "-AutoFlowReviews=$ids" '-ExecCmds=Automation RunTests VisualEffectAutoFlow.Phase4' '-TestExit=Automation Test Queue Empty'
```

## 性能与对照

在 PIE 或实时预览中调用 `CaptureSystemPerformance(System, 300, true)`。一次只采一个 System，统计本进程各世界中同一资产的实例。先关闭其他同资产预览，统一画质、输入、相机和预热。输出位于 `Saved/VisualEffectAutoFlow/Performance`。GT 总量含并行工作，不能与 GTOnly 相加。GPU 仅含可归因的模拟计时，空值表示缺少有效样本。派发统计存在回读延迟，不能按帧直接相加。材质绘制和整帧收益仍需用目标设备或 Insights 检查。

```powershell
& $py $compare --manifest "$run\manifest.json" --capture A.json --out single.md
& $py $compare A.json B.json --manifest "$run\manifest.json" --out ab.md
& $py $compare A.csv B.csv NS_AF_HelixColumn --out csv-ab.md
```

S1Game 可选试点会临时在测试进程内允许 HelixColumn 的 SpawnRate，预演下调 25%，依次在两个独立预览世界中各预热 60 帧、以 60 Hz 模拟并采集 300 帧。该用例检查 CPU 模拟和采集链路，不模拟战斗负载或材质绘制。

```powershell
& $ue $project @common /Engine/Maps/Entry -AutoFlowPilot '-ExecCmds=Automation RunTests VisualEffectAutoFlow.Optimization.SpawnRatePilot' '-TestExit=Automation Test Queue Empty'
```

第二阶段用例仅在当前进程临时允许样本模块。GPU 试点生成配对采集，ManagedHlsl 用例验证完整的外部函数体提案。以下命令复用前文的 PowerShell 变量。

```powershell
& $ue $project @common /Engine/Maps/Entry -AutoFlowGpuPilot '-ExecCmds=Automation RunTests VisualEffectAutoFlow.Optimization.GpuStagePilot+VisualEffectAutoFlow.Optimization.ManagedHlsl' '-TestExit=Automation Test Queue Empty'
if ($LASTEXITCODE -ne 0) { throw '请检查 UE 自动化日志' }
$file = Get-ChildItem .\Saved\VisualEffectAutoFlow\Reviews\*\comparison.json | Sort-Object LastWriteTime -Descending | Select-Object -First 1
$pair = Get-Content $file.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
if ($pair.error) { throw $pair.error }
& $py $compare $pair.baseline.capture $pair.candidate.capture --out "$($file.DirectoryName)\ab.md"
```
