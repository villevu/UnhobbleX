"""Prepare a small, reviewed source export and Windows package. Never publishes."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = "release/source-files.txt"
PUBLIC_DOCS = {"README.md", "DEVELOPMENT.md", "CONTRIBUTING.md"}
# The panel embeds no programs or scripts: the loader, the scene scripts and the mini-game ship as plain files in this folder next to
# UnhobbleX.exe, in the source tree's layout (AppFiles in tools/UnhobbleX/DataFolder.cs finds them).
APP_FOLDER = "UnhobbleX-files"
# The mini-game (on the Jolt engine) is exported as source; its prebuilt exe is a binary input: --standalone-exe.
STANDALONE_PATH = "playground/build/StandalonePlayground.exe"
JOLT_LICENSE = "assets/licenses/Jolt.LICENSE.txt"
# The mini-game as shipped: path in APP_FOLDER -> path in the build tree. The game finds its models next to its exe.
MINIGAME_FILES = {
    STANDALONE_PATH: STANDALONE_PATH,
    "playground/build/rabbit.ply": "assets/3d/rabbit.ply",
    "playground/build/watergun_rig.uxw": "assets/3d/watergun_rig.uxw",
    "assets/minigame/arena/arena.uxb": "assets/minigame/arena/arena.uxb",
    "assets/minigame/arena/texture1.png": "assets/minigame/arena/texture1.png",
    "assets/minigame/arena/texture3.jpg": "assets/minigame/arena/texture3.jpg",
    "assets/branding/unhobblex.ico": "assets/branding/unhobblex.ico",
    JOLT_LICENSE: JOLT_LICENSE,
}
# Never published: the Mirror's Edge quick launch edits the game's start-up code in memory, which antivirus heuristics flag in any archive
# that carries it, GitHub's automatic source archives included. It stays a tool of the private development checkout; the scenes start
# through TdEngine.ini. read_manifest refuses it, so neither a release nor tools/sync_public_preview.py can export it.
PRIVATE_ONLY = {"tools/me_quick_launch.ps1"}
# Embedded resources that would make the panel write programs or scripts out of itself.
PAYLOAD_SUFFIXES = (".dll", ".exe", ".ps1", ".psm1", ".cs", ".bat", ".cmd", ".py", ".js", ".vbs")


class ReleaseError(Exception):
    pass


def digest(data):
    return hashlib.sha256(data).hexdigest()


def safe_name(name):
    p = PurePosixPath(name)
    if (not name or "\\" in name or ":" in name or p.is_absolute()
            or any(part in {"", ".", ".."} for part in name.split("/"))):
        raise ReleaseError("Unsafe export path: " + name)
    return name


def read_manifest(data):
    names = [safe_name(line.strip()) for line in data.decode("utf-8-sig").splitlines()
             if line.strip() and not line.lstrip().startswith("#")]
    if not names or len({n.casefold() for n in names}) != len(names):
        raise ReleaseError("The source manifest is empty or contains duplicate paths.")
    private = {n.casefold() for n in PRIVATE_ONLY} & {n.casefold() for n in names}
    if private:
        raise ReleaseError("The source manifest lists private development files: " + ", ".join(sorted(private)))
    docs = {n for n in names if n.lower().endswith(".md")}
    if docs != PUBLIC_DOCS:
        raise ReleaseError("Public documentation must be exactly README.md, DEVELOPMENT.md and CONTRIBUTING.md.")
    required = {MANIFEST, "LICENSE", "loader/build.bat", "tools/UnhobbleX/build.bat",
                "tools/audit_public_release.py", "tools/release.py",
                "loader/par_overlay_font.LICENSE.txt", "release/run_checks.ps1",
                "release/verify_resources.ps1"}
    if not required.issubset(names):
        raise ReleaseError("Missing required source inputs: " + ", ".join(sorted(required - set(names))))
    return names


def snapshot(root, ref=None):
    """Freeze bytes once, so later edits cannot change what is built or archived."""
    if ref:
        try:
            commit = subprocess.check_output(
                ["git", "rev-parse", "--verify", "--end-of-options", ref + "^{commit}"],
                cwd=root, stderr=subprocess.PIPE).decode().strip()
        except subprocess.CalledProcessError as error:
            raise ReleaseError("Cannot resolve the selected commit.") from error

        def read(name):
            try:
                entry = subprocess.check_output(
                    ["git", "ls-tree", "-z", commit, "--", name], cwd=root)
                if not entry.startswith((b"100644 blob ", b"100755 blob ")):
                    raise ReleaseError("Missing or non-regular committed input: " + name)
                return subprocess.check_output(["git", "show", commit + ":" + name],
                                               cwd=root, stderr=subprocess.PIPE)
            except subprocess.CalledProcessError as error:
                raise ReleaseError("Cannot read committed input: " + name) from error

        origin = {"kind": "commit", "commit": commit}
    else:
        def read(name):
            path = root / safe_name(name)
            if not path.resolve().is_relative_to(root.resolve()) or path.is_symlink() or not path.is_file():
                raise ReleaseError("Missing or redirected working input: " + name)
            return path.read_bytes()

        origin = {"kind": "working-tree", "review_required": True}
    names = read_manifest(read(MANIFEST))
    files = {name: read(name) for name in names}
    validate_docs(files)
    return files, origin


def anchors(text):
    counts, found = {}, set()
    for title in re.findall(r"^#{1,6}\s+(.+?)\s*#*\s*$", text, re.M):
        slug = re.sub(r"[^\w -]", "", title.lower()).replace(" ", "-")
        index = counts.get(slug, 0)
        counts[slug] = index + 1
        found.add(slug + ("-" + str(index) if index else ""))
    return found


def validate_docs(files):
    validate_doc_links(files, PUBLIC_DOCS)


def validate_doc_links(files, documents):
    for name in documents:
        text = files[name].decode("utf-8-sig")
        targets = re.findall(r"!?\[[^\]]*\]\(([^\s)]+)\)", text)
        targets += re.findall(r'<(?:img|a|source)\b[^>]*(?:src|href|srcset)="([^"]+)"', text)
        for target in targets:
            if target.startswith(("https://", "http://", "mailto:")):
                continue
            path, _, fragment = target.partition("#")
            destination = safe_name(path) if path else name
            if destination not in files:
                raise ReleaseError(name + " links to an excluded file: " + destination)
            if fragment and destination in PUBLIC_DOCS:
                if fragment not in anchors(files[destination].decode("utf-8-sig")):
                    raise ReleaseError(name + " has a broken heading link: " + target)


def download_guide(data):
    """Same canonical guide; adapt source-only links for the small Windows ZIP."""
    text = data.decode("utf-8-sig")
    # Centred image paragraphs (the logo, screenshots and their captions, and the video's picture, which is a link) are
    # one line each, the banner a <picture> with a light and a dark version; the ZIP has no images.
    text = re.sub(r'^<p align="center">(?:<a [^>\n]*>)?(?:<picture>(?:<source [^>\n]*>)*)?<img [^\n]+</p>[ \t]*(?:\r?\n)*', "",
                  text, flags=re.M)
    if not text.startswith("#"):
        # The README opens with its banner image instead of a title; the ZIP's copy gets the name as its title.
        newline = "\r\n" if "\r\n" in text else "\n"
        text = "# UnhobbleX" + newline * 2 + text
    text = text.replace("[DEVELOPMENT.md](DEVELOPMENT.md)", "`DEVELOPMENT.md` in the source package")
    text = text.replace("(loader/par_overlay_font.LICENSE.txt)", "(THIRD_PARTY_NOTICES.txt)")
    return text.encode("utf-8")


def fingerprint(files):
    inventory = {name: digest(data) for name, data in sorted(files.items())}
    return digest(json.dumps(inventory, sort_keys=True).encode()), inventory


def write_files(folder, files):
    folder.mkdir(parents=True, exist_ok=False)
    for name, data in files.items():
        target = folder / safe_name(name)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)


def run(command, cwd, log, env=None):
    print("Checking " + log.stem + "...", flush=True)
    with log.open("w", encoding="utf-8") as output:
        result = subprocess.run(command, cwd=cwd, env=env, stdout=output,
                                stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise ReleaseError("Step failed: " + log.stem + ". See " + str(log))


def load_guard(source):
    spec = importlib.util.spec_from_file_location("release_privacy_guard", source / "tools/audit_public_release.py")
    module = importlib.util.module_from_spec(spec)
    # Inspection must not add bytecode (with local build paths) to the export.
    previous = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = previous
    # The export carries no private patterns of its own; apply this working repository's.
    module.use_local(Path(os.environ.get("UNHOBBLEX_AUDIT_PATTERNS") or ROOT / ".audit-local-patterns"))
    return module


def scan(guard, files, report, artifact=False):
    audit = guard.Audit()
    for name, data in files.items():
        rule = guard.path_rule(name, artifact=artifact)
        if rule:
            audit.add(rule, name)
        audit.content(name, data)
    report.write_text(json.dumps({"scanned": audit.scanned, "findings": audit.findings}, indent=2))
    if audit.findings:
        raise ReleaseError("Privacy scan requires review; matching values are withheld. See " + str(report))


def resource_inputs(build):
    text = (build / "tools/UnhobbleX/build.bat").read_text(encoding="utf-8-sig")
    resources = {}
    for path, name in re.findall(r'/resource:"([^"%]+)",([\w.]+)', text):
        resolved = (build / "tools/UnhobbleX" / path.replace("\\", "/")).resolve()
        if name.lower().endswith(PAYLOAD_SUFFIXES) or path.lower().endswith(PAYLOAD_SUFFIXES):
            raise ReleaseError("The panel must not embed programs or scripts: " + name)
        if not resolved.is_relative_to(build.resolve()) or not resolved.is_file():
            raise ReleaseError("Missing or redirected resource: " + name)
        if name in resources:
            raise ReleaseError("Duplicate resource: " + name)
        resources[name] = resolved.relative_to(build.resolve()).as_posix()
    if "UnhobbleX.Icon" not in resources:
        raise ReleaseError("Required panel resources are missing from the build command.")
    return resources


def scene_files(build):
    """What the panel runs scenes and game setup from (SceneFiles in Scenes.cs), plus the recorded takes."""
    text = (build / "tools/UnhobbleX/Scenes.cs").read_text(encoding="utf-8-sig")
    found = re.search(r"static readonly string\[\] SceneFiles = \{(.*?)\};", text, re.S)
    if not found:
        raise ReleaseError("Scenes.cs no longer lists the scene files.")
    names = [name.replace("\\", "/") for name in re.findall(r'@?"([^"]+)"', found.group(1))]
    if "loader/PhysXLoader.dll" not in names or "scripts/FixPhysx_SceneLauncher.ps1" not in names:
        raise ReleaseError("The scene file list lost the loader or the scene launcher.")
    return names + sorted(p.relative_to(build).as_posix() for p in (build / "scripts/takes").glob("*.json"))


def app_files(build, with_game):
    """The files shipped in APP_FOLDER, keyed by their path in the ZIP's top folder."""
    pairs = [(name, name) for name in scene_files(build)] + (list(MINIGAME_FILES.items()) if with_game else [])
    shipped = {}
    for target, source in pairs:
        path = (build / source).resolve()
        if not path.is_relative_to(build.resolve()) or not path.is_file():
            raise ReleaseError("Missing file for " + APP_FOLDER + ": " + source)
        shipped[APP_FOLDER + "/" + safe_name(target)] = path.read_bytes()
    return shipped


