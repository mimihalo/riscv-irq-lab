#!/usr/bin/env python3
"""Host regressions use recorded UI, fake registers and temporary proc fixtures."""
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
OPT = ROOT / "src/klipper-optimizer"
spec = importlib.util.spec_from_file_location("affinity", OPT / "irq_affinity.py")
affinity = importlib.util.module_from_spec(spec)
spec.loader.exec_module(affinity)


def run(args, **kwargs):
    result = subprocess.run([str(x) for x in args], text=True, capture_output=True, timeout=30, **kwargs)
    if result.returncode:
        raise AssertionError(f"{args}: exit={result.returncode}\n{result.stdout}\n{result.stderr}")
    return result.stdout


class Regressions(unittest.TestCase):
    def test_actual_inspector_and_statistics(self):
        with tempfile.TemporaryDirectory() as tmp:
            for source in ("inspector_test.c", "stats_test.c"):
                exe = Path(tmp) / "test"
                run([os.environ.get("CC_NATIVE", "gcc"), "-O1", "-g", "-fsanitize=address,undefined",
                     "-I" + str(ROOT / "tests/include"), ROOT / "tests" / source, "-o", exe])
                # LeakSanitizer cannot enumerate threads in some sandbox/ptrace environments.
                output = run([exe], env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
                self.assertIn("PASS:", output)

    def test_context_configuration(self):
        inspector = ROOT / "src/plic-inspector/plic-inspector"
        for board, contexts, maximum in (("milkvmars", (2,4,6,8), 136),
                                         ("qemu", (1,3,5,7), 127),
                                         ("orangepirv2", (1,3,5,7,9,11,13,15), 159)):
            output = run([inspector, "--board", board, "--show-config"])
            self.assertIn(f"sources=1..{maximum}", output)
            for i, ctx in enumerate(contexts):
                self.assertIn(f"column={i} context={ctx}", output)
        output = run([inspector, "--contexts", "8,2", "--base", "0xc000000", "--show-config"])
        self.assertIn("column=0 context=8", output)
        self.assertIn("base=0xe0000000", run([inspector, "--base", "e0000000",
                                            "--contexts", "1,3", "--show-config"]))
        for args in (("--base", "0xc000000"), ("--board", "qemu", "--contexts", "1,1"),
                     ("--board", "qemu", "--max-irq", "-1"),
                     ("--board", "qemu", "--harts", "8"),
                     ("--base", "0xc000000", "--contexts", "2,")):
            result = subprocess.run([str(inspector), *args, "--show-config"], capture_output=True)
            self.assertNotEqual(result.returncode, 0, args)

    def fixture(self, root):
        irq_root = root / "proc/irq"
        for irq, mask in ((32,"8"), (28,"1"), (44,"f"), (55,"c"), (80,"80")):
            path = irq_root / str(irq)
            path.mkdir(parents=True)
            (path / "smp_affinity").write_text(mask + "\n")
        cpu = root / "cpu"
        cpu.mkdir()
        (cpu / "online").write_text("0-3\n")
        return irq_root, {**os.environ, "IRQ_LAB_PROC_ROOT":str(root/"proc"),
                         "IRQ_LAB_CPU_ROOT":str(cpu), "IRQ_LAB_STATE_FILE":str(root/"saved.state")}

    def test_mask_plan(self):
        with tempfile.TemporaryDirectory() as tmp:
            irq_root, _ = self.fixture(Path(tmp))
            plan = affinity.plan(irq_root, 15, 32, 3)
            self.assertEqual(plan, [(32,"8","8"), (44,"f","7"), (55,"c","4")])
            self.assertEqual(affinity.parse_mask("00000001,00000000"), 1 << 32)
            self.assertEqual(affinity.format_mask((1 << 40) | 7), "100,00000007")
            (irq_root/"32/smp_affinity").write_text("100,00000000\n")
            (irq_root/"44/smp_affinity").write_text("100,00000007\n")
            plan = affinity.plan(irq_root, (1 << 40) | 7, 32, 40)
            self.assertEqual(plan, [(32,"100,00000000","100,00000000"), (44,"100,00000007","7")])
            with self.assertRaises(ValueError): affinity.plan(irq_root, 7, 32, 3)

    def test_optimizer_separates_source_and_irq(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _, env = self.fixture(root)
            script = OPT / "klipper-optimize.sh"
            output = run(["bash", script, "--stepper-irq", "32", "--dry-run"], env=env)
            self.assertIn("Affinity-only", output)
            self.assertNotIn("plic_setprio", output)
            output = run(["bash", script, "--stepper-irq", "32", "--stepper-source", "65",
                          "--noise-sources", "101", "--plic-base", "0xc000000", "--dry-run"], env=env)
            self.assertIn("0xc000000 65 6", output)
            self.assertIn("0xc000000 101 2", output)
            self.assertNotIn("0xc000000 32", output)
            self.assertEqual(output.count("Linux IRQ 32 affinity"), 1)
            self.assertFalse((root/"saved.state").exists())

    def test_apply_restore_and_partial_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            irq_root, env = self.fixture(root)
            registers = root / "registers.json"
            registers.write_text(json.dumps({"65":1,"101":3}))
            helper = root / "plic-helper"
            helper.write_text("#!/usr/bin/env python3\nimport json,os,sys\nfrom pathlib import Path\n"
                              "p=Path(os.environ['FAKE_REGISTERS']); r=json.loads(p.read_text())\n"
                              "if len(sys.argv)==3: print(r[sys.argv[2]])\n"
                              "else:\n r[sys.argv[2]]=int(sys.argv[3]); p.write_text(json.dumps(r))\n")
            helper.chmod(0o755)
            # The shell root check is stubbed only in this copied test executable;
            # all paths and register operations target fixture files.
            script = root / "optimizer.sh"
            script.write_text((OPT/"klipper-optimize.sh").read_text().replace(
                '[[ $EUID -eq 0 ]]', 'true').replace(
                'SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"',
                'SCRIPT_DIR=' + str(OPT)))
            env.update(IRQ_LAB_SETPRIO=str(helper), FAKE_REGISTERS=str(registers))
            args = ["bash", script, "--stepper-irq", "32", "--stepper-source", "65",
                    "--noise-sources", "101", "--plic-base", "0xc000000"]
            run(args, env=env)
            self.assertEqual(json.loads(registers.read_text()), {"65":6,"101":2})
            self.assertEqual((irq_root/"55/smp_affinity").read_text().strip(), "4")
            self.assertNotEqual(subprocess.run([str(a) for a in args], env=env, capture_output=True).returncode, 0)
            state = (root/"saved.state").read_text()
            self.assertIn("65:1", state)
            self.assertNotIn("32:1", state)
            run(["bash", script, "--restore"], env=env)
            self.assertEqual(json.loads(registers.read_text()), {"65":1,"101":3})
            self.assertEqual((irq_root/"55/smp_affinity").read_text().strip(), "c")
            run(args, env=env)
            missing = irq_root/"44/smp_affinity"
            missing.unlink()
            missing.parent.rmdir()
            result = subprocess.run(["bash", str(script), "--restore"], env=env, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(json.loads(registers.read_text()), {"65":1,"101":3})
            self.assertEqual((irq_root/"55/smp_affinity").read_text().strip(), "c")
            self.assertTrue((root/"saved.state").exists())
            missing.parent.mkdir(); missing.write_text("7\n")
            run(["bash", script, "--restore"], env=env)
            helper.write_text("#!/bin/sh\nif [ $# = 2 ]; then echo 1; else exit 1; fi\n")
            self.assertNotEqual(subprocess.run([str(a) for a in args], env=env, capture_output=True).returncode, 0)
            self.assertTrue((root/"saved.state").exists())

    def test_priority_invalid_inputs(self):
        helper = OPT / "plic_setprio"
        for values in (("0xc000001","32","6"), ("0xc000000","32x","6"),
                       ("0xc000000","32","garbage"), ("ffffffffffffffff","1","0")):
            result = subprocess.run([str(helper), *values], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertNotIn("open(/dev/mem)", result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
