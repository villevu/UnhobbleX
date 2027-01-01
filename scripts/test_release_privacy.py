"""Synthetic secret fixtures; never requires real credentials or game files."""
import gzip
import importlib.util
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

spec=importlib.util.spec_from_file_location('audit',Path(__file__).resolve().parents[1]/'tools/audit_public_release.py')
audit=importlib.util.module_from_spec(spec);spec.loader.exec_module(audit)

class PrivacyContracts(unittest.TestCase):
    def scan(self,data):
        result=audit.Audit();result.content('fixture',data);return result.findings
    def test_secret_redaction(self):
        token=('ghp_'+'A'*36).encode();findings=self.scan(token)
        self.assertTrue(any(f['kind']=='github-token' for f in findings))
        self.assertNotIn(token.decode(),str(findings))
    def test_utf16_paths(self):
        path='C:'+chr(92)+'Users'+chr(92)+'Example'+chr(92)+'Desktop'+chr(92)+'file.txt'
        for encoding in ['utf-8','utf-16le','utf-16be']:
            self.assertTrue(any(f['kind']=='personal-user-path' for f in self.scan(path.encode(encoding))))
    def test_email_review(self):
        self.assertFalse(self.scan(('developer'+'@'+'users.noreply.github.com').encode()))
        self.assertTrue(any(f['kind']=='email-review' for f in self.scan(('developer'+'@'+'example.invalid').encode())))
    def test_binary_email_requires_real_code_units(self):
        address='dev'+'@'+'example.invalid'
        for encoding in ('utf-16le','utf-16be'):
            for prefix in (b'',b'\xff'):
                self.assertTrue(any(f['kind']=='email-review' for f in self.scan(prefix+address.encode(encoding))))
        fake=address.encode('utf-16le').replace(b'\0',b'\x91')
        self.assertFalse(self.scan(bytes(64)+fake))
    def test_private_key(self):
        data=('-----BEGIN '+'OPENSSH PRIVATE KEY-----').encode()
        self.assertTrue(any(f['kind']=='private-key' for f in self.scan(data)))
    def test_compressed_content(self):
        secret=('ghp_'+'B'*36).encode()
        self.assertTrue(any(f['kind']=='github-token' for f in self.scan(gzip.compress(secret))))
        out=io.BytesIO()
        with zipfile.ZipFile(out,'w') as archive:archive.writestr('source.txt',secret)
        self.assertTrue(any(f['kind']=='github-token' for f in self.scan(out.getvalue())))
    def test_deflated_members_and_entry_names_are_scanned(self):
        secret=('ghp_'+'D'*36).encode()
        out=io.BytesIO()
        with zipfile.ZipFile(out,'w',zipfile.ZIP_DEFLATED) as archive:
            archive.writestr('source.txt',secret)
            archive.writestr('contact-developer'+'@'+'example.invalid',b'x')
        kinds={f['kind'] for f in self.scan(out.getvalue())}
        self.assertIn('github-token',kinds)
        self.assertIn('email-review',kinds)
    def test_archive_metadata(self):
        out=io.BytesIO()
        with zipfile.ZipFile(out,'w') as archive:archive.writestr('.git/config','fixture')
        self.assertTrue(any(f['kind']=='private-metadata' for f in self.scan(out.getvalue())))
    def test_forbidden_artifacts(self):
        for name in ['minisim/results/run/save.bin','scripts/results/run/save.bin','sdk284/bin/tool.exe','.env','tools/window-backups/save.bin','debug.pdb']:
            self.assertIsNotNone(audit.path_rule(name),name)
        for name in ['loader/par.c','docs/README.md','.env.example']:
            self.assertIsNone(audit.path_rule(name),name)
        self.assertIsNotNone(audit.path_rule('release.exe'))
        self.assertIsNone(audit.path_rule('release.exe',artifact=True))
    def test_local_patterns(self):
        parent=Path(__file__).resolve().parent/'results'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='privacy-fixture-',dir=parent,ignore_cleanup_errors=True) as temp:
            good=Path(temp)/'good.txt';bad=Path(temp)/'bad.txt'
            good.write_text('# synthetic\nre:ExamplePrivateMarker\\d+\ndir:example-private-dir\n',encoding='utf-8')
            bad.write_text('whatever:value\n',encoding='utf-8')
            try:
                self.assertFalse(self.scan(b'ExamplePrivateMarker42'))
                self.assertIsNone(audit.path_rule('example-private-dir/notes.txt'))
                audit.use_local(good)
                self.assertTrue(any(f['kind'].startswith('local-pattern') for f in self.scan(b'ExamplePrivateMarker42')))
                self.assertIsNotNone(audit.path_rule('example-private-dir/notes.txt'))
                with self.assertRaises(ValueError):audit.use_local(bad)
                audit.use_local(Path(temp)/'missing.txt')
                self.assertFalse(self.scan(b'ExamplePrivateMarker42'))
            finally:audit.use_local(Path(temp)/'missing.txt')
    def test_history_remains_after_tree_cleanup(self):
        original=audit.ROOT
        parent=Path(__file__).resolve().parent/'results'
        parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='privacy-fixture-',dir=parent,ignore_cleanup_errors=True) as temp:
            root=Path(temp).resolve()
            assert root.is_relative_to(parent.resolve())
            def git(*args):return subprocess.check_output(['git','-C',str(root),*args],stderr=subprocess.STDOUT)
            git('init','-q');git('config','user.name','Privacy Fixture');git('config','user.email','fixture'+'@'+'users.noreply.github.com')
            (root/'source.txt').write_text('ghp_'+'C'*36);git('add','source.txt');git('commit','-qm','fixture')
            (root/'source.txt').write_text('clean source');git('add','source.txt');git('commit','-qm','cleanup')
            audit.ROOT=root
            try:
                tree=audit.Audit();tree.tree('HEAD');tree.close();self.assertFalse(tree.findings)
                history=audit.Audit();history.history();history.close()
                self.assertTrue(any(f['kind']=='github-token' for f in history.findings))
            finally:audit.ROOT=original

if __name__=='__main__':unittest.main()
