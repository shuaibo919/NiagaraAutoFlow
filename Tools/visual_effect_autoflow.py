"""Headless Visual Effect AutoFlow runner. Requires Python 3.8+ and the project's built editor."""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from uuid import uuid4

from niagara_feedback import check_plan, collect, feedback, prior_proposals, read_object, round_files, save
from niagara_replay import settings


HERE = Path(__file__).resolve()
WINDOWS = sys.platform == "win32"
BACKENDS = {
    "niagara": {
        "assetClass": "NiagaraSystem",
        "actions": ["prepare", "generate", "run", "iterate", "optimize", "evaluate", "feedback", "status"],
        "operations": ["OptimizeHlsl", "OptimizeSystem", "OptimizeEmitter", "OptimizeRenderer", "OptimizeStage",
                       "SetModuleInput", "SetInput", "LinkInput", "SetModuleEnabled", "MoveModule", "SetRenderer",
                       "BindAttribute"],
        "conditionalOperations": {
            "InsertModule": "Requires prepare.niagaraGraph.canInsertModule and graph preview permission",
            "RewriteScratch": "Requires a matching prepare.niagaraGraph.managedScratch entry and graph preview permission",
        },
        "proposalCount": [2, 8],
    },
    "cascade": {
        "assetClass": "ParticleSystem",
        "actions": ["prepare", "dry-run", "generate", "run", "status"],
        "operations": ["ScaleSpawnRate", "ScaleBurstCount", "ScaleLifetime", "SetMaxDrawCount",
                       "SetSortMode", "SetLODDistance"],
        "proposalCount": [1, 8],
        "measurement": "CascadeCpuSimulation",
    },
}


class CliParser(argparse.ArgumentParser):
    def error(self, message):
        # Adapters consume a single JSON response, including for invalid arguments.
        raise ValueError(message)


