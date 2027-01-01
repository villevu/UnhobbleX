"""Fail-closed privacy/release checks. Findings never print matching secret values.

Examples:
  python tools/audit_public_release.py --index
  python tools/audit_public_release.py --tree HEAD --history
  python tools/audit_public_release.py --artifact dist/UnhobbleX.exe
This is a guard, not proof that arbitrary private data or visible image text is absent.
"""
import argparse
import atexit
import gzip
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
import zipfile

ROOT=Path(__file__).resolve().parents[1]
LIMIT=64*1024*1024
RULES={
    'private-key':rb'-----BEGIN (?:RSA |EC |OPENSSH |DSA )?PRIVATE KEY-----',
    'github-token':rb'(?<![A-Za-z0-9])(?:gh[pousr]_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{30,})',
    'aws-access-key':rb'(?<![A-Z0-9])(?:AKIA|ASIA)[A-Z0-9]{16}(?![A-Z0-9])',
    'google-api-key':rb'AIza[A-Za-z0-9_-]{35}',
    'slack-token':rb'xox[baprs]-[A-Za-z0-9-]{20,}',
    'credential-assignment':rb'''(?i)(?:api[_-]?key|client[_-]?secret|password|access[_-]?token)\s*[=:]\s*["']([^"'\r\n]{12,})["']''',
    'personal-user-path':rb'(?i)[A-Z]:[\\/]+Users[\\/]+(?!Public[\\/]|Default[\\/]|USER[\\/]|USERNAME[\\/]|<)',
    'steam-account-id':rb'(?<![0-9])7656119[0-9]{10}(?![0-9])',
    'private-repository-url':rb'''(?i)(?:https?|ssh)://[^\s'"<>]+/[^\s'"<>]*private[^\s'"<>]*''',
}
EMAIL=re.compile(rb'[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}')
PRIVATE_ROOTS={'sdk284','.git','.aws','.codex','.agents'}
PRIVATE_FILES={'credentials','id_rsa','id_ed25519','folders.txt','userdata','loginusers.vdf'}
LOCAL_RULES={};LOCAL_ROOTS=set()
def use_local(path):
    """Your own private patterns, kept outside the published tree (default .audit-local-patterns, or UNHOBBLEX_AUDIT_PATTERNS).
    One entry per line: `re:<regex>` for file content, `dir:<name>` for a private folder name. A bad line fails the scan."""
    LOCAL_RULES.clear();LOCAL_ROOTS.clear()
    try:lines=Path(path).read_text(encoding='utf-8').splitlines()
    except OSError:return
    for number,line in enumerate(lines,1):
        line=line.strip()
        if not line or line.startswith('#'):continue
        kind,_,value=line.partition(':')
        if kind=='re' and value:LOCAL_RULES['local-pattern-%d'%number]=re.compile(value.encode())
        elif kind=='dir' and value:LOCAL_ROOTS.add(value)
        else:raise ValueError('Bad private pattern on line %d of %s'%(number,path))
use_local(os.environ.get('UNHOBBLEX_AUDIT_PATTERNS') or ROOT/'.audit-local-patterns')
def git(*args,input=None):
    return subprocess.check_output(['git',*args],cwd=ROOT,input=input)

def path_rule(name,artifact=False):
    p=PurePosixPath(name.replace('\\','/'))
    if p.is_absolute() or '..' in p.parts:return 'unsafe-archive-path'
    if any(part in {'.git','.aws','.codex','.agents'} for part in p.parts):return 'private-metadata'
    if any(part in PRIVATE_ROOTS or part in LOCAL_ROOTS for part in p.parts):return 'private-research-or-vendor-tree'
    if any(a in {'minisim','scripts'} and b in {'runs','results','analysis_deps'} for a,b in zip(p.parts,p.parts[1:])):return 'private-test-output'
    if 'window-backups' in p.parts:return 'personal-backup'
    if p.name in PRIVATE_FILES or (p.name.startswith('.env') and p.name!='.env.example'):return 'credential-or-local-config-file'
    if p.suffix.lower() in {'.pdb','.sav','.pem','.pfx','.p12','.key','.log','.dmp'}:return 'private-or-debug-artifact'
    if re.match(r'(?i)(?:PhysX(?:Core|Cooking|Device)|APEX|(?:physx)?cudart).*\.dll$',p.name):return 'original-engine-binary'
    if not artifact and p.suffix.lower() in {'.exe','.dll','.lib','.obj','.zip','.7z','.gz'}:return 'binary-or-archive-in-source'
    return None

