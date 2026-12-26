import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import visual_effect_autoflow as cli


class VisualEffectCliTest(unittest.TestCase):
    def test_backend_dispatch_and_status(self):
        def invoke(*args):
            return cli.run(cli.arguments(args))

        system = "/Game/FX/P_A.P_A"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            project = root / "Example.uproject"
            project.touch()
            options = ["--project", str(project), "--editor", sys.executable]
            plan = root / "in.json"
            data = dict(schemaVersion=1, backend="Cascade", system=system, baseRevision="rev")
            cli.save(plan, dict(data, proposals=[dict(id="thin", reason="rate", check="density", operations=[
                dict(op="ScaleSpawnRate", emitterIndex=0, lodIndex=0, value=.8)])]))

            def editor(cmd, **kwargs):
                folder = Path(next(x.split("=", 1)[1] for x in cmd if x.startswith("-FlowDir=")))
                if "-Backend=Cascade" in cmd:
                    if "-FlowAction=Prepare" in cmd:
                        cli.save(folder / "context.json", dict(data, ok=True, targets=[dict(op="ScaleSpawnRate")]))
                    else:
                        self.assertIn("-PlanFile=" + str(folder / "plan.json"), cmd)
                        self.assertEqual(cli.read_object(folder / "plan.json"), cli.read_object(plan))
                        cli.save(folder / "manifest.json", dict(data, ok=True, candidates=[
                            dict(id="thin", measurement={"mode": "CascadeCpuSimulation"})]))
                else:
                    cli.save(folder / "context.json", dict(schemaVersion=1, system=system, baseRevision="v1", targets=[]))
                return subprocess.CompletedProcess(cmd, 0)

            with patch.object(cli.subprocess, "run", side_effect=editor) as spawn:
                self.assertIn("cascade", invoke("capabilities")["backends"])
                spawn.assert_not_called()
                invoke("prepare", "--system", system, *options)
                self.assertNotIn("-Backend=Cascade", spawn.call_args.args[0])
                for action in ("prepare", "dry-run", "generate", "run"):
                    out = root / action
                    inputs = ["--system", system] if action == "prepare" else ["--plan", str(plan)]
                    info = invoke(action, "--backend", "cascade", "--out", str(out), *options, *inputs)
                    self.assertEqual(info, invoke("status", str(out)))
                    cmd = spawn.call_args.args[0]
                    self.assertIn("-Backend=Cascade", cmd)
                    self.assertIn("-FlowAction=" + action.title().replace("-", ""), cmd)
                    if action == "run":
                        self.assertIn("-AutoFlowBatch", cmd)
                        self.assertIn("-Frames=300", cmd)
                        self.assertEqual(info["candidates"][0]["measurement"]["mode"], "CascadeCpuSimulation")
                    else:
                        self.assertIn("-run=VisualEffectAutoFlow", cmd)
                with self.assertRaisesRegex(ValueError, "preview"):
                    invoke("run", "--backend", "cascade", "--plan", str(plan), "--preview-graph")
                with self.assertRaisesRegex(ValueError, "--backend cascade"):
                    invoke("run", "--plan", str(plan))
                with self.assertRaisesRegex(ValueError, "feedback"):
                    invoke("feedback", str(out))
                self.assertEqual(spawn.call_count, 5)
