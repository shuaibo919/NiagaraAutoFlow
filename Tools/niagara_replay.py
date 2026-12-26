"""Scene replay inputs and paired GPU evidence. Python 3.8+, no engine access."""
import json
import math
import re
from pathlib import Path
from statistics import median


def number(value):
    return (type(value) is int and value.bit_length() <= 1023) or (type(value) is float and math.isfinite(value))


def vector(values, bound):
    return (isinstance(values, list) and len(values) == 3
            and all(number(n) and abs(n) <= bound for n in values))


def validate(config):
    if not isinstance(config, dict) or not isinstance(config.get("map"), str) or not re.fullmatch(
            r"/Game/(?:[\w-]+/)*[\w-]+", config["map"]):
        raise ValueError("Replay map must be a project package such as /Game/FX/Map")
    for field, low, high in (("instances", 2, 128), ("frames", 24, 240), ("spacingCm", 1, 5000), ("fov", 10, 120)):
        value = config.get(field)
        if (not number(value) or not low <= value <= high
                or (field in ("instances", "frames") and int(value) != value)):
            raise ValueError(f"Replay {field} must be in {low}..{high}")
    for key in ("origin", "camera", "cameraEnd", "lookAt"):
        if not vector(config.get(key), 1e7):
            raise ValueError(f"Replay {key} must contain three finite coordinates in cm")
    if "motion" in config:
        track = config["motion"]
        if not isinstance(track, dict) or not isinstance(track.get("actor"), str) or not track["actor"].strip():
            raise ValueError("Replay motion requires one unique mesh actor name or label")
        keys, last = track.get("keys"), -1
        if not isinstance(keys, list) or not 2 <= len(keys) <= config["frames"]:
            raise ValueError("Replay motion needs 2..frames keyframes")
        for i, key in enumerate(keys):
            frame = key.get("frame") if isinstance(key, dict) else None
            if (not number(frame) or frame != int(frame) or not last < frame < config["frames"]
                    or not vector(key.get("offsetCm"), 1e7) or not vector(key.get("rotationDeg"), 360)):
                raise ValueError(f"Invalid motion key {i}. Use increasing frame indices, offsetCm and rotationDeg")
            last = frame
        if keys[0]["frame"] != 0 or last != config["frames"] - 1:
            raise ValueError("The first and last motion keys must span the replay")
    return config


