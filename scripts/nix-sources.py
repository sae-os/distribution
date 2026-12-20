"""Derive source hashes exclusively from committed Git trees."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

def run(*args):
    return subprocess.check_output(args, text=True).strip()

def generate():
    inputs = {
        "manifest.lock": hashlib.sha256(Path("manifest.lock").read_bytes()).hexdigest(),
        "manifest.sexp": hashlib.sha256(Path("manifest.sexp").read_bytes()).hexdigest(),
    }
    data = json.loads(run(os.getenv("MESS", "mess"), "list", "--locked", "--json"))
    if data["schema"] != 1 or not data["locked"] or not data["success"]:
        raise ValueError("invalid MESS response")
    for project in data["projects"]:
        root = Path(project["path"])
        rev = project["commit"]
        if root.resolve() != Path(run("git", "-C", root, "rev-parse", "--show-toplevel")):
            raise ValueError(f"missing repository {root}")
        if run("git", "-C", root, "cat-file", "-t", rev) != "commit":
            raise ValueError(rev)
        with tempfile.TemporaryDirectory() as d:
            index = Path(d) / "index"
            tree = Path(d) / "tree"
            tree.mkdir()
            env = dict(os.environ, GIT_INDEX_FILE=str(index))
            for args in [("read-tree", rev), ("checkout-index", "-a", f"--prefix={tree}/")]:
                subprocess.run(["git", "-C", root, *args], env=env, check=True)
            project["hash"] = run("nix", "hash", "path", tree)
    return json.dumps(dict(schema=1, inputs=inputs, projects=data["projects"]),
                      sort_keys=True, indent=2) + "\n"

if __name__ == "__main__":
    path = Path("nix/generated/sources.json")
    value = generate()
    if sys.argv[1:] == ["--check"]:
        if Path("nix/generated/sources.json").read_text() != value:
            sys.exit("stale sources.json")
    elif len(sys.argv) == 1:
        path.parent.mkdir(exist_ok=True)
        with tempfile.NamedTemporaryFile(dir=path.parent, mode="w", delete=False) as f:
            f.write(value)
        os.replace(f.name, path)
    else:
        sys.exit("usage: nix-sources.py [--check]")
