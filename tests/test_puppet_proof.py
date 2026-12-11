"""Run tools/puppet_proof.py first: it saves the vanilla script this test patches."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import puppet_proof  # noqa: E402


class PuppetPatchTest(unittest.TestCase):
    @unittest.skipUnless(
        (puppet_proof.WORK / "fc3_master.vanilla.lua").is_file(),
        "puppet proof fixture not generated; run tools/puppet_proof.py first",
    )
    def test_patch_parses_and_hooks_once(self):
        vanilla = puppet_proof.WORK / "fc3_master.vanilla.lua"
        out = puppet_proof.patch(vanilla.read_bytes().decode("latin-1"))  # patch() luaparser-validates
        self.assertEqual(out.count("self:FC3PuppetStart()"), 2)  # Init and In
        for hook in (
            'FC3PuppetLog("fc3_master chunk loaded")',
            'FC3PuppetLog("Create called")',
            'FC3PuppetLog("Init called")',
            'FC3PuppetLog("In called")',
            "pcall(function() FC3PuppetStop(); end)",
            "function export:FC3PuppetStart()",
            "function export:FC3PuppetTick()",
        ):
            self.assertEqual(out.count(hook), 1, hook)


if __name__ == "__main__":
    unittest.main()

