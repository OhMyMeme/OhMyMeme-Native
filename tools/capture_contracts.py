import ast
import hashlib
import json
import os
import subprocess
from pathlib import Path


PROJECT_ROOT = Path(__file__).resolve().parent.parent
SOURCE_ROOT = Path(
    os.environ.get("OHMYMEME_PYTHON_ROOT", PROJECT_ROOT.parent / "表情包管理器")
)
OUTPUT_DIR = PROJECT_ROOT / "contracts" / "artifacts"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest().upper()


def signature(node):
    return ast.unparse(node.args)


def collect_api(tree):
    result = {}
    for node in tree.body:
        if not isinstance(node, ast.ClassDef) or node.name not in {
            "JsApi",
            "SettingsApi",
        }:
            continue
        methods = []
        for child in node.body:
            if isinstance(child, (ast.FunctionDef, ast.AsyncFunctionDef)):
                if child.name.startswith("_"):
                    continue
                methods.append({"name": child.name, "signature": signature(child)})
        result[node.name] = methods
    return result


def collect_routes(tree):
    routes = []
    for node in ast.walk(tree):
        if not isinstance(node, ast.FunctionDef):
            continue
        for decorator in node.decorator_list:
            if not isinstance(decorator, ast.Call):
                continue
            function = decorator.func
            if not isinstance(function, ast.Attribute) or function.attr != "route":
                continue
            if not decorator.args:
                continue
            path = ast.literal_eval(decorator.args[0])
            method = "GET"
            for keyword in decorator.keywords:
                if keyword.arg == "method":
                    method = ast.literal_eval(keyword.value)
            routes.append({"handler": node.name, "method": method, "path": path})
    return routes


def collect_defaults(tree):
    for node in tree.body:
        if isinstance(node, ast.ClassDef) and node.name == "Config":
            for child in node.body:
                if not isinstance(child, ast.Assign):
                    continue
                if any(isinstance(target, ast.Name) and target.id == "DEFAULTS" for target in child.targets):
                    return ast.literal_eval(child.value)
    raise RuntimeError("Config.DEFAULTS not found")


def collect_schema(tree):
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        if not isinstance(node.func, ast.Attribute) or node.func.attr != "executescript":
            continue
        if node.args and isinstance(node.args[0], ast.Constant):
            return node.args[0].value.strip()
    raise RuntimeError("SQLite schema script not found")


def git_output(*args):
    return subprocess.check_output(
        ["git", *args], cwd=SOURCE_ROOT, text=True, encoding="utf-8"
    ).strip()


def main():
    OUTPUT_DIR.mkdir(parents=True, exist_ok=True)
    webui_path = SOURCE_ROOT / "src" / "webui.py"
    config_path = SOURCE_ROOT / "src" / "config.py"
    database_path = SOURCE_ROOT / "src" / "database.py"
    webui_tree = ast.parse(webui_path.read_text(encoding="utf-8"))
    config_tree = ast.parse(config_path.read_text(encoding="utf-8"))
    database_tree = ast.parse(database_path.read_text(encoding="utf-8"))

    contract = {
        "source_commit": git_output("rev-parse", "HEAD"),
        "source_branch": git_output("branch", "--show-current"),
        "api": collect_api(webui_tree),
        "routes": collect_routes(webui_tree),
        "config_defaults": collect_defaults(config_tree),
        "sqlite_schema": collect_schema(database_tree),
    }
    (OUTPUT_DIR / "python-contract.json").write_text(
        json.dumps(contract, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )

    copied = []
    for path in sorted((PROJECT_ROOT / "resources").rglob("*")):
        if path.is_file():
            copied.append(
                {
                    "path": path.relative_to(PROJECT_ROOT).as_posix(),
                    "size": path.stat().st_size,
                    "sha256": sha256(path),
                }
            )
    for path in sorted((PROJECT_ROOT / "contracts" / "python-reference").glob("*")):
        if path.is_file():
            copied.append(
                {
                    "path": path.relative_to(PROJECT_ROOT).as_posix(),
                    "size": path.stat().st_size,
                    "sha256": sha256(path),
                }
            )
    (OUTPUT_DIR / "copied-files.json").write_text(
        json.dumps(copied, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )


if __name__ == "__main__":
    main()
