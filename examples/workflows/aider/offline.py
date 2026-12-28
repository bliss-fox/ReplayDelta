"""Isolate tests from personal configuration, telemetry and network models."""
import os
from pathlib import Path
import sys
import tempfile
import subprocess

REVISIONS = {
    "5dc9490bb35f9729ef2c95d00a19ccd30c26339c": "main",
    "36845abfdf7c69c2bb320e3739192e849a0282a3": "pr6082",
    "747f0be0d744dbd02266326e3599c2a22fd45bf5": "pr6117",
}

def init(repo, temp):
    repo = Path(repo).resolve(strict=True)
    rev = subprocess.check_output(["git","rev-parse","HEAD"],cwd=repo,text=True).strip()
    if rev not in REVISIONS:
        raise ValueError("Use the pinned Aider commit")
    if subprocess.check_output(["git","status","--porcelain"],cwd=repo,text=True).strip():
        raise ValueError("Expected clean Aider checkout")
    for key in list(os.environ):
        if key.upper() not in {"SYSTEMROOT","WINDIR","SYSTEMDRIVE","COMSPEC","PATH","PATHEXT",
                                "TEMP","TMP","TMPDIR","LANG","LC_ALL","PYTHONUTF8"}:
            del os.environ[key]
    os.environ.update(HOME=temp, USERPROFILE=temp, APPDATA=temp, LOCALAPPDATA=temp,
                      AIDER_ANALYTICS="false", LITELLM_LOCAL_MODEL_COST_MAP="True",
                      PYTEST_DISABLE_PLUGIN_AUTOLOAD="1", GIT_CONFIG_NOSYSTEM="1",
                      GIT_TERMINAL_PROMPT="0", DO_NOT_TRACK="1", TOKENIZERS_PARALLELISM="false")
    def offline(event, args):
        if event in {"socket.connect", "socket.getaddrinfo"}:
            host = args[1][0] if event == "socket.connect" else args[0]
            if host not in {"localhost", "127.0.0.1", "::1"}:
                raise OSError("offline test")
    sys.addaudithook(offline)
    sys.path.insert(0, str(repo))
    os.chdir(repo)
    # Model names in the upstream tests are placeholders. Use packaged pricing
    # metadata in place of fetching the optional online price list.
    data = Path(sys.prefix)/("Lib" if os.name=="nt" else "lib")
    metadata = next(data.rglob("litellm/model_prices_and_context_window_backup.json"), None)
    if metadata is not None:
        cache = Path(temp) / ".aider" / "caches"
        cache.mkdir(parents=True, exist_ok=True)
        (cache / "model_prices_and_context_window.json").write_bytes(metadata.read_bytes())
    return rev

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as home:
        init(sys.argv[1], home)
        import pytest
        raise SystemExit(pytest.main(["-q","-p","no:cacheprovider","--disable-warnings",
                                    "tests/basic/test_editblock.py","tests/basic/test_find_or_blocks.py", "tests/basic/test_wholefile.py"]))
