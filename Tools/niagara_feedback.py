"""Join proposals and independently measured candidates. No model or engine access."""
import hashlib
import json
import re
from pathlib import Path
from uuid import uuid4


def read_object(path):
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(data, dict) or data.get("schemaVersion") != 1 or not data.get("system"):
        raise ValueError(f"{path}: expected schemaVersion 1 and system")
    return data


def save(path, value):
    # Readers such as status must never see half a round.
    temp = path.with_name(path.name + "." + uuid4().hex + ".tmp")
    temp.write_text(json.dumps(value, ensure_ascii=False, allow_nan=False, indent=2), encoding="utf-8")
    temp.replace(path)


def _tokens(source):
    # Ignore comments/spacing without merging distinct tokens such as "x + +y" and "x++y".
    tokens = re.findall(r"//[^\r\n]*|/\*[\s\S]*?\*/|\w+|<<=|>>=|[+\-*/%=!<>^&|]=|\+\+|--|&&|\|\||<<|>>|\S",
                        source)
    return tuple(t for t in tokens if not t.startswith(("//", "/*")))


def _graph_key(actions, *, algorithm=False):
    # UE emits doubles for JSON numbers. Keep 1 and 1.0 equivalent, but distinguish
    # true from 1. Array order matters for stack edits. Object key order does not.
    def normalize(value):
        if isinstance(value, dict):
            return {k: _tokens(v) if algorithm and k in ("hlsl", "expression") and isinstance(v, str) else normalize(v)
                    for k, v in value.items()}
        if isinstance(value, list):
            return [normalize(v) for v in value]
        if isinstance(value, float) and value.is_integer():
            return int(value)
        return value

    return json.dumps(normalize(actions), sort_keys=True, allow_nan=False, separators=(",", ":"))


def algorithm_key(proposal):
    material = proposal.get("material") or {}
    return (proposal["targetId"], _tokens(proposal.get("hlsl", "")),
            _graph_key(proposal.get("niagaraGraph"), algorithm=True),
            material.get("path", "").lower(), _tokens(material.get("hlsl", "")),
            json.dumps(material.get("graph"), sort_keys=True, allow_nan=False, separators=(",", ":")))


def prior_proposals(history):
    """Keep executable material recipes in the input plans, outside the final candidate and feedback."""
    for refs in (history or {}).get("history", []):
        yield from read_object(Path(refs["planFile"]))["proposals"]


