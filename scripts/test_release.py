"""Publication-boundary tests using synthetic source trees; no games or SDK."""
import importlib.util
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zipfile

spec = importlib.util.spec_from_file_location("release_tool", Path(__file__).resolve().parents[1] / "tools/release.py")
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)


class ReleaseContracts(unittest.TestCase):
    def setUp(self):
        parent = Path(__file__).resolve().parent / "results"
        parent.mkdir(exist_ok=True)
        self.tmp = tempfile.TemporaryDirectory(prefix="release-fixture-", dir=parent, ignore_cleanup_errors=True)
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.files = {
            "README.md": b"# UnhobbleX\n[Build](DEVELOPMENT.md#build)\n",
            "DEVELOPMENT.md": b"# Development\n## Build\n",
            "CONTRIBUTING.md": b"# Contributing\n[Build](DEVELOPMENT.md#build)\n",
            "LICENSE": b"Synthetic license fixture",
            "loader/build.bat": b"",
            "loader/par_overlay_font.LICENSE.txt": b"Synthetic font notice",
            "tools/UnhobbleX/build.bat": b"",
            "tools/audit_public_release.py": b"def use_local(path):\n    pass\n",
            "tools/release.py": b"",
            "release/verify_resources.ps1": b"",
            "release/run_checks.ps1": b"",
        }
        self.files[release.MANIFEST] = ("\n".join(sorted([*self.files, release.MANIFEST])) + "\n").encode()
        for name, data in self.files.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)

    def test_exactly_three_documents_are_required(self):
        self.assertEqual(set(release.read_manifest(self.files[release.MANIFEST])) & release.PUBLIC_DOCS,
                         release.PUBLIC_DOCS)
        for extra in [b"docs/old.md\n", b"notes.MD\n"]:
            with self.assertRaises(release.ReleaseError):
                release.read_manifest(self.files[release.MANIFEST] + extra)
        for missing in [b"DEVELOPMENT.md\n", b"CONTRIBUTING.md\n"]:
            with self.assertRaises(release.ReleaseError):
                release.read_manifest(self.files[release.MANIFEST].replace(missing, b""))

    def test_rejects_traversal_absolute_and_ambiguous_names(self):
        for name in ["../private.txt", "/private.txt", "a/../b", "a//b", "./b", "a\\b", "C:/file", "x:stream"]:
            with self.subTest(name=name), self.assertRaises(release.ReleaseError):
                release.safe_name(name)

    def test_case_collisions_are_rejected(self):
        with self.assertRaises(release.ReleaseError):
            release.read_manifest(self.files[release.MANIFEST] + b"license\n")

    def test_missing_required_input_is_rejected(self):
        with self.assertRaises(release.ReleaseError):
            release.read_manifest(self.files[release.MANIFEST].replace(b"LICENSE\n", b""))

    def test_export_ignores_research_results_and_git_metadata(self):
        (self.root / "private-notes.md").write_text("not in export")
        hidden = self.root / ".git"
        hidden.mkdir()
        (hidden / "config").write_text("not in export")
        files, origin = release.snapshot(self.root)
        self.assertEqual(set(files), set(self.files))
        self.assertTrue(origin["review_required"])
        self.assertNotIn("private-notes.md", files)

    def test_missing_allowed_file_blocks_export(self):
        (self.root / "LICENSE").unlink()
        with self.assertRaises(release.ReleaseError):
            release.snapshot(self.root)

    def test_frozen_snapshot_does_not_follow_later_edits(self):
        files, _ = release.snapshot(self.root)
        (self.root / "README.md").write_text("changed after snapshot")
        exported = self.root / "export"
        release.write_files(exported, files)
        self.assertEqual((exported / "README.md").read_bytes(), self.files["README.md"])

    def test_links_to_private_docs_and_missing_headings_are_rejected(self):
        for link in [b"[old](docs/INSTALL.md)", b"[old](DEVELOPMENT.md#missing)"]:
            with self.assertRaises(release.ReleaseError):
                release.validate_docs(dict(self.files, **{"README.md": link}))

    def test_local_and_external_links_are_valid(self):
        release.validate_docs(dict(self.files, **{"README.md": b"# Start\n[here](#start) [web](https://example.com)"}))

    def test_download_guide_has_no_source_only_dependencies(self):
        guide = (b'<p align="center"><img src="assets/logo.png"></p>\n\n# UnhobbleX\n'
                 b'[DEVELOPMENT.md](DEVELOPMENT.md) [font](loader/par_overlay_font.LICENSE.txt) [license](LICENSE)')
        packaged = {"README.md": release.download_guide(guide), "LICENSE": b"license",
                    "THIRD_PARTY_NOTICES.txt": b"notice"}
        release.validate_doc_links(packaged, {"README.md"})
        self.assertNotIn(b"<img", packaged["README.md"])

    def test_download_guide_drops_every_centred_image(self):
        guide = (b'<p align="center"><img src="assets/logo.png"></p>\r\n\r\n# UnhobbleX\r\n\r\nIntro.\r\n\r\n'
                 b'<p align="center"><img src="assets/readme/shot.jpg" alt="x"><br><sub>Caption.</sub></p>\r\n\r\n'
                 b'## Next\r\n')
        packaged = release.download_guide(guide)
        self.assertNotIn(b"<img", packaged)
        self.assertNotIn(b"Caption.", packaged)
        self.assertEqual(packaged, b"# UnhobbleX\r\n\r\nIntro.\r\n\r\n## Next\r\n")
        release.validate_doc_links({"README.md": packaged}, {"README.md"})

    def test_download_guide_gets_a_title_when_the_readme_opens_with_a_banner(self):
        guide = (b'<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="assets/readme/banner-dark.webp">'
                 b'<img src="assets/readme/banner-light.webp" alt="x"></picture></p>\r\n\r\n'
                 b'<p align="center"><img src="a.webp" width="49%"> <img src="b.webp" width="49%"><br><sub>Both.</sub></p>\r\n\r\n'
                 b'Intro.\r\n\r\n## Next\r\n')
        packaged = release.download_guide(guide)
        self.assertEqual(packaged, b"# UnhobbleX\r\n\r\nIntro.\r\n\r\n## Next\r\n")

    def test_download_guide_drops_a_linked_picture(self):
        guide = (b'Intro.\r\n\r\n<p align="center"><a href="https://www.youtube.com/watch?v=x"><img src="assets/readme/video.webp" '
                 b'width="100%" alt="Watch"></a></p>\r\n\r\n## Next\r\n')
        self.assertEqual(release.download_guide(guide), b"# UnhobbleX\r\n\r\nIntro.\r\n\r\n## Next\r\n")

    def test_missing_html_image_is_rejected(self):
        with self.assertRaises(release.ReleaseError):
            release.validate_docs(dict(self.files, **{"README.md": b'<img src="private/screenshot.png">'}))

    def test_fingerprint_is_order_independent_and_content_sensitive(self):
        first = release.fingerprint(self.files)[0]
        self.assertEqual(first, release.fingerprint(dict(reversed(list(self.files.items()))))[0])
        self.assertNotEqual(first, release.fingerprint(dict(self.files, LICENSE=b"changed"))[0])

    def test_existing_export_is_never_reused(self):
        folder = self.root / "export"
        folder.mkdir()
        sentinel = folder / "keep.txt"
        sentinel.write_text("existing file")
        with self.assertRaises(FileExistsError):
            release.write_files(folder, self.files)
        self.assertEqual(sentinel.read_text(), "existing file")

    def test_archives_contain_only_explicit_bytes(self):
        archive = self.root / "source.zip"
        release.archive(archive, self.files, "candidate")
        with zipfile.ZipFile(archive) as z:
            self.assertEqual(set(z.namelist()), {"candidate/" + n for n in self.files})
            self.assertEqual(z.read("candidate/README.md"), self.files["README.md"])
        with self.assertRaises(FileExistsError):
            release.archive(archive, self.files, "candidate")

    def test_checksums_have_unix_line_ends(self):
        folder = self.root / "upload"
        folder.mkdir()
        (folder / "b.zip").write_bytes(b"two")
        (folder / "a.zip").write_bytes(b"one")
        release.write_checksums(folder)
        self.assertEqual((folder / "SHA256SUMS.txt").read_bytes(),
                         (release.digest(b"one") + "  a.zip\n" + release.digest(b"two") + "  b.zip\n").encode())

    def test_version_is_safe_and_records_source_identity(self):
        self.assertEqual(release.versions("0.1.0-preview.1", "a" * 64),
                         ("0.1.0.0", "0.1.0-preview.1+source." + "a" * 12))
        for value in ["../other", "1.2", "01.2.3", "1.2.3 & run", "65535.0.0"]:
            with self.assertRaises(release.ReleaseError):
                release.versions(value, "a" * 64)

    def test_failed_step_stops_the_pipeline(self):
        with patch.object(release.subprocess, "run", return_value=subprocess.CompletedProcess([], 7)):
            with self.assertRaises(release.ReleaseError):
                release.run(["synthetic"], self.root, self.root / "failed.log")

    @unittest.skipUnless(release.os.name == "nt", "Windows release pipeline")
    def test_failed_build_creates_no_upload_directory_or_archives(self):
        with patch.object(release, "load_guard"), patch.object(release, "scan"), \
                patch.object(release, "run", side_effect=release.ReleaseError("synthetic build failure")):
            output = self.root / "candidate"
            with self.assertRaises(release.ReleaseError):
                release.prepare(self.root, output, "0.1.0-preview")
        self.assertFalse((output / "artifacts").exists())
        self.assertEqual(list(output.rglob("*.zip")), [])

    def test_resource_manifest_is_derived_from_the_build_command(self):
        (self.root / "assets/branding").mkdir(parents=True)
        (self.root / "assets/branding/unhobblex.ico").write_bytes(b"synthetic icon")
        script = self.root / "tools/UnhobbleX/build.bat"
        script.write_text('"%CSC%" /resource:"../../assets/branding/unhobblex.ico",UnhobbleX.Icon')
        self.assertEqual(release.resource_inputs(self.root), {"UnhobbleX.Icon": "assets/branding/unhobblex.ico"})
        script.write_text(script.read_text() + ' /resource:"../../missing.wav",missing.wav')
        with self.assertRaises(release.ReleaseError):
            release.resource_inputs(self.root)

    def test_the_panel_embeds_no_programs_or_scripts(self):
        (self.root / "assets/branding").mkdir(parents=True)
        (self.root / "assets/branding/unhobblex.ico").write_bytes(b"synthetic icon")
        (self.root / "loader/PhysXLoader.dll").write_bytes(b"synthetic loader")
        (self.root / "scripts").mkdir()
        (self.root / "scripts/scene.ps1").write_text("synthetic script")
        script = self.root / "tools/UnhobbleX/build.bat"
        icon = '/resource:"../../assets/branding/unhobblex.ico",UnhobbleX.Icon '
        for payload in ['/resource:"../../loader/PhysXLoader.dll",PhysXLoader.dll',
                        '/resource:"../../scripts/scene.ps1",scene.ps1',
                        '/resource:"../../loader/PhysXLoader.dll",Loader.Data']:
            with self.subTest(payload=payload), self.assertRaises(release.ReleaseError):
                script.write_text(icon + payload)
                release.resource_inputs(self.root)

    def _scene_tree(self):
        names = ["SceneCatalog.json", "loader/PhysXLoader.dll", "scripts/FixPhysx_SceneLauncher.ps1", "tools/SceneDisplay.ps1"]
        (self.root / "tools/UnhobbleX/Scenes.cs").write_text(
            "static readonly string[] SceneFiles = { " + ", ".join(('"' if "/" not in n else '@"') + n.replace("/", "\\") + '"' for n in names) + " };")
        for name in names + ["scripts/takes/b.json", "scripts/takes/a.json"]:
            (self.root / name).parent.mkdir(parents=True, exist_ok=True)
            (self.root / name).write_bytes(name.encode())
        return names

    def test_shipped_files_follow_the_panel_scene_list_and_takes(self):
        names = self._scene_tree()
        shipped = release.app_files(self.root, with_game=False)
        expected = [release.APP_FOLDER + "/" + n for n in names + ["scripts/takes/a.json", "scripts/takes/b.json"]]
        self.assertEqual(list(shipped), expected)
        self.assertEqual(shipped[release.APP_FOLDER + "/loader/PhysXLoader.dll"], b"loader/PhysXLoader.dll")
        (self.root / "tools/SceneDisplay.ps1").unlink()
        with self.assertRaises(release.ReleaseError):
            release.app_files(self.root, with_game=False)

    def test_the_mini_game_ships_in_its_run_layout_only_when_supplied(self):
        self._scene_tree()
        for source in set(release.MINIGAME_FILES.values()):
            (self.root / source).parent.mkdir(parents=True, exist_ok=True)
            (self.root / source).write_bytes(source.encode())
        without = release.app_files(self.root, with_game=False)
        self.assertFalse(any("playground/" in name for name in without))
        shipped = release.app_files(self.root, with_game=True)
        folder = release.APP_FOLDER + "/"
        self.assertEqual(shipped[folder + release.STANDALONE_PATH], release.STANDALONE_PATH.encode())
        self.assertEqual(shipped[folder + "playground/build/rabbit.ply"], b"assets/3d/rabbit.ply")
        self.assertIn(folder + release.JOLT_LICENSE, shipped)

    def test_notices_add_the_jolt_licence_only_when_the_source_carries_it(self):
        base = {"loader/par_overlay_font.LICENSE.txt": b"font notice"}
        self.assertEqual(release.notices(base), b"font notice")
        both = release.notices({**base, release.JOLT_LICENSE: b"jolt licence text"})
        self.assertTrue(both.startswith(b"font notice"))
        self.assertIn(b"Jolt Physics", both)
        self.assertIn(b"jolt licence text", both)

    def test_private_development_files_cannot_be_exported(self):
        for name in sorted(release.PRIVATE_ONLY):
            for listed in (name, name.upper()):
                with self.assertRaisesRegex(release.ReleaseError, "private development files"):
                    release.read_manifest(self.files[release.MANIFEST] + (listed + "\n").encode())

    def test_private_development_files_are_not_published_or_required(self):
        root = Path(__file__).resolve().parents[1]
        listed = set(release.read_manifest((root / release.MANIFEST).read_bytes()))
        self.assertFalse(release.PRIVATE_ONLY & listed)
        self.assertFalse(release.PRIVATE_ONLY & set(release.scene_files(root)), "The panel's required scene files include a private file.")

    def test_privacy_failure_stops_without_printing_the_match(self):
        module = release.load_guard(Path(__file__).resolve().parents[1])
        token = ("ghp_" + "A" * 36).encode()
        report = self.root / "privacy.json"
        with self.assertRaises(release.ReleaseError) as error:
            release.scan(module, {"source.txt": token}, report)
        self.assertNotIn(token.decode(), str(error.exception))
        self.assertNotIn(token.decode(), report.read_text())
        self.assertEqual(json.loads(report.read_text())["findings"][0]["kind"], "github-token")

    def test_privacy_inspection_does_not_add_unlisted_files(self):
        release.load_guard(self.root)
        self.assertEqual(list(self.root.rglob("*.pyc")), [])

    @unittest.skipUnless(release.os.name == "nt", "Windows batch build gates")
    def test_build_all_does_not_copy_stale_panel_after_a_failure(self):
        (self.root / "BuildAll.bat").write_bytes((release.ROOT / "BuildAll.bat").read_bytes())
        panel = self.root / "tools/UnhobbleX/UnhobbleX.exe"
        panel.write_bytes(b"synthetic previous panel")
        for loader_code, panel_code in [(7, 0), (0, 9), (0, 0)]:
            with self.subTest(loader=loader_code, panel=panel_code):
                (self.root / "loader/build.bat").write_text("@echo off\nexit /b " + str(loader_code) + "\n")
                (self.root / "tools/UnhobbleX/build.bat").write_text("@echo off\nexit /b " + str(panel_code) + "\n")
                result = subprocess.run([release.os.environ.get("COMSPEC", "cmd.exe"), "/d", "/c", r".\BuildAll.bat", "--no-pause"],
                                        cwd=self.root, capture_output=True, timeout=10)
                target = self.root / "dist/UnhobbleX.exe"
                if loader_code or panel_code:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertFalse(target.exists())
                else:
                    self.assertEqual(result.returncode, 0)
                    self.assertEqual(target.read_bytes(), panel.read_bytes())

    def test_commit_export_uses_committed_manifest_and_bytes(self):
        def git(*args):
            return subprocess.check_output(["git", "-C", str(self.root), *args], stderr=subprocess.STDOUT)
        git("init", "-q")
        git("config", "user.name", "Release Fixture")
        git("config", "user.email", "fixture" + "@" + "users.noreply.github.com")
        git("add", ".")
        git("commit", "-qm", "synthetic source")
        (self.root / release.MANIFEST).write_text("an-invalid-working-manifest")
        (self.root / "README.md").write_text("an-uncommitted-edit")
        files, origin = release.snapshot(self.root, "HEAD")
        self.assertEqual(files, self.files)
        self.assertEqual(origin["kind"], "commit")

    def test_test_gate_runs_on_the_candidate_binaries(self):
        (self.root / "tools/test_gate.py").write_text("synthetic gate")
        build, private = self.root / "private/build", self.root / "private"
        panel = build / "tools/UnhobbleX/UnhobbleX.exe"
        with patch.object(release, "run") as run:
            self.assertEqual(release.test_gate(self.root, build, panel, private, {}), "passed")
        command, cwd = run.call_args.args[0], run.call_args.args[1]
        self.assertEqual(command[2], str(self.root / "tools/test_gate.py"))
        for flag, value in [("--source", build), ("--loader", build / "loader/PhysXLoader.dll"), ("--panel", panel), ("--out", private / "test-gate")]:
            self.assertEqual(command[command.index(flag) + 1], str(value))
        self.assertEqual(cwd, self.root)

    def test_a_failed_test_gate_stops_the_release(self):
        (self.root / "tools/test_gate.py").write_text("synthetic gate")
        with patch.object(release, "run", side_effect=release.ReleaseError("Step failed: test-gate")):
            with self.assertRaises(release.ReleaseError):
                release.test_gate(self.root, self.root / "build", self.root / "panel.exe", self.root, {})

    def test_test_gate_is_skipped_only_when_absent_or_turned_off(self):
        with patch.object(release, "run") as run:
            self.assertEqual(release.test_gate(self.root, self.root, self.root / "panel.exe", self.root, {}), "not in this source tree")
            (self.root / "tools/test_gate.py").write_text("synthetic gate")
            self.assertEqual(release.test_gate(self.root, self.root, self.root / "panel.exe", self.root, {}, enabled=False), "skipped (--no-test-gate)")
        run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
