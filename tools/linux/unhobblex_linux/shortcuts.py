"""The keyboard shortcuts file: the in-game loader reads its own copy (unhobblex_shortcuts.txt next to it), so setup copies the player's
choice into every game.  The format and defaults are the Windows panel's (tools/UnhobbleX/Shortcuts.cs, loader/par_shortcuts.h); the editor
for them comes in a later phase."""
import os
import uuid

from .paths import data_in

GAME_COPY = "unhobblex_shortcuts.txt"


def file_path():
    return data_in("shortcuts.txt")


def has_custom():
    return os.path.isfile(file_path())


def copy_to(folder):
    """No copy in the game means the default keys."""
    if not folder or not os.path.isdir(folder):
        return
    target = os.path.join(folder, GAME_COPY)
    if not has_custom():
        if os.path.isfile(target):
            os.remove(target)
        return
    with open(file_path(), "rb") as f:
        data = f.read()
    if os.path.isfile(target):
        with open(target, "rb") as f:
            if f.read() == data:
                return
    temp = "%s.%s.tmp" % (target, uuid.uuid4().hex)
    try:
        with open(temp, "wb") as f:
            f.write(data)
        os.replace(temp, target)
    finally:
        if os.path.exists(temp):
            os.remove(temp)


def sync_games(games):
    """Every game with UnhobbleX set up gets the current copy; best effort."""
    from .installer import CURRENT, OUTDATED
    for g in games or []:
        if g.dir and g.state in (CURRENT, OUTDATED):
            try:
                copy_to(g.dir)
            except OSError:
                pass
