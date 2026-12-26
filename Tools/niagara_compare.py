"""Build a cross-round VFX review from paired measurements. No UE runtime needed."""
import json
import math
import os
import re
from pathlib import Path
from urllib.parse import quote

import niagara_replay


PIXEL = ("normalizedError", "coverageDelta")
DISTRIBUTION = ("distributionError", "energyDelta", "centroidShift", "colorDelta", "coverageDelta")
ENVIRONMENT = ("systemPath", "baseRevision", "dependencyRevision", "mode", "adapter", "rhi",
               "qualityLevel", "frames", "warmup", "fixedStepSeconds", "deterministic", "seedOffset")
PREVIEWS = ("baselinePng", "candidatePng", "diffPng")


def _number(value):
    return type(value) in (int, float) and math.isfinite(value)


def _load(path):
    value = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(value, dict):
        raise ValueError(f"Expected a JSON object in {path}")
    return value


def _stage(report):
    if report.get("stageComparable") is False:
        return None
    sides = [report[key].get("stage") or {} for key in ("baseline", "candidate")]
    if not sides[0].get("stageName") or any(sides[0].get(k) != sides[1].get(k)
            for k in ("stageName", "emitterHandleId", "kind", "usageId")):
        return None
    stats = [side.get("gpuFrameMs") or {} for side in sides]
    if not all(s.get("n") == report["frames"] and _number(s.get("p95")) and s["p95"] > 0 for s in stats):
        return None
    a, b = (s["p95"] for s in stats)
    return dict(stageName=sides[0]["stageName"], kind=sides[0].get("kind"),
                baselineP95Ms=a, candidateP95Ms=b, savedMs=a - b)


def _visuals(report, directory, deterministic, thresholds):
    """Collect review cues independently of timing, including for partially captured previews."""
    raw = report.get("visualSamples")
    samples = [dict(s) for s in raw if isinstance(s, dict)] if isinstance(raw, list) else []
    for sample in samples:
        for key in PREVIEWS:
            name = sample.pop(key, None)
            if isinstance(name, str) and name.lower().endswith(".png") and Path(name).name == name:
                image = directory / name
                if image.is_file():
                    sample[key] = str(image)
    valid = (not report.get("visualError") and len(samples) == 3
             and all(s.get("valid") is True and _number(s.get("tick")) for s in samples)
             and samples[0]["tick"] < samples[1]["tick"] < samples[2]["tick"]
             and all(s.get("kind") == samples[0].get("kind") for s in samples))
    quality = {}
    for key in PIXEL + DISTRIBUTION[:-1]:
        if valid and all(_number(s.get(key)) and 0 <= s[key] <= (2 if key == "normalizedError" else 1)
                         for s in samples):
            quality[key] = max(s[key] for s in samples)
    # Fluid samples measure the field before shading. They have no image distribution.
    field = valid and samples[0].get("kind") == "FluidField"
    basis = PIXEL if deterministic or field else DISTRIBUTION
    risks = _visual_risk(quality, deterministic or field, thresholds)
    if not all(key in quality for key in basis):
        risks.append("incompleteVisuals")
        basis = ()
    for side in ("baseline", "candidate"):
        if len(samples) == 3 and all(s.get(side + "Coverage") == 0 for s in samples):
            risks.append(side + "NotVisible")
    return dict(visualSamples=samples, quality=quality, qualityBasis=list(basis),
                visualRisk=risks, visualError=report.get("visualError") or "")


# Large visual changes warrant review even on a fast variant. Keep this warning separate
# from the timing verdict. Never apply the pixel tolerance to stochastic particle motion.
def _visual_risk(quality, deterministic, thresholds):
    limits = {"coverageDelta": thresholds.get("maxCoverageDelta")}
    if deterministic:
        limits["normalizedError"] = thresholds.get("maxVisualError")
    # A 50% shift in a normalized measure is a warning for triage, not an artist veto.
    return [key for key, value in quality.items()
            if (key != "normalizedError" or deterministic)
            and (value >= .5 or (_number(limits.get(key)) and value > limits[key]))]


def _raster_pair(scene, directory):
    # Never substitute the group-overlap proxy for the counting-material pass.
    counts = []
    for key in ("baseline", "candidate"):
        side = scene.get(key) or {}
        draw = side.get("rasterOverdraw")
        if not isinstance(draw, dict):
            continue
        image = draw.pop("heatmapPng", None)
        if isinstance(image, str) and image.lower().endswith(".png") and Path(image).name == image:
            path = directory / image
            if path.is_file():
                draw["heatmapPng"] = str(path)
        if draw.get("available") is not True:
            continue
        if (draw.get("method") != "AdditiveFragmentCount"
                or not all(_number(draw.get(k)) and draw[k] >= 0 for k in (
                    "tick", "width", "height", "coveredPixels", "fragments", "meanLayers", "peakLayers",
                    "screenLayers", "overlapRatio"))
                or draw["overlapRatio"] > 1 or not 0 < draw["coveredPixels"] <= draw["width"] * draw["height"]
                or draw["fragments"] < draw["coveredPixels"]):
            draw.update(available=False, reason="计数方法、尺寸或片元统计无效。")
            continue
        counts.append(draw)
    if len(counts) != 2:
        return dict(available=False, reason="缺少完整的双侧片元计数。")
    a, b = counts
    if any(a[k] != b[k] for k in ("width", "height", "tick", "method")):
        return dict(available=False, reason="计数时间、分辨率或方法不匹配。")
    return dict(available=True, tick=a["tick"], method=a["method"], savedFragments=a["fragments"] - b["fragments"],
                savedPercent=100 * (1 - b["fragments"] / a["fragments"]),
                meanLayerReduction=a["meanLayers"] - b["meanLayers"])


