import os
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

manifest = tomllib.loads((Path(sys.argv[1]) / "hyprpm.toml").read_text())["hyprcapture"]
steps = [step for step in manifest["build"] if "hyprcapture-ui" in step]
assert len(steps) == 1, steps

# hyprpm ignores the exit status of build steps and only checks that the output exists.
for helper_built in (True, False):
    with tempfile.TemporaryDirectory() as root:
        home = Path(root) / "home"
        plugin = Path(root) / manifest["output"]
        plugin.parent.mkdir()
        plugin.touch()
        if helper_built:
            (plugin.parent / "hyprcapture-ui").touch()
        subprocess.run(["sh", "-c", steps[0]], cwd=root, env={**os.environ, "HOME": str(home)}, check=False)
        assert plugin.exists() == helper_built
        assert (home / ".local/bin/hyprcapture-ui").exists() == helper_built
