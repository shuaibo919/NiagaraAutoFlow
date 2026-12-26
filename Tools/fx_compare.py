"""Triage Visual Effect AutoFlow snapshots or compare native performance JSON and UE CSV captures."""
import argparse
import csv
import gzip
import json
import math
import sys
from collections import Counter
from pathlib import Path
from uuid import UUID


LEVELS = ("High", "Medium", "Low", "Info")
TIMERS = ("GTOnly", "Total", "Activation", "Waits", "RT", "GPU")
NATIVE = dict(zip(("Instances", *TIMERS), ("instances", "gtOnlyMs", "gtIncludingConcurrentMs",
                                           "activationMs", "waitMs", "rtMs", "gpuSimulationMs")))
NOTE = ("粒子计时已从 µs 转为 ms。Total 包含 GTOnly，GTOnly 包含 Activation 和 Waits。"
        "GPU 只代表 FX 模拟计数。全零 GPU、缺失列记为 —。"
        "按整个窗口计算最近秩分位数，保留 UE 填入的零。"
        "CSV 只有短名，无法证明版本、场景及输入一致，需核对同名资产和采样条件。")


def cell(value):
    return " ".join(str(value).split()).replace("|", r"\|")


def table(header, rows):
    return "\n".join("| " + " | ".join(map(cell, row)) + " |"
                     for row in [header, ["---"] * len(header), *rows])


def read_json(path):
    with path.open(encoding="utf-8-sig") as stream:
        data = json.load(stream)
    if not isinstance(data, dict) or data.get("schemaVersion") != 1:
        raise ValueError(f"{path}: expected schemaVersion 1")
    return data


def load_run(path):
    manifest = read_json(path)
    systems = manifest["systems"]
    if not systems or len(systems) != manifest["discovered"] or not manifest["runId"]:
        raise ValueError(f"{path}: empty or incomplete manifest")
    seen = set()
    for row in systems:
        asset = row["systemPath"]
        if asset.casefold() in seen:
            raise ValueError(f"duplicate manifest path: {asset}")
        seen.add(asset.casefold())
        row["name"] = asset.rsplit(".", 1)[-1]
        row["counts"] = None
        if not row.get("snapshot"):
            if not row.get("error"):
                raise ValueError(f"{asset}: missing snapshot or error")
            continue
        source = (path.parent / row["snapshot"]).resolve()
        if source.parent != path.parent.resolve():
            raise ValueError(f"{asset}: snapshot must be beside manifest.json")
        snap = read_json(source)
        if (snap["systemPath"] != asset or snap["runId"] != manifest["runId"]
                or snap["baseRevision"] != row["baseRevision"]
                or snap["compilation"]["readiness"] != row["readiness"]):
            raise ValueError(f"{source}: snapshot identity or readiness differs from manifest")
        findings = snap["audit"]["findings"]
        if not isinstance(findings, list) or any(f["severity"] not in LEVELS for f in findings):
            raise ValueError(f"{source}: invalid audit findings")
        counts = Counter(f["severity"] for f in findings)
        row["counts"] = tuple(counts[level] for level in LEVELS)
        emitters = snap["emitters"]
        enabled = [e for e in emitters if e["enabled"]]
        row["emitters"] = f"{len(enabled)}/{len(emitters)}"
        stages = [e.get("simulationStages") for e in enabled]
        row["stages"] = sum(map(len, stages)) if all(isinstance(s, list) for s in stages) else "—"
        row["actions"] = []
        if row["readiness"] != "Ready":
            row["actions"].append("先在目标 RHI 验证编译，缓存数据可能过期。")
        if findings:
            first = min(findings, key=lambda f: LEVELS.index(f["severity"]))
            target = first.get("emitterName") or "System"
            row["actions"].append(f'{first["ruleId"]} / {target} · {first["suggestion"]}')
        if snap.get("packageDirty") or not row["baseRevision"]:
            row["actions"].append("基线不可用，跳过采样关联。")
            row["baseRevision"] = None
    return manifest


