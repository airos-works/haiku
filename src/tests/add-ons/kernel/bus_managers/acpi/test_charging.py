#!/usr/bin/env python3
# Copyright 2025, haikuos_fixes contributors.
# Distributed under the terms of the MIT License.

"""Host regression tests for the EC query loop (no ACPI hardware access).

Run with Python 3 and a C++ compiler. Compiles the actual handler and Haiku
atomic implementation with a simulated query operation and GPE arrivals.
--check-old also verifies that the pre-fix loop fails these tests.
"""
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


def function(source, name):
    """Extract one function definition, including its return type."""
    match = re.search(r"(?:static[^\n]*\n)?[^\n]+\n" + name
                      + r"\([^;]*?\n\{", source)
    if match is None:
        raise ValueError(f"Function not found: {name}")
    start = match.start()
    end = match.end()
    depth = 1
    while depth:
        if source[end] == "{":
            depth += 1
        elif source[end] == "}":
            depth -= 1
        end += 1
    return source[start:end]


PREAMBLE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
using int32 = int32_t;
#define ASSERT(x) assert(x)
'''

HARNESS = r'''
struct acpi_ec_cookie { int32 ec_sci_pending; };
static int queries;
static int arrivalsDuringQuery;
static bool arrivalAfterReset;
static int queuedHandlers;

static void GpeArrival(acpi_ec_cookie* sc)
{
    if (atomic_add(&sc->ec_sci_pending, 1) == 0)
        queuedHandlers++;
}

static int32 TestAndSet(int32* value, int32 newValue, int32 expected)
{
    int32 previous = atomic_test_and_set(value, newValue, expected);
    // Simulate an interrupt immediately after a successful reset, before
    // the old worker evaluates the return value. The new worker owns pending.
    if (previous == expected && arrivalAfterReset) {
        arrivalAfterReset = false;
        acpi_ec_cookie* sc = reinterpret_cast<acpi_ec_cookie*>(value);
        GpeArrival(sc);
    }
    return previous;
}
#define atomic_test_and_set TestAndSet

static void EcGpeQueryHandlerSub(acpi_ec_cookie* sc)
{
    if (++queries > 100) {
        std::fprintf(stderr, "FAIL: query loop did not terminate\n");
        std::exit(1);
    }
    if (queries == 1) {
        for (int i = 0; i < arrivalsDuringQuery; i++)
            GpeArrival(sc);
    }
}
'''

TESTS = r'''
static bool Check(int initial, int arrivals, bool afterReset,
    int expectedQueries, int expectedPending, int expectedQueued)
{
    acpi_ec_cookie sc = {initial};
    queries = queuedHandlers = 0;
    arrivalsDuringQuery = arrivals;
    arrivalAfterReset = afterReset;
    EcGpeQueryHandler(&sc);
    if (queries != expectedQueries || sc.ec_sci_pending != expectedPending
        || queuedHandlers != expectedQueued) {
        std::fprintf(stderr,
            "FAIL: initial=%d arrivals=%d afterReset=%d: "
            "queries=%d pending=%d queued=%d (expected %d/%d/%d)\n",
            initial, arrivals, afterReset, queries, sc.ec_sci_pending,
            queuedHandlers, expectedQueries, expectedPending, expectedQueued);
        return false;
    }
    return true;
}

int main()
{
    bool ok = true;
    ok &= Check(1, 0, false, 1, 0, 0);
    ok &= Check(7, 0, false, 1, 0, 0);
    ok &= Check(1, 1, false, 2, 0, 0);
    ok &= Check(1, 10, false, 2, 0, 0);
    ok &= Check(1, 0, true, 1, 1, 1);
    ok &= Check(1, 1, true, 2, 1, 1);
    if (!ok)
        return 1;
    std::puts("PASS: 6 EC query / GPE interleaving scenarios");
    return 0;
}
'''


EXECUTE_HARNESS = r'''
using status_t = int32;
using ACPI_STATUS = int32;
using ACPI_EXECUTE_TYPE = int;
using ACPI_OSD_EXEC_CALLBACK = void (*)(void*);
enum { B_OK = 0, B_NO_MEMORY = -1, B_BAD_VALUE = -2, B_CANCELED = -3,
    B_ERROR = -4, AE_OK = 0, AE_NO_MEMORY = 1, AE_BAD_PARAMETER = 2,
    AE_ERROR = 3 };
