# VisualEffectAutoFlow

VisualEffectAutoFlow 是一个 Unreal Engine 编辑器插件，用于分析和优化已有的 **Niagara** 与 **Cascade** 特效。它可以从同一份源资产生成多个独立候选，分别与原版做 A/B 评测，再由 VFX Artist 决定是否采用。

可在编辑器中分析和预览特效，也可通过 CLI 启动离屏编辑器。命令行只生成候选和报告，源资产的修改需要人工确认。

| 能力 | Niagara | Cascade |
| --- | --- | --- |
| 静态分析 | 模块栈、粒子属性、HLSL 计算与采样热点 | 发射器、LOD、发射与寿命分布、材质引用 |
| 可调整项 | 模块输入与顺序、渲染器、属性绑定、模拟阶段、可编辑的 HLSL | 发射率、Burst 数量、寿命、绘制上限、排序、LOD 距离 |
| A/B 评测 | CPU 或 GPU 模拟，可选多实例场景回放 | 自包含 CPU Sprite 和 Mesh 的 LOD 0 模拟 |
| 人工验收 | 检查补丁和画面，确认后应用到原系统 | 对照预览，批准后另存独立资产 |

## 安装

支持原生 UE 5.8.3 和 5.9.0（Win64 Development Editor），无需 MCP 服务或引擎补丁。CLI 使用 Python 3.8+ 标准库。

1. 将 `AutoFlow-CLI` 分支下载到项目的 `Plugins/VisualEffectAutoFlow` 目录。目录下应直接包含 `VisualEffectAutoFlow.uplugin`。
2. 启用引擎自带的 Niagara 和 Cascade，重新生成项目文件并编译项目的 Editor 目标。
3. 双击一个 Niagara System，在 Niagara 编辑器中选择 **Tools → Visual Effect AutoFlow → Static analysis...**。面板会自动选中当前系统，也可以手动切换资产。从独立的 Emitter 编辑器打开时，需要先选择一个 System。

以下 PowerShell 命令均在含有 `.uproject` 的项目根目录执行。

```powershell
$cli = '.\Plugins\VisualEffectAutoFlow\Tools\visual_effect_autoflow.py'
python $cli capabilities
```

`capabilities` 离线列出命令和操作。运行时若无法自动定位工程或引擎，可用 `--project` 指定 `.uproject`，用 `--editor` 指定 `UnrealEditor-Cmd.exe`。

## Niagara 快速开始

下面用两个候选分别测试属性裁剪和属性压缩。在内容浏览器中启用「显示引擎内容」和「显示插件内容」，找到 Niagara 的 `SimpleExplosion` 模板，复制到项目的 `Content` 根目录并保存。使用已有系统时，将 `$system` 换成对应的完整对象路径。

### 1. 分析源资产

```powershell
$system = '/Game/SimpleExplosion.SimpleExplosion'
$ctx = python $cli prepare --system $system --preview-graph | ConvertFrom-Json
if (!$ctx.ok) { throw $ctx.error }
$data = Get-Content -LiteralPath $ctx.contextFile -Raw -Encoding UTF8 | ConvertFrom-Json
$data.niagaraGraph.tuning.system
```

打开 `$ctx.contextFile` 指向的 `context.json`，按需求查看以下字段。

- `staticAnalysis` 给出 HLSL 运算、纹理采样、分支与循环的静态估算。实际耗时以 A/B 采样为准。
- `niagaraGraph` 列出模块、渲染器、粒子属性和可调整参数。`--preview-graph` 仅授权本次候选的图改写。
- `targets` 列出可识别的 HLSL 调用。此列表为空时，仍可使用图操作。

### 2. 生成独立候选

确认上一步列出的 `bTrimAttributes` 和 `bCompressAttributes` 当前均为 `false`。以下计划让每个候选只改一个开关，便于分别判断收益与画面影响。

```powershell
$proposals = foreach ($key in 'bTrimAttributes', 'bCompressAttributes') {
    @{
        id = $key.Substring(1)
        targetId = 'NiagaraGraph'
        reason = "Enable $key to reduce particle data cost"
        check = 'Compare particle size, color and fade throughout the burst'
        niagaraGraph = @(@{ op = 'OptimizeSystem'; property = $key; value = $true })
    }
}
$plan = @{
    schemaVersion = 1
    system = $ctx.system
    baseRevision = $ctx.baseRevision
    proposals = @($proposals)
}
$niagaraPlan = Join-Path $ctx.folder 'plan.json'
$plan | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $niagaraPlan -Encoding UTF8
$result = python $cli generate --plan $niagaraPlan --preview-graph | ConvertFrom-Json
$result.candidates | Format-Table id, ok, reviewId, error
```

每份 Niagara 计划包含 2–8 个方案。源资产或依赖发生变化时，重新执行 `prepare` 并核对操作目标。

### 3. 评测与预览

在 Niagara 编辑器的 **Tools → Visual Effect AutoFlow → Patch lists and candidates...** 中按 `reviewId` 选择候选，对照原版并运行 A/B。也可以从命令行评测第一个生成成功的候选。

```powershell
$first = $result.candidates | Where-Object { $_.ok } | Select-Object -First 1
if (!$first) { throw 'No candidate generated. Check the errors above.' }
python $cli evaluate --system $system --review-id $first.reviewId --preview-graph --frames 300
```

