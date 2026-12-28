"""Unit tests for whole-function translation that don't need the Pi
(hardware checks: python -m recomp.functest)."""

from __future__ import annotations

import struct
import unittest
from unittest import mock

from recomp import function


def code(*words: int) -> function.Code:
    return function.Code(struct.pack(f"<{len(words)}I", *words), 4 * len(words))


class DecodeFlowTest(unittest.TestCase):
    def test_branch_targets(self):
        self.assertEqual(function.decode_flow(0x14000002, 0x100).target, 0x108)   # b .+8
        self.assertEqual(function.decode_flow(0x97FFFFFF, 0x100).target, 0xFC)    # bl .-4
        self.assertEqual(function.decode_flow(0x97FFFFFF, 0x100).kind, "bl")
        self.assertEqual(function.decode_flow(0x54000040, 0x100).target, 0x108)   # b.eq .+8
        self.assertEqual(function.decode_flow(0xB4000040, 0x100).target, 0x108)   # cbz x0, .+8
        self.assertEqual(function.decode_flow(0x37F80040, 0x100).target, 0x108)   # tbnz w0, #31, .+8

    def test_conditions(self):
        self.assertEqual(function.decode_flow(0xB4000040, 0).cond, "((uint64_t)ctx->x[0]) == 0")
        self.assertEqual(function.decode_flow(0x37F80040, 0).cond, "(((((uint64_t)ctx->x[0])) >> 31) & 1) != 0")

    def test_register_branches(self):
        self.assertEqual(function.decode_flow(0xD65F03C0, 0).kind, "ret")
        self.assertEqual(function.decode_flow(0xD63F0100, 0), function.Flow("blr", reg=8))
        self.assertEqual(function.decode_flow(0xD61F0220, 0), function.Flow("br", reg=17))
        self.assertIsNone(function.decode_flow(0x8B020020, 0))                  # add x0, x1, x2


class PcRelativeTest(unittest.TestCase):
    def test_adrp_uses_the_page_of_the_instruction(self):
        # adrp x0, .+0x1000 at 0x1234 -> page 0x1000 + 0x1000
        self.assertEqual(function.emit_pc_relative(0xB0000000, 0x1234),
                         "ctx->x[0] = (uint64_t)(uint64_t)((yw4_image_base + 0x2000ull));")

    def test_adr_is_exact(self):
        self.assertIn("0x1238", function.emit_pc_relative(0x10000020, 0x1234))  # adr x0, .+4


class DiscoverTest(unittest.TestCase):
    def test_branch_to_other_entry_is_a_tail_call(self):
        # 0: cbz x0, 8 ; 4: b 12 (another entry) ; 8: ret ; 12: ret
        c = code(0xB4000040, 0x14000002, 0xD65F03C0, 0xD65F03C0)
        fn = function.discover(c, 0, {0, 12})
        self.assertEqual(fn.body, {0, 4, 8})
        src = function.emit_function(c, fn, {0, 12})
        self.assertIn("TAILCALL(f_c);", src)
        self.assertIn("goto L_8;", src)

    def test_code_below_the_entry_is_not_run_first(self):
        # 0: ret (only reached by the jump at 4) ; 4: entry: cbz x0, 0 ; 8: ret
        c = code(0xD65F03C0, 0xB4FFFFE0, 0xD65F03C0)
        fn = function.discover(c, 4, {4})
        self.assertEqual(fn.body, {0, 4, 8})
        body = function.emit_function(c, fn, {4}).split("\n")
        first = next(l.strip() for l in body[1:] if "yw4_probe" not in l)
        self.assertEqual(first, "goto L_4;")
        self.assertIn("L_4:", body)

    def test_hook_runs_before_the_body(self):
        # 0: ret
        c = code(0xD65F03C0)
        fn = function.discover(c, 0, {0})
        lines = [l.strip() for l in function.emit_function(c, fn, {0}, hook="my_hook").split("\n")]
        self.assertEqual(lines[0], "int my_hook(CPUState *ctx);  /* hook (recomp/overrides.toml) */")
        body = [l for l in lines[2:] if "yw4_probe" not in l]
        self.assertEqual(body[0], "if (my_hook(ctx)) return;")

    def test_hook_inside_the_body_runs_at_its_label(self):
        # 0: cbz x0, 8 ; 4: ret ; 8: ret (the hook here also runs when the branch lands)
        c = code(0xB4000040, 0xD65F03C0, 0xD65F03C0)
        fn = function.discover(c, 0, {0})
        lines = [l.strip() for l in function.emit_function(c, fn, {0}, at_hooks={8: "my_hook"}).split("\n")]
        self.assertEqual(lines[0], "int my_hook(CPUState *ctx);  /* hook (recomp/overrides.toml) */")
        i = lines.index("L_8:")
        self.assertEqual(lines[i + 1], "my_hook(ctx); return;")

    def test_hook_outside_the_body_is_an_error(self):
        c = code(0xD65F03C0)
        fn = function.discover(c, 0, {0})
        with self.assertRaises(ValueError):
            function.emit_function(c, fn, {0}, at_hooks={4: "my_hook"})

    def test_hook_with_skip_to_jumps_there_when_it_returns_nonzero(self):
        # 0: cbz x0, 8 ; 4: ret ; 8: ret. The hook at 4 may leave for 8 instead.
        c = code(0xB4000040, 0xD65F03C0, 0xD65F03C0)
        fn = function.discover(c, 0, {0})
        out = function.emit_function(c, fn, {0}, at_hooks={4: ("my_guard", 8)})
        lines = [l.strip() for l in out.split("\n")]
        self.assertEqual(lines[0], "int my_guard(CPUState *ctx);  /* hook (recomp/overrides.toml) */")
        self.assertIn("if (my_guard(ctx)) { goto L_8; } return;", lines)
        self.assertIn("L_8:", lines)

    def test_skip_to_outside_the_body_is_an_error(self):
        c = code(0xD65F03C0, 0xD65F03C0)
        fn = function.discover(c, 0, {0})
        with self.assertRaises(ValueError):
            function.emit_function(c, fn, {0}, at_hooks={0: ("my_guard", 0x40)})