def notices(files):
    """The font and bunny notice, plus Jolt's licence (the mini-game links it) when the source carries it."""
    text = files["loader/par_overlay_font.LICENSE.txt"]
    if JOLT_LICENSE in files:
        text = text.rstrip() + b"\r\n\r\n\r\nJolt Physics (mini-game)\r\n===================================\r\n\r\n" \
            b"The mini-game uses Jolt Physics, https://github.com/jrouwe/JoltPhysics, under this licence:\r\n\r\n" \
            + files[JOLT_LICENSE].strip() + b"\r\n"
    return text


def versions(version, source_hash):
    if not re.fullmatch(r"(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?", version):
        raise ReleaseError("Use a version such as 0.1.0-preview.1.")
    numbers = version.split("-", 1)[0].split(".")
    if any(int(n) > 65534 for n in numbers):
        raise ReleaseError("Version components must be at most 65534.")
    return ".".join(numbers + ["0"]), version + "+source." + source_hash[:12]


def archive(path, files, prefix):
    with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_DEFLATED) as output:
        for name, data in sorted(files.items()):
            output.writestr(prefix + "/" + safe_name(name), data)


def write_checksums(folder):
    """SHA256SUMS.txt for the files in folder. Bytes, not text: Windows line ends would make `sha256sum -c` fail on Linux."""
    sums = "".join(digest(p.read_bytes()) + "  " + p.name + "\n" for p in sorted(folder.iterdir()))
    (folder / "SHA256SUMS.txt").write_bytes(sums.encode("ascii"))