def _scene(report, row, directory, data, requested):
    # The scene evidence is independent of the isolated simulation verdict.
    raw = report.get("replay")
    if not requested and not raw:
        return
    scene = dict(raw if isinstance(raw, dict) else {}, label=row["label"], evidenceError="", screening={},
                 quality={}, qualityBasis=[], frontier=None, dominatedBy=[], visualSamples=[])
    row["replay"] = scene
    data["replay"] = dict(config=requested, mapRevision=scene.get("mapRevision"), scope=scene.get("scope"),
                          resolution=scene.get("resolution"), warmup=scene.get("warmup"))
    try:
        config = niagara_replay.validate(scene["config"])
        if requested and requested != config:
            raise ValueError("回放与本轮指定的地图、负载或相机设置不符。")
        data["replay"]["config"] = config
        data["replay"]["motion"] = niagara_replay.motion_evidence(scene)
        scene["rasterComparison"] = _raster_pair(scene, directory)
        scene["screening"] = niagara_replay.score(scene, data["thresholds"]["timingNoiseMs"])
        scene["passComparison"] = niagara_replay.pass_evidence(scene, data["thresholds"]["timingNoiseMs"])
        scene["drawAttribution"] = {key: niagara_replay.draw_evidence(scene[key], config["frames"])
                                    for key in ("baseline", "candidate")}
        # Foreground visibility is sampled, not proof of a missing workload. Flag it for the artist.
        scene.update(_visuals(raw, directory, data["deterministic"], row["screening"]["thresholds"]))
        row["retainForArtist"] = bool(row["screening"].get("retainForArtist") or scene["screening"]["retainForArtist"])
    except (ValueError, AttributeError, KeyError, TypeError) as failure:
        scene["evidenceError"] = scene.get("error") or f"无法核对回放。{failure}"
        data["replay"]["unverified"] = row["label"]


def _experiment(row, report, directory, data, requested):
    """Compare the final Niagara with and without the temporary material in a separate scope."""
    receipt, probe = row.get("materialExperiment"), report.get("materialExperiment")
    if receipt is None and probe is None:
        return
    if (not isinstance(probe, dict) or not isinstance(receipt, dict)
            or any(receipt.get(k) != probe.get(k) for k in ("path", "kind", "planMd5", "revision", "rolledBack", "niagaraUnchanged"))
            or not receipt.get("path") or receipt.get("kind") not in ("Graph", "Hlsl")
            or not isinstance(receipt.get("niagaraUnchanged"), bool) or receipt.get("rolledBack") is not True):
        raise ValueError("材质实验与清单不匹配或无法确认回退。")
    experiment = row["materialExperiment"] = {k: probe[k] for k in
        ("path", "kind", "planMd5", "revision", "rolledBack", "niagaraUnchanged", "error") if k in probe}
    experiment.update(opportunity=False, opportunityStatus="Inconclusive",
                      advice="材质实验缺少可靠回放证据，无法确认收益。")
    if probe.get("error") or not probe.get("replay") or row.get("ok") is not True or report.get("error"):
        return
    holder = dict(label=row["label"], screening={"thresholds": row["screening"]["thresholds"]})
    environment = dict(data)
    _scene(probe, holder, directory / "materialProbe", environment, requested)
    scene = experiment["replay"] = holder["replay"]
    score = scene["screening"]
    score["retainForArtist"] = False
    if data.get("replay") != environment["replay"]:
        scene["evidenceError"] = "实验和交付方案的地图、镜头或轨迹不一致。"
    if scene["evidenceError"] or row["replay"].get("evidenceError"):
        return
    status = score.get("performanceStatus")
    # Unrelated scene windows must not be credited to the temporary sprite material.
    local = scene["passComparison"]["intervals"].get("translucencyWindow", {}).get("performanceStatus")
    if local == status == "Gain":
        experiment.update(opportunity=True, opportunityStatus="Gain",
                          advice="透明窗口与场景耗时均有收益。请核对画面和共享材质的其他用途。")
    elif local in ("Gain", "PotentialGain"):
        experiment.update(opportunityStatus="Review",
                          advice="透明窗口存在局部改善迹象，尚未同时证实场景和透明窗口收益。请核对两者的波动与回退。")
    elif local:
        experiment.update(opportunityStatus=local,
                          advice="透明窗口未证实加速。其他区间的场景耗时变化不能归因于材质。")
    else:
        experiment["advice"] = "缺少可靠的透明窗口计时，无法将场景耗时变化归因于材质。"


