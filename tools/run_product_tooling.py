#!/usr/bin/env python3
"""Run a bounded product-tooling suite without changing the underlying tests."""

from __future__ import annotations

import argparse
import fnmatch
import json
from pathlib import Path
import sys
import time
import unittest

import test_product_tooling as tooling


# Keep every class in exactly one suite. New classes require an explicit cost
# decision so a release integration test cannot silently enter the fast path.
SUITES = {
    "fast": ("SdkconfigVerificationTests", "ProductManifestTests"),
    "integration": ("ProductFontPipelineTests",),
    "release": (
        "TaggedReleaseHeadingTests",
        "ReleaseMetadataTests",
        "ProductGeneratorTests",
        "ProductBspSelectionTests",
        "ProductFirmwareReleaseGateTests",
    ),
}


def load_suite(name: str) -> unittest.TestSuite:
    classes = {
        key: value for key, value in vars(tooling).items()
        if isinstance(value, type) and issubclass(value, unittest.TestCase)
        and value.__module__ == tooling.__name__
    }
    assigned = [key for group in SUITES.values() for key in group]
    if len(assigned) != len(set(assigned)) or set(assigned) != set(classes):
        raise ValueError(
            "Product-tooling suite coverage changed: "
            f"unassigned={sorted(set(classes) - set(assigned))}, "
            f"missing={sorted(set(assigned) - set(classes))}; "
            "assign each test class to exactly one suite"
        )
    selected = assigned if name == "all" else SUITES[name]
    loader = unittest.defaultTestLoader
    return unittest.TestSuite(loader.loadTestsFromTestCase(classes[key])
                              for key in selected)


class TimedResult(unittest.TextTestResult):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.timings: list[tuple[float, str]] = []

    def startTest(self, test):
        self.started = time.monotonic()
        super().startTest(test)

    def stopTest(self, test):
        elapsed = time.monotonic() - self.started
        self.timings.append((elapsed, test.id()))
        if elapsed >= 1:
            self.stream.writeln(f"\n{elapsed:.3f}s {test.id()}")
        super().stopTest(test)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", choices=(*SUITES, "all"), default="fast")
    parser.add_argument("--list", action="store_true", help="List selected test IDs without running them")
    parser.add_argument("--match", help="Glob over test IDs within the selected suite")
    parser.add_argument("--timings", type=Path, help="Write per-case elapsed seconds to JSON")
    args = parser.parse_args()
    try:
        suite = load_suite(args.suite)
        if args.match:
            suite = unittest.TestSuite(unittest.TestSuite(
                test for test in group if fnmatch.fnmatchcase(test.id(), args.match)
            ) for group in suite)
            if not suite.countTestCases():
                parser.error("No tests matched --match")
    except ValueError as exc:
        parser.error(str(exc))
    if args.list:
        for group in suite:
            for test in group:
                print(test.id())
        return 0
    result = unittest.TextTestRunner(verbosity=1, resultclass=TimedResult).run(suite)
    if args.timings:
        args.timings.write_text(json.dumps([
            {"test": name, "seconds": round(elapsed, 6)}
            for elapsed, name in result.timings
        ], indent=2) + "\n", encoding="utf-8")
    print(f"Product tooling: suite={args.suite}, tests={result.testsRun}")
    for elapsed, name in sorted(result.timings, reverse=True)[:5]:
        print(f"  {elapsed:.3f}s {name}")
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