def check_plan(plan, system, context=None, history=None, preview_materials=(), replay=None, preview_graph=False):
    if not isinstance(plan, dict) or plan.get("schemaVersion") != 1 or plan.get("system") != system or not plan.get("baseRevision"):
        raise ValueError("Expected schemaVersion 1 and matching system and baseRevision")
    for previous in (context, history):
        if previous and (previous["system"], previous["baseRevision"]) != (system, plan["baseRevision"]):
            raise ValueError("Different system or revision. Prepare a new context.")
    proposals = plan.get("proposals")
    if not isinstance(proposals, list) or not 2 <= len(proposals) <= 8:
        raise ValueError(plan.get("error") or "Expected 2..8 independent proposals")
    prior = (history or {}).get("candidates", [])
    ids = {row["id"].lower() for row in prior}
    tried = {algorithm_key(row) for row in prior_proposals(history)} if (history or {}).get("history") else {
        algorithm_key(row) for row in prior}
    for row in proposals:
        if not isinstance(row, dict) or not all(isinstance(row.get(k), str) and row[k].strip()
                                                for k in ("id", "targetId", "reason", "check")):
            raise ValueError("Each proposal requires id, targetId, reason and check")
        if not re.fullmatch("[a-zA-Z0-9_-]{1,64}", row["id"]) or row["id"].lower() in ids:
            raise ValueError("All proposal ids must be valid and unique across rounds")
        ids.add(row["id"].lower())
        if max(len(row["reason"]), len(row["check"])) > 1024:
            raise ValueError("Each reason and check must fit in 1024 characters")
        if row["targetId"] == "NiagaraGraph":
            if "niagaraGraph" not in row or "hlsl" in row:
                raise ValueError("NiagaraGraph proposals require niagaraGraph and omit top-level hlsl")
        else:
            body = row.get("hlsl")
            if not isinstance(body, str) or not body.strip() or len(body) > 262144:
                raise ValueError("An HLSL proposal requires a complete body of 1..262144 characters")
            if context and not any(t["targetId"] == row["targetId"] and t.get("allowed") is True
                                   for t in context["targets"]):
                raise ValueError("Agent selected an unknown or unauthorized HLSL target")
        if "niagaraGraph" in row:
            if not preview_graph or (context and context.get("niagaraGraph", {}).get("previewAllowed") is not True):
                raise ValueError("Niagara graph edits require --preview-graph and an authorized context")
            actions = row["niagaraGraph"]
            if not isinstance(actions, list) or not 1 <= len(actions) <= 64:
                raise ValueError("niagaraGraph requires 1..64 ordered edits")
            for edit in actions:
                if (not isinstance(edit, dict) or not isinstance(edit.get("op"), str) or not edit["op"].strip()
                        or (edit["op"] == "OptimizeSystem" and "emitterId" in edit)
                        or (edit["op"] != "OptimizeSystem" and (not isinstance(edit.get("emitterId"), str)
                            or not re.fullmatch("[a-fA-F0-9]{32}", edit["emitterId"])))):
                    raise ValueError("Only OptimizeSystem omits the 32-digit emitterId")
        if "material" in row:
            material = row["material"]
            if not isinstance(material, dict) or set(material) not in ({"path", "hlsl"}, {"path", "graph"}):
                raise ValueError("material requires path and exactly one of graph or hlsl")
            if not isinstance(material["path"], str) or material["path"] not in preview_materials:
                raise ValueError("A material proposal needs an explicit matching --preview-material")
            if replay is None:
                raise ValueError("Material experiments require run/iterate/optimize with --replay, never generate")
            if "hlsl" in material:
                if (not isinstance(material["hlsl"], str) or not material["hlsl"].strip()
                        or len(material["hlsl"]) > 32768):
                    raise ValueError("material.hlsl must be a complete HLSL body of 1..32768 characters")
            else:
                graph = material["graph"]
                if (not isinstance(graph, dict) or set(graph) != {"nodes", "outputs"}
                        or not isinstance(graph["nodes"], list) or len(graph["nodes"]) > 64
                        or not isinstance(graph["outputs"], dict) or set(graph["outputs"]) != {"emissive", "opacity"}):
                    raise ValueError("material.graph requires up to 64 nodes and emissive / opacity outputs")
            if context and not any(m.get("path") == material["path"] and m.get("previewAllowed") is True
                                   for m in context.get("materials", {}).get("materials", [])):
                raise ValueError("Agent selected an unavailable or unauthorized material")
        if algorithm_key(row) in tried:
            raise ValueError(f"{row['id']} repeats a previous algorithm. Submit a new design or stop.")
        if "parentId" in row and "parentReviewId" in row:
            raise ValueError("Choose parentReviewId or parentId, not both")
        if "parentId" in row and not any(p["id"] == row["parentId"] and p["targetId"] == row["targetId"]
                                         and not p.get("reviewId") and not p.get("ok") for p in prior):
            raise ValueError("parentId must reference a failed proposal without a candidate for this target")
        if "parentReviewId" in row:
            parent = row["parentReviewId"]
            if not isinstance(parent, str) or not re.fullmatch("[a-fA-F0-9]{32}", parent):
                raise ValueError("Invalid parentReviewId")
            if history is not None and not any(p.get("reviewId", "").lower() == parent.lower()
                                               and p["targetId"] == row["targetId"] for p in prior):
                raise ValueError("Unknown parentReviewId for this target")
        # The engine diagnoses same-round duplicates per candidate. Only cross-round repeats
        # are rejected here, before launching another editor process.


def round_files(folder, plan=None):
    refs = {"manifestFile": str(folder / "manifest.json"),
            "planFile": str((plan or folder / "plan.json").resolve())}
    if (folder / "replay.json").is_file():
        refs["replayFile"] = str((folder / "replay.json").resolve())
    return refs