def _candidate(item, manifest, directory, index, requested):
    if item.get("materialFile") or item.get("material"):
        raise ValueError("Legacy material candidates cannot enter a Niagara-only review. Re-run with --replay.")
    row = dict(item, round=index, group=None, screening={}, visualSamples=[], stage=None, quality={},
               qualityBasis=[], frontier=None, dominatedBy=[], advice="", evidenceError="",
               visualRisk=[], retainForArtist=False, rankingStatus="InsufficientEvidence")
    row.pop("replay", None)  # Only accept the measurements in the matching comparison file.
    row["label"] = f"R{index} / {row.get('id', '?')}"
    receipt = item.get("materialExperiment") or {}
    if item.get("comparisonOnly"):
        row["diagnosticOnly"] = True
    if receipt:
        if not isinstance(receipt, dict) or receipt.get("rolledBack") is not True:
            raise ValueError("Material rollback unverified. Cannot include candidate.")
        row["diagnosticOnly"] = bool(item.get("comparisonOnly") or receipt.get("niagaraUnchanged"))
    if not item.get("comparisonFile"):
        row["evidenceError"] = item.get("error") or "没有配对评测，无法比较。"
        row["advice"] = "修正提案后重试。" if item.get("error") else "请先评测候选。"
        return row, None
    try:
        path = (directory / item["comparisonFile"]).resolve()
        report = _load(path)
        if (report.get("systemPath") != manifest["system"] or report.get("baseRevision") != manifest["baseRevision"]
                or report.get("frames") != manifest["frames"]
                or any(not item.get(key) or report.get(key) != item[key] for key in ("reviewId", "pairId", "mode"))):
            raise ValueError("资产版本、评测编号、帧数或模式与本轮清单不符。")
        score = report["screening"]
        if not isinstance(score.get("thresholds"), dict):
            raise ValueError("缺少配对评测阈值。")
        metric = score["primaryMetric"]
        data = {k: report[k] for k in ENVIRONMENT}
        if (not all(data[k] for k in ("systemPath", "baseRevision", "dependencyRevision", "adapter", "rhi"))
                or not isinstance(data["deterministic"], bool)
                or metric != ("gtIncludingConcurrentMs" if data["mode"] == "CpuSimulation" else "window.gpuFrameMs")
                or data["mode"] not in ("CpuSimulation", "GpuStage", "GpuParticles")):
            raise ValueError("缺少测量环境或主指标不匹配。")
        row.update(_visuals(report, path.parent, data["deterministic"], score["thresholds"]))
        row.update(screening=score, retainForArtist=score.get("retainForArtist") is True,
                   stage=_stage(report), deterministic=data["deterministic"], comparisonFile=str(path),
                   summaryFile=str(path.with_name("summary.md")), advice=score.get("artistReview", ""))
        # The replay config fixes the workload and camera. Optional screenshots and
        # artist warning thresholds must not split a timing group or mask baseline drift.
        data.update(primaryMetric=metric, thresholds={k: v for k, v in score["thresholds"].items()
                                                      if k not in ("maxVisualError", "maxCoverageDelta")})
        _scene(report, row, path.parent, data, requested)
        _experiment(row, report, path.parent, data, requested)
        if row.get("diagnosticOnly"):
            row.update(retainForArtist=False, advice="Niagara 保持原样，仅作材质对照，不参加排名或转正。")
            score.update(retainForArtist=False, decision="DiagnosticOnly", artistReview=row["advice"])
            if row.get("replay"):
                row["replay"]["diagnosticOnly"] = True
                if row["replay"]["screening"]:
                    row["replay"]["screening"]["retainForArtist"] = False
        if (item.get("ok") is not True or report.get("error") or report.get("fullCoverage") is not True
                or score.get("performanceStatus") == "Inconclusive"):
            row["evidenceError"] = item.get("error") or report.get("error") or "配对计时证据不足。"
            if item.get("ok") is not True or report.get("error"):
                row.update(retainForArtist=False, advice="评测未完成，不能纳入交付排名。")
                score["retainForArtist"] = False
                if row.get("replay") and row["replay"]["screening"]:
                    row["replay"]["screening"]["retainForArtist"] = False
        elif not all(_number(score.get(k)) for k in ("savedMs", "savedPercent", "baselineP95Ms", "candidateP95Ms")):
            row["evidenceError"] = "缺少主指标 P95。"
        elif (not _number(data["thresholds"].get("timingNoiseMs")) or score["baselineP95Ms"] <= 0
              or score["candidateP95Ms"] <= 0 or data["thresholds"]["timingNoiseMs"] < 0):
            row["evidenceError"] = "主指标或噪声门槛无效。"
        return row, data
    except (KeyError, ValueError, TypeError, AttributeError, OSError) as error:
        row.pop("replay", None)
        row.update(screening={}, retainForArtist=False, evidenceError=f"无法核对配对报告。{error}", advice="检查报告与资产版本后重测。")
        return row, None


def _dominates(a, b):
    # Within measurement noise both candidates remain available. Only performance
    # can establish dominance, never the spatial alignment of stochastic output.
    x, y = a["screening"], b["screening"]
    noise = max(x["thresholds"]["timingNoiseMs"], y["thresholds"]["timingNoiseMs"]) + 1e-9
    pct = 100 * noise / min(x["baselineP95Ms"], y["baselineP95Ms"])
    ms_gain = x["savedMs"] - y["savedMs"]
    pct_gain = x["savedPercent"] - y["savedPercent"]
    median_gain = x.get("pairedMedianSavedMs", 0) - y.get("pairedMedianSavedMs", 0)
    return (ms_gain >= -noise and pct_gain >= -pct and median_gain >= -noise
            and (median_gain > noise or (ms_gain > noise and pct_gain > pct)))


def _rank(group, rows):
    measured = [r["screening"] for r in rows if not r.get("diagnosticOnly") and not r["evidenceError"]
                and _number(r["screening"].get("baselineP95Ms"))]
    times = [s["baselineP95Ms"] for s in measured]
    spread = max(times) - min(times) if len(times) > 1 else None
    group["baselineSpreadMs"] = spread
    group["baselineUnstable"] = spread is not None and spread > max(
        s["thresholds"]["timingNoiseMs"] for s in measured) + 1e-9

    eligible = []
    for row in rows:
        score = row["screening"]
        status = score.get("performanceStatus")
        if row.get("diagnosticOnly"):
            row["rankingStatus"] = "DiagnosticOnly"
        elif row["evidenceError"] or status == "Inconclusive":
            row["rankingStatus"] = "InsufficientEvidence"
        elif status in ("Mixed", "PotentialGain"):
            row["rankingStatus"] = "NeedsRemeasurement"
        elif status != "Gain" or score.get("retainForArtist") is not True:
            row["rankingStatus"] = "NotRanked"
        elif group["baselineUnstable"]:
            row["rankingStatus"] = "UnstableBaseline"
        else:
            eligible.append(row)
    for row in eligible:
        row["dominatedBy"] = [other["label"] for other in eligible if _dominates(other, row)]
        row["frontier"] = not row["dominatedBy"]
        row["rankingStatus"] = "Frontier" if row["frontier"] else "Dominated"
    group["frontier"] = [r["label"] for r in eligible if r["frontier"]]