class Audit:
    def __init__(self):self.findings=[];self.scanned=0;self.seen=set();self.reader=None
    def read_object(self,oid):
        if self.reader is None:
            self.reader=subprocess.Popen(['git','cat-file','--batch'],cwd=ROOT,stdin=subprocess.PIPE,stdout=subprocess.PIPE)
            atexit.register(self.close)
        self.reader.stdin.write(oid.encode()+b'\n');self.reader.stdin.flush()
        header=self.reader.stdout.readline().decode().strip().split()
        if len(header)!=3:raise RuntimeError('Cannot read Git object '+oid)
        _,kind,size=header;data=self.reader.stdout.read(int(size));self.reader.stdout.read(1)
        if len(data)!=int(size):raise RuntimeError('Truncated Git object '+oid)
        return kind,data
    def close(self):
        if self.reader is not None:
            self.reader.stdin.close();self.reader.stdout.close();self.reader.wait();self.reader=None
    def add(self,kind,path,**extra):
        finding=dict(kind=kind,path=path,**extra)
        if finding not in self.findings:self.findings.append(finding)
    def content(self,path,data,depth=0):
        if len(data)>LIMIT:self.add('scan-size-limit',path);return
        self.scanned+=1
        # Archive members are decompressed and scanned below. The same patterns "found" in raw deflate bytes are chance, and likelier the larger the archive.
        container=data.startswith((b'PK\x03\x04',b'\x1f\x8b'))
        for encoding,body in ([] if container else [('bytes',data),('utf16le',data[::2] if data.count(b'\0')>32 else b''),('utf16be',data[1::2] if data.count(b'\0')>32 else b'')]):
            if not body:continue
            for kind,pattern in [*RULES.items(),*LOCAL_RULES.items()]:
                hits=list(re.finditer(pattern,body))
                if hits:self.add(kind,path,encoding=encoding,count=len(hits),line=body.count(b'\n',0,hits[0].start())+1)
        # Taking every other byte can turn machine code into an email address.
        # Decode complete code units, including short strings and odd offsets.
        if not container:
            for encoding,offset in [('bytes',0),('utf-16le',0),('utf-16be',0),('utf-16le',1),('utf-16be',1)]:
                if encoding!='bytes' and (b'@\0' if encoding=='utf-16le' else b'\0@') not in data:continue
                body=data if encoding=='bytes' else data[offset:].decode(encoding,'replace').encode('ascii','replace')
                emails=[m for m in EMAIL.finditer(body) if not m[0].lower().endswith(b'@users.noreply.github.com')]
                if emails:self.add('email-review',path,encoding=encoding,count=len(emails),line=body.count(b'\n',0,emails[0].start())+1)
        if depth>=3:
            if data.startswith((b'PK\x03\x04',b'\x1f\x8b')):self.add('archive-depth-limit',path)
            return
        if data.startswith(b'\x1f\x8b'):
            try:
                with gzip.GzipFile(fileobj=io.BytesIO(data)) as stream:body=stream.read(LIMIT+1)
                self.content(path+'!gzip',body,depth+1)
            except (OSError,EOFError):self.add('invalid-gzip',path)
        if data.startswith(b'PK\x03\x04'):
            try:
                with zipfile.ZipFile(io.BytesIO(data)) as archive:
                    # Entry names and the archive comment are plain text in the headers.
                    self.content(path+'!headers','\n'.join(i.filename for i in archive.infolist()).encode('utf-8','replace')+b'\n'+archive.comment,depth+1)
                    total=0
                    for info in archive.infolist():
                        if info.is_dir():continue
                        child=path+'!'+info.filename
                        rule=path_rule(info.filename,artifact=True)
                        if rule:self.add(rule,child)
                        total+=info.file_size
                        if total>LIMIT or info.file_size>LIMIT:self.add('archive-size-limit',path);break
                        if info.flag_bits&1:self.add('encrypted-archive',child);continue
                        with archive.open(info) as stream:body=stream.read(LIMIT+1)
                        self.content(child,body,depth+1)
            except (OSError,RuntimeError,zipfile.BadZipFile):self.add('invalid-zip',path)
    def blob(self,path,oid,mode='100644'):
        if mode in {'120000','160000'}:self.add('symlink-or-submodule-review',path)
        if mode=='160000':return
        rule=path_rule(path)
        if rule:self.add(rule,path)
        if oid not in self.seen:
            self.seen.add(oid);kind,data=self.read_object(oid)
            if kind!='blob':self.add('non-blob-object',path)
            else:self.content(path,data)
    def tree(self,ref,index=False):
        if index:
            entries=git('ls-files','--stage','-z').split(b'\0')
            for entry in entries:
                if not entry:continue
                meta,path=entry.split(b'\t',1);mode,oid,stage=meta.decode().split()
                if stage!='0':self.add('unmerged-index',path.decode());continue
                self.blob(path.decode(),oid,mode)
        else:
            for entry in git('ls-tree','-rz',ref).split(b'\0'):
                if not entry:continue
                meta,path=entry.split(b'\t',1);mode,kind,oid=meta.decode().split()
                if kind=='blob':self.blob(path.decode(),oid,mode)
                else:self.add('non-blob-tree-entry',path.decode())
    def history(self):
        for line in git('rev-list','--objects','--all').decode().splitlines():
            oid,_,path=line.partition(' ')
            if not path or oid in self.seen:continue
            kind,data=self.read_object(oid)
            if kind=='blob':
                rule=path_rule(path)
                if rule:self.add(rule,path)
                self.seen.add(oid);self.content(path,data)
        for line in git('log','--all','--format=%H%x00%aE%x00%cE').decode().splitlines():
            commit,author,committer=line.split('\0')
            if any(not e.lower().endswith('@users.noreply.github.com') for e in [author,committer]):
                self.add('non-private-commit-email','commit:'+commit[:12])
        # Commit messages, annotated tags and branch names can contain private data.
        self.content('git-commit-messages',git('log','--all','--format=%B'))
        self.content('git-ref-names',git('for-each-ref','--format=%(refname)'))
        for oid in git('for-each-ref','--format=%(objectname)','refs/tags').decode().splitlines():
            if git('cat-file','-t',oid).strip()==b'tag':self.content('tag:'+oid[:12],git('cat-file','tag',oid))

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    choice=parser.add_mutually_exclusive_group()
    choice.add_argument('--tree',metavar='REF')
    choice.add_argument('--index',action='store_true')
    choice.add_argument('--artifact',type=Path)
    parser.add_argument('--history',action='store_true',help='Scan all locally referenced history, including commit emails')
    parser.add_argument('--report',type=Path,help='Write findings without matched values; keep raw audit reports private')
    args=parser.parse_args();audit=Audit()
    if args.artifact:
        rule=path_rule(args.artifact.name,artifact=True)
        if rule:audit.add(rule,args.artifact.name)
        audit.content(args.artifact.name,args.artifact.read_bytes())
    else:audit.tree(args.tree or 'HEAD',args.index)
    if args.history:audit.history()
    audit.close()
    out=dict(passed=not audit.findings,scanned_contents=audit.scanned,findings=audit.findings,
        limitations=['Pattern scanning is not a guarantee against unknown secrets or arbitrary personal data.',
                     'Review images/video visually; binary embedded resources need extraction and separate inspection.',
                     'History means locally referenced commits and tags; remote-only/deleted/host-cached copies are not covered.'])
    if args.report:args.report.parent.mkdir(parents=True,exist_ok=True);args.report.write_text(json.dumps(out,indent=2),encoding='utf-8')
    print(('PASS' if out['passed'] else 'BLOCKED')+f': {audit.scanned} contents scanned; {len(audit.findings)} findings')
    for finding in audit.findings[:60]:print(f"  {finding['kind']}: {finding['path']}"+(f":{finding['line']}" if 'line' in finding else ''))
    return 0 if out['passed'] else 1
if __name__=='__main__':sys.exit(main())