def static_report(rows, run_id):
    ranked = sorted(rows, key=lambda r: r["counts"] or (), reverse=True)
    entries = []
    for row in ranked:
        counts = "/".join(map(str, row["counts"])) if row["counts"] is not None else "—"
        action = " ".join(row.get("actions", [])) or "无命中"
        if row.get("error"):
            action = "导出异常 · " + row["error"]
        entries.append([row["systemPath"], row.get("readiness", "—"), row.get("emitters", "—"), row.get("stages", "—"),
                        counts, action, row.get("snapshot", "—")])
    return "\n\n".join([
        f"## 静态排查 · {run_id}",
        f"{len(entries)} 个 System，{sum(bool(r.get('error')) for r in rows)} 个异常。"
        "优先按 High、Medium、Low、Info 命中数依次降序。每项列出最高级别的一条建议，不能据此判断耗时或删除属性。",
        "Emitter 列为启用数/总数。Stage 是启用发射器下声明的阶段数，缺少阶段信息时记为 —，实际 dispatch 需另采。",
        table(["System", "编译", "Emitter", "Stage", "H/M/L/I", "建议核查", "快照"], entries)
    ])


class Capture:
    def __init__(self, path):
        self.path = path
        opener = gzip.open if path.suffix.lower() == ".gz" else open
        with opener(path, "rt", encoding="utf-8-sig", errors="replace", newline="") as stream:
            rows = [row for row in csv.reader(stream) if row]
        # The final EVENTS header includes columns first observed during capture.
        headers = [i for i, row in enumerate(rows) if row[0] == "EVENTS"]
        if len(headers) != 2 or headers[0] != 0 or headers[1] < 2:
            raise ValueError(f"{path}: expected a complete UE CSV with two EVENTS headers")
        header = rows[headers[1]]
        self.frames = rows[1:headers[1]]
        if header[:len(rows[0])] != rows[0] or any(len(row) > len(header) for row in self.frames):
            raise ValueError(f"{path}: inconsistent CSV headers or frame lengths")
        self.index = {}
        for idx, key in enumerate(header):
            key = key.casefold()
            if key.startswith("particles/") or key == "frametime":
                if key in self.index:
                    raise ValueError(f"{path}: ambiguous column {key}")
                self.index[key] = idx

    def series(self, key, scale=1.0):
        idx = self.index.get(key.casefold())
        values = []
        if idx is not None:
            for row in self.frames:
                if idx < len(row) and row[idx].strip():
                    value = float(row[idx]) * scale
                    if not math.isfinite(value) or value < 0:
                        raise ValueError(f"{self.path}: invalid sample for {key}")
                    values.append(value)
        return sorted(values)

    def system(self, name):
        count = self.series(f"Particles/Count/{name}")
        if not any(count):
            return None
        data = {"Instances": count}
        for key in TIMERS:
            values = self.series(f"Particles/{key}/{name}", 0.001)
            data[key] = [] if key == "GPU" and not any(values) else values
        return data


def p95(values):
    return values[math.ceil(len(values) * .95) - 1]


def summarize(values):
    if not values:
        return "—"
    n = len(values)
    return f"{n} / {values[math.ceil(n * .5) - 1]:.4f} / {p95(values):.4f} / {values[-1]:.4f}"


def compare(a, b, name, candidate):
    na, nb = len(a.frames), len(b.frames)
    left, right = a.system(name), b.system(candidate)
    if not left or not right:
        raise ValueError("No active Particles/Count samples on one side. Check names and fx.DetailedCSVStats.")
    entries = []
    left["FrameTime"], right["FrameTime"] = a.series("FrameTime"), b.series("FrameTime")
    matched = len(left["Instances"]) == na == nb == len(right["Instances"])
    for key, x in left.items():
        y = right[key]
        delta = f"{p95(y) - p95(x):+.4f}" if matched and len(x) == na == len(y) else "—"
        entries.append([key, summarize(x), summarize(y), delta])
    return "\n\n".join([
        f"## 实测 A/B · {name} → {candidate}",
        f"A · {a.path.name}（{na} 帧）  \nB · {b.path.name}（{nb} 帧）",
        table(["指标", "A n / P50 / P95 / max", "B n / P50 / P95 / max", "B − A P95"], entries),
        "Instances 为实例数，FrameTime 为整帧时间。帧数不同或样本不全的列不计算差值。" + NOTE
    ])