class FewCallsRegisters(unittest.TestCase):
    """YW4_CACHE_REGISTERS=few (decision 0035): registers in locals only where calls are rare."""

    ADD = 0x91000400  # add x0, x0, #1

    def emit(self, *words, mode="few", entries=(0,)):
        c = code(*words)
        fn = function.discover(c, 0, set(entries))
        with mock.patch.object(function, "CACHE_REGISTERS", mode):
            return [l.strip() for l in function.emit_function(c, fn, set(entries)).split("\n")]

    def test_without_calls_it_loads_once_and_writes_back_at_the_return(self):
        lines = self.emit(*[self.ADD] * 40, 0xD65F03C0)
        self.assertIn("uint64_t rx0 = ctx->x[0];", lines)
        self.assertIn("{ ctx->x[0] = rx0; return; }", lines)
        self.assertEqual(sum("ctx->x[0]" in l for l in lines), 2)

    def test_a_loop_reads_memory_again_each_time_round(self):
        # 40 adds ; cbnz x0, back to 4 ; ret
        lines = self.emit(*[self.ADD] * 40, 0xB5000000 | ((4 - 160) // 4 & 0x7FFFF) << 5, 0xD65F03C0)
        self.assertEqual(lines[lines.index("L_4:") + 1], function.BARRIER)

    def test_a_rare_call_gets_the_registers_and_they_are_read_again(self):
        lines = self.emit(*[self.ADD] * 70, 0xD63F0020, 0xD65F03C0)  # blr x1
        call = next(l for l in lines if "c_->fn(ctx);" in l)
        before, after = call.split("c_->fn(ctx);")
        self.assertIn("ctx->x[0] = rx0;", before)
        self.assertIn("ctx->x[30] = rx30;", before)
        self.assertIn("rx0 = ctx->x[0];", after)

    def test_these_keep_their_registers_in_the_cpustate(self):
        ret = 0xD65F03C0
        cases = {"short": [self.ADD, ret],
                 "call": [self.ADD] * 40 + [0x94000000 | (-40 & 0x3FFFFFF), ret],
                 "indirect call": [self.ADD] * 40 + [0xD63F0020, ret],
                 "exclusive": [self.ADD] * 40 + [0xC85F7C20, ret]}  # ldxr x0, [x1]
        for name, words in cases.items():
            with self.subTest(name):
                self.assertFalse(any("rx0" in l for l in self.emit(*words)))
        self.assertFalse(any("rx0" in l for l in self.emit(*[self.ADD] * 40, ret, mode="0")))


if __name__ == "__main__":
    unittest.main()
