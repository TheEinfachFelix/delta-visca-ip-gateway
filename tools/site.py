#!/usr/bin/env python3
"""Puts the web page for flashing (web/) together with the firmware from build/flash into build/site and checks it."""
import json, pathlib, shutil, subprocess, sys

root = pathlib.Path(__file__).resolve().parent.parent
flash, site = root / "build/flash", root / "build/site"
git = lambda *a: subprocess.check_output(["git", "-c", "safe.directory=*", "-C", str(root), *a], text=True).strip()

commit = git("rev-parse", "--short=7", "HEAD")
version = f"{git('log', '-1', '--format=%cs')} ({commit})"
firmware = (flash / "delta-visca-ip-gateway.bin").read_bytes()
if commit.encode() not in firmware or commit.encode() + b"-dirty" in firmware:
    sys.exit(f"the firmware was not built from a clean {commit}")

shutil.rmtree(site, ignore_errors=True)
site.mkdir(parents=True)
for page in (root / "web").iterdir():
    (site / page.name).write_text(page.read_text("utf-8").replace("@VERSION@", version), "utf-8")

# the addresses and presets have to survive an update, so nothing may be written there
partitions = {}
for line in (root / "partitions.csv").read_text().splitlines():
    if line.strip() and not line.startswith("#"):
        name, _, _, offset, size = [f.strip() for f in line.split(",")][:5]
        partitions[name] = range(int(offset, 0), int(offset, 0) + int(size, 0))

manifest = json.loads((site / "manifest.json").read_text("utf-8"))
expected = {"bootloader.bin": 0x1000, "partition-table.bin": 0x8000, "ota_data_initial.bin": partitions["otadata"].start,
            "delta-visca-ip-gateway.bin": partitions["app0"].start}
assert manifest["new_install_prompt_erase"] is True, "every update would erase the settings"
assert {p["path"]: p["offset"] for p in manifest["builds"][0]["parts"]} == expected
end = 0
for path, offset in expected.items():
    data = (flash / path).read_bytes()
    assert offset >= end, f"{path} overlaps the part before"
    end = offset + len(data)
    assert end <= partitions["nvs"].start or offset >= partitions["nvs"].stop, f"{path} overwrites the settings"
    (site / path).write_bytes(data)
assert end <= partitions["app0"].stop, "the firmware is too large"
print(f"site: {version}, firmware {len(firmware)} bytes")
