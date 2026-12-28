"""Verify that an interrupted campaign continues where it stopped, without an SDK."""

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
sys.path[:0] = [str(TESTS / "contract/fuzz"), str(TESTS / "contract")]

import campaign  # noqa: E402

APPEND = "import sys; open(sys.argv[1], 'a').write(sys.argv[2]); "
KILLED = "import os; os.kill(os.getpid(), 9)"


class CampaignTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name, "campaign.json")
        self.trace = Path(directory.name, "trace")
        self.state = {"batches": {}}

    def run_batches(self, **ends):
        commands = {
            name: [sys.executable, "-c", APPEND + end, str(self.trace), name]
            for name, end in ends.items()
        }
        with contextlib.redirect_stdout(io.StringIO()):
            campaign.run(commands, self.state, self.path)
        self.state = json.loads(self.path.read_text())

    def test_repeats_only_the_batches_that_did_not_finish(self):
        self.run_batches(a="", b="sys.exit(1)", c="sys.exit(3)", d=KILLED)
        self.run_batches(a="", b="", c="", d="")
        self.assertEqual(self.trace.read_text(), "abcdcd")

    def test_names_the_missing_batches(self):
        self.run_batches(a="")
        state = {"revision": "1", "programs": {}, "batches": self.state["batches"]}
        lines = list(campaign.summarize(self.path.parent, ["a", "b"], state))
        self.assertIn("1 of 2 batches finished", lines)
        self.assertIn("missing: b", lines)

    def test_covers_every_seed_once(self):
        here = Path("/")
        names = campaign.batches(here, here, here, 1)
        ranges = [
            command[command.index("--seeds") + 1]
            for name, command in names.items()
            if name.startswith("kernels")
        ]
        seeds = [
            seed
            for first, last in (map(int, part.split("-")) for part in ranges)
            for seed in range(first, last + 1)
        ]
        self.assertEqual(seeds, list(range(4001, 6001)))


if __name__ == "__main__":
    unittest.main()