短时爆发特效可能在采样窗口结束前停止。遇到有效帧不足时，先检查候选的视觉表现，再用能复现实际负载的场景评估性能。

<details>
<summary>进阶用法 · 批量评测、Agent 接入、场景回放与材质实验</summary>

已有计划时，可用 `run` 代替 `generate`，一次完成生成和评测。根据 `feedback.json` 编写 `next-plan.json` 后，可用 `iterate` 延续上轮评测。

```powershell
$round = python $cli run --plan $niagaraPlan --preview-graph --frames 300 | ConvertFrom-Json
python $cli status $round.folder
python $cli iterate --previous $round.folder --plan .\next-plan.json --preview-graph
```

- **外部 Agent** — 插件不内置模型。将可信启动程序及参数写成 JSON 数组，保存为 `agent.json`。程序从标准输入读取资产源码和评测反馈，通过标准输出返回 JSON 计划。详见 [Agent 输入与计划格式](Tools/visual_effect_autoflow_agent.md)。

  ```powershell
  python $cli optimize --system $system --preview-graph --agent-argv '@agent.json' --rounds 2
  ```

- **HLSL 改写** — 用 `--preview-module` 指定项目内的模块对象路径，选择 `allowed` 为 `true` 的目标。可选操作 `InsertModule` 和 `RewriteScratch` 需要额外的引擎写入接口。
- **场景回放** — 用 `--replay` 指定 [静态场景配置](Tools/replay.example.json) 或 [动态场景配置](Tools/replay.motion.json)。先替换地图、机位和场景对象。原生引擎可测渲染区间，单次 Draw 耗时需要额外探针。
- **材质实验** — 使用 `--preview-material` 配合回放评估材质优化空间。实验结束后回退材质改动，交付候选保留原材质。

</details>

## Cascade 快速开始

Cascade 使用 `--backend cascade`。可以先用 `dry-run` 在内存副本上检查计划，再用 `run` 生成候选并执行 A/B。

<details>
<summary>完整示例 · 将引擎教程粒子系统的持续发射率调至原来的 70%</summary>

```powershell
$asset = '/Engine/Tutorial/SubEditors/TutorialAssets/TutorialParticleSystem.TutorialParticleSystem'
$ctx = python $cli prepare --backend cascade --system $asset | ConvertFrom-Json
if (!$ctx.ok) { throw $ctx.error }
$plan = @{
    schemaVersion = 1
    backend = 'Cascade'
    system = $ctx.system
    baseRevision = $ctx.baseRevision
    proposals = @(@{
        id = 'Rate70'
        reason = 'Reduce the sustained spawn rate'
        check = 'Compare density and motion over the full lifetime'
        operations = @(@{ op = 'ScaleSpawnRate'; emitterIndex = 0; lodIndex = 0; value = 0.7 })
    })
}
$cascadePlan = Join-Path $ctx.folder 'rate.json'
$plan | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $cascadePlan -Encoding UTF8
python $cli dry-run --backend cascade --plan $cascadePlan
if ($LASTEXITCODE -ne 0) { throw 'Check the dry-run result.' }
python $cli run --backend cascade --plan $cascadePlan --frames 300
```

</details>

每份计划包含 1–8 个方案，每个方案包含 1–64 步。换用其他资产时，从 `context.json` 的 `targets` 中选取操作、发射器和 LOD 下标。GPU 粒子或依赖场景交互的效果可使用 `generate` 单独生成候选，交给美术预览。

## 查看结果

默认运行目录为 `Saved/VisualEffectAutoFlow/Runs/<id>/`。CLI 在标准输出返回 JSON，`folder` 指向该次运行目录。若使用 `--out`，请指定 `Content` 之外的空目录。

| 文件 | 用途 |
| --- | --- |
| `context.json` | 查看源资产版本、分析结果和可编辑目标 |
| `manifest.json` | 按候选查看成功状态、错误、评审 ID 和文件路径 |
| `comparison_overview.md` | 比较 Niagara 候选的实测收益与画面差异 |
| `feedback.json` | 为下一轮 Niagara 优化提供指标、失败原因和历史方案 |

每组 A/B 采集 300–600 帧。比较相同负载下的 P95、配对耗时差和波动。Niagara 的 GPU 模拟计时只覆盖模拟阶段，Cascade 的 CPU 计时不含材质绘制和过绘。缺少有效样本时，性能收益仍待确认。

## VFX Artist 验收

随机发射、运动和材质采样可能让两次播放的粒子位置不同。差异图用于定位变化，最终由 VFX Artist 反复播放，检查轮廓、密度、节奏和关键视角。

退出 PIE 后，双击原资产，在对应的 Niagara 或 Cascade 编辑器中打开 **Tools → Visual Effect AutoFlow**。

- **Niagara** — 在 **Patch lists and candidates...** 中检查候选。满足项目编辑权限后，通过 **Review and apply Niagara patch...** 应用到原系统。改动需要手动保存。
- **Cascade** — 在 **Review Cascade candidates...** 中预览原版与候选，批准或拒绝时可填写意见。批准后在 `/Game/VisualEffectAutoFlow/Approved/` 生成独立资产，原资产和引用保持不变。
