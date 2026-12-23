"""Per-game setup beyond the loader: Mirror's Edge's effects opt-ins and private glass package (scripts/ME_EnableEnhanced.ps1 and
tools/me_glass_asset.ps1), and removing the old BL2 mod-SDK add-on (scripts/BL2_EnableEnhanced.ps1 -Remove).  Same files, same manifest, same
hashes and the same refusals as the scripts, so an installation made by either panel can be removed by the other."""
import hashlib
import json
import os
import re
import shutil
import struct
import tempfile

from . import steam
from .paths import ci_join

EXE_SHA256 = "A0F653B63B299D5D3899B8B4FA6E4D47EEB390BF26B1F020710482EABFE297F0"
EMPTY_SHA256 = "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855"


def file_hash(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest().upper()


def _same(a, b):
    return (a or "").upper() == (b or "").upper() and a is not None and b is not None


class _Entry:
    def __init__(self, path, backup, existed, hash_, installed_hash=None):
        self.path, self.backup, self.existed, self.hash, self.installed_hash = path, backup, existed, hash_, installed_hash


class MirrorsEdge:
    @staticmethod
    def _package(d):
        return ci_join(d, "../TdGame/CookedPC/Effects/PXPar_ImpactEffects.upk")

    @staticmethod
    def _original(d):
        return ci_join(d, "../TdGame/CookedPC/Effects/PX_ImpactEffects.upk")

    @staticmethod
    def _manifest_path(d):
        return os.path.join(d, "par_me_install.json")

    @staticmethod
    def _backup_root(d):
        return os.path.join(d, "unhobblex_me_backup")

    @classmethod
    def _targets(cls, d):
        return [os.path.join(d, "par_allow280.txt"), os.path.join(d, "par_me_effects.txt"), os.path.join(d, "par_me_private_glass.txt"), cls._package(d)]

    @classmethod
    def installed(cls, d):
        return os.path.isfile(cls._manifest_path(d))

    @classmethod
    def setup_complete(cls, d):
        return cls.installed(d) and all(os.path.isfile(t) for t in cls._targets(d))

    @classmethod
    def _read_manifest(cls, d):
        """A manifest written by the Windows panel holds Windows paths: entries are matched to the targets by position and file name."""
        path = cls._manifest_path(d)
        if not os.path.isfile(path):
            return None
        with open(path, encoding="utf-8-sig") as f:
            data = json.load(f)
        files = data.get("files") if isinstance(data, dict) else None
        targets = cls._targets(d)
        if not isinstance(files, list) or len(files) != len(targets):
            raise ValueError("Invalid Mirror's Edge installation manifest.")
        out = []
        for i, (f, target) in enumerate(zip(files, targets)):
            recorded = f.get("path") or ""
            name = recorded[max(recorded.rfind("\\"), recorded.rfind("/")) + 1:]
            if name.lower() != os.path.basename(target).lower() or f.get("backup") != "%d.bin" % i:
                raise ValueError("Unexpected installation restoration target.")
            e = _Entry(target, "%d.bin" % i, bool(f.get("existed")), f.get("hash"), f.get("installedHash"))
            if e.existed and not os.path.isfile(os.path.join(cls._backup_root(d), e.backup)):
                raise ValueError("Original Mode 3 installation backup is missing.")
            out.append(e)
        return out

    @classmethod
    def _write_manifest(cls, d, entries):
        files = [{"path": e.path, "existed": e.existed, "backup": e.backup, "hash": e.hash, "installedHash": e.installed_hash} for e in entries]
        with open(cls._manifest_path(d), "w", encoding="utf-8") as f:
            json.dump({"files": files}, f, indent=2)

    @staticmethod
    def _check_unchanged(manifest):
        for e in manifest:
            if os.path.isfile(e.path) and not _same(file_hash(e.path), e.installed_hash):
                raise RuntimeError("Mode 3 file changed after installation; preserved: " + e.path)

    @classmethod
    def check(cls, d):
        """The game can be set up, and nothing UnhobbleX installed earlier was changed by someone else."""
        if steam.running("MirrorsEdge.exe"):
            raise RuntimeError("Close Mirror's Edge before changing the Mode 3 installation.")
        exe = ci_join(d, "MirrorsEdge.exe")
        if not os.path.isfile(exe) or not _same(file_hash(exe), EXE_SHA256):
            raise RuntimeError("Unsupported Mirror's Edge executable.")
        manifest = cls._read_manifest(d)
        if not os.path.isfile(cls._original(d)):
            raise FileNotFoundError("Mirror's Edge is missing PX_ImpactEffects.upk. Restore the game asset and retry setup.")
        if manifest is not None:
            cls._check_unchanged(manifest)

    @classmethod
    def install(cls, d):
        cls.check(d)
        targets, manifest_path, backup_root = cls._targets(d), cls._manifest_path(d), cls._backup_root(d)
        old_manifest = None
        if os.path.isfile(manifest_path):
            with open(manifest_path, "rb") as f:
                old_manifest = f.read()
        manifest = cls._read_manifest(d)
        work = tempfile.mkdtemp(prefix="UnhobbleX-ME-")
        generated = os.path.join(work, "PXPar_ImpactEffects.upk")
        writing, rollback = False, []
        try:
            try:
                GlassPackage.build(cls._original(d), generated)
            except Exception as ex:
                raise RuntimeError("Could not generate the Mirror's Edge glass package. %s" % ex) from ex
            if manifest is None:
                os.makedirs(backup_root, exist_ok=True)
                manifest = []
                for i, t in enumerate(targets):
                    exists = os.path.isfile(t)
                    manifest.append(_Entry(t, "%d.bin" % i, exists, file_hash(t) if exists else None))
                    if exists:
                        shutil.copyfile(t, os.path.join(backup_root, "%d.bin" % i))
            for i, t in enumerate(targets):
                exists, b = os.path.isfile(t), os.path.join(work, "rollback-%d.bin" % i)
                rollback.append((t, exists, b))
                if exists:
                    shutil.copyfile(t, b)
            for i in range(3):
                manifest[i].installed_hash = EMPTY_SHA256
            manifest[3].installed_hash = file_hash(generated)
            writing = True
            cls._write_manifest(d, manifest)
            shutil.copyfile(generated, targets[3])
            for i in range(3):
                open(targets[i], "wb").close()
            for e in manifest:
                if not _same(file_hash(e.path), e.installed_hash):
                    raise OSError("Mode 3 installation verification failed.")
        except BaseException:
            if writing:
                for path, existed, b in rollback:
                    if existed:
                        shutil.copyfile(b, path)
                    elif os.path.isfile(path):
                        os.remove(path)
                if old_manifest is not None:
                    with open(manifest_path, "wb") as f:
                        f.write(old_manifest)
                elif os.path.isfile(manifest_path):
                    os.remove(manifest_path)
            raise
        finally:
            shutil.rmtree(work, ignore_errors=True)

    @classmethod
    def remove(cls, d):
        """Puts back what setup replaced, only if every installed file is still the one UnhobbleX wrote; the backups stay for recovery."""
        if steam.running("MirrorsEdge.exe"):
            raise RuntimeError("Close Mirror's Edge before changing the Mode 3 installation.")
        manifest = cls._read_manifest(d)
        if manifest is None:
            return
        root = cls._backup_root(d)
        cls._check_unchanged(manifest)
        for e in manifest:
            if e.existed and not _same(file_hash(os.path.join(root, e.backup)), e.hash):
                raise ValueError("Original Mode 3 backup hash mismatch.")
        for e in manifest:
            if e.existed:
                shutil.copyfile(os.path.join(root, e.backup), e.path)
                if not _same(file_hash(e.path), e.hash):
                    raise OSError("Mode 3 restoration verification failed.")
            elif os.path.isfile(e.path):
                os.remove(e.path)
        os.remove(cls._manifest_path(d))


class _Obj:
    def __init__(self, name, outer, size=0, offset=0):
        self.name, self.outer, self.size, self.offset = name, outer, size, offset


class _Package:
    """An uncompressed Mirror's Edge (536/43) UE3 package: names, imports, exports and int properties."""

    def __init__(self, data):
        self.data, self.pos, self.imports, self.exports = data, 0, [], []
        if self.u32() != 0x9E2A83C1 or self.u32() != ((43 << 16) | 536):
            raise ValueError("Unsupported package build")
        self.u32()
        self.string()
        if self.u32() & 0x02000000:
            raise ValueError("Compressed package unsupported")
        nc, no, ec, eo, ic, io = (self.u32() for _ in range(6))
        self.pos = no
        self.names = []
        for _ in range(nc):
            self.names.append(self.string())
            self.pos += 8
        self.pos = io
        for _ in range(ic):
            self.fname(); self.fname()
            outer = self.i32()
            self.imports.append(_Obj(self.fname(), outer))
        self.pos = eo
        for _ in range(ec):
            self.i32(); self.i32()
            outer = self.i32()
            name = self.fname()
            self.i32()
            self.pos += 8
            size, offset = self.i32(), self.i32()
            components = self.u32()
            if components > 10000:
                raise ValueError("Invalid component map")
            self.pos += components * 12 + 4
            generations = self.u32()
            if generations > 100:
                raise ValueError("Invalid generation array")
            self.pos += generations * 4 + 16 + 4
            if size < 0 or offset < 0 or offset + size > len(data):
                raise ValueError("Invalid export payload")
            self.exports.append(_Obj(name, outer, size, offset))

    def u32(self):
        v = struct.unpack_from("<I", self.data, self.pos)[0]
        self.pos += 4
        return v

    def i32(self):
        v = struct.unpack_from("<i", self.data, self.pos)[0]
        self.pos += 4
        return v

    def string(self):
        count = self.i32()
        if abs(count) > 100000:
            raise ValueError("Invalid string")
        size, enc = abs(count), "latin-1"
        if count < 0:
            size, enc = size * 2, "utf-16-le"
        s = bytes(self.data[self.pos:self.pos + size]).decode(enc)
        self.pos += size
        return s.rstrip("\0")

    def fname(self):
        index, number = self.u32(), self.u32()
        if index >= len(self.names):
            raise ValueError("Invalid name index")
        return "%s_%d" % (self.names[index], number - 1) if number else self.names[index]

    def _at(self, index):
        return self.exports[index - 1] if index > 0 else self.imports[-index - 1] if index < 0 else None

    def obj_path(self, index):
        parts = []
        for _ in range(32):
            o = self._at(index)
            if o is None:
                break
            parts.insert(0, o.name)
            index = o.outer
        return ".".join(parts)

    def export(self, path):
        last = path[path.rfind(".") + 1:]
        for i, e in enumerate(self.exports, 1):
            if e.name == last and self.obj_path(i) == path:
                return e
        raise ValueError("No %s export in the package" % path)

    def ints(self, o):
        self.pos, end, result = o.offset + 4, o.offset + o.size, {}
        while self.pos < end:
            label = self.fname()
            if label == "None":
                return result
            kind = self.fname()
            size, index = self.u32(), self.u32()
            if kind == "StructProperty":
                self.fname()
            if kind == "BoolProperty":
                self.u32()
            else:
                if kind == "IntProperty" and size == 4 and index == 0:
                    result[label] = struct.unpack_from("<i", self.data, self.pos)[0]
                self.pos += size
            if self.pos > end:
                raise ValueError("Property outside export")
        raise ValueError("No property terminator")


class GlassPackage:
    """The private Mirror's Edge glass package: in PX_ImpactEffects.upk's weapon_debris system MaxParticles/ParticleReserve 2300/300 become
    3500/450, and the package gets a GUID of its own; nothing else changes (checked byte for byte)."""
    ASSET = "PXPar_ImpactEffects.Effects.PX_Impact_Glass_Heli_01"
    CAPACITY = (("MaxParticles", 3500), ("ParticleReserve", 450))

    @classmethod
    def build(cls, source, output):
        source, output = os.path.abspath(source), os.path.abspath(output)
        if source == output or os.path.splitext(os.path.basename(output))[0] != "PXPar_ImpactEffects":
            raise ValueError("Output must be a separate PXPar_ImpactEffects.upk")
        with open(source, "rb") as f:
            original = f.read()
        p = _Package(original)
        system = p.export("weapon_debris")
        props = p.ints(system)
        if props.get("MaxParticles") != 2300 or props.get("ParticleReserve") != 300:
            raise ValueError("Unsupported authored debris capacity")
        stem = os.path.splitext(os.path.basename(source))[0]
        if any(o.name == stem for o in p.imports):
            raise ValueError("Self-package imports require an explicit remap")

        data = bytearray(original)
        p.pos, changes = system.offset + 4, []
        while True:
            label = p.fname()
            if label == "None":
                break
            kind = p.fname()
            size, index = p.u32(), p.u32()
            if kind == "StructProperty":
                p.fname()
            if kind == "BoolProperty":
                p.u32()
                continue
            for key, value in cls.CAPACITY:
                if label == key:
                    if kind != "IntProperty" or size != 4 or index != 0:
                        raise ValueError("Unsupported capacity property layout")
                    struct.pack_into("<i", data, p.pos, value)
                    changes.append(p.pos)
            p.pos += size
        if len(changes) != 2:
            raise ValueError("Capacity properties were not found exactly once")

        # The package GUID is uuid5(NAMESPACE_URL, source SHA-256 + asset + capacity as JSON), little-endian: the bytes the Windows tools write.
        folder = struct.unpack_from("<i", data, 12)[0]
        guid_pos = 16 + abs(folder) * (2 if folder < 0 else 1) + 4 + 24 + 4
        identity = hashlib.sha256(original).hexdigest() + cls.ASSET + json.dumps(dict(cls.CAPACITY), sort_keys=True)
        ns = bytes([0x6b, 0xa7, 0xb8, 0x11, 0x9d, 0xad, 0x11, 0xd1, 0x80, 0xb4, 0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8])
        u = bytearray(hashlib.sha1(ns + identity.encode("utf-8")).digest()[:16])
        u[6] = (u[6] & 0x0F) | 0x50
        u[8] = (u[8] & 0x3F) | 0x80
        guid = bytes([u[3], u[2], u[1], u[0], u[5], u[4], u[7], u[6]]) + bytes(u[8:])
        data[guid_pos:guid_pos + 16] = guid
        os.makedirs(os.path.dirname(output), exist_ok=True)
        with open(output, "wb") as f:
            f.write(data)

        with open(output, "rb") as f:
            written = f.read()
        check = _Package(written)
        got = check.ints(check.export("weapon_debris"))
        if any(got.get(k) != v for k, v in cls.CAPACITY):
            raise ValueError("Generated package verification failed")
        expected = bytearray(original)
        expected[guid_pos:guid_pos + 16] = data[guid_pos:guid_pos + 16]
        for at in changes:
            expected[at:at + 4] = data[at:at + 4]
        if bytes(expected) != written:
            raise ValueError("Unexpected package modification")


class Bl2Bridge:
    """Earlier versions put BL2's Enhanced effects into the BL2 mod SDK (sdk_mods/unhobblex_effects); they run in the loader now, and an old copy
    would take Mode 3 over.  Remove deletes only the files its marker lists, unmodified, and their compiled copies; the SDK and other mods stay."""

    @staticmethod
    def _mod_dir(d):
        return ci_join(d, "../../sdk_mods/unhobblex_effects")

    @classmethod
    def _marker(cls, d):
        return os.path.join(cls._mod_dir(d), "unhobblex.install.json")

    @classmethod
    def installed(cls, d):
        try:
            return os.path.isfile(cls._marker(d))
        except OSError:
            return False

    @classmethod
    def remove(cls, d):
        game_root, mod_dir, marker = ci_join(d, "../.."), cls._mod_dir(d), cls._marker(d)
        if not os.path.isfile(ci_join(d, "Borderlands2.exe")):
            raise RuntimeError("Choose the BL2 Binaries/Win32 directory.")
        if not os.path.isdir(ci_join(game_root, "WillowGame/CookedPCConsole")):
            raise RuntimeError("The supplied directory is not inside the expected BL2 installation layout.")
        if steam.running("Borderlands2.exe"):
            raise RuntimeError("Close BL2 before changing normal-play SDK support.")
        if not os.path.isfile(marker):
            raise RuntimeError("No UnhobbleX normal-play bridge installation found.")
        with open(marker, encoding="utf-8-sig") as f:
            hashes = (json.load(f) or {}).get("hashes") or {}
        for name in ("__init__.py", "runtime.py"):
            target = os.path.join(mod_dir, name)
            if not os.path.isfile(target) or not _same(file_hash(target), hashes.get(name)):
                raise RuntimeError("Bridge file was modified; preserve it manually before removing: " + target)
        for name in ("__init__.py", "runtime.py", "unhobblex.install.json"):
            os.remove(os.path.join(mod_dir, name))
        cache = os.path.join(mod_dir, "__pycache__")
        if os.path.isdir(cache):
            for f in os.listdir(cache):
                if re.match(r"^(__init__|runtime)\.[^.]+\.pyc$", f):
                    os.remove(os.path.join(cache, f))
        for folder in (cache, mod_dir):
            if os.path.isdir(folder) and not os.listdir(folder):
                os.rmdir(folder)