def measured_report(capture, rows):
    n = len(capture.frames)
    entries = []
    unmatched = []
    names = Counter(row["name"].casefold() for row in rows)
    for row in rows:
        name = row["name"]
        metrics = capture.system(name)
        if not metrics or row["counts"] is None or not row["baseRevision"]:
            unmatched.append(row["systemPath"])
            continue
        if names[name.casefold()] != 1:
            raise ValueError(f"ambiguous CSV short name in manifest: {name}")
        values = []
        for key in ("Instances", "GTOnly", "Total", "RT", "GPU", "Activation"):
            series = metrics[key]
            if len(series) != n:
                values.append(f"{len(series)}/{n} 帧" if series else "—")
            else:
                value = series[-1] if key in ("Instances", "Activation") else p95(series)
                values.append(f"{value:g}")
        order = p95(metrics["GTOnly"]) if len(metrics["GTOnly"]) == n else -1
        entries.append((order, [row["systemPath"], *values]))
    if not entries:
        raise ValueError("No active systems matched the snapshots. Check names and fx.DetailedCSVStats.")
    entries.sort(key=lambda entry: entry[0], reverse=True)
    return "\n\n".join([
        f"## 实测 · {capture.path.name} · {n} 帧",
        "按完整 GTOnly P95 降序。覆盖不全时仅显示采样帧数。" + NOTE,
        table(["System", "实例峰值", "GTOnly P95", "Total P95", "RT P95", "GPU P95", "Activation 峰值"],
              [entry for _, entry in entries]),
        "无可用基线或未采到活动实例的 System · " + ("、".join(unmatched) or "无")
    ])


def load_native(path):
    data = read_json(path)
    if (not all(isinstance(data[k], str) and data[k] for k in ("systemPath", "runId"))
            or not isinstance(data["baseRevision"], str)
            or not isinstance(data["requestedDispatches"], bool)
            or any(type(data[k]) is not int for k in ("frames", "activeFrames", "qualityLevel"))
            or not 0 < data["activeFrames"] <= data["frames"]):
        raise ValueError(f"{path}: invalid capture identity, quality or frame counts")
    for key, stats in [(k, data[k]) for k in NATIVE.values()] + list(data["dispatchMs"].items()):
        per_frame = key in NATIVE.values()
        if key == "gpuSimulationMs" and stats is None:
            continue
        if type(stats["n"]) is not int or stats["n"] < 0 or (per_frame and stats["n"] > data["frames"]):
            raise ValueError(f"{path}: invalid sample count for {key}")
        if not per_frame and (not stats["n"] or not stats["peak"] <= stats["sum"] < math.inf):
            raise ValueError(f"{path}: invalid dispatch summary for {key}")
        if not stats["n"]:
            data[key] = None
        elif (not 0 <= stats["p50"] <= stats["p95"] <= stats["peak"]
              or not math.isfinite(stats["peak"])):
            raise ValueError(f"{path}: invalid quantiles for {key}")
        elif key == "gpuSimulationMs" and not stats["peak"]:
            data[key] = None
    if not data["instances"] or not data["instances"]["peak"] or data["instances"]["n"] < data["activeFrames"]:
        raise ValueError(f"{path}: inconsistent active instance coverage")
    return data


def stage_key(group):
    # A duplicate asset can change its object path or rename its stages. Never join by name or index.
    kind = group["kind"]
    if kind not in ("SimulationStage", "ParticleSpawnUpdate"):
        return None
    emitter = UUID(group["emitterHandleId"])
    usage = UUID(group["usageId"]) if kind == "SimulationStage" else None
    if not emitter.int or (usage is not None and not usage.int):
        raise ValueError("Invalid zero GUID in dispatch group")
    return emitter, usage