def _rank_label(row):
    label = {"Frontier": "性能前沿", "Dominated": "备选", "InsufficientEvidence": "证据不足",
             "NeedsRemeasurement": "待复测", "UnstableBaseline": "基线波动待复测",
             "DiagnosticOnly": "仅对照"}.get(row["rankingStatus"], "单独核对")
    return label + (" · 画面风险需复核" if row.get("visualRisk") else "")


def _same_views(row, parent):
    keys = ("kind", "tick", "width", "height", "framing", "horizontalFovDegrees",
            "cameraYawDegrees", "cameraLocationCm", "visibilityThreshold", "relativeVisibilityThreshold")
    def views(r):
        return [tuple(sample.get(k) for k in keys) for sample in r["visualSamples"]]
    return views(row) == views(parent)


def _difference(row, parent):
    if row["evidenceError"] or parent["evidenceError"]:
        return
    new, old = row["screening"], parent["screening"]
    gain = new["savedMs"] - old["savedMs"]
    noise = max(new["thresholds"]["timingNoiseMs"], old["thresholds"]["timingNoiseMs"])
    row["changeFromParent"] = dict(
        additionalSavedMs=gain, withinNoise=abs(gain) <= noise,
        errorReduction={k: parent["quality"][k] - row["quality"][k] for k in row["qualityBasis"]
                        if k in parent["qualityBasis"]} if _same_views(row, parent) else {})
    if "pairedMedianSavedMs" in new:
        row["changeFromParent"]["additionalMedianSavedMs"] = new["pairedMedianSavedMs"] - old["pairedMedianSavedMs"]
        x, y = row["rasterComparison"], parent["rasterComparison"]
        if x.get("available") and y.get("available") and x["tick"] == y["tick"]:
            row["changeFromParent"]["additionalSavedFragments"] = x["savedFragments"] - y["savedFragments"]
        # Compare each round's own A/B savings. A graph edit may reduce coverage
        # while leaving the measured render bottleneck unchanged.
        old_pass = parent["passComparison"]["intervals"]
        differences = {}
        for name, interval in row["passComparison"]["intervals"].items():
            prior = old_pass.get(name)
            if prior and prior["scope"] == interval["scope"]:
                delta = interval["pairedMedianSavedMs"] - prior["pairedMedianSavedMs"]
                floor = max(prior["thresholds"]["timingNoiseMs"], interval["thresholds"]["timingNoiseMs"])
                differences[name] = dict(additionalMedianSavedMs=delta, withinNoise=abs(delta) <= floor)
        if differences:
            row["changeFromParent"]["passChanges"] = differences


def _lineage(rows):
    # Compare paired savings, never subtract raw timings of candidates from different runs.
    parents = {}
    for row in rows:
        parent = parents.get((row.get("parentReviewId") or "").lower())
        if parent and parent["round"] < row["round"] and parent.get("targetId") == row.get("targetId"):
            row["parentLabel"] = parent["label"]
            if row["group"] and row["group"] == parent["group"]:
                _difference(row, parent)
                if row.get("replay") and parent.get("replay"):
                    _difference(row["replay"], parent["replay"])
        if row.get("reviewId"):
            parents[row["reviewId"].lower()] = row


def _plain(text):
    return re.sub(r"([^\w\s\u0080-\uffff])", lambda m: f"&#{ord(m.group())};", " ".join(str(text or "—").split()))


def _fmt(value, percent=False):
    if not _number(value):
        return "—"
    return f"{100 * value:.2f}%" if percent else f"{value:.4f}"


def _count(value):
    return str(value) if _number(value) else "—"


def _link(path, folder):
    try:
        return quote(Path(os.path.relpath(path, folder)).as_posix(), safe="/")
    except ValueError:  # Different Windows volumes.
        return Path(path).as_uri()


def _preview(row, folder, title, names=("原版", "候选", "差异")):
    lines = []
    risks = row.get("visualRisk", [])
    if "baselineNotVisible" in risks or "candidateNotVisible" in risks:
        lines.append(f"**{title}可见性待确认**　有一侧的三个关键帧均无可见前景。请核对随机生成、遮挡、机位与材质绑定，"
                     "确认特效主体仍在后再判断这项计时收益。")
    if "incompleteVisuals" in risks:
        lines.append(f"**{title}画面资料不全**　请在目标场景多次播放核对。" + _plain(row["visualError"] or "缺少关键帧或可比较的指标。"))
    candidates = [s for s in row["visualSamples"] if s.get("valid") is True and all(s.get(k) for k in PREVIEWS)]
    if not candidates:
        return lines
    key = "distributionError" if "distributionError" in row["qualityBasis"] else "normalizedError"
    frame = max(candidates, key=lambda s: s.get(key) if _number(s.get(key)) else -1)
    label = "分布差" if key == "distributionError" else "像素差"
    return lines + [f"{title}第 {_plain(str(frame.get('tick', '')))} 帧，按{label}选取。依次为{names[0]}、{names[1]}、放大差异。",
                    " ".join(f'<img src="{_link(frame[k], folder)}" alt="{alt}" width="196">' for k, alt in
                             zip(PREVIEWS, names))]


