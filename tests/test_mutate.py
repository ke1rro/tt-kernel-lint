"""Verify that the mutation rules replace whole statements, without an SDK."""

import random
import sys
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
sys.path[:0] = [str(TESTS / "contract/fuzz"), str(TESTS / "contract")]

import device_code  # noqa: E402
import mutate  # noqa: E402

KERNEL = """void kernel_main() {
    copy_init(cb_in);
    add_init<true>(cb_in, cb_other);
    for (uint32_t i = 0; i < 2; ++i) {
        cb_wait_front(cb_in, 1);
        tile_regs_acquire();
        copy_tile(cb_in, 0, 0);
        tile_regs_commit();
        pack_tile(0, cb_out);
        cb_pop_front(cb_in, 1);
    }
}
"""


def mutants_of(rule):
    rng = random.Random(1)
    return [text for _, text in mutate.RULES[rule].mutants(KERNEL, rng)]


class MutationTests(unittest.TestCase):
    def test_replaces_whole_statements(self):
        deleted = KERNEL.replace("copy_init(cb_in);", ";")
        self.assertIn(deleted, mutants_of("delete init"))
        twice = KERNEL.replace(
            "tile_regs_commit();", "{tile_regs_commit();tile_regs_commit();}"
        )
        self.assertEqual([twice], mutants_of("duplicate commit"))

    def test_keeps_the_brackets_balanced(self):
        for name in mutate.RULES:
            for text in mutants_of(name):
                with self.subTest(rule=name):
                    self.assertEqual(text.count("("), text.count(")"))
                    self.assertEqual(text.count("{"), text.count("}"))

    def test_proves_nothing_with_a_statement_that_no_run_reaches(self):
        self.assertTrue(mutate.is_proof("same trace", "code"))
        self.assertFalse(mutate.is_proof("not reached", "code"))
        self.assertFalse(mutate.is_proof("same code", "code"))

    def test_releases_a_buffer_only_with_tiles(self):
        offset = min(device_code.STREAM_OFFSETS)
        register = 5
        store = device_code.OP_STOREREG << 24 | register << 18 | offset >> 2
        for tiles, released in ((0, 0), (1, 1)):
            trace = device_code.Trace()
            tensix = device_code.Tensix("wh", trace)
            tensix.issue(device_code.OP_SETDMAREG << 24 | tiles << 8 | 2 * register)
            tensix.issue(store)
            self.assertEqual(released, len(trace.released))

    def test_rejects_a_campaign_that_tests_nothing(self):
        broken = {"label": "compile failure"}
        valid = {"label": "invalid"}
        self.assertTrue(mutate.tests_too_little([broken] * 2 + [valid] * 8))
        self.assertTrue(mutate.tests_too_little([]))
        self.assertFalse(mutate.tests_too_little([broken] + [valid] * 19))


if __name__ == "__main__":
    unittest.main()
