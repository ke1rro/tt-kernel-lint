"""Verify how the kernel fuzzer judges its regression kernels, without an SDK."""

import sys
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
sys.path[:0] = [str(TESTS / "contract/fuzz"), str(TESTS / "contract")]

import backends  # noqa: E402
import fuzz  # noqa: E402

FIXED = {"property": "windows", "expected": ["satisfied"]}
LIMIT = {**FIXED, "limit": {"class": "false positive"}}


def answer(verdict):
    return backends.Answer(verdict, result={"properties": {"windows": verdict}})


class RegressionKernels(unittest.TestCase):
    def test_accepts_the_expected_verdict(self):
        self.assertEqual(fuzz.complaint(FIXED, answer("satisfied")), "")

    def test_rejects_another_verdict(self):
        self.assertIn("wrong", fuzz.complaint(FIXED, answer("violation")))

    def test_reports_a_limit_only_when_it_is_fixed(self):
        self.assertEqual(fuzz.complaint(LIMIT, answer("violation")), "")
        self.assertIn("fixed", fuzz.complaint(LIMIT, answer("satisfied")))

    def test_rejects_a_kernel_that_does_not_compile(self):
        failed = backends.Answer("failed", error="kernel.cpp:7: error: no copy_init")
        for case in (FIXED, LIMIT):
            self.assertIn("cannot be checked", fuzz.complaint(case, failed))


if __name__ == "__main__":
    unittest.main()
