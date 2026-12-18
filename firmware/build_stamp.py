# Writes src/build_stamp.h with the current build time + git short hash.
# Included by main.cpp so every build gets a fresh FW_BUILD string (used by
# the boot log and the :8080 /info endpoint to verify which firmware is running).
import os
import subprocess
import time

Import("env")

proj = env.subst("$PROJECT_DIR")
path = os.path.join(proj, "src", "build_stamp.h")
stamp = time.strftime("%Y-%m-%d %H:%M:%S")
rev = ""
try:
    rev = subprocess.check_output(
        ["git", "rev-parse", "--short", "HEAD"],
        cwd=proj,
        stderr=subprocess.DEVNULL,
    ).decode().strip()
except Exception:
    pass

content = '#pragma once\n#define FW_BUILD_STAMP "%s %s"\n' % (stamp, rev)
old = ""
try:
    with open(path, "r") as f:
        old = f.read()
except Exception:
    pass
if old != content:
    with open(path, "w") as f:
        f.write(content)
    print("[build_stamp] %s %s" % (stamp, rev))