def stage_stats(group, key):
    if group is None:
        return None
    stats = group[key]
    if stats is None and key == "gpuFrameMs":
        return None
    if (type(stats["n"]) is not int or stats["n"] < 1
            or not 0 <= stats["p50"] <= stats["p95"] <= stats["peak"] <= stats["sum"] < math.inf):
        raise ValueError(f'{group["stageName"]}: invalid {key} summary')
    return stats


def stage_cell(stats):
    if not stats:
        return "—"
    if not stats["sum"]:
        return f'{stats["n"]} / — / — / —'
    return f'{stats["n"]} / {stats["p50"]:.4f} / {stats["p95"]:.4f} / {stats["sum"]:.4f}'


def stage_delta(a, b, matched):
    if not a or not b:
        return "—"
    count = b["n"] - a["n"]
    if count or not matched or not a["sum"] or not b["sum"]:
        return f"{count:+d} / — / — / —"
    return f"{count:+d} / " + " / ".join(f"{b[k] - a[k]:+.4f}" for k in ("p50", "p95", "sum"))


def stage_report(captures, matched):
    if not any("dispatchGroups" in d and d["requestedDispatches"] for d in captures):
        return []
    parts = ["### GPU 模拟阶段与派发"]
    windows = []
    groups = {}
    for label, data in zip("AB", captures):
        window = data.get("dispatchWindow", {})
        frames, contexts = window.get("matchedGpuFrames", 0), window.get("matchedContexts", 0)
        if any(type(v) is not int or v < 0 for v in (frames, contexts)):
            raise ValueError("Invalid GPU dispatch coverage")
        status = data.get("dispatchStatus", "旧版采集缺少阶段标识")
        parts.append(f"{label} · {status} · 匹配 {frames} 个 GPU 回调帧，{contexts} 个上下文")
        windows.append(frames)
        matched = matched and status == "Sampled" and contexts == 1 and frames == data["frames"]
        for i, group in enumerate(data.get("dispatchGroups", [])):
            identity = stage_key(group) or (label, i)
            pair = groups.setdefault(identity, {})
            if label in pair:
                raise ValueError(f'{label}: duplicate dispatch identity for {group["stageName"]}')
            pair[label] = group

    if not groups:
        return parts + ["未采到可归因的派发。检查 GPU 发射器、渲染视图、RHI 和 Niagara GPU Profiler。缺样不代表耗时为零。"]
    both = len(captures) == 2
    header = ["Emitter / Stage", "来源", "统计单位", "A n / P50 / P95 / 合计"]
    if both:
        header.extend(["B n / P50 / P95 / 合计", "B − A n / P50 / P95 / 合计"])
        matched = matched and windows[0] == windows[1]
        if not matched:
            parts.append("采样窗口不匹配、缺样或存在多个 GPU 上下文，隐藏阶段耗时差。")

    def total(pair):
        return max(g["dispatchMs"]["sum"] for g in pair.values())

    totals = [d.get("dispatchWindow", {}).get("gpuFrameMs") for d in captures]
    aggregate = ["全部匹配的模拟派发", "按回调求和", "GPU 回调帧", *map(stage_cell, totals)]
    if both:
        aggregate.append(stage_delta(*totals, matched))
    entries = [aggregate]
    for pair in sorted(groups.values(), key=total, reverse=True):
        names = [f'{g["emitterName"]} / {g["stageName"]}' for g in pair.values()]
        name = " → ".join(dict.fromkeys(names))
        kind = next(iter(pair.values()))["kind"]
        for key, unit in (("gpuFrameMs", "GPU 回调帧"), ("dispatchMs", "单次派发")):
            stats = [stage_stats(pair.get(label), key) for label in "AB"[:len(captures)]]
            entry = [name, kind, unit, *map(stage_cell, stats)]
            if both:
                complete = all(g.get("gpuFrameMs") and g["gpuFrameMs"]["n"] == windows[0] for g in pair.values())
                entry.append(stage_delta(*stats, matched and complete))
            entries.append(entry)
    parts.append(table(header, entries))
    parts.append("时间单位为 ms。每个 GPU 回调帧只累计该组在该次回调中收到的派发，未出现的帧不补零。"
                 "回读有延迟，无法逐帧对应游戏线程。两行描述同一批模拟派发，不能相加，也不含材质绘制。"
                 "仅覆盖可归属到发射器的派发。DI 候选与来源不明的分组无法确认对应的阶段，缺样或累计时间为零时耗时记为 —。")
    if both:
        parts.append("SimulationStage 按发射器 Handle ID 和阶段 Usage ID 匹配，内置 ParticleSpawnUpdate 按发射器 Handle ID 匹配。"
                     "其余来源仅单侧展示，名称相同不代表同一阶段。仅在窗口匹配、单上下文、回调帧数及该行样本数相同时计算耗时差。")
    return parts


