#!/usr/bin/env python3
"""Compare opt-in compiler timing against external wall time and resource usage.

Example: python3 scripts/benchmark-compilation-timings.py --source app=app/main.sun
Run from the Sun repository root after builds and tests have finished.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import time


def measure(command, environment, directory):
    """Run one compiler command and retain diagnostics, resources, and reports.

    Args:
        command: Compiler argument list without a shell.
        environment: Explicit inherited environment with timing controls.
        directory: Unique directory for this sample's output.
    Returns:
        Measurements in seconds and KiB, plus parsed timing reports.
    """
    directory.mkdir(parents=True)
    resources = directory / "resources.json"
    start = time.perf_counter()
    with (directory / "stdout").open("w") as stdout, (directory / "stderr").open("w") as stderr:
        result = subprocess.run(
            ["/usr/bin/time", "-f", '{"wall_s":%e,"user_s":%U,"system_s":%S,"peak_kib":%M}',
             "-o", str(resources), *command], env=environment, stdout=stdout, stderr=stderr,
            check=False,
        )
    elapsed = time.perf_counter() - start
    if result.returncode:
        raise RuntimeError(f"Compiler failed: {directory / 'stderr'}")
    measurement = json.loads(resources.read_text())
    measurement["external_wall_s"] = elapsed
    measurement["command"] = command
    measurement["reports"] = [json.loads(path.read_text())
                              for path in sorted((directory / "reports").glob("*.json"))]
    return measurement


def digest(path):
    """Return an artifact digest for checking profiling-independent output."""
    return hashlib.sha256(path.read_bytes()).hexdigest()


def summarize(samples):
    """Summarize repeated samples by workload, optimization, cache state, and mode.

    For example, five JSON-enabled clean builds produce one median and range.
    Args:
        samples: Completed measurements with workload and timing-mode metadata.
    Returns:
        A dictionary of grouped measurements and differences from disabled timing.
    """
    groups = {}
    for sample in samples:
        key = "/".join(sample[name] for name in ("source", "optimization", "cache", "mode"))
        groups.setdefault(key, []).append(sample)
    result = {}
    for key, values in groups.items():
        times = [value["external_wall_s"] for value in values]
        summary = {"median_s": statistics.median(times), "min_s": min(times), "max_s": max(times),
                   "samples": len(times), "peak_kib": max(value["peak_kib"] for value in values)}
        reports = [report for value in values for report in value["reports"]]
        if reports:
            summary["median_unaccounted_fraction"] = statistics.median(
                report["unaccounted_ns"] / max(report["elapsed_ns"], 1) for report in reports)
            summary["median_command_s"] = statistics.median(report["elapsed_ns"] / 1e9 for report in reports)
            stages = {}
            for report in reports:
                current = {}
                for stage in report["stages"]:
                    if stage["category"] not in ("container", "job"):
                        current[stage["name"]] = current.get(stage["name"], 0) + stage["exclusive_ns"] / 1e9
                for name, duration in current.items():
                    stages.setdefault(name, []).append(duration)
            summary["median_exclusive_stage_s"] = {name: statistics.median(values) for name, values in stages.items()}
        result[key] = summary
    for key, summary in result.items():
        disabled = result[key.rsplit("/", 1)[0] + "/disabled"]["median_s"]
        summary["overhead_percent"] = 100 * (summary["median_s"] / disabled - 1)
    return result


def main():
    """Measure warmups and interleaved clean/cache-hit builds, writing a JSON summary."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", action="append", required=True, metavar="NAME=PATH")
    parser.add_argument("--compiler", type=Path, default=Path("build/sun"))
    parser.add_argument("--output", type=Path, default=Path("build/compilation-timings"))
    parser.add_argument("--samples", type=int, default=5)
    args = parser.parse_args()
    if args.samples < 1:
        parser.error("--samples must be positive")
    root = Path.cwd()
    output = args.output.resolve() / f"run-{time.time_ns()}"
    output.mkdir(parents=True)
    environment = dict(os.environ, SUN_PATH=str(root), TMPDIR=str(root / "tmp"))
    for name in ("SUN_TIMINGS", "SUN_TIMINGS_DIR"):
        environment.pop(name, None)
    metadata = {"compiler": str(args.compiler.resolve()), "compiler_sha256": digest(args.compiler),
                "platform": platform.platform(), "cpu_affinity": sorted(os.sched_getaffinity(0)),
                "samples_per_case": args.samples, "worker_count": 1,
                "revision": subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip(),
                "dirty": bool(subprocess.check_output(["git", "status", "--porcelain"], text=True)),
                "compiler_version": subprocess.check_output([str(args.compiler.resolve()), "--version"], text=True),
                "link_driver": environment.get("SUN_CC", "compiler default")}
    metadata["toolchains"] = {}
    for tool in ("cc", "x86_64-linux-musl-gcc", "llvm-config-20"):
        if shutil.which(tool):
            metadata["toolchains"][tool] = subprocess.check_output([tool, "--version"], text=True).splitlines()[0]
    metadata["sources"] = {}
    samples = []
    for source in args.source:
        name, separator, path = source.partition("=")
        if not separator or not name or Path(name).name != name or name in (".", ".."):
            parser.error("--source requires NAME=PATH with a simple filename as NAME")
        source_path = Path(path).resolve()
        metadata["sources"][name] = {
            "entrypoint": str(source_path),
            "sun_files_sha256": {str(file.relative_to(source_path.parent)): digest(file)
                                 for file in sorted(source_path.parent.rglob("*.sun"))},
        }
        for optimization in ("O0", "default"):
            artifact = output / f"{name}-{optimization}"
            command = [str(args.compiler.resolve()), "-c", "--no-test", str(source_path), "-o", str(artifact)]
            if optimization == "O0":
                command.append("-O0")
            measure([*command, "--force-rebuild"], environment,
                    output / f"{name}-{optimization}-warmup")
            reference_digest = digest(artifact)
            for iteration in range(args.samples):
                modes = ["disabled", "human", "json"]
                modes = modes[iteration % 3:] + modes[:iteration % 3]
                for mode in modes:
                    for cache in ("clean", "hit"):
                        directory = output / f"{name}-{optimization}-{iteration}-{mode}-{cache}"
                        env = dict(environment)
                        if mode == "human":
                            env["SUN_TIMINGS"] = "1"
                        if mode in ("human", "json"):
                            env["SUN_TIMINGS_DIR"] = str(directory / "reports")
                        previous_mtime = artifact.stat().st_mtime_ns
                        measured = measure([*command, "--force-rebuild"] if cache == "clean" else command, env, directory)
                        if digest(artifact) != reference_digest:
                            raise RuntimeError(f"Artifact changed when timing settings changed: {artifact}")
                        if cache == "hit" and artifact.stat().st_mtime_ns != previous_mtime:
                            raise RuntimeError(f"Cache hit rewrote artifact: {artifact}")
                        if mode in ("human", "json"):
                            if len(measured["reports"]) != 1:
                                raise RuntimeError(f"Expected one timing report: {directory}")
                            report = measured["reports"][0]
                            if report["outcome"] != "success" or not report["jobs"]:
                                raise RuntimeError(f"Missing successful compilation job: {directory}")
                            expected = "forced" if cache == "clean" else "hit"
                            if report["jobs"][0]["cache_status"] != expected:
                                raise RuntimeError(f"Incorrect cache status: {directory}")
                        measured.update(source=name, optimization=optimization, cache=cache, mode=mode)
                        samples.append(measured)
                        print(f"{name} {optimization} {cache} {mode}: {measured['external_wall_s']:.3f}s", flush=True)
            document = {"metadata": metadata, "summary": summarize(samples), "samples": samples}
            (output / "summary.json").write_text(json.dumps(document, indent=2) + "\n")
    print(output / "summary.json")


if __name__ == "__main__":
    main()
