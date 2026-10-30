"""Opt-in shared-pool transaction and original wrapper/caller store tests."""

import struct
import unittest
from dataclasses import replace
from typing import Any
from unittest import mock

import code_boot
import cro
import kernel_3ds
import memory_3ds
import resource_3ds
import test_memory_commit as ordinary
from test_code_boot import (
    ARM,
    REAL_EXHEADER_KERNEL_CAPS,
    make_crs,
    make_exheader,
    synth_code,
)

BASE = 0x100000
WRAPPER = BASE + 0x100
OUT = 0x102010
FIELDS = 0x102020
HEAP = 0x8000000
LINEAR = 0x30000000
HSIZE = 0x20000
LSIZE = 0x4000


def payload(op=0x10003, addr0=0, addr1=0, size=LSIZE, perm=3):
    """Two calls through the verbatim wrapper; ARM words disassembled in tests."""
    words = []
    literals = []

    def emit(word):
        words.append(word)

    def load(reg, value):
        literals.append((len(words), reg, value))
        emit(0)

    def call():
        pc = BASE + len(words) * 4
        emit(0xEB000000 | (((WRAPPER - pc - 8) // 4) & 0xFFFFFF))

    load(0, OUT)
    load(1, HEAP)
    emit(0xE3A02000)
    load(3, HSIZE)
    load(4, HSIZE)
    load(5, FIELDS)
    emit(0xE3A06003)
    emit(0xE3A07003)
    emit(0xE92D00C0)
    call()
    emit(0xE28DD008)
    emit(0xE5854008)  # ordinary cache store
    load(0, OUT)
    load(1, addr0)
    load(2, addr1)
    load(3, size)
    load(4, size)
    load(6, op)
    load(7, perm)
    emit(0xE92D00C0)
    call()
    emit(0xE28DD008)
    # Original caller's actual conditional latch / size-store instructions.
    emit(0xE5951004)
    emit(0xE3510000)
    load(8, OUT)
    emit(0x05981000)
    latch_pc = BASE + len(words) * 4
    emit(0x05851000)
    emit(0xE5854004)
    emit(0xE3A0005A)
    emit(0xE5810010)  # CPU changes the new backing
    stop_pc = BASE + len(words) * 4
    emit(0xEF00007F)
    body = bytearray(0x200)
    for index, reg, value in literals:
        offset = 0x140 + 4 * literals.index((index, reg, value))
        words[index] = 0xE59F0000 | reg << 12 | (offset - index * 4 - 8)
        struct.pack_into("<I", body, offset, value)
    body[: len(words) * 4] = b"".join(ARM(w) for w in words)
    body[0x100 : 0x100 + len(ordinary.ORIGINAL_WRAPPER)] = ordinary.ORIGINAL_WRAPPER
    return bytes(body), latch_pc, stop_pc


def run_fixture(policy="application-linear", after_setup=None, old_size=0, **request):
    body, latch_pc, stop_pc = payload(**request)
    code = bytearray(synth_code(body))
    struct.pack_into("<II", code, FIELDS - BASE, LINEAR, old_size)
    exh = bytearray(
        make_exheader(text=(BASE, 1, 0x200), kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
    )
    exh[0x20E] = 0x30
    exh = bytes(exh)
    ps = kernel_3ds.ProcessState.from_exheader(exh)
    system = ordinary._system_state(exh)
    backing = resource_3ds.ResourceLimit(0, system.sizes[0], "fixture profile")
    kernel = kernel_3ds.Kernel3DS(
        "minimal-srv-connect",
        process_state=ps,
        resource_limits="application-commit",
        resource_limit_state=backing,
        memory_control=policy,
        system_state=system,
    )
    crs = make_crs(
        [(BASE, 0x200, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60
    )
    layout = code_boot.build_layout(
        bytes(code),
        code_boot.parse_exheader(exh),
        cro.parse_cro("/fixture.crs", crs),
        None,
        ps,
    )
    runner = code_boot.Runner(
        layout, bytes(code), 300, 128, 128, kernel, cpu="arm11mpcore"
    )
    setup = runner.setup

    def prepared():
        setup()
        if after_setup is not None:
            after_setup(runner)

    with mock.patch.object(runner, "setup", side_effect=prepared):
        result = runner.run()
    return kernel, runner, result, latch_pc, stop_pc


class LinearRunnerTests(unittest.TestCase):
    def test_two_shared_pool_commits_guest_stores_and_live_physical_storage(self):
        kernel, runner, result, latch_pc, stop_pc = run_fixture()
        self.assertEqual(result["stop_category"], "svc_unhandled")
        self.assertEqual(result["pc_at_stop"], stop_pc)
        mc = result["memory_control"]
        first, second = mc["commits"]
        self.assertEqual(
            first["physical_allocation"]["offset"], ordinary.APPCAP - 0x13000 - HSIZE
        )
        self.assertEqual(second["physical_allocation"]["offset"], 0)
        self.assertEqual(second["requested_addr0"], 0)
        self.assertEqual(second["allocated_addr"], LINEAR)
        self.assertEqual(second["physical_allocation"]["model_pa"], 0x20000000)
        self.assertEqual(second["vma_after"]["state"], 7)
        self.assertEqual(second["vma_after"]["perm"], 3)
        self.assertTrue(second["zero_init"]["verified_all_zero_at_allocation"])
        self.assertTrue(result["memory_map_engine_check"]["match"])
        self.assertTrue(second["all_stores_observed"])
        self.assertEqual(
            [s["matching_store"]["pc"] for s in second["writer_stores"]],
            [WRAPPER + 20, latch_pc, latch_pc + 4],
        )
        self.assertEqual(second["linear_pool_fields_before"], [LINEAR, 0, HSIZE])
        self.assertEqual(second["linear_pool_fields_final"], [LINEAR, LSIZE, HSIZE])
        self.assertEqual(first["outptr_value_before_next_commit"], [HEAP])
        self.assertEqual(first["wrapper_outptr_final"], [LINEAR])
        self.assertEqual(len(first["writer_stores"][0]["all_captures"]), 1)
        self.assertEqual(first["physical_pool_after"]["used"], 0x13000 + HSIZE)
        self.assertEqual(mc["physical_pool_seed"]["used"], 0x13000)
        self.assertEqual(mc["physical_pool"]["used"], 0x13000 + HSIZE + LSIZE)
        assert kernel.application_physical_pool is not None
        self.assertEqual(
            kernel.application_physical_pool.read_physical(runner.uc, 0x10, 4),
            b"Z\0\0\0",
        )
        self.assertEqual(bytes(runner.uc.mem_read(LINEAR + 0x10, 4)), b"Z\0\0\0")
        self.assertEqual(second["registers_before"]["r1"], 0)
        self.assertEqual(second["registers_after"]["r1"], LINEAR)

    def test_nonzero_old_pool_size_really_skips_conditional_latch(self):
        _, _, result, _, _ = run_fixture(old_size=123)
        call = result["memory_control"]["commits"][1]
        self.assertEqual(call["linear_pool_fields_before"], [LINEAR, 123, HSIZE])
        self.assertFalse(call["writer_stores"][1]["store_observed"])
        self.assertTrue(call["writer_stores"][2]["store_observed"])

    def test_old_policies_do_not_map_linear(self):
        for policy, count in (("none", 0), ("application-commit", 1)):
            with self.subTest(policy=policy):
                kernel, runner, result, _, _ = run_fixture(policy)
                self.assertEqual(kernel.memory_control_commits, count)
                self.assertIsNone(kernel.application_physical_pool)
                self.assertFalse(
                    any(b <= LINEAR <= e for b, e, _ in runner.uc.mem_regions())
                )
                if policy == "none":
                    self.assertEqual(result["stop_category"], "svc_unhandled")
                else:
                    self.assertEqual(
                        result["stop_detail"]["reason"], "linear_operation"
                    )

    def test_bad_combinations_refuse_without_second_charge_or_physical_consumption(
        self,
    ):
        cases: list[dict[str, Any]] = [
            {"op": 0x10103},
            {"op": 0x20010003},
            {"addr0": LINEAR},
            {"addr1": 0x1000},
            {"size": 0},
            {"size": 123},
            {"perm": 7},
            {"size": ordinary.APPCAP},
        ]
        for request in cases:
            with self.subTest(request=request):
                kernel, runner, result, _, _ = run_fixture(**request)
                self.assertEqual(result["stop_category"], "memory_control_failclosed")
                self.assertEqual(kernel.memory_control_commits, 1)
                assert kernel.application_physical_pool is not None
                self.assertEqual(kernel.application_physical_pool.used, 0x13000 + HSIZE)
                self.assertFalse(
                    any(b <= LINEAR <= e for b, e, _ in runner.uc.mem_regions())
                )

    def test_quota_is_not_proof_of_physical_contiguity(self):
        def fragment(runner):
            pool = runner.kernel.application_physical_pool
            shift = 0x20000 - (pool.capacity - pool.used)
            shifted = tuple(replace(a, offset=a.offset + shift) for a in pool.allocations)
            runner.kernel.application_physical_pool = replace(
                pool, free_blocks=((0, 0x20000), (0x20000 + pool.used, pool.capacity)),
                allocations=shifted)
            runner.kernel.application_physical_pool.validate()

        kernel, runner, result, _, _ = run_fixture(
            after_setup=fragment, size=ordinary.APPCAP - 0x13000 - HSIZE)
        self.assertEqual(result['stop_detail']['reason'], 'physical_contiguity_unavailable')
        self.assertEqual(kernel.memory_control_commits, 1)
        self.assertFalse(any(b <= LINEAR <= e for b, e, _ in runner.uc.mem_regions()))
        assert kernel.application_physical_pool is not None
        self.assertEqual(kernel.application_physical_pool.used, 0x13000 + HSIZE)

    def test_missing_physical_history_refuses_even_an_ordinary_commit(self):
        def missing(runner):
            runner.kernel.application_physical_pool = None

        kernel, _, result, _, _ = run_fixture(after_setup=missing)
        self.assertEqual(result['stop_detail']['reason'], 'physical_history_unproven')
        self.assertEqual(kernel.memory_control_commits, 0)

    def test_ordinary_failed_charge_does_not_publish_physical_candidate(self):
        with mock.patch.object(resource_3ds.ResourceLimit, 'charge',
                               side_effect=resource_3ds.ResourceLimitError('injected ordinary refusal')):
            kernel, runner, result, _, _ = run_fixture()
        self.assertEqual(result['stop_detail']['reason'], 'budget_charge_failed')
        assert kernel.application_physical_pool is not None
        self.assertEqual(kernel.application_physical_pool.used, 0x13000)
        self.assertEqual(kernel.memory_control_commits, 0)
        self.assertFalse(any(b <= HEAP <= e for b, e, _ in runner.uc.mem_regions()))

    def test_backend_zero_model_and_charge_failures_preserve_previous_transaction(self):
        for stage in ("map", "zero", "verify", "model", "crosscheck", "charge"):
            with self.subTest(stage=stage):

                def inject(runner, stage=stage):
                    original_map = runner.uc.mem_map
                    original_write = runner.uc.mem_write
                    original_read = runner.uc.mem_read

                    def mapped(va, size, perms):
                        if stage == "map" and va == LINEAR:
                            raise code_boot.UcError(11)
                        return original_map(va, size, perms)

                    def written(va, data):
                        if stage == "zero" and va == LINEAR:
                            raise code_boot.UcError(7)
                        return original_write(va, data)

                    def read(va, size):
                        if stage == "verify" and va == LINEAR:
                            return bytearray(b"X" * size)
                        return original_read(va, size)

                    runner.uc.mem_map = mapped
                    runner.uc.mem_write = written
                    runner.uc.mem_read = read

                rebuild = memory_3ds.rebuild_map_with_heap
                charge = resource_3ds.ResourceLimit.charge

                def model(*args, stage=stage, rebuild=rebuild, **kwargs):
                    if args[4] == 7 and stage == "model":
                        raise kernel_3ds.MemoryMapError("injected model refusal")
                    result = rebuild(*args, **kwargs)
                    if args[4] == 7 and stage == "crosscheck":
                        result.regions[-1] = {**result.regions[-1], "perm": 1}
                    return result

                def charged(backing, name, *args, stage=stage, charge=charge, **kwargs):
                    if name == "linear_commit" and stage == "charge":
                        raise resource_3ds.ResourceLimitError("injected charge refusal")
                    return charge(backing, name, *args, **kwargs)

                with (
                    mock.patch.object(
                        memory_3ds, "rebuild_map_with_heap", side_effect=model
                    ),
                    mock.patch.object(
                        resource_3ds.ResourceLimit, "charge", new=charged
                    ),
                ):
                    kernel, runner, result, _, _ = run_fixture(after_setup=inject)
                self.assertEqual(result["stop_category"], "memory_control_failclosed")
                self.assertEqual(result["registers_at_stop"]["r0"], 0x10003)
                self.assertEqual(kernel.memory_control_commits, 1)
                assert kernel.application_physical_pool is not None
                assert kernel.resource_limit_state is not None
                self.assertEqual(kernel.application_physical_pool.used, 0x13000 + HSIZE)
                self.assertEqual(
                    kernel.resource_limit_state.commit_value(), 0x13000 + HSIZE
                )
                self.assertEqual(len(kernel.application_physical_pool.allocations), 5)
                self.assertTrue(result["memory_map_engine_check"]["match"])
                self.assertIn((HEAP, HEAP + HSIZE - 1, 3), runner.uc.mem_regions())
                self.assertFalse(
                    any(b <= LINEAR <= e for b, e, _ in runner.uc.mem_regions())
                )


if __name__ == "__main__":
    unittest.main()