def stage_game(guard, build, private, exe, target, flag, label):
    """Copy one prebuilt mini-game exe into the build tree after scanning it; returns its bytes (or None)."""
    if not exe:
        print("No " + flag + ": the panel will report that the " + label + " is not included.", flush=True)
        return None
    path = Path(exe).resolve()
    if not path.is_file():
        raise ReleaseError("The " + label + " executable does not exist.")
    data = path.read_bytes()
    scan(guard, {path.name: data}, private / (Path(target).stem.lower() + "-privacy.json"), artifact=True)
    (build / target).parent.mkdir(parents=True, exist_ok=True)
    (build / target).write_bytes(data)
    return data


def test_gate(root, build, panel, private, env, enabled=True):
    """The development checkout's offline test gate (tools/test_gate.py, not part of the public source) on this candidate's own
    sources, loader and panel. A failure stops the release like any other check."""
    if not enabled:
        return "skipped (--no-test-gate)"
    gate = root / "tools/test_gate.py"
    if not gate.is_file():
        return "not in this source tree"
    run([sys.executable, "-B", str(gate), "--source", str(build), "--loader", str(build / "loader/PhysXLoader.dll"),
         "--panel", str(panel), "--out", str(private / "test-gate")], root, private / "test-gate.log", env)
    return "passed"