def native_report(paths, rows):
    captures = [load_native(path) for path in paths]
    a = captures[0]
    if rows:
        rows = [r for r in rows if r["systemPath"] == a["systemPath"]]
        if (len(rows) != 1 or rows[0]["counts"] is None or not rows[0]["baseRevision"]
                or rows[0]["baseRevision"] != a["baseRevision"]):
            raise ValueError("Baseline systemPath and baseRevision must match a valid manifest snapshot.")
    parts = ["## 原生实测" + (" A/B" if len(captures) == 2 else "")]
    matched = False
    header = ["指标"]
    for label, path, data in zip("AB", paths, captures):
        header.append(f"{label} n / P50 / P95 / max")
        parts.append(f'{label} · {path.name} · {data["systemPath"]} · 修订 {data["baseRevision"] or "未知（无法核验）"}'
                     f' · 质量档 {data["qualityLevel"]} · 活动 {data["activeFrames"]}/{data["frames"]} 帧'
                     f' · dispatch 采样请求 {"开" if data["requestedDispatches"] else "关"}')
    if len(captures) == 2:
        b = captures[1]
        if a.get("pairId") or b.get("pairId"):
            if (a.get("pairId") != b.get("pairId") or a.get("pairRole") != "Baseline"
                    or b.get("pairRole") != "Candidate"):
                raise ValueError("Expected Baseline and Candidate from the same paired session.")
            parts.append(f'配对采集 · {a["pairId"]}。两个独立预览世界共用编辑器帧，逐帧交换模拟提交顺序。')
        if a["runId"] == b["runId"] or a["qualityLevel"] != b["qualityLevel"]:
            raise ValueError("A/B requires different runId values and the same qualityLevel.")
        header.append("B − A P95")
        matched = (all(a[k] == b[k] for k in ("frames", "activeFrames", "requestedDispatches"))
                   and all(d["instances"]["n"] == d["frames"] for d in captures))
        if not matched:
            parts.append("帧数、活动覆盖或 dispatch 采样设置不一致，或实例采样不完整，已隐藏耗时与实例数差值。")
    entries = []
    for label, key in NATIVE.items():
        stats = [data[key] for data in captures]
        entry = [label] + [f'{s["n"]} / {s["p50"]:.4f} / {s["p95"]:.4f} / {s["peak"]:.4f}' if s else "—"
                           for s in stats]
        if len(captures) == 2:
            full = matched and all(s and s["n"] == a["frames"] for s in stats)
            entry.append(f'{b[key]["p95"] - a[key]["p95"]:+.4f}' if full else "—")
        entries.append(entry)
    parts.append(table(header, entries))
    parts.append("Instances 为实例数，其他指标单位为 ms。Total 包含 GTOnly。GT/RT 包含非活动帧，"
                 "GPU 行按渲染线程收到的回读统计，可能合并多帧。评估模拟请查看下方按 GPU 回调计算的合计。"
                 "无数据或不足整窗的差值记为 —。计时覆盖进程内同一 System 的所有实例，请核对场景、实例负载和画面一致性。")
    parts.extend(stage_report(captures, matched))
    dispatches = []
    for label, data in zip("AB", captures):
        if "dispatchGroups" in data:
            continue
        hottest = sorted(data["dispatchMs"].items(), key=lambda item: item[1]["sum"], reverse=True)
        for stage, s in hottest[:5]:
            dispatches.append([label, stage, s["n"], f'{s["p95"]:.4f}', f'{s["sum"]:.4f}'])
    if dispatches:
        parts.append("各次采集按累计耗时列出前 5 个 dispatch 分组。按单次派发统计，存在回读延迟，不能逐帧对齐。")
        parts.append(table(["采集", "Emitter ID / Stage 或 DI", "次数", "P95 ms", "合计 ms"], dispatches))
    return "\n\n".join(parts), rows