def _scene_table(group, rows):
    config = group.get("config") or {}
    lines = [f"### 场景回放　{_plain(config.get('map'))}　·　{_count(config.get('instances'))} 实例　·　{_count(config.get('frames'))} 帧",
             "渲染为相机路径上的地图捕获 GPU 时间，排除预置 Niagara、后处理与游戏逻辑。背景为相同机位和对象姿态下去掉本次特效的对照。"
             "单独看渲染和模拟，两者不可相加或换算成实际游戏帧收益。"
             "噪声取设置下限与同帧节省量 MAD × 1.4826 的较大值。P95 与同帧中位数均超过该值才计入 Gain。"
             "两者方向相反且均超出噪声时标记 Mixed，需要复测。"]
    if group.get("motion"):
        track = group["motion"]
        lines.append(f"动态遮挡　{_plain(track['actor'])} · {_plain(track.get('mesh'))}，"
                     f"{len(config['motion']['keys'])} 个关键帧，已核对 {config['frames']} 帧的轨迹执行记录。")
    elif config.get("motion"):
        lines.append("动态轨迹缺少有效执行记录，请检查回放诊断。")
    if group["baselineUnstable"]:
        lines.append(f"组内场景原版 P95 波动 {group['baselineSpreadMs']:.4f} ms，暂停同组场景排名，保留配对结果供复测。")
    lines.append("| 方案 | 渲染 P95 原版→候选 ms | 背景 P95 ms | P95 节省 ms | 同帧节省中位 ms | 噪声 ms | 片元平均层数 原版→候选 | 像素 | 覆盖 | 分布 | 能量 | 重心 | 颜色 | 场景评审 |\n"
                 "|---|" + "---:|" * 12 + "---|")
    for scene in rows:
        score = scene["screening"]
        status = _rank_label(scene)
        layers = "—"
        if scene.get("rasterComparison", {}).get("available"):
            layers = " → ".join(_fmt(scene[k]["rasterOverdraw"]["meanLayers"]) for k in ("baseline", "candidate"))
        cells = [_plain(scene["label"]), _fmt(score.get("baselineP95Ms")) + " → " + _fmt(score.get("candidateP95Ms")),
                 _fmt(score.get("backgroundP95Ms")), _fmt(score.get("savedMs")), _fmt(score.get("pairedMedianSavedMs")),
                 _fmt(score.get("thresholds", {}).get("timingNoiseMs")), layers]
        cells += [_fmt(scene["quality"].get(k), True) for k in PIXEL + DISTRIBUTION[:-1]]
        cells.append(status + " · " + _plain(score.get("performanceStatus", "Inconclusive")))
        lines[-1] += "\n| " + " | ".join(cells) + " |"
    lines.append("片元层数由独立计数材质在单采样下测得，包含组内叠加，受不透明场景深度遮挡。"
                 "计数反映几何覆盖，无法直接推断透明度、实际着色器调用次数或耗时。"
                 "中间机位的可见组重叠率另列，采样时刻与统计口径不同。")
    return lines


def _intervals(scene, pair):
    evidence = scene.get("passComparison")
    if not evidence:
        return []
    lines = ["**GPU 渲染区间**　" + _plain(error) for error in evidence["errors"]]
    if scene.get("drawAttribution"):
        lines.append("**Draw 快照**　末帧独立复放。只用于定位热点，零值可能来自时间戳精度，不参与收益判定。")
        for side, title in zip(("baseline", "candidate"), pair.split("→")):
            draws = scene["drawAttribution"][side]
            if not draws.get("available"):
                lines.append(f"{title}　" + _plain(draws.get("reason")))
                continue
            hottest = draws["hottestDraw"]
            lines.append(f"{title}　第 {draws['tick']} 帧，{draws['drawCount']} 次绘制合计 {_fmt(draws['totalMs'])} ms。"
                         + (f"最慢 Draw {_fmt(hottest['ms'])} ms，材质 {_plain(hottest['material'])}。" if hottest else ""))
            lines.append("| 材质 | Draw 数 | 其中间接绘制 | 合计 ms | 单次峰值 ms |\n|---|---:|---:|---:|---:|")
            for m in draws["materials"]:
                lines[-1] += (f"\n| {_plain(m['material'])} | {m['drawCount']} | {m['indirectCount']} | "
                              f"{_fmt(m['totalMs'])} | {_fmt(m['maxMs'])} |")
    if not evidence["intervals"]:
        return lines
    hot = evidence["hotspot"]
    lines.append("**GPU 渲染区间**　" + (f"相对同帧背景，{_plain(hot)} 的可辨增量最大。" if hot else
                  "未找到稳定超出背景波动的区间。") + "区间可能包含多次绘制与队列间隙，不能归为单个材质或单个 Draw。")
    lines.append(f"| 区间 | P95 {pair} ms | 同帧节省中位 ms | 配对噪声 ms | 相对背景中位增量 ms | 判断 |\n"
                 "|---|---:|---:|---:|---:|---|")
    for name, item in evidence["intervals"].items():
        cells = [_plain(name), _fmt(item["baselineP95Ms"]) + " → " + _fmt(item["candidateP95Ms"]),
                 _fmt(item["pairedMedianSavedMs"]), _fmt(item["thresholds"]["timingNoiseMs"]),
                 _fmt(item["baselineOverBackgroundMedianMs"]) + " → " + _fmt(item["candidateOverBackgroundMedianMs"]),
                 _plain(item["performanceStatus"])]
        lines[-1] += "\n| " + " | ".join(cells) + " |"
    return lines