def prepare(root, output, version, ref=None, standalone_exe=None, run_test_gate=True):
    files, origin = snapshot(root, ref)
    source_hash, inventory = fingerprint(files)
    numeric, informational = versions(version, source_hash)
    if os.name != "nt":
        raise ReleaseError("Packaging builds the Windows binaries and requires Windows.")
    # Never reuse existing staging, source, binary or archive outputs.
    output.mkdir(parents=True, exist_ok=False)
    private = output / "private"
    private.mkdir()
    source = output / "source"
    build = private / "build"
    write_files(source, files)
    write_files(build, files)
    (private / "source-inputs.json").write_text(json.dumps(inventory, indent=2))
    guard = load_guard(source)
    scan(guard, files, private / "source-privacy.json")
    standalone = stage_game(guard, build, private, standalone_exe, STANDALONE_PATH, "--standalone-exe", "mini-game")
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    temp = private / "temp"
    temp.mkdir()
    env.update(TEMP=str(temp), TMP=str(temp))
    # A caller's 64-bit compiler prompt must not bypass vcvars32 in vsenv.bat.
    env.pop("VSCMD_VER", None)
    info = private / "ReleaseInfo.cs"
    attributes = {"AssemblyTitle": "UnhobbleX", "AssemblyProduct": "UnhobbleX",
                  "AssemblyCopyright": "Copyright (c) 2026 UnhobbleX authors",
                  "AssemblyVersion": numeric, "AssemblyFileVersion": numeric,
                  "AssemblyInformationalVersion": informational}
    info.write_text("using System.Reflection;\n" + "\n".join(
        "[assembly: " + key + "(" + json.dumps(value) + ")]" for key, value in attributes.items()))
    env["UNHOBBLEX_RELEASE_INFO"] = str(info)
    cmd = os.environ.get("COMSPEC", "cmd.exe")
    ps = "powershell.exe"
    # ".\" because NoDefaultCurrentDirectoryInExePath stops cmd finding a bare build.bat in the working directory.
    # The loader's version resource carries the release version (loader/par_sound.rc).
    (build / "loader/par_release_version.h").write_text(
        "#define UX_VERSION " + numeric.replace(".", ",") + "\n#define UX_VERSION_TEXT " + json.dumps(version) + "\n")
    run([cmd, "/d", "/c", r".\build.bat"], build / "loader", private / "loader-build.log", env)
    if not (build / "loader/PhysXLoader.dll").is_file():
        raise ReleaseError("The loader build did not produce its DLL.")
    run([cmd, "/d", "/c", r".\build.bat", "UnhobbleX.exe"], build / "tools/UnhobbleX",
        private / "panel-build.log", env)
    panel = build / "tools/UnhobbleX/UnhobbleX.exe"
    if not panel.is_file():
        raise ReleaseError("The panel build did not produce its executable.")
    expected = private / "resource-inputs.json"
    expected.write_text(json.dumps(resource_inputs(build), indent=2))
    resources = private / "resources"
    run([ps, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File",
         str(build / "release/verify_resources.ps1"), "-Executable", str(panel),
         "-SourceRoot", str(build), "-Manifest", str(expected), "-Destination", str(resources),
         "-ExpectedVersion", numeric, "-ExpectedInfoVersion", informational,
         "-Loader", str(build / "loader/PhysXLoader.dll"), "-LoaderVersion", version],
        build, private / "resources.log", env)
    scan(guard, {"UnhobbleX.exe": panel.read_bytes(),
                 "PhysXLoader.dll": (build / "loader/PhysXLoader.dll").read_bytes(),
                 **{p.name: p.read_bytes() for p in resources.iterdir()}},
         private / "binary-privacy.json", artifact=True)
    run([sys.executable, "-B", "-m", "unittest", "test_release", "test_release_privacy"],
        build / "scripts", private / "python-checks.log", env)
    run([ps, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File",
         str(build / "release/run_checks.ps1")], build, private / "windows-checks.log", env)
    gate = test_gate(root, build, panel, private, env, run_test_gate)
    shipped = app_files(build, standalone is not None)
    metadata = {"version": version, "file_version": numeric, "source_sha256": source_hash,
                "source": origin, "public_documents": sorted(PUBLIC_DOCS),
                "source_file_count": len(files),
                "executable_sha256": digest(panel.read_bytes()),
                "embedded_resource_count": len(resource_inputs(build)),
                "app_file_count": len(shipped),
                "standalone_exe_sha256": digest(standalone) if standalone else None,
                "checks": "passed; clean-machine and real-game validation remain manual",
                "test_gate": gate}
    binary = {"UnhobbleX.exe": panel.read_bytes(), "README.md": download_guide(files["README.md"]),
              "LICENSE": files["LICENSE"],
              "THIRD_PARTY_NOTICES.txt": notices(files),
              "release.json": (json.dumps(metadata, indent=2) + "\n").encode(), **shipped}
    validate_doc_links(binary, {"README.md"})
    binary["SHA256SUMS.txt"] = "".join(digest(data) + "  " + name + "\n"
                                       for name, data in sorted(binary.items())).encode()
    scan(guard, binary, private / "package-privacy.json", artifact=True)
    # Publish the local upload directory only after every check succeeds.
    pending = output / "artifacts.pending"
    pending.mkdir()
    archive(pending / ("UnhobbleX-" + version + "-source.zip"), files, "UnhobbleX-" + version + "-source")
    archive(pending / ("UnhobbleX-" + version + "-windows.zip"), binary, "UnhobbleX-" + version)
    scan(guard, {p.name: p.read_bytes() for p in pending.iterdir()}, private / "archive-privacy.json", artifact=True)
    write_checksums(pending)
    pending.rename(output / "artifacts")
    print("Prepared " + str(len(files)) + " source files with exactly three public docs.")
    print("New repository files: " + str(source))
    print("Manual upload files: " + str(output / "artifacts"))
    print("Local logs/builds only: " + str(private))
    print("Test gate: " + gate)
    print("Nothing was published. Review the candidate and complete game/setup validation before release.")
    return metadata


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True)
    origin = parser.add_mutually_exclusive_group(required=True)
    origin.add_argument("--ref", help="Reviewed commit or tag; its own manifest and files are used")
    origin.add_argument("--working-tree", action="store_true", help="Explicitly include uncommitted allowed files for local review")
    parser.add_argument("--output", type=Path, help="New output directory; existing directories are never reused")
    parser.add_argument("--no-test-gate", action="store_true", help="Skip the development checkout's offline test gate (recorded in release.json)")
    parser.add_argument("--standalone-exe", type=Path, help="Prebuilt StandalonePlayground.exe (the Jolt mini-game) to ship in UnhobbleX-files for the Mini-game tab; it is scanned and its hash recorded")
    args = parser.parse_args()
    try:
        versions(args.version, "0" * 64)
        output = (args.output or ROOT / "dist/releases" / args.version).resolve()
        if ROOT.resolve().is_relative_to(output):
            raise ReleaseError("The output cannot contain the project directory.")
        prepare(ROOT, output, args.version, args.ref, args.standalone_exe, not args.no_test_gate)
    except (ReleaseError, OSError, subprocess.CalledProcessError) as error:
        print("BLOCKED: " + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