def arguments(argv=None):
    parser = CliParser(
        description="Visual Effect AutoFlow · 分析、算法提案、独立候选和离屏评测。最终由 VFX Artist 验收。",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""示例（在插件目录运行，路径含空格时加引号）
  python Tools/visual_effect_autoflow.py capabilities
  python Tools/visual_effect_autoflow.py prepare --backend cascade --system /Game/FX/P_A.P_A
  python Tools/visual_effect_autoflow.py dry-run --backend cascade --plan D:/Jobs/cascade.json
  python Tools/visual_effect_autoflow.py prepare --system /Game/FX/NS_A.NS_A --out D:/Jobs/Analysis
  python Tools/visual_effect_autoflow.py run --plan D:/Jobs/graph.json --preview-graph --replay Tools/replay.motion.json
  python Tools/visual_effect_autoflow.py generate --plan D:/Jobs/plan.json --preview-module /Game/FX/M_A.M_A
  python Tools/visual_effect_autoflow.py run --plan D:/Jobs/plan.json --preview-module /Game/FX/M_A.M_A
  python Tools/visual_effect_autoflow.py feedback D:/Jobs/RoundOne
  python Tools/visual_effect_autoflow.py iterate --previous D:/Jobs/RoundOne --plan D:/Jobs/next.json --preview-module /Game/FX/M_A.M_A
  python Tools/visual_effect_autoflow.py optimize --system /Game/FX/NS_A.NS_A --agent-argv @agent.json --rounds 2 --replay Tools/replay.motion.json --preview-module /Game/FX/M_A.M_A --preview-material /Game/FX/M_Sprite.M_Sprite
  python Tools/visual_effect_autoflow.py evaluate --system /Game/FX/NS_A.NS_A --review-id <32位ID>
  python Tools/visual_effect_autoflow.py status D:/Jobs/Analysis
agent.json 示例 ["python", "my_agent.py"]。本地程序从 stdin 读取 {task, goal, context, round, maxRounds, feedback, replay, previewGraph, previewMaterials, priorExperiments}，向 stdout 写入单个 plan JSON。
可直接由聊天 Agent 读取 context.json 与 visual_effect_autoflow_agent.md，写好 plan.json 后执行 run。""")
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("capabilities", help="离线列出协议与可选操作，资产的可用目标以 prepare 输出为准")
    for action, desc in (("prepare", "导出静态分析与优化目标"), ("dry-run", "在内存副本上校验 Cascade 计划"),
                         ("generate", "仅生成独立候选"),
                         ("run", "执行多提案并评测"), ("iterate", "基于已有评测历史执行新一轮方案"),
                         ("optimize", "分析、调用指定 Agent、执行多提案并评测"), ("evaluate", "复测已有候选")):
        cmd = sub.add_parser(action, help=desc)
        cmd.add_argument("--backend", type=str.lower, choices=BACKENDS, default="niagara",
                         help="默认为 niagara。Cascade 操作使用 --backend cascade")
        cmd.add_argument("--system", required=action not in ("dry-run", "generate", "run", "iterate"),
                         help="完整特效对象路径，可从计划中读取")
        cmd.add_argument("--project", type=Path, help="项目 .uproject 路径")
        cmd.add_argument("--editor", type=Path, help="UnrealEditor-Cmd 可执行文件路径")
        cmd.add_argument("--out", type=Path, help="本次输出目录，必须为空，默认在 Saved/VisualEffectAutoFlow/Runs 中新建")
        cmd.add_argument("--preview-module", action="append", default=[], metavar="PATH",
                         help="仅本次允许生成隔离副本的模块完整对象路径，可重复")
        cmd.add_argument("--preview-graph", action="store_true",
                         help="仅本次允许在候选副本中改写 Niagara 图、Renderer 和粒子属性绑定，不授权材质实验或转正")
        cmd.add_argument("--preview-material", action="append", default=[], metavar="PATH",
                         help="允许实验的 Sprite 材质路径，可重复。实验需要 --replay，材质只用于临时对照并在交付前回退。")
        cmd.add_argument("--timeout", type=int, default=1800, help="每次 UE 进程的超时秒数，默认 1800")
        if action not in ("prepare", "dry-run", "generate"):
            cmd.add_argument("--frames", type=int, help="每组模拟 A/B 帧数，300 到 600，默认 300。续轮沿用前轮")
            cmd.add_argument("--replay", type=Path, metavar="FILE", help="高负载模拟和场景回放配置，续轮自动沿用。静态与动态示例见 replay.example.json 和 replay.motion.json")
        if action in ("dry-run", "generate", "run", "iterate"):
            cmd.add_argument("--plan", type=Path, required=True)
        if action == "iterate":
            cmd.add_argument("--previous", type=Path, required=True, help="上一轮的运行目录")
        if action == "evaluate":
            cmd.add_argument("--review-id", action="append", required=True, help="32 位候选 ID，可重复")
        if action == "optimize":
            cmd.add_argument("--rounds", type=int, choices=range(1, 6), default=2, help="最多 1 到 5 轮，默认 2")
            cmd.add_argument("--agent-argv", required=True, help="可信本地 Agent 的 argv JSON 数组或 @JSON文件。将提供所选资产源码")
            cmd.add_argument("--agent-timeout", type=int, default=600)
            cmd.add_argument("--goal", default="结合模拟、GPU 渲染区间及叠绘实测，优化原材质下的性能与画质。单列材质实验的潜在收益与风险。")
    sub.add_parser("status", help="读取本次评测清单或分析结果，无需启动 UE").add_argument("directory", type=Path)
    fb = sub.add_parser("feedback", help="从 UE 评测清单和方案重建多轮反馈，无需启动 UE")
    fb.add_argument("directory", type=Path)
    fb.add_argument("--plan", type=Path, help="旧版单轮报告缺少计划快照时，指定对应的原始计划")
    return parser.parse_args(argv)


def check_cascade_plan(plan, system):
    # The engine validates values, target ownership and the current revision against the saved asset.
    if (plan.get("backend") != "Cascade" or plan["system"] != system
            or not isinstance(plan.get("baseRevision"), str) or not plan["baseRevision"].strip()):
        raise ValueError("Expected backend Cascade, a matching system and baseRevision from prepare")
    rows = plan.get("proposals")
    if not isinstance(rows, list) or not 1 <= len(rows) <= 8:
        raise ValueError("Cascade expects 1..8 proposals")
    ids = set()
    for row in rows:
        if not isinstance(row, dict) or not all(isinstance(row.get(k), str) and row[k].strip()
                                                for k in ("id", "reason", "check")):
            raise ValueError("Each Cascade proposal requires id, reason and check")
        if row["id"].lower() in ids:
            raise ValueError("Duplicate Cascade proposal id")
        ids.add(row["id"].lower())
        ops = row.get("operations")
        if not isinstance(ops, list) or not 1 <= len(ops) <= 64:
            raise ValueError("Cascade expects 1..64 operations per proposal")
        if any(not isinstance(op, dict) or op.get("op") not in BACKENDS["cascade"]["operations"] for op in ops):
            raise ValueError("Unknown Cascade operation. Use capabilities and the prepared targets.")


def asset(value):
    if not isinstance(value, str) or not re.fullmatch(r'/(?:[^/.\s"+\\=,]+/)+[^/.\s"+\\=,]+\.[^/.\s"+\\=,]+', value):
        raise ValueError(f"Expected full asset path like /Game/FX/NS_A.NS_A, got {value!r}")
    return value


def launcher_editor(version, executable):
    # A neighbouring source checkout can have the same minor version and a different build ID.
    manifest = Path(os.environ.get("PROGRAMDATA", "C:/ProgramData")) / "Epic/UnrealEngineLauncher/LauncherInstalled.dat"
    try:
        data = json.loads(manifest.read_text(encoding="utf-8-sig"))
        installs = data.get("InstallationList", []) if isinstance(data, dict) else []
    except (OSError, ValueError):
        installs = []
    if isinstance(installs, list):
        for entry in installs:
            if not isinstance(entry, dict) or entry.get("AppName") != f"UE_{version}":
                continue
            root = entry.get("InstallLocation")
            if isinstance(root, str) and Path(root).is_absolute():
                editor = Path(root) / "Engine/Binaries" / executable
                if editor.is_file():
                    return editor
    raise ValueError(f"Cannot locate Launcher UE {version}. Specify --editor for this project.")


def resolve_tools(args):
    if not args.project:
        projects = list(HERE.parents[3].glob("*.uproject"))
        if len(projects) != 1:
            raise ValueError("Provide --project path/to/game.uproject")
        args.project = projects[0]
    args.project = args.project.resolve()
    if args.project.suffix.lower() != ".uproject" or not args.project.is_file():
        raise ValueError(f"Missing project: {args.project}")
    if not args.editor:
        exe = "Win64/UnrealEditor-Cmd.exe" if WINDOWS else "Linux/UnrealEditor"
        association = json.loads(args.project.read_text(encoding="utf-8-sig")).get("EngineAssociation")
        if WINDOWS and isinstance(association, str) and re.fullmatch(r"\d+\.\d+", association):
            args.editor = launcher_editor(association, exe)
    if not args.editor:
        for root in list(args.project.parents)[:3]:
            direct = root / "Engine/Binaries" / exe
            if direct.is_file():
                args.editor = direct
                break
            candidates = [path for path in root.glob(f"UE*/Engine/Binaries/{exe}") if path.is_file()]
            if len(candidates) > 1:
                raise ValueError("Multiple engines found. Specify --editor for this project.")
            if candidates:
                args.editor = candidates[0]
                break
    if not args.editor or not args.editor.is_file():
        raise ValueError("Provide --editor path/to/UnrealEditor-Cmd")
    args.editor = args.editor.resolve()


def agent_command(value):
    command = json.loads(Path(value[1:]).read_text(encoding="utf-8-sig") if value.startswith("@") else value)
    if not isinstance(command, list) or not command or not all(isinstance(v, str) for v in command) or not command[0].strip():
        raise ValueError("--agent-argv requires a JSON array of command and arguments")
    if WINDOWS and Path(command[0]).suffix.lower() in (".bat", ".cmd"):
        raise ValueError("Use a native executable or interpreter for --agent-argv")
    return command


def propose(args, context, folder, number, previous):
    graph_allowed = args.preview_graph and context.get("niagaraGraph", {}).get("previewAllowed") is True
    if not graph_allowed and not any(target.get("allowed") is True for target in context["targets"]):
        raise ValueError("No authorized Niagara graph or HLSL targets. See context.json and project preview policy.")
    request = {"task": HERE.with_name("visual_effect_autoflow_agent.md").read_text(encoding="utf-8"),
               "goal": args.goal, "context": context, "round": number, "maxRounds": args.rounds,
               "feedback": previous, "replay": args.replay, "previewGraph": graph_allowed,
               "previewMaterials": args.preview_material,
               "priorExperiments": {row["id"]: row["material"] for row in prior_proposals(previous) if "material" in row}}
    log = folder / "agent.log"
    with log.open("xb") as stream:
        result = subprocess.run(args.agent_argv, input=json.dumps(request, ensure_ascii=False).encode("utf-8"),
                                stdout=subprocess.PIPE, stderr=stream, shell=False, timeout=args.agent_timeout)
    if result.returncode:
        raise ValueError(f"Agent exited with {result.returncode}, see {log}")
    plan = json.loads(result.stdout.decode("utf-8-sig"))
    if isinstance(plan, dict) and plan.get("stop") is True:
        reason = plan.get("reason")
        if not previous or not isinstance(reason, str) or not reason.strip() or plan.get("proposals"):
            raise ValueError("Early stop needs a prior round, a reason and no proposals")
        save(folder / "stop.json", plan)
        return None, reason
    check_plan(plan, args.system, context, previous, args.preview_material, args.replay, graph_allowed)
    return plan, ""


def report(folder, system=None, prepare=False):
    path = folder / ("context.json" if prepare else "manifest.json")
    data = read_object(path)
    if system and data["system"] != system:
        raise ValueError(f"Unexpected System in {path}")
    if data.get("backend") == "Cascade":
        if prepare:
            return dict(ok=data.get("ok") is True, backend="Cascade", system=data["system"],
                        baseRevision=data.get("baseRevision"), contextFile=str(path),
                        error=data.get("error", ""), targetCount=len(data.get("targets", []))), data
        return dict(data, manifestFile=str(path)), data
    if prepare:
        return {"ok": True, "system": data["system"], "contextFile": str(path),
                "baseRevision": data["baseRevision"], "targetCount": len(data["targets"]),
                "previewGraph": data.get("niagaraGraph", {}).get("previewAllowed") is True,
                "allowed": [row["targetId"] for row in data["targets"] if row.get("allowed") is True],
                "previewMaterials": [m["path"] for m in data.get("materials", {}).get("materials", [])
                                     if m.get("previewAllowed") is True]}, data
    fields = ("round", "id", "reviewId", "parentReviewId", "parentId", "ok", "error", "summaryFile",
              "advice", "frontier", "rankingStatus", "visualRisk", "diagnosticOnly")
    verdict = ("decision", "performanceStatus", "visualStatus", "savedMs", "savedPercent", "retainForArtist")
    info = {k: data[k] for k in ("system", "summaryFile", "error", "state", "stopReason", "roundCount", "partial", "failedCount") if k in data}
    if (folder / "feedback.json").is_file():
        info["feedbackFile"] = str(folder / "feedback.json")
    if (folder / "replay.json").is_file():
        info["replayFile"] = str(folder / "replay.json")
    if (folder / "comparison_overview.md").is_file():
        info["overviewFile"] = str(folder / "comparison_overview.md")
    measurements = {}
    overview = folder / "comparison_overview.json"
    if overview.is_file():
        result = read_object(overview)
        info.update({k: result[k] for k in ("approval", "rankingBasis") if k in result})
        measurements = {(r["reviewId"], r["pairId"]): r for r in result["candidates"]
                        if r.get("reviewId") and r.get("pairId")}
    info.update(ok=data.get("ok") is True, manifestFile=str(path), candidates=[])
    for row in data["candidates"]:
        row = measurements.get((row.get("reviewId"), row.get("pairId")), row)
        if row.get("materialFile") or row.get("material"):
            raise ValueError("Legacy material candidate. Re-run with --replay for a Niagara-only review.")
        item = {k: row[k] for k in fields if k in row}
        if row.get("niagaraGraph"):
            item["graphOps"] = [op["op"] for op in row["niagaraGraph"]]
        screening = row.get("screening") or {}
        item.update({k: screening[k] for k in verdict if k in screening})
        scene = row.get("replay")
        if scene:
            score = scene["screening"]
            item["simulationRetainForArtist"] = bool(screening.get("retainForArtist"))
            item["retainForArtist"] = item["simulationRetainForArtist"] or bool(score.get("retainForArtist"))
            item["scene"] = dict(performanceStatus=score.get("performanceStatus", "Inconclusive"),
                                 retainForArtist=bool(score.get("retainForArtist")),
                                 rasterComparison=scene.get("rasterComparison"),
                                 hotspot=scene.get("passComparison", {}).get("hotspot"),
                                 drawSnapshot={side: {k: d[k] for k in ("available", "drawCount", "totalMs", "hottestDraw")
                                                      if k in d} for side, d in scene.get("drawAttribution", {}).items()},
                                 motionActor=(scene.get("motion") or {}).get("actor"),
                                 savedMs=score.get("savedMs"), pairedMedianSavedMs=score.get("pairedMedianSavedMs"),
                                 rankingStatus=scene.get("rankingStatus"), visualRisk=scene.get("visualRisk", []),
                                 evidenceError=scene["evidenceError"], frontier=scene["frontier"])
        probe = row.get("materialExperiment")
        if probe:
            item["materialExperiment"] = {k: probe[k] for k in ("path", "kind", "rolledBack", "niagaraUnchanged",
                                          "error", "opportunity", "opportunityStatus", "advice") if k in probe}
            if probe.get("niagaraUnchanged") or probe.get("rolledBack") is not True:
                item.update(diagnosticOnly=True, retainForArtist=False, frontier=None)
        info["candidates"].append(item)
    return info, data


def editor_command(args):
    return [str(args.editor), str(args.project), "-unattended", "-nop4", "-nosound", "-NoSplash", "-NoLiveCoding",
            "-RenderOffscreen",
            # UE 5.9's default AllToolsets dependency would re-enable the MCP client and Niagara toolsets.
            "-DisablePlugins=RenderDocPlugin,PixWinPlugin,GPUReshape,ModelContextProtocol,AIAssistant,"
            "AllToolsets,MCPClientToolset,EditorToolset,NiagaraToolsets,ToolsetRegistry",
            "-stdout", "-UTF8Output"] + (["-d3d12"] if WINDOWS else [])


def launch(args, folder, action):
    prepare = action == "prepare"
    path = folder / ("context.json" if prepare else "manifest.json")
    if path.exists():
        raise ValueError(f"Refusing to reuse existing result {path}")
    flow_action = action.title().replace("-", "")
    cmd = editor_command(args) + [f"-FlowDir={folder}", f"-System={args.system}", f"-FlowAction={flow_action}"]
    if args.backend == "cascade":
        cmd.append("-Backend=Cascade")
    if args.preview_module:
        cmd.append("-PreviewModules=" + "+".join(args.preview_module))
    if args.preview_graph:
        cmd.append("-PreviewGraph")
    if args.preview_material:
        cmd.append("-PreviewMaterials=" + "+".join(args.preview_material))
    if action in ("prepare", "dry-run", "generate"):
        cmd.extend(["-run=VisualEffectAutoFlow", "-AllowCommandletRendering"])
    else:
        cmd.insert(2, args.replay["map"] if args.replay else "/Engine/Maps/Entry")
        cmd.extend(["-AutoFlowBatch", f"-Frames={args.frames}"])
        if args.replay is not None:
            snapshot = folder / "replay.json"
            save(snapshot, args.replay)
            cmd.append(f"-ReplayFile={snapshot.resolve()}")
    if action in ("dry-run", "generate", "run"):
        cmd.append(f"-PlanFile={args.plan}")
    elif action == "evaluate":
        cmd.append("-ReviewIds=" + "+".join(args.review_id))
    log = folder / (action + ".log")
    with log.open("xb") as stream:
        result = subprocess.run(cmd, shell=False, stdin=subprocess.DEVNULL, stdout=stream,
                                stderr=subprocess.STDOUT, timeout=args.timeout)
    if not path.is_file():
        raise ValueError(f"UE exited with {result.returncode} without {path.name}, see {log}")
    info, data = report(folder, args.system, prepare)
    if str(data.get("backend", "Niagara")).lower() != args.backend:
        raise ValueError(f"Unexpected backend in {path}")
    if result.returncode:
        info.update(ok=False, exitCode=result.returncode, log=str(log))
    return info, data


def measured_round(args, folder, plan):
    # Snapshot what is actually submitted, even when --plan points outside the job directory.
    args.plan = folder / "plan.json"
    save(args.plan, plan)
    info, manifest = launch(args, folder, "run")
    if not manifest.get("candidates") or manifest.get("error"):
        raise ValueError(manifest.get("error") or f"No candidate evidence in {folder}")
    return info


def summarize(args, previous, latest, stopped="", pending=False):
    rows = previous["candidates"]
    failed = sum(not item.get("ok") for item in rows)
    info = {k: latest[k] for k in ("ok", "exitCode", "log") if k in latest}
    # UE manifests remain untouched in their own round directories.
    info.update(schemaVersion=1, system=args.system, baseRevision=previous["baseRevision"],
                action=args.action, approval="VFXArtistRequired", roundCount=previous["roundCount"],
                history=previous["history"], partial=bool(failed), failedCount=failed,
                summaryFile=str(args.folder / "comparison_overview.md"), stopReason=stopped,
                candidates=[{k: v for k, v in row.items() if k not in ("hlsl", "material")} for row in rows])
    info["state"] = "AwaitingAgent" if pending else "Stopped" if stopped else "Completed"
    if pending:
        info["ok"] = False
    save(args.folder / "manifest.json", info)
    return report(args.folder, args.system)[0]


def iterate(args, previous=None):
    folder = args.folder
    context = None
    if args.action == "optimize":
        info, context = launch(args, folder, "prepare")
        if not info["ok"]:
            return info
    history = list(previous["history"]) if previous else []
    for _ in range(args.rounds if context else 1):
        number = len(history) + 1
        current = folder / f"round-{number:02d}"
        current.mkdir()
        if context:
            plan, stopped = propose(args, context, current, number, previous)
            if stopped:
                return summarize(args, previous, info, stopped)
        else:
            plan = args.next_plan
        info = measured_round(args, current, plan)
        history.append(round_files(current))
        previous = collect(history, folder)
        # Preserve completed rounds if a later provider call or UE job fails.
        result = summarize(args, previous, info, pending=bool(context) and number < args.rounds)
    return result


def run(args):
    if args.action == "capabilities":
        return dict(ok=True, schemaVersion=1, plugin="VisualEffectAutoFlow", defaultBackend="niagara",
                    approval="VFXArtistRequired", backends=BACKENDS)
    if args.action == "status":
        folder = args.directory.resolve()
        return report(folder, prepare=not (folder / "manifest.json").exists())[0]
    if args.action in ("feedback", "iterate"):
        prior = args.directory if args.action == "feedback" else args.previous
        if (prior / "manifest.json").is_file() and read_object(prior / "manifest.json").get("backend") == "Cascade":
            raise ValueError("Cascade does not support Niagara feedback or iteration. Use status and a new plan.")
        if args.action == "feedback":
            return dict(feedback(prior.resolve(), args.plan, refresh=True), ok=True)
    if args.action not in BACKENDS[args.backend]["actions"]:
        raise ValueError(f"{args.action} is not supported by {args.backend}. See capabilities.")
    if args.backend == "cascade" and (args.preview_module or args.preview_material or args.preview_graph
                                      or getattr(args, "replay", None)):
        raise ValueError("Cascade does not accept Niagara preview or replay options")
    previous = feedback(args.previous.resolve()) if args.action == "iterate" else None
    if hasattr(args, "replay"):
        args.replay = settings(args, previous)
    if args.action in ("dry-run", "generate", "run", "iterate"):
        args.plan = args.plan.resolve()
        plan = read_object(args.plan)
        args.system = args.system or plan["system"]
        if args.backend == "cascade":
            check_cascade_plan(plan, args.system)
        else:
            if plan.get("backend", "Niagara") != "Niagara":
                raise ValueError("Expected a Niagara plan. Use --backend cascade for Cascade plans.")
            check_plan(plan, args.system, history=previous, preview_materials=args.preview_material,
                       replay=getattr(args, "replay", None), preview_graph=args.preview_graph)
        args.next_plan = plan
    if args.action == "optimize":
        args.agent_argv = agent_command(args.agent_argv)
    if args.action == "evaluate" and not all(re.fullmatch("[a-fA-F0-9]{32}", v) for v in args.review_id):
        raise ValueError("--review-id must be a 32-character hexadecimal review ID")
    if min(args.timeout, getattr(args, "agent_timeout", 1)) <= 0:
        raise ValueError("Timeout must be positive")
    if not 300 <= getattr(args, "frames", 300) <= 600:
        raise ValueError("--frames must be between 300 and 600")
    asset(args.system)
    for path in args.preview_module + args.preview_material:
        asset(path)
    resolve_tools(args)
    folder = (args.out or args.project.parent / "Saved/VisualEffectAutoFlow/Runs" / uuid4().hex).resolve()
    folder.mkdir(parents=True, exist_ok=True)
    if any(folder.iterdir()):
        raise ValueError(f"Output directory must be empty: {folder}")
    args.folder = folder
    print(f"AutoFlow: {folder}", file=sys.stderr, flush=True)
    if args.backend == "cascade":
        if args.action != "prepare":
            args.plan = folder / "plan.json"
            save(args.plan, args.next_plan)
        return launch(args, folder, args.action)[0]
    if args.action in ("optimize", "iterate"):
        return iterate(args, previous)
    if args.action == "run":
        info = measured_round(args, folder, plan)
        collect([round_files(folder)], folder)
        info.update(report(folder, args.system)[0], ok=info["ok"])
        return info
    info, data = launch(args, folder, args.action)
    if args.action == "evaluate" and data.get("candidates"):
        from niagara_compare import compare
        compare([folder / "manifest.json"], folder)
        info.update(report(folder, args.system)[0], ok=info["ok"])
    return info


def main():
    args = None
    try:
        args = arguments()
        info = run(args)
        result = 0 if info["ok"] else 1
    except subprocess.TimeoutExpired as error:
        info, result = {"ok": False, "error": f"Process timed out after {error.timeout}s"}, 124
    except (OSError, ValueError, KeyError, TypeError) as error:
        info, result = {"ok": False, "error": str(error)}, 2
    if hasattr(args, "folder"):
        info["folder"] = str(args.folder)
        if result in (2, 124) and args.action in ("optimize", "iterate"):
            # A later Agent/process failure must not leave status reporting the last round as a success.
            path = args.folder / "manifest.json"
            try:
                partial = read_object(path) if path.exists() else dict(
                    schemaVersion=1, system=args.system, candidates=[], roundCount=0, action=args.action)
                partial.update(ok=False, state="Failed", error=info["error"], partial=bool(partial["candidates"]))
                save(path, partial)
                info.update(state="Failed", manifestFile=str(path), roundCount=partial["roundCount"])
            except (ValueError, OSError, KeyError) as failure:
                info["statusError"] = str(failure)
    print(json.dumps(info, ensure_ascii=False))
    return result


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    raise SystemExit(main())