def _probe_details(experiment, folder):
    lines = [f"#### 材质实验已回退　·　{_plain(experiment.get('kind'))}　·　{_plain(experiment.get('path'))}",
             _plain(experiment.get("advice") or experiment.get("error") or "未完成材质实验。")]
    if experiment.get("error"):
        lines.append(_plain(experiment["error"]))
    scene = experiment.get("replay")
    if scene:
        if scene.get("evidenceError"):
            lines.append(_plain(scene["evidenceError"]))
        score = scene["screening"]
        lines.append("固定 Niagara，仅替换临时材质。"
                     f"场景 GPU P95 {_fmt(score.get('baselineP95Ms'))} → {_fmt(score.get('candidateP95Ms'))} ms，"
                     f"同帧节省中位数 {_fmt(score.get('pairedMedianSavedMs'))} ms，"
                     f"噪声 {_fmt(score.get('thresholds', {}).get('timingNoiseMs'))} ms。"
                     + "最差关键帧偏差　" + "、".join(
                         f"{title} {_fmt(scene['quality'].get(k), True)}" for k, title in
                         zip(PIXEL + DISTRIBUTION[:-1], ("像素", "覆盖", "分布", "能量", "重心", "色彩"))))
        lines.extend(_intervals(scene, "原材质→临时材质"))
        lines.extend(_preview(scene, folder, "材质对照", ("原材质", "临时材质", "差异")))
    return lines


def _scene_details(scene, folder):
    lines = []
    status = scene["screening"].get("performanceStatus")
    if scene["screening"].get("retainForArtist"):
        reason = ("请复核实际绘制负载和镜头表现。" if status == "Gain" else
                  "渲染收益仍需复测，结合模拟侧回退风险与动态画面验收。")
        lines.append("**场景建议**　保留给 VFX Artist。" + reason)
    if scene["evidenceError"]:
        lines.append("**场景证据限制**　" + _plain(scene["evidenceError"]))
    score = scene["screening"]
    if score:
        lines.append("同帧相对背景的耗时增量中位数　"
                     f"{_fmt(score['baselineOverBackgroundMedianMs'])} → {_fmt(score['candidateOverBackgroundMedianMs'])} ms。"
                     "包含整组特效的绘制与队列波动。负值可能来自噪声。")
    lines.extend(_intervals(scene, "原版→候选"))
    pair = scene.get("rasterComparison") or {}
    if pair.get("available"):
        lines.append(f"第 {_count(pair['tick'])} 帧几何覆盖　片元减少 {_count(pair['savedFragments'])}，"
                     f"降幅 {pair['savedPercent']:.2f}%，平均层数减少 {pair['meanLayerReduction']:.3f}。")
    else:
        lines.append("**片元计数限制**　" + _plain(pair.get("reason") or "缺少可比较的计数证据。"))
    delta = scene.get("changeFromParent")
    if delta:
        lines.append(f"相较父方案，场景 P95 节省量变化 {delta['additionalSavedMs']:+.4f} ms，"
                     f"同帧节省量中位数变化 {delta['additionalMedianSavedMs']:+.4f} ms。")
        if "additionalSavedFragments" in delta:
            lines.append(f"末帧片元节省量变化 {delta['additionalSavedFragments']:+,}。")
        hotspot = scene.get("passComparison", {}).get("hotspot")
        change = delta.get("passChanges", {}).get(hotspot)
        if change:
            lines.append(f"{_plain(hotspot)} 同帧节省量中位数变化 {change['additionalMedianSavedMs']:+.4f} ms"
                         + ("（在噪声内）。" if change["withinNoise"] else "。"))
    if scene["dominatedBy"]:
        lines.append("场景同组占优方案　" + _plain("、".join(scene["dominatedBy"])))
    for key, title in (("baseline", "原版"), ("candidate", "候选")):
        side = scene.get(key) or {}
        raster = side.get("rasterOverdraw") or {}
        if raster.get("available") is True:
            note = (f"{title}片元计数　{_count(raster.get('fragments'))} 个片元，"
                    f"覆盖 {_count(raster.get('coveredPixels'))} 像素，"
                    f"峰值 {_count(raster.get('peakLayers'))} 层，重叠占比 {_fmt(raster.get('overlapRatio'), True)}。")
            if raster.get("heatmapPng"):
                note += f" [查看热图]({_link(raster['heatmapPng'], folder)})"
            lines.append(note)
        elif raster.get("reason"):
            lines.append(f"{title}片元计数不可用　{_plain(raster['reason'])}")
        draw = side.get("overdraw") or {}
        if draw.get("available") is True:
            lines.append(f"{title}跨组估算　{_plain(draw.get('method'))}，覆盖 {_fmt(draw.get('coverage'), True)}，"
                         f"重叠占比 {_fmt(draw.get('overlapRatio'), True)}。")
        else:
            lines.append(f"{title}跨组估算不可用　{_plain(draw.get('reason'))}")
        materials = side.get("materials") or {}
        if key == "candidate" and materials == (scene.get("baseline") or {}).get("materials"):
            continue
        for mat in materials.get("materials") or []:
            if not isinstance(mat, dict):
                continue
            lines.append(f"{title}材质　{_plain(mat.get('path'))} · {_plain(mat.get('blendMode'))} · "
                         f"像素指令上限 {_count(mat.get('pixelInstructionsMax'))} · "
                         f"像素纹理采样估计 {_count(mat.get('estimatedPixelTextureSamples'))}")
    return lines + _preview(scene, folder, "场景回放")