def main():
    cli = argparse.ArgumentParser(description=__doc__, epilog="A/B: A.json B.json or A.csv B.csv SystemName")
    cli.add_argument("baseline", type=Path, nargs="?")
    cli.add_argument("candidate", type=Path, nargs="?")
    cli.add_argument("system", nargs="?", help="Unique System short name for CSV A/B only")
    cli.add_argument("--candidate-system", help="Short name for a renamed candidate")
    cli.add_argument("--manifest", type=Path, help="VisualEffectAutoFlow manifest.json and sibling snapshots")
    cli.add_argument("--capture", type=Path, help="Single performance .json, or .csv/.csv.gz with --manifest")
    cli.add_argument("--out", type=Path, help="Write UTF-8 Markdown instead of stdout")
    args = cli.parse_args()
    paths = [path for path in (args.baseline, args.candidate, args.capture) if path]
    native = any(path.suffix.lower() == ".json" for path in paths)
    if args.baseline:
        if not args.candidate or args.capture or (not native and not args.system):
            cli.error("A/B expects A.json B.json or A.csv B.csv SystemName without --capture")
        if native and (args.system or args.candidate_system or any(p.suffix.lower() != ".json" for p in paths)):
            cli.error("Native A/B expects two performance JSON files without short names")
    elif (not args.manifest and not native) or args.candidate_system:
        cli.error("Provide A.json B.json, --capture A.json, A.csv B.csv SystemName or --manifest manifest.json [--capture FILE]")
    try:
        run = load_run(args.manifest) if args.manifest else None
        rows = run["systems"] if run else []
        sections = ["# Visual Effect AutoFlow"]
        if native:
            measured, rows = native_report(paths, rows)
            sections.append(measured)
        elif args.baseline:
            candidate = args.candidate_system or args.system
            if run:
                selected = [r for r in rows if r["name"].casefold() == args.system.casefold()]
                if len(selected) != 1 or selected[0]["counts"] is None or not selected[0]["baseRevision"]:
                    raise ValueError("Baseline System must have exactly one matching snapshot and unique short name.")
                if sum(r["name"].casefold() == candidate.casefold() for r in rows) > 1:
                    raise ValueError(f"ambiguous candidate short name: {candidate}")
                rows = selected
                sections.append("基线修订 · " + rows[0]["baseRevision"])
            sections.append(compare(Capture(args.baseline), Capture(args.candidate), args.system, candidate))
        elif args.capture:
            sections.append(measured_report(Capture(args.capture), rows))
        if run:
            sections.append(static_report(rows, run["runId"]))
        report = "\n\n".join(sections)
        if args.out:
            if args.out.suffix.lower() != ".md":
                cli.error("--out expects a .md file")
            args.out.write_text(report + "\n", encoding="utf-8")
        else:
            if not sys.stdout.isatty():
                sys.stdout.reconfigure(encoding="utf-8")
            print(report)
    except (OSError, ValueError, csv.Error, EOFError, KeyError, TypeError, AttributeError) as exc:
        cli.error(f"Cannot use input: {exc}")


if __name__ == "__main__":
    main()
