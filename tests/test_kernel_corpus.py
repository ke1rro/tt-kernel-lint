"""Exercise coverage accounting and resume with a small temporary corpus."""

import csv
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from scripts import run_kernel_corpus as corpus


class CorpusTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        override = patch.object(corpus, "OUT", self.root)
        override.start()
        self.addCleanup(override.stop)

    def test_capture_resume_and_timeout(self):
        node = "tests/test_pool.py::test_pool[0]"
        corpus.save(self.root / "progress.json", {node: {"code": 1}})
        corpus.capture([node], 1)
        result = corpus.run(
            [sys.executable, "-c", "import time; time.sleep(30)"],
            self.root / "run.log",
            0.1,
        )
        self.assertEqual(result["code"], 124)

    def test_all_cases_keeps_every_parameterization_in_scope(self):
        cases = ["tests/test_pool.py::test_pool[1]", "tests/test_pool.py::test_pool[2]"]
        corpus.save(
            self.root / "test_cases.json",
            {
                "pool": {"nodes": cases},
                "other": {"nodes": ["tests/test_other.py::test_other"]},
            },
        )
        self.assertEqual(corpus.select(".*", 0, ["pool"]), cases[:1])
        self.assertEqual(corpus.select(".*", None, ["pool"]), cases)

    def test_failed_role_preserves_other_variants(self):
        path = self.root / "pytest.sample"
        path.mkdir()
        corpus.save(
            self.root / "environment.json",
            {"revision": "rev", "metal": "/metal", "ttkl": "rev"},
        )
        corpus.save(self.root / "inventory.json", {"unused.cpp": {}})
        contexts = [
            dict(
                kernel="pool",
                kernel_source="/metal/pool.cpp",
                role=role,
                variant=v,
                ok=True,
            )
            for v in ["A", "B"]
            for role in ["math", "pack", "unpack"]
        ]
        corpus.save(
            path / "manifest.json",
            dict(contexts=contexts, ok=True, command=["pytest"], child_exit_code=0),
        )
        results = self.root / "results" / path.name
        results.mkdir(parents=True)
        for i in range(len(contexts)):
            corpus.save(results / f"{i}.json", dict(ok=i != 5))
        corpus.save(
            results / "0.json",
            dict(
                ok=True,
                diagnostics=[
                    dict(
                        location=dict(file="/metal/pool.cpp", line=20, column=4),
                        check="tt-kernel-exit",
                        message="dirty",
                        confidence="definite",
                    )
                ],
            ),
        )
        corpus.replay([path])
        script = Path(corpus.__file__).with_name("report_kernel_corpus.py")

        def report():
            subprocess.run(
                [sys.executable, "-B", script],
                env=dict(os.environ, TTKL_CORPUS_DIR=str(self.root)),
                check=True,
            )

        report()
        queue = self.root / "review.csv"
        queue.write_text(queue.read_text().replace("unresolved", "false positive"))
        report()
        with (self.root / "reports/diagnostics.csv").open() as stream:
            rows = list(csv.DictReader(stream))
        self.assertEqual([row["classification"] for row in rows], ["false positive"])
        self.assertEqual(len(queue.read_text().splitlines()), 2)
        with (self.root / "reports/coverage.csv").open() as stream:
            rows = {r["source"]: r for r in csv.DictReader(stream)}
        self.assertEqual(rows["pool.cpp"]["variants"], "2")
        self.assertEqual(rows["pool.cpp"]["status"], "partial")
        self.assertEqual(rows["unused.cpp"]["status"], "uncovered")