def _graph_steps(row, folder):
    if not row.get("niagaraGraph"):
        return []
    steps = []
    for edit in row["niagaraGraph"]:
        op = edit["op"]
        if op == "SetInput":
            change = f"{edit.get('input')} = {edit.get('value')}"
        elif op == "SetModuleInput":
            field = next((k for k in ("value", "attribute", "expression", "dynamicInput", "editCondition") if k in edit), "")
            change = f"{edit.get('input')} · {field} = {edit.get(field)}"
        elif op in ("OptimizeSystem", "OptimizeEmitter", "OptimizeStage"):
            change = f"{edit.get('property')} = {edit.get('value')}"
        elif op == "RewriteScratch":
            change = f"改写已有局部算法 {edit.get('name')}"
        elif op in ("SetRenderer", "OptimizeRenderer"):
            change = f"Renderer {edit.get('rendererIndex')}　{edit.get('property')} = {edit.get('value')}"
        elif op == "BindAttribute":
            change = f"Renderer {edit.get('rendererIndex')}　{edit.get('binding')} ← {edit.get('attribute')}"
        elif op == "LinkInput":
            change = f"{edit.get('input')} ← {edit.get('attribute')}"
        elif op == "MoveModule":
            change = f"移到 {str(edit['beforeGuid'])[:8]} 之前" if edit.get("beforeGuid") else "移到当前栈末尾"
        elif op == "SetModuleEnabled":
            change = "启用模块" if edit.get("enabled") else "停用模块"
        elif op == "InsertModule":
            outputs = "、".join(str(p.get("attribute")) for p in edit.get("outputs", []) if isinstance(p, dict)) \
                if isinstance(edit.get("outputs"), list) else "—"
            change = f"{edit.get('usage')} 追加 {edit.get('name')}，写入 {outputs}"
        else:
            change = "查看操作详情"
        address = " · ".join(str(edit[k])[:8] for k in ("emitterId", "nodeGuid", "usageId") if k in edit)
        steps.append(f"{len(steps) + 1}. {_plain(address)}　{_plain(op)}　{_plain(change)}")
    heading = "**Niagara 图修改**　发射器与模块以 ID 前八位标识。保留原材质。"
    if row.get("patchFile") and Path(row["patchFile"]).is_file():
        heading += f" [查看完整补丁]({_link(row['patchFile'], folder)})"
    return [heading, "\n".join(steps)]


def _details(row, folder):
    lines = [f"### {_plain(row['label'])}"]
    if row.get("reviewId"):
        lines.append("Review ID　" + _plain(row["reviewId"]))
    if row.get("summaryFile") and row["screening"] and Path(row["summaryFile"]).is_file():
        lines.append(f"[查看逐帧对照和实测数据]({_link(row['summaryFile'], folder)})")
    lines.extend(_graph_steps(row, folder))
    for title, field in (("算法", "reason"), ("验收重点", "check"), ("模拟建议", "advice"), ("模拟证据限制", "evidenceError")):
        if row.get(field):
            lines.append(f"**{title}**　{_plain(row[field])}")
    if row["screening"].get("performanceStatus") == "Regression":
        lines.extend(_plain(reason) for reason in row["screening"].get("reasons", []) if "P95 增加" in reason)
    if row.get("parentLabel"):
        text = "由 " + _plain(row["parentLabel"]) + " 派生。"
        delta = row.get("changeFromParent")
        if delta:
            text += f"配对节省量变化 {delta['additionalSavedMs']:+.4f} ms"
            text += "（在噪声内）。" if delta["withinNoise"] else "。"
            errors = delta["errorReduction"]
            labels = {"normalizedError": "像素", "distributionError": "分布", "energyDelta": "能量",
                      "centroidShift": "重心", "colorDelta": "颜色", "coverageDelta": "覆盖"}
            if errors:
                text += "误差降幅（百分点）　" + "，".join(f"{labels[k]} {v * 100:+.3f}" for k, v in errors.items())
        else:
            text += "缺少同组完整证据，无法计算迭代差值。"
        lines.append(text)
    if row["dominatedBy"]:
        lines.append("同组占优方案　" + _plain("、".join(row["dominatedBy"])))
    if row["stage"]:
        stage = row["stage"]
        lines.append(f"{_plain(stage['stageName'])} P95　{stage['baselineP95Ms']:.4f} → {stage['candidateP95Ms']:.4f} ms")
    lines.extend(_preview(row, folder, "独立预览"))
    if row.get("replay"):
        lines.extend(_scene_details(row["replay"], folder))
    if row.get("materialExperiment"):
        lines.extend(_probe_details(row["materialExperiment"], folder))
    return "\n\n".join(lines)


