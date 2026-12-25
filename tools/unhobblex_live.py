"""Live UnhobbleX settings for Windows and native Linux clients of Wine/Proton."""
import argparse
import contextlib
import ctypes as ct
import json
import mmap
import os
from pathlib import Path
import re
import secrets
import stat
import struct
import time

# loader/par_live.h. All supported hosts are little-endian x86/x64.
WIRE = struct.Struct("<11Ii8I")
MODES = ("off", "exact", "plus", "max")
ERRORS = {1: "invalid or unsupported setting", 2: "benchmark locked", 3: "CPU hook unavailable"}
PREFIX = "UnhobbleX-Live-v1-"
SESSION = re.compile(r"([1-9][0-9]{0,9})-([0-9a-f]{16})")


class LiveError(RuntimeError):
    pass


if os.name == "nt":
    from ctypes import wintypes as wt

    kernel = ct.WinDLL("kernel32", use_last_error=True)

    def bind(name, result, *args):
        fn = getattr(kernel, name)
        fn.restype, fn.argtypes = result, args
        return fn

    open_mapping = bind("OpenFileMappingW", wt.HANDLE, wt.DWORD, wt.BOOL, wt.LPCWSTR)
    map_view = bind("MapViewOfFile", ct.c_void_p, wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, ct.c_size_t)
    unmap = bind("UnmapViewOfFile", wt.BOOL, ct.c_void_p)
    close = bind("CloseHandle", wt.BOOL, wt.HANDLE)
    mutex = bind("CreateMutexW", wt.HANDLE, ct.c_void_p, wt.BOOL, wt.LPCWSTR)
    release = bind("ReleaseMutex", wt.BOOL, wt.HANDLE)
    enum = bind("K32EnumProcesses", wt.BOOL, ct.POINTER(wt.DWORD), wt.DWORD, ct.POINTER(wt.DWORD))

    def candidates():
        capacity = 1024
        used = wt.DWORD()
        while True:
            pids = (wt.DWORD * capacity)()
            if not enum(pids, ct.sizeof(pids), ct.byref(used)):
                raise ct.WinError(ct.get_last_error())
            if used.value < ct.sizeof(pids):
                return [(pid, None) for pid in pids[:used.value // 4] if pid]
            capacity *= 2

    @contextlib.contextmanager
    def mapping(pid, session, write):
        name = f"Local\\UnhobbleX_Live_v1_{pid}"
        access = 6 if write else 4  # FILE_MAP_WRITE | FILE_MAP_READ, or read only
        with contextlib.ExitStack() as stack:
            handle = open_mapping(access, False, name)
            if not handle:
                raise ct.WinError(ct.get_last_error())
            stack.callback(close, handle)
            addr = map_view(handle, access, 0, 0, WIRE.size)
            if not addr:
                raise ct.WinError(ct.get_last_error())
            stack.callback(unmap, addr)
            if write:
                ct.set_last_error(0)
                lock = mutex(None, True, name + "_writer")
                if not lock:
                    raise ct.WinError(ct.get_last_error())
                stack.callback(close, lock)
                if ct.get_last_error() == 183:
                    raise LiveError("another controller is writing")
                stack.callback(release, lock)
            yield (ct.c_ubyte * WIRE.size).from_address(addr)
else:
    import fcntl

    def private(info):
        return stat.S_ISDIR(info.st_mode) and info.st_uid == os.getuid() and not info.st_mode & 0o077

    def runtime_dir():
        directory = Path(os.environ.get("PXPAR_LIVE_DIR") or os.environ.get("XDG_RUNTIME_DIR")
                         or f"/run/user/{os.getuid()}")
        if not directory.is_absolute() or not private(directory.lstat()):
            raise LiveError("runtime directory must be private and owned by the current user")
        return directory

    def runtime_dirs():
        # Steam runs Proton games in its Linux runtime container, which has its
        # own /run/user/<uid>. Without PXPAR_LIVE_DIR, also look in the same
        # directory of this user's containers, through /proc/<pid>/root.
        own = runtime_dir()
        yield own
        if os.environ.get("PXPAR_LIVE_DIR"):
            return
        info = own.stat()
        seen = {(info.st_dev, info.st_ino)}
        relative = own.relative_to("/")
        for proc in Path("/proc").iterdir():
            if not proc.name.isdigit():
                continue
            directory = proc / "root" / relative
            try:
                if proc.stat().st_uid != os.getuid():
                    continue
                info = directory.lstat()
            except OSError:
                continue
            if (info.st_dev, info.st_ino) not in seen and private(info):
                seen.add((info.st_dev, info.st_ino))
                yield directory

    def candidates():
        for directory in runtime_dirs():
            for path in directory.glob(PREFIX + "*.shm"):
                session = path.name[len(PREFIX):-4]
                match = SESSION.fullmatch(session)
                if match:
                    yield int(match[1]), session

    def session_path(session):
        name = PREFIX + session + ".shm"
        for directory in runtime_dirs():
            if os.path.lexists(directory / name):
                return directory / name
        return runtime_dir() / name

    @contextlib.contextmanager
    def mapping(pid, session, write):
        path = session_path(session)
        fd = os.open(path, os.O_NOFOLLOW | os.O_NONBLOCK | (os.O_RDWR if write else os.O_RDONLY))
        try:
            info = os.fstat(fd)
            if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                    or info.st_nlink != 1 or info.st_size != WIRE.size):
                raise LiveError("invalid shared memory file")
            if write:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            with mmap.mmap(fd, WIRE.size, access=mmap.ACCESS_WRITE if write else mmap.ACCESS_READ) as data:
                yield data
        finally:
            os.close(fd)


def _read(data, pid, session, *, after=None, ack=None, timeout=1.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        seq = struct.unpack_from("<I", data)[0]
        if seq and not seq & 1 and seq != after:
            row = WIRE.unpack_from(data)
            if row[0] == seq == struct.unpack_from("<I", data)[0]:
                (_, magic, version, size, owner, hi, lo, game, hook, proc, locked, mode,
                 highest, threads, limit, frames, calls, echoed, result, pending) = row
                identity = f"{owner}-{hi:08x}{lo:08x}"
                if (magic, version, size, owner) != (0x564C5855, 1, WIRE.size, pid):
                    raise LiveError("incompatible live interface")
                if session is not None and identity != session:
                    raise LiveError("game session changed")
                if ack is None or (not pending and echoed == ack):
                    if ack is not None and result:
                        raise LiveError(ERRORS.get(result, "request rejected"))
                    cpu = (proc & 0x103) == 0x100
                    return dict(session=identity, game=game, mode=MODES[mode] if 0 <= mode < 4
                                else "gpu" if mode == 4 else "unavailable",
                                threads=threads, limit=limit, modes=MODES[:highest + 1] if hook and cpu else (),
                                locked=bool(locked), frames=frames, parallel_calls=calls), seq, echoed, pending
        time.sleep(0.01)
    raise LiveError("request timed out and may still apply" if ack else "inactive game session")


def _live(data, pid, session):
    state, seq, _, _ = _read(data, pid, session)
    return _read(data, pid, state["session"], after=seq)


def sessions():
    """Discover responsive sessions without acquiring write access."""
    for pid, session in candidates():
        try:
            with mapping(pid, session, False) as data:
                state = _live(data, pid, session)[0]
        except (OSError, LiveError):
            continue
        yield state


def _pid(session):
    match = SESSION.fullmatch(session)
    if not match:
        raise LiveError("expected a session ID from list")
    return int(match[1])


def status(session):
    pid = _pid(session)
    with mapping(pid, session, False) as data:
        return _live(data, pid, session)[0]


def configure(session, *, mode=None, threads=None):
    """Submit one command and return the loader's acknowledged state."""
    pid = _pid(session)
    if mode is None and threads is None:
        raise LiveError("supply a mode or thread count")
    if mode is not None and mode not in MODES:
        raise LiveError("unknown mode")
    if threads is not None and (type(threads) is not int or not 2 <= threads <= 32):
        raise LiveError("expected 2 to 32 threads")
    with mapping(pid, session, True) as data:
        _, seq, echoed, pending = _live(data, pid, session)
        if pending:
            raise LiveError("another request is pending")
        token = secrets.randbelow(65535) + 1
        if token == echoed >> 16:
            token = token % 65535 + 1
        code = 0 if mode is None else MODES.index(mode) + 1
        word = (token << 16) | (code << 8) | (threads or 0)
        ct.c_uint32.from_buffer(data, WIRE.size - 4).value = word
        return _read(data, pid, session, after=seq, ack=word, timeout=2.0)[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("list")
    commands.add_parser("status").add_argument("session")
    change = commands.add_parser("set")
    change.add_argument("session")
    change.add_argument("--threads", type=int)
    change.add_argument("--mode", choices=MODES)
    args = parser.parse_args()
    try:
        if args.action == "list":
            output = list(sessions())
        elif args.action == "status":
            output = status(args.session)
        else:
            output = configure(args.session, mode=args.mode, threads=args.threads)
        print(json.dumps(output, indent=2))
    except (OSError, LiveError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
