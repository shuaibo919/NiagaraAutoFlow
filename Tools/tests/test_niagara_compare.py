import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from niagara_compare import compare
from niagara_feedback import check_plan, collect, round_files, save


class ComparisonTest(unittest.TestCase):
    def test_graph_only_round_is_bound_to_saved_edits_and_can_iterate(self):
        scale = dict(op="SetInput", emitterId="B"*32, nodeGuid="C"*32, input="Module.SpawnRate", value=160)
        module = dict(op="InsertModule", emitterId="B"*32, name="Fade", usage="ParticleUpdateScript",
                      inputs=[dict(name="Size", type="float2", attribute="Particles.SpriteSize")],
                      outputs=[dict(name="New", type="float2", attribute="Particles.SpriteSize")],
                      hlsl="New = Size * 0.97;")
        first = dict(id="spawn", targetId="NiagaraGraph", reason="coverage", check="gaps", niagaraGraph=[scale])
        second = dict(first, id="size", niagaraGraph=[module])
        plan = dict(schemaVersion=1, system="/Game/A.A", baseRevision="v1", proposals=[first, second])
        context = dict(plan, targets=[], niagaraGraph=dict(previewAllowed=True))
        with self.assertRaisesRegex(ValueError, "preview-graph"):
            check_plan(plan, plan["system"], context=context)
        check_plan(plan, plan["system"], context=context, preview_graph=True)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            save(root / "plan.json", plan)
            patch = dict(asset=plan["system"], baseRevision="v1", operations=[
                dict(op="OptimizeGraph", targetId="NiagaraGraph", niagaraGraph=[dict(scale, value=160.0)])])
            save(root / "patch.json", patch)
            save(root / "manifest.json", dict(plan, candidates=[
                dict(first, reviewId="A"*32, patchFile=str(root / "patch.json")), dict(second, ok=False)]))
            history = collect([round_files(root)], root)
            self.assertEqual(history["candidates"][0]["niagaraGraph"], [scale])
            self.assertIn("SetInput", (root / "comparison_overview.md").read_text(encoding="utf-8"))
            revised = dict(first, id="retry", parentReviewId="A"*32, niagaraGraph=[dict(scale, value=150)])
            varied = dict(second, id="other", niagaraGraph=[dict(module, hlsl="New=Size*0.97; // same")])
            following = dict(plan, proposals=[revised, varied])
            with self.assertRaisesRegex(ValueError, "repeats"):
                check_plan(following, plan["system"], history=history, preview_graph=True)
            varied["niagaraGraph"] = [dict(module, hlsl="New = Size * 0.96;")]
            check_plan(following, plan["system"], history=history, preview_graph=True)
            patch["operations"][0]["niagaraGraph"] = [module]
            save(root / "patch.json", patch)
            with self.assertRaisesRegex(ValueError, "Stored Niagara graph"):
                collect([round_files(root)])

    def test_material_experiments_have_separate_identity_and_clean_patch(self):
        graph = dict(nodes=[], outputs=dict(emissive=dict(node=0), opacity=dict(node=1)))
        material = dict(path="/Game/M.M", graph=graph)
        first = dict(id="one", targetId="T", reason="shape", check="edge", hlsl="Size = 6;", material=material)
        other = dict(first, id="two", material=dict(path=material["path"], hlsl="OutColor = ParticleColor * UV.x;"))
        plan = dict(schemaVersion=1, system="/Game/A.A", baseRevision="v1", proposals=[first, other])
        with self.assertRaisesRegex(ValueError, "preview-material"):
            check_plan(plan, plan["system"])
        with self.assertRaisesRegex(ValueError, "replay"):
            check_plan(plan, plan["system"], preview_materials=[material["path"]])
        args = dict(preview_materials=[material["path"]], replay={})
        check_plan(plan, plan["system"], **args)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            save(root / "plan.json", plan)
            receipt = dict(path=material["path"], kind="Graph", rolledBack=True, niagaraUnchanged=False,
                           planMd5=hashlib.md5((root / "plan.json").read_bytes()).hexdigest())
            save(root / "manifest.json", dict(plan, candidates=[
                dict(id="one", targetId="T", reviewId="a", patchFile=str(root / "patch.json"),
                     materialExperiment=receipt), dict(id="two", targetId="T", ok=False)]))
            patch = dict(asset=plan["system"], baseRevision="v1", operations=[dict(targetId="T", value=first["hlsl"])])
            save(root / "patch.json", patch)
            history = collect([round_files(root)])
            self.assertNotIn("material", history["candidates"][0])
            second = dict(plan, proposals=[dict(first, id="three"), dict(other, id="four", hlsl="Size = 9;")])
            with self.assertRaisesRegex(ValueError, "repeats"):
                check_plan(second, plan["system"], history=history, **args)
            second["proposals"][0]["material"] = dict(material, graph=dict(
                graph, outputs=dict(emissive=dict(node=2), opacity=dict(node=1))))
            check_plan(second, plan["system"], history=history, **args)
            patch["operations"][0]["material"] = material
            save(root / "patch.json", patch)
            with self.assertRaisesRegex(ValueError, "final Niagara patch"):
                collect([round_files(root)])

    def test_replay_is_independent_and_grouped_by_load(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            run = dict(schemaVersion=1, system="/Game/A.A", baseRevision="v1", frames=300, candidates=[])
            config = json.loads(Path(__file__).parents[1].joinpath("replay.motion.json").read_text(encoding="utf-8"))
            frames = config["frames"]
            motion = dict(actor=config["motion"]["actor"], complete=True, appliedFrames=frames, lastFrame=frames-1,
                          mesh="mesh", path="actor", samples=[
                              dict(frame=k["frame"], locationCm=k["offsetCm"], rotationDeg=k["rotationDeg"])
                              for k in config["motion"]["keys"]])

            def side(ms):
                return dict(sceneGpuMs=dict(n=frames, p50=ms, p95=ms, samples=[ms] * frames),
                            passGpuMs=dict(translucencyWindow=dict(scope="FX", n=frames, p50=ms/2, p95=ms/2,
                                                                  samples=[ms/2] * frames)))

            samples = [dict(tick=t, kind="SceneColor", valid=True, normalizedError=.01, coverageDelta=0)
                       for t in (1, 12, 24)]
            score = dict(primaryMetric="window.gpuFrameMs", savedMs=0, savedPercent=0, baselineP95Ms=1,
                         candidateP95Ms=1, thresholds=dict(timingNoiseMs=.01),
                         performanceStatus="NoBenefit", retainForArtist=False)
            for i, instances in enumerate((16, 16, 32, 32, 16, 32, 32)):
                row = dict(id=str(i), ok=True, reviewId=str(i), mode="GpuParticles",
                           pairId=str(i), comparisonFile=f"{i}.json")
                run["candidates"].append(row)
                scene = dict(config=dict(config, instances=instances), mapRevision="v1", complete=True, motion=motion,
                             baseline=side(1), candidate=side(.8 if i != 1 else .995), background=side(.3),
                             visualSamples=samples)
                if i == 0:
                    scene.pop("visualSamples")  # Capture failed but all paired timestamps exist.
                if i == 2:
                    # A deterministic simulation can still have stochastic material sampling.
                    scene["visualSamples"] = [dict(s, normalizedError=.9, baselineCoverage=.2,
                                                    candidateCoverage=0, coverageDelta=.2) for s in samples]
                for key, count in (("baseline", 200), ("candidate", 150)):
                    scene[key]["rasterOverdraw"] = dict(
                        available=True, tick=frames, method="AdditiveFragmentCount", width=512, height=512,
                        fragments=count, coveredPixels=100, peakLayers=3, overlapRatio=.5, meanLayers=count/100,
                        screenLayers=count/512**2)
                if i == 1:
                    scene["candidate"]["rasterOverdraw"]["tick"] -= 1
                    scene["candidate"]["passGpuMs"]["translucencyWindow"]["samples"].pop()
                scene["candidate"]["drawGpu"] = dict(available=True, tick=frames, totalMs=.12, drawCount=3, draws=[
                    dict(material="A", indirect=True, ms=.05), dict(material="A", indirect=True, ms=0),
                    dict(material="B", indirect=False, ms=.07)])
                if i == 3:
                    scene["baseline"]["sceneGpuMs"]["samples"].pop()
                if i == 5:  # A P95-only benefit must not outrank a confirmed gain.
                    scene["candidate"]["sceneGpuMs"].update(p95=1, samples=[1.] * frames)
                    scene["baseline"]["sceneGpuMs"].update(p95=1.2, samples=[1.] * (frames-3) + [1.2] * 3)
                    scene["config"]["instances"] = 48
                if i == 6:  # Stale aggregate, same number of samples.
                    scene["candidate"]["sceneGpuMs"]["p95"] = .4
                report = dict(row, systemPath=run["system"], baseRevision="v1", dependencyRevision="d1",
                              frames=300, deterministic=True, seedOffset=0, fixedStepSeconds=1 / 60, replay=scene,
                              warmup=60, adapter="GPU", rhi="D3D12", qualityLevel=3, fullCoverage=True,
                              visualSamples=samples, baseline={}, candidate={}, screening=score)
                if i in (0, 1, 4):
                    row["materialExperiment"] = dict(path="/Game/M.M", kind="Graph", niagaraUnchanged=i==4,
                                                     rolledBack=True, error="", planMd5="a" * 32)
                    report["materialExperiment"] = dict(row["materialExperiment"], replay=dict(
                        scene, baseline=side(.995), candidate=side(.5)))
                    if i == 0:
                        # Other windows improved, the measured translucent window did not.
                        trial = report["materialExperiment"]["replay"]
                        trial["candidate"]["passGpuMs"] = trial["baseline"]["passGpuMs"]
                (root / row["comparisonFile"]).write_text(json.dumps(report), encoding="utf-8")
            path = root / "manifest.json"
            path.write_text(json.dumps(run), encoding="utf-8")
            rows = compare([path], root)["candidates"]
            self.assertEqual([r["replay"]["frontier"] for r in rows], [True, None, True, None, None, None, None])
            self.assertEqual(rows[0]["replay"]["visualRisk"], ["incompleteVisuals"])
            self.assertIn("normalizedError", rows[2]["replay"]["visualRisk"])
            self.assertIn("candidateNotVisible", rows[2]["replay"]["visualRisk"])
            self.assertTrue(rows[2]["retainForArtist"])
            self.assertFalse(rows[0]["materialExperiment"]["opportunity"])
            self.assertEqual(rows[0]["materialExperiment"]["opportunityStatus"], "NoBenefit")
            self.assertEqual(rows[5]["replay"]["rankingStatus"], "NeedsRemeasurement")
            self.assertTrue(rows[5]["retainForArtist"])
            self.assertIn("P95", rows[6]["replay"]["evidenceError"])
            self.assertEqual(rows[0]["group"], rows[1]["group"])
            self.assertNotEqual(rows[0]["group"], rows[2]["group"])
            self.assertIsNone(rows[0]["frontier"])
            self.assertTrue(rows[3]["replay"]["evidenceError"])
            self.assertEqual(rows[0]["replay"]["rasterComparison"]["savedFragments"], 50)
            self.assertFalse(rows[1]["replay"]["rasterComparison"]["available"])
            self.assertEqual(rows[0]["replay"]["passComparison"]["hotspot"], "translucencyWindow")
            self.assertTrue(rows[1]["replay"]["passComparison"]["errors"])
            self.assertEqual(rows[1]["replay"]["drawAttribution"]["candidate"]["hottestDraw"]["material"], "B")
            self.assertEqual(rows[1]["replay"]["drawAttribution"]["candidate"]["materials"][1]["indirectCount"], 2)
            self.assertTrue(rows[1]["materialExperiment"]["opportunity"])
            self.assertFalse(rows[1]["retainForArtist"])
            self.assertFalse(rows[4]["replay"]["screening"]["retainForArtist"])
            self.assertIn("全部材质实验均已回退", (root / "comparison_overview.md").read_text(encoding="utf-8"))

    def test_non_deterministic_frontier_and_missing_evidence(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            run = dict(schemaVersion=1, system="/Game/A.A", baseRevision="v1", frames=300, candidates=[])
            # The two fastest differ by less than the timing noise. One lacks a distribution,
            # the other has a large energy shift. Both must reach the artist.
            for i, (saved, error) in enumerate(((0.1, 0.01), (0.105, 0.2), (0.2, 0.3), (0.495, None),
                                                (0.2, 0.1), (0.5, 0.01), (0.35, 0.01))):
                row = dict(id=str(i), ok=True, reviewId=str(i), mode="GpuParticles",
                           pairId=str(i), comparisonFile=f"{i}.json")
                run["candidates"].append(row)
                score = dict(primaryMetric="window.gpuFrameMs", savedMs=saved, savedPercent=saved * 100,
                             baselineP95Ms=1, candidateP95Ms=1 - saved, thresholds=dict(timingNoiseMs=0.01),
                             performanceStatus="Gain", retainForArtist=True)
                if i == 6:
                    score.update(baselineP95Ms=2, candidateP95Ms=2-saved, savedPercent=100*saved/2)
                samples = [dict(tick=t, kind="SceneColor", valid=True, width=512, height=512,
                                distributionError=error, energyDelta=.66 if i == 5 else 0, colorDelta=0, coverageDelta=0,
                                centroidShift=0, normalizedError=1 if i == 0 else 0) for t in (15, 45, 384)]
                doc = dict(row, systemPath=run["system"], baseRevision="v1", dependencyRevision="d1",
                           frames=300, deterministic=False, seedOffset=0, fixedStepSeconds=1 / 60,
                           warmup=60, adapter="GPU", rhi="D3D12", qualityLevel=1 if i in (4, 6) else 3,
                           fullCoverage=True, visualSamples=samples, baseline={}, candidate={}, screening=score)
                (root / row["comparisonFile"]).write_text(json.dumps(doc), encoding="utf-8")
            run["candidates"].append(dict(id="failed", ok=False, error="cannot compile"))
            path = root / "manifest.json"
            path.write_text(json.dumps(run), encoding="utf-8")
            result = compare([path], root)
            self.assertEqual(len(result["groups"]), 2)
            rows = result["candidates"]
            self.assertEqual(result["approval"], "VFXArtistRequired")
            self.assertEqual(result["rankingBasis"], "PerformanceOnly")
            self.assertEqual([r["frontier"] for r in rows], [False, False, False, True, None, True, None, None])
            self.assertEqual(rows[3]["evidenceError"], "")
            self.assertIn("incompleteVisuals", rows[3]["visualRisk"])
            self.assertEqual(rows[0]["visualRisk"], [])  # Random particles need not align pixel-by-pixel.
            self.assertEqual(rows[5]["visualRisk"], ["energyDelta"])
            self.assertTrue(rows[5]["retainForArtist"])
            self.assertEqual(rows[4]["rankingStatus"], "UnstableBaseline")
            self.assertTrue(result["groups"][1]["baselineUnstable"])
            self.assertIn("画面风险需复核", Path(result["overviewFile"]).read_text(encoding="utf-8"))
            self.assertTrue(result["candidates"][3]["screening"]["retainForArtist"])
            self.assertIn("cannot compile", Path(result["overviewFile"]).read_text(encoding="utf-8"))

            # A later round with images can still compare timings to an image-less parent.
            parent = json.loads((root / "3.json").read_text(encoding="utf-8"))
            parent.pop("visualSamples")
            save(root / "3.json", parent)
            next_round = root / "next.json"
            save(next_round, dict(run, candidates=[dict(run["candidates"][5], parentReviewId="3")]))
            save(path, dict(run, candidates=[run["candidates"][3]]))
            before, after = compare([path, next_round])["candidates"]
            self.assertEqual(before["group"], after["group"])
            self.assertTrue(after["changeFromParent"]["withinNoise"])
            self.assertEqual(after["changeFromParent"]["errorReduction"], {})


if __name__ == "__main__":
    unittest.main()