def _markdown(result, folder):
    lines = ["# Niagara 特效候选评审", _plain(result["system"]) + "　·　" + _plain(result["baseRevision"]),
             "仅在同组内比较各方案相对自身原版的 P95 收益。正数代表节省，模拟计时不含整帧绘制。"
             "仅 Gain 且组内基线稳定的有效候选参加性能排名。潜在收益需复测。画面差异不参与排名或打破平局。"
             "**性能前沿不代表画面通过，最终由 VFX Artist 验收。**",
             "画面列为各项最差关键帧。随机 Spawn、运行时随机数和材质采样都可能造成差异，即使模拟种子固定也请多次播放。"
             "请结合分布、能量、重心、颜色和覆盖范围判断。流体场比较着色前的通道与覆盖范围。"
             "项目画面阈值和明显偏差仅触发复核提示，缺失数据标为 —。"]
    experiments = [row for row in result["candidates"] if row.get("materialExperiment")]
    if experiments:
        lines += ["## 给 VFX Artist 的材质建议",
                  "**全部材质实验均已回退。** 排名和交付仅使用原材质下的 Niagara 结果。"
                  "临时材质有收益时，请与材质负责人核对共享资产、双面效果、遮挡和亮度，独立决定是否另行改造。"]
        for row in experiments:
            probe = row["materialExperiment"]
            label = "仅作对照" if row.get("diagnosticOnly") else "已回退"
            detail = ""
            trial = probe.get("replay", {})
            window = trial.get("passComparison", {}).get("intervals", {}).get("translucencyWindow")
            if window and not trial.get("evidenceError"):
                detail = (f"透明窗口 P95 节省 {_fmt(window.get('savedMs'))} ms，"
                          f"同帧节省中位数 {_fmt(window.get('pairedMedianSavedMs'))} ms，"
                          f"噪声 {_fmt(window['thresholds'].get('timingNoiseMs'))} ms，"
                          f"亮度能量偏差 {_fmt(trial['quality'].get('energyDelta'), True)}。")
            lines.append(f"- {_plain(row['label'])} · {_plain(probe['path'])} · {label}　"
                         + _plain(probe.get("error") or probe.get("advice") or "实验未完成。") + detail)
    for group in result["groups"]:
        rows = [r for r in result["candidates"] if r["group"] == group["id"]]
        rows.sort(key=lambda r: (r["frontier"] is not True, not r["screening"].get("retainForArtist")))
        metric = "GT 含并行任务" if group["mode"] == "CpuSimulation" else "GPU 模拟"
        lines.extend([f"## {group['id']}　{metric}　·　{_plain(group['mode'])}",
                      f"{_plain(group['adapter'])} · {_plain(group['rhi'])} · 画质 {_plain(str(group['qualityLevel']))} · "
                      f"采样 {group['frames']} 帧 · 噪声 {_fmt(group['thresholds'].get('timingNoiseMs'))} ms"])
        if group["baselineUnstable"]:
            lines.append(f"组内原版 P95 波动 {group['baselineSpreadMs']:.4f} ms，暂停同组模拟排名，保留配对结果供复测。")
        lines.append("| 方案 | 原版→候选 ms | 节省 ms | 降幅 | 目标阶段节省 ms | 像素 | 覆盖 | 分布 | 能量 | 重心 | 颜色 | 评审 |\n"
                     "|---|---|" + "---:|" * 9 + "---|")
        for row in rows:
            score = row["screening"]
            times = _fmt(score.get("baselineP95Ms")) + " → " + _fmt(score.get("candidateP95Ms"))
            percent = score.get("savedPercent")
            status = _rank_label(row)
            cells = [_plain(row["label"]), times, _fmt(score.get("savedMs")), f"{percent:.2f}%" if _number(percent) else "—",
                     _fmt((row["stage"] or {}).get("savedMs"))]
            cells += [_fmt(row["quality"].get(k), True) for k in PIXEL + DISTRIBUTION[:-1]]
            cells.append(status + " · " + _plain(score.get("performanceStatus")))
            lines[-1] += "\n| " + " | ".join(cells) + " |"
        if group.get("replay"):
            lines.extend(_scene_table(group["replay"], [r["replay"] for r in rows]))
        lines.extend(_details(r, folder) for r in rows)
    failed = [r for r in result["candidates"] if not r["group"]]
    if failed or not result["groups"]:
        lines.append("## 暂无可比数据")
        lines.extend(_details(r, folder) for r in failed)
    return "\n\n".join(lines) + "\n"


def compare(manifests, output_dir=None):
    """Return JSON-ready per-round evidence, preserving failed candidates for follow-up."""
    documents = [(Path(p).resolve(), _load(Path(p))) for p in manifests]
    if not documents:
        raise ValueError("No run manifests")
    first = documents[0][1]
    rows, groups, members = [], {}, {}
    for index, (path, manifest) in enumerate(documents, 1):
        if any(manifest.get(k) != first.get(k) for k in ("system", "baseRevision")):
            raise ValueError("Cannot combine different systems or base revisions")
        snapshot = path.with_name("replay.json")
        requested = niagara_replay.load_config(snapshot) if snapshot.is_file() else None
        for item in manifest.get("candidates", []):
            row, data = _candidate(item, manifest, path.parent, index, requested)
            rows.append(row)
            if data:
                key = json.dumps(data, sort_keys=True, allow_nan=False)
                if key not in groups:
                    groups[key] = dict(data, id=f"G{len(groups) + 1}")
                    members[key] = []
                row["group"] = groups[key]["id"]
                members[key].append(row)
    for key in groups:
        _rank(groups[key], members[key])
        if "replay" in groups[key]:
            _rank(groups[key]["replay"], [r["replay"] for r in members[key]])
    _lineage(rows)
    result = dict(schemaVersion=1, system=first["system"], baseRevision=first["baseRevision"],
                  approval="VFXArtistRequired", rankingBasis="PerformanceOnly",
                  groups=list(groups.values()), candidates=rows)
    if output_dir is not None:
        folder = Path(output_dir).resolve()
        folder.mkdir(parents=True, exist_ok=True)
        md, data = folder / "comparison_overview.md", folder / "comparison_overview.json"
        result.update(overviewFile=str(md), overviewJson=str(data))
        md.write_text(_markdown(result, folder), encoding="utf-8")
        data.write_text(json.dumps(result, ensure_ascii=False, allow_nan=False, indent=2), encoding="utf-8")
    return result