def collect(rounds, folder=None):
    """Rebuild from each immutable UE manifest and matching plan, not cached measurements."""
    from niagara_compare import compare

    merged = []
    baseline = None
    for number, refs in enumerate(rounds, 1):
        manifest = read_object(Path(refs["manifestFile"]))
        plan_path = Path(refs["planFile"])
        if not plan_path.is_file():
            raise ValueError(f"Missing plan {plan_path}. Use feedback DIR --plan FILE to pair it with the UE run.")
        plan = read_object(plan_path)
        system, revision = manifest["system"], manifest["baseRevision"]
        if (baseline and baseline != (system, revision)) or (system, revision) != (plan["system"], plan["baseRevision"]):
            raise ValueError("Plan and measured history must refer to the same saved system and revision")
        baseline = system, revision
        if str(manifest.get("action", "Run")).lower() != "run" or not manifest.get("candidates"):
            raise ValueError(manifest.get("error") or "Only completed Run manifests support iteration")
        by_id = {entry["id"]: entry for entry in plan["proposals"]}
        if len(by_id) != len(manifest["candidates"]):
            raise ValueError("Incomplete or mismatched plan and manifest")
        plan_md5 = None
        for candidate in manifest["candidates"]:
            row = by_id.pop(candidate["id"], None)
            if (not row or row.get("targetId") != candidate.get("targetId")
                    or (row.get("targetId") == "NiagaraGraph" and (not row.get("niagaraGraph") or "hlsl" in row))
                    or (row.get("targetId") != "NiagaraGraph" and not isinstance(row.get("hlsl"), str))):
                raise ValueError(f"Plan does not match candidate in round {number}")
            graph = _graph_key(row.get("niagaraGraph"))
            if candidate.get("reviewId") and (graph != _graph_key(candidate.get("niagaraGraph"))
                                               or ("niagaraGraph" in row and not candidate.get("patchFile"))):
                raise ValueError(f"Missing or mismatched Niagara graph receipt for {row['id']}")
            experiment = candidate.get("materialExperiment")
            if candidate.get("materialFile"):
                raise ValueError("Legacy material candidates cannot enter a Niagara-only review. Re-run with --replay.")
            if candidate.get("reviewId") and ("material" in row or experiment is not None):
                recipe = row.get("material")
                if plan_md5 is None:
                    plan_md5 = hashlib.md5(plan_path.read_bytes()).hexdigest()
                if not candidate.get("patchFile"):
                    raise ValueError(f"Missing final Niagara patch for {row['id']}")
                # A failed measurement can end before the temporary material even exists.
                failed_before_probe = (experiment is None and candidate.get("ok") is False and candidate.get("error"))
                if not failed_before_probe and (not isinstance(recipe, dict) or not isinstance(experiment, dict)
                        or experiment.get("path") != recipe.get("path")
                        or experiment.get("kind") != ("Graph" if "graph" in recipe else "Hlsl")
                        or experiment.get("planMd5") != plan_md5
                        or experiment.get("rolledBack") is not True
                        or not isinstance(experiment.get("niagaraUnchanged"), bool)):
                    raise ValueError(f"Missing or mismatched material experiment or rollback for {row['id']}")
            if candidate.get("reviewId") and candidate.get("patchFile"):
                patch = json.loads(Path(candidate["patchFile"]).read_text(encoding="utf-8-sig"))
                steps = patch.get("operations", [])
                if ((patch.get("asset"), patch.get("baseRevision")) != baseline or len(steps) != 1
                        or steps[0].get("targetId") != row["targetId"] or steps[0].get("value") != row.get("hlsl")):
                    raise ValueError(f"Stored Niagara proposal no longer matches {row['id']}")
                expected_op = "OptimizeGraph" if row["targetId"] == "NiagaraGraph" else "OptimizeHlsl"
                if (_graph_key(steps[0].get("niagaraGraph")) != graph
                        or ("niagaraGraph" in row and steps[0].get("op") != expected_op)):
                    raise ValueError(f"Stored Niagara graph no longer matches {row['id']}")
                if "material" in steps[0] or Path(candidate["patchFile"]).with_name("material.json").exists():
                    raise ValueError(f"Material changes cannot enter the final Niagara patch for {row['id']}")
            merged.append((number, row))

    result = compare([r["manifestFile"] for r in rounds], folder)
    if len(result["candidates"]) != len(merged):
        raise ValueError("Comparison result omitted candidate records")
    for row, (number, proposal) in zip(result["candidates"], merged):
        if row["id"] != proposal["id"] or row["round"] != number:
            raise ValueError("Cannot associate measured results with proposals")
        row.update({k: proposal[k] for k in ("targetId", "hlsl", "niagaraGraph", "parentReviewId", "parentId")
                    if k in proposal})
    result.update(schemaVersion=1, system=baseline[0], baseRevision=baseline[1], history=rounds,
                  roundCount=len(rounds), approval="VFXArtistRequired")
    if folder:
        save(folder / "feedback.json", result)
    return result


def feedback(folder, plan=None, refresh=False):
    path = folder / "feedback.json"
    if path.is_file() and not plan:
        history = read_object(path)["history"]
    else:
        history = [round_files(folder, plan)]
    return collect(history, folder if refresh or not path.exists() else None)