def motion_evidence(scene):
    """Require the intended object and a complete replay before comparing dynamic and static costs."""
    config, motion = scene["config"], scene.get("motion")
    if "motion" not in config and not motion:
        return None
    frames = config["frames"]
    if (not isinstance(motion, dict) or "motion" not in config or motion.get("complete") is not True
            or motion.get("actor") != config["motion"]["actor"] or not motion.get("path")
            or motion.get("appliedFrames") != frames or motion.get("lastFrame") != frames - 1):
        raise ValueError("动态回放缺少目标对象或帧轨迹，不能比较。")
    samples = motion.get("samples") or []
    expected = {k["frame"] for k in config["motion"]["keys"]} | {int(frames) // 2}
    if (not isinstance(samples, list)
            or any(not isinstance(s, dict) or not number(s.get("frame"))
                   or not vector(s.get("locationCm"), 1e8) or not vector(s.get("rotationDeg"), 360) for s in samples)
            or not expected.issubset(s["frame"] for s in samples)):
        raise ValueError("缺少实际动态关键帧位置或旋转。")
    return {k: motion.get(k) for k in ("actor", "path", "mesh", "startLocationCm", "startRotationDeg",
                                       "startScale", "interpolation", "samples")}


def load_config(path):
    return validate(json.loads(path.read_text(encoding="utf-8-sig")))


def settings(args, previous):
    """Reuse the previous immutable workload. Explicit configuration changes need a new run."""
    selected = load_config(args.replay) if args.replay else None
    if previous:
        latest = previous["history"][-1]
        manifest = Path(latest["manifestFile"])
        snapshot = manifest.with_name("replay.json")
        if latest.get("replayFile") or snapshot.is_file():
            prior = load_config(snapshot)
            if selected and selected != prior:
                raise ValueError("Replay settings differ from the previous round. Start a new run or evaluate.")
            selected = prior
        elif selected:
            raise ValueError("Previous round has no replay. Start a new run or evaluate with --replay.")
        frames = json.loads(manifest.read_text(encoding="utf-8-sig"))["frames"]
        if selected and args.frames is not None and args.frames != frames:
            raise ValueError("Simulation frames differ from the previous replay. Start a new run or evaluate.")
        if args.frames is None:
            args.frames = frames
    if args.frames is None:
        args.frames = 300
    return selected


def score(scene, floor):
    """Keep frame correspondence. The camera path is not a sequence of IID samples."""
    frames = scene["config"]["frames"]
    if scene.get("complete") is not True or scene.get("error"):
        raise ValueError(scene.get("error") or "场景采集未完成。")
    if not isinstance(scene.get("mapRevision"), str) or not scene["mapRevision"] or not number(floor) or floor < 0:
        raise ValueError("缺少地图版本或有效噪声下限。")
    a, b, background = (scene[key]["sceneGpuMs"] for key in ("baseline", "candidate", "background"))
    for stats in (a, b, background):
        if (stats["n"] != frames or not isinstance(stats["samples"], list) or len(stats["samples"]) != frames
                or not all(number(v) and v > 0 for v in stats["samples"])
                or not all(number(stats[k]) and stats[k] > 0 for k in ("p50", "p95"))
                or stats["p95"] != sorted(stats["samples"])[math.ceil(.95 * frames) - 1]):
            raise ValueError("场景时间戳缺失、无效，或与报告帧数和 P95 不一致。")
    return _paired(a, b, background, floor, "sceneGpuMs")


def _band(samples, center, floor):
    mad = median(abs(d - center) for d in samples)
    # A conservative variability band, not a confidence interval or a significance test.
    return mad, max(floor, 1.4826 * mad)


def _paired(a, b, background, floor, metric):
    paired = [left - right for left, right in zip(a["samples"], b["samples"])]
    # This control includes the entire FX group and render queue jitter. Preserve negative measurements.
    increments = [[v - base for v, base in zip(side["samples"], background["samples"])] for side in (a, b)]
    typical = median(paired)
    mad, noise = _band(paired, typical, floor)
    gain = a["p95"] - b["p95"]
    above, below = max(gain, typical) > noise + 1e-9, min(gain, typical) < -noise - 1e-9
    if above and below:
        status = "Mixed"
    elif above:
        status = "Gain" if min(gain, typical) > noise + 1e-9 else "PotentialGain"
    else:
        status = "Regression" if below else "NoBenefit"
    return dict(primaryMetric=metric, baselineP95Ms=a["p95"], candidateP95Ms=b["p95"],
                backgroundP95Ms=background["p95"], savedMs=gain,
                savedPercent=gain / a["p95"] * 100 if a["p95"] else None,
                baselineOverBackgroundMedianMs=median(increments[0]), candidateOverBackgroundMedianMs=median(increments[1]),
                baselineOverBackgroundNoiseMs=_band(increments[0], median(increments[0]), floor)[1],
                pairedMedianSavedMs=typical, pairedMadMs=mad, pairedWins=sum(v > noise for v in paired),
                thresholds=dict(timingNoiseMs=noise, noiseFloorMs=floor), performanceStatus=status,
                retainForArtist=above)


def pass_evidence(scene, floor):
    """Compare like-for-like GPU intervals. Missing intervals never invalidate scene timings."""
    frames = scene["config"]["frames"]
    sides = ("baseline", "candidate", "background")
    groups, errors = [], []
    for side in sides:
        stats = scene[side].get("passGpuMs")
        if not isinstance(stats, dict) or not stats or scene[side].get("passGpuError"):
            errors.append(f"{side} · " + str(scene[side].get("passGpuError") or "缺少 GPU 区间时间戳"))
        else:
            groups.append(stats)
    result = dict(intervals={}, hotspot=None, errors=errors)
    if errors:
        return result
    for name in dict.fromkeys(k for group in groups for k in group):
        samples = [group.get(name) for group in groups]
        if not all(isinstance(s, dict) and s.get("n") == frames and isinstance(s.get("samples"), list)
                   and len(s["samples"]) == frames and all(number(x) and x >= 0 for x in s["samples"])
                   and number(s.get("p95")) and s["p95"] == sorted(s["samples"])[math.ceil(.95 * frames) - 1]
                   and isinstance(s.get("scope"), str) and s["scope"] and s["scope"] == samples[0]["scope"]
                   for s in samples):
            errors.append(f"{name} · 区间定义、帧数或时间戳不一致")
            continue
        item = _paired(*samples, floor, name)
        item.pop("retainForArtist")  # A local speedup alone never promotes a candidate.
        item.update(scope=samples[0]["scope"])
        result["intervals"][name] = item
    # Rank the effect's incremental cost, not the duration of unrelated scene work.
    observed = {name: item["baselineOverBackgroundMedianMs"] for name, item in result["intervals"].items()
                if item["baselineOverBackgroundMedianMs"] > item["baselineOverBackgroundNoiseMs"] + 1e-9}
    if observed:
        result["hotspot"] = max(observed, key=observed.get)
    return result


def draw_evidence(side, tick):
    """Individual timestamps come from a separate frozen replay. Never classify gains from these."""
    data = side.get("drawGpu")
    if not isinstance(data, dict) or data.get("available") is not True:
        return dict(available=False, reason=(data or {}).get("reason") if isinstance(data, dict) else "缺少单次绘制采样。")
    draws = data.get("draws")
    if (data.get("tick") != tick or not isinstance(draws, list) or not draws or len(draws) != data.get("drawCount")
            or not all(isinstance(d, dict) and number(d.get("ms")) and d["ms"] >= 0
                       and isinstance(d.get("material"), str) and isinstance(d.get("indirect"), bool) for d in draws)
            or not number(data.get("totalMs")) or not math.isclose(data["totalMs"], sum(d["ms"] for d in draws),
                                                                  abs_tol=1e-6)):
        return dict(available=False, reason="绘制帧位、数量或时间戳不一致。")
    groups = {}
    for row in draws:
        group = groups.setdefault(row["material"], dict(material=row["material"], drawCount=0, indirectCount=0,
                                                        totalMs=0.0, maxMs=0.0))
        group["drawCount"] += 1
        group["indirectCount"] += int(row["indirect"])
        group["totalMs"] += row["ms"]
        group["maxMs"] = max(group["maxMs"], row["ms"])
    return dict(available=True, tick=tick, drawCount=len(draws), totalMs=data["totalMs"],
                materials=sorted(groups.values(), key=lambda m: -m["totalMs"]),
                hottestDraw=max(draws, key=lambda d: d["ms"]) if data["totalMs"] > 0 else None)