#define DEBUG_FUNCTION() ((void)0)
#define DEBUG_FUNCTION_F(...) ((void)0)
static status_t queueStatus;
static void* gDPCHandle = reinterpret_cast<void*>(1);
static ACPI_OSD_EXEC_CALLBACK lastFunction;
static void* lastContext;
struct DPC {
    status_t queue_dpc(void* handle, ACPI_OSD_EXEC_CALLBACK function, void* context)
    {
        assert(handle == gDPCHandle);
        lastFunction = function;
        lastContext = context;
        return queueStatus;
    }
};
static DPC dpc;
static DPC* gDPC = &dpc;
'''

EXECUTE_TESTS = r'''
static void Callback(void*) {}
int main()
{
    const status_t statuses[] = {B_OK, B_NO_MEMORY, B_BAD_VALUE, B_CANCELED, B_ERROR};
    const ACPI_STATUS expected[] = {AE_OK, AE_NO_MEMORY, AE_BAD_PARAMETER,
        AE_ERROR, AE_ERROR};
    for (int i = 0; i < 5; i++) {
        queueStatus = statuses[i];
        if (AcpiOsExecute(0, Callback, &dpc) != expected[i]) {
            std::fprintf(stderr, "FAIL: AcpiOsExecute status mapping %d\n", i);
            return 1;
        }
        assert(lastFunction == Callback && lastContext == &dpc);
    }
    std::puts("PASS: 5 AcpiOsExecute status mappings and callback forwarding");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check-old", action="store_true")
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    root = next(p for p in Path(__file__).resolve().parents
                if (p / "Jamrules").is_file())
    acpi = root / "src/add-ons/kernel/bus_managers/acpi"
    handler = function((acpi / "EmbeddedController.cpp").read_text(),
                       "EcGpeQueryHandler")
    support = (root / "headers/os/support/SupportDefs.h").read_text()
    atomics = "\n".join(function(support, name) for name in
                        ("atomic_get", "atomic_add", "atomic_test_and_set"))
    # No copy of the implementation is kept in the test: source is extracted
    # at runtime, including the atomics' old-value return semantics.
    variants = [("fixed", PREAMBLE + atomics + HARNESS + handler + TESTS, 0)]
    execute = function((acpi / "ACPICAHaiku.cpp").read_text(), "AcpiOsExecute")
    variants.append(("execute", PREAMBLE + EXECUTE_HARNESS
                     + execute + EXECUTE_TESTS, 0))
    if args.check_old:
        old = handler.replace(
            "atomic_test_and_set(&sc->ec_sci_pending, 0, pending) != pending",
            "atomic_test_and_set(&sc->ec_sci_pending, 0, pending)")
        if old == handler:
            raise ValueError("Cannot construct pre-fix negative control")
        variants.append(("old", PREAMBLE + atomics + HARNESS + old + TESTS, 1))
    output = args.output_dir or root / "generated/acpi-charging-tests"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="run-", dir=output) as directory:
        directory = Path(directory)
        for name, implementation, expected in variants:
            source = directory / f"{name}.cpp"
            binary = directory / name
            source.write_text(implementation)
            subprocess.run(shlex.split(os.environ.get("CXX", "g++"))
                           + ["-std=c++11", "-O2", "-Wall", "-Wextra", "-Werror",
                              "-Wno-unused-parameter", str(source), "-o",
                              str(binary)], check=True)
            result = subprocess.run([str(binary)], timeout=5)
            if result.returncode != expected:
                raise SystemExit(f"Unexpected {name} result: {result.returncode}")
            if name == "old":
                print("PASS: pre-fix negative control fails as expected")


if __name__ == "__main__":
    main()
