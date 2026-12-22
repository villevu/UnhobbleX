"""The window (GTK 4 + libadwaita): one card per supported game that was found, with its state and what can be done to it, and the games
not found below.  Changes run one at a time on a worker thread, after the player has seen and confirmed what will change."""
import os
import shutil
import subprocess
import threading

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gio, GLib, Gtk  # noqa: E402

from . import installer as ins  # noqa: E402
from . import shortcuts, steam  # noqa: E402
from .paths import APP_FILES, data_root  # noqa: E402

APP_ID = "io.github.villevu.UnhobbleX"
CSS = b"""
.pill { border-radius: 999px; padding: 2px 10px; font-weight: 600; font-size: smaller; color: white; }
.pill.good { background: #2e7d32; } .pill.warn { background: #b26a00; } .pill.bad { background: #c62828; }
.pill.info { background: #1565c0; } .pill.quiet { background: alpha(currentColor, 0.45); }
.gamecard { padding: 14px 18px; }
button.toggle.mode-0:checked { background: #c8463c; color: white; } button.toggle.mode-1:checked { background: #2ea05a; color: white; }
button.toggle.mode-2:checked { background: #7a54be; color: white; } button.toggle.mode-3:checked { background: #d66e1e; color: white; }
button.toggle.mode-4:checked { background: #568c14; color: white; }
"""


def _background(work, done):
    """work() on a worker thread, then done(result, error) on the UI thread."""
    def run():
        try:
            r, e = work(), None
        except Exception as ex:      # noqa: BLE001 - every failure is shown to the player
            r, e = None, ex
        GLib.idle_add(lambda: (done(r, e), False)[1])
    threading.Thread(target=run, daemon=True).start()


def _label(text, *classes, wrap=True, selectable=False):
    lb = Gtk.Label(label=text, xalign=0, wrap=wrap, selectable=selectable)
    lb.set_wrap_mode(2)              # Pango.WrapMode.WORD_CHAR
    for c in classes:
        if c:
            lb.add_css_class(c)
    return lb


def _open(path):
    try:
        subprocess.Popen(["xdg-open", path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    except OSError:
        pass


class GameCard(Gtk.Box):
    def __init__(self, win, g):
        super().__init__(orientation=Gtk.Orientation.VERTICAL, spacing=6)
        self.add_css_class("card")
        self.add_css_class("gamecard")
        self.win, self.game, self.actions = win, g, []
        self.message = _label("", wrap=True)
        self.message.set_visible(False)
        self.save_timer = 0
        self.show_game(g)

    # ------------------------------------------------------------ helpers
    def set_message(self, text, kind=None):
        for c in ("success", "warning", "error", "accent"):
            self.message.remove_css_class(c)
        if kind:
            self.message.add_css_class(kind)
        self.message.set_label(text or "")
        self.message.set_visible(bool(text))

    def set_enabled(self, on):
        for w, closed_only in self.actions:
            w.set_sensitive(on and not (closed_only and self.game.running))

    def _action(self, widget, closed_only=True):
        self.actions.append((widget, closed_only))
        return widget

    def _button(self, text, handler, style=None, tip=None, closed_only=True):
        b = Gtk.Button(label=text)
        if style:
            b.add_css_class(style)
        if tip:
            b.set_tooltip_text(tip)
        b.connect("clicked", lambda *_: handler())
        return self._action(b, closed_only)

    # ------------------------------------------------------------ the card
    def show_game(self, g):
        self.game, self.actions = g, []
        child = self.get_first_child()
        while child:
            nxt = child.get_next_sibling()
            self.remove(child)
            child = nxt
        d = g.d

        if g.running:
            pill, kind = "Running", "info"
        elif g.state == ins.ORIGINAL:
            pill, kind = ("Not set up", "quiet") if g.core_ok else ("Not supported", "warn")
        elif g.state == ins.OUTDATED:
            pill, kind = ("Setup incomplete" if g.setup_incomplete else "Update available"), "warn"
        elif not g.core_ok:
            pill, kind = "No speed-up", "warn"
        elif g.working:
            pill, kind = "Working", "good"
        else:
            pill, kind = "Ready to play", "good"
        top = Gtk.Box(spacing=12)
        name = _label(ins.title(g), "title-3", wrap=True)
        name.set_hexpand(True)
        top.append(name)
        badge = Gtk.Label(label=pill, valign=Gtk.Align.CENTER)
        badge.add_css_class("pill")
        badge.add_css_class(kind)
        top.append(badge)
        self.append(top)

        where = _label("%s · %s" % (g.store or "Installed by another launcher", g.dir), "dim-label", "caption", selectable=True)
        self.append(where)
        self.append(_label("Wine prefix: " + g.prefix.root if g.prefix else
                           "No Proton prefix yet: start the game once from Steam." if g.steam else
                           "Wine prefix unknown: its settings can't be read here.", "dim-label", "caption", selectable=True))

        effects_word = d.effects_partial if g.partial and d.effects_partial else d.effects
        self.append(_label(("Speeds up %s. " % effects_word if g.core_ok else "") + g.core_text, None if g.core_ok else "warning"))

        fx = Gtk.Box(spacing=10)
        kind = None
        if g.effects == 1:
            text = "PhysX effects are on in the game."
        elif g.effects == 0:
            text, kind = "PhysX effects are off in the game, so there is nothing to speed up.", "warning"
        elif not ins.reads_effects(d):
            text = "Switch PhysX effects on in the game" + (": " + d.hint if d.hint else ".")
        else:
            text = "PhysX effects: not checked yet. Start the game once so it writes its settings, close it, then Rescan."
        fl = _label(text, kind)
        fl.set_valign(Gtk.Align.CENTER)
        if d.hint:
            fl.set_tooltip_text(d.hint)
        fx.append(fl)
        if g.effects == 0:
            fx.append(self._button("Turn effects on", lambda: self.win.turn_on_effects(self),
                                   tip="Changes the game's settings file in its prefix; a copy of the old one is kept. The game must be closed."))
        self.append(fx)

        if g.state != ins.ORIGINAL:
            if g.working:
                self.append(_label("Parallel physics confirmed (%s)." % g.working, "success", "caption"))
            elif g.last_run_no_work:
                self.append(_label("The last run didn't use parallel physics: check that PhysX effects are on, and play a scene that uses them.",
                                   "warning", "caption"))

            row = Gtk.Box(spacing=12, margin_top=4)
            self.start_on = Gtk.Switch(active=g.start_enabled, valign=Gtk.Align.CENTER)
            self.start_on.set_tooltip_text("What the game starts with. While playing, F5/F6 switch between Original PhysX, UnhobbleX, "
                                           "UnhobbleX+ and (where available) UnhobbleX Max.")
            self.start_text = _label("", wrap=False)
            self.threads = Gtk.SpinButton.new_with_range(2, steam.thread_limit(), 1)
            self.threads.set_value(min(g.start_threads, steam.thread_limit()))
            self.threads.set_valign(Gtk.Align.CENTER)
            self.threads.set_tooltip_text("Physics threads. The default is recommended; too many can starve the game itself.")
            self.threads_text = _label("threads  (%d logical processors)" % steam.logical_processors(), "dim-label", wrap=False)
            self._update_start_widgets()
            self.start_on.connect("notify::active", lambda *_: self._start_changed())
            self.threads.connect("value-changed", lambda *_: self._start_changed())
            row.append(self.start_on)
            row.append(self.start_text)
            row.append(self.threads)
            row.append(self.threads_text)
            self._action(self.start_on, False)
            self._action(self.threads, False)
            self.append(row)

        buttons = Gtk.FlowBox(selection_mode=Gtk.SelectionMode.NONE, column_spacing=8, row_spacing=6, margin_top=6, homogeneous=False)
        buttons.set_max_children_per_line(8)

        def add(w):
            buttons.append(w)
            w.get_parent().set_focusable(False)

        if ins.our_loader() is not None:
            verb = "Set up" if g.state == ins.ORIGINAL else "Update" if g.state == ins.OUTDATED else "Reinstall"
            add(self._button(verb, lambda: self.win.install(self), None if g.state == ins.CURRENT else "suggested-action"))
        if g.state != ins.ORIGINAL:
            add(self._button("Remove UnhobbleX", lambda: self.win.remove(self)))
        if g.steam and d.app_id:
            add(self._button("Play", lambda: self.win.play(self)))
        add(self._button("Open folder", lambda: _open(g.dir), closed_only=False))
        log = os.path.join(g.dir, "physx_loader.log")
        if os.path.isfile(log):
            add(self._button("Loader log", lambda: _open(log), closed_only=False,
                             tip="physx_loader.log from the last start: what the loader recognised and how much ran in parallel."))
        self.append(buttons)
        if g.running:
            self.append(_label("The game is running. Close it to change its files; the start settings apply the next time it starts.",
                               "accent", "caption"))
        self.append(self.message)
        self.set_enabled(not self.win.busy)

    def _update_start_widgets(self):
        on = self.start_on.get_active()
        self.start_text.set_label("Starts with UnhobbleX on," if on else "Starts on the original PhysX")
        self.threads.set_visible(on)
        self.threads_text.set_visible(on)

    def _start_changed(self):
        self._update_start_widgets()
        if self.save_timer:
            GLib.source_remove(self.save_timer)
        self.save_timer = GLib.timeout_add(400, self._save_startup)

    def _save_startup(self):
        self.save_timer = 0
        try:
            ins.save_startup(self.game, self.start_on.get_active(), int(self.threads.get_value()))
            g = self.game
            self.set_message("Saved: the game starts " + ("with UnhobbleX on, %d threads." % g.start_threads if g.start_enabled
                                                            else "on the original PhysX."), "success")
        except Exception as ex:      # noqa: BLE001
            self.set_message("Not saved: %s" % ex, "error")
        return False


class MainWindow(Adw.ApplicationWindow):
    def __init__(self, app):
        super().__init__(application=app, title="UnhobbleX", default_width=980, default_height=820)
        self.set_size_request(560, 420)
        self.busy = self.scanning = False
        self.cards = []

        header = Adw.HeaderBar()
        self.pages = Adw.ViewStack()
        header.set_title_widget(Adw.ViewSwitcher(stack=self.pages, policy=Adw.ViewSwitcherPolicy.WIDE))
        self.rescan = Gtk.Button(icon_name="view-refresh-symbolic", tooltip_text="Look for the supported games again, and refresh their state.")
        self.rescan.connect("clicked", lambda *_: self.scan())
        self.add_folder = Gtk.Button(icon_name="folder-new-symbolic",
                                     tooltip_text="A game UnhobbleX didn't find (not in a Steam library, Heroic or Lutris): choose its folder.")
        self.add_folder.connect("clicked", lambda *_: self.choose_folder())
        header.pack_start(self.rescan)
        header.pack_start(self.add_folder)
        menu = Gio.Menu()
        menu.append("Remove from all games", "win.remove-all")
        menu.append("Open settings folder", "win.open-settings")
        menu.append("About UnhobbleX", "win.about")
        header.pack_end(Gtk.MenuButton(icon_name="open-menu-symbolic", menu_model=menu, tooltip_text="Menu"))
        self.remove_all_action = Gio.SimpleAction.new("remove-all", None)
        self.remove_all_action.connect("activate", lambda *_: self.remove_all())
        self.add_action(self.remove_all_action)
        for name, fn in (("open-settings", self._open_settings), ("about", self._about)):
            a = Gio.SimpleAction.new(name, None)
            a.connect("activate", lambda *_, f=fn: f())
            self.add_action(a)

        self.banners = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        self.list = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12, margin_top=12, margin_bottom=18, margin_start=12, margin_end=12)
        clamp = Adw.Clamp(maximum_size=920, child=self.list)
        scroller = Gtk.ScrolledWindow(vexpand=True, child=clamp)
        self.status = _label("", "dim-label", "caption")
        self.status.set_margin_start(14)
        self.status.set_margin_end(14)
        self.status.set_margin_top(6)
        self.status.set_margin_bottom(6)

        games = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        games.append(self.banners)
        games.append(scroller)
        self.pages.add_titled_with_icon(games, "games", "Games", "applications-games-symbolic")
        from .monitor import MonitorPage
        self.monitor = MonitorPage(self)
        self.monitor_page = self.pages.add_titled_with_icon(self.monitor, "monitor", "Live monitor", "utilities-system-monitor-symbolic")
        self.pages.connect("notify::visible-child-name", lambda *_: self.monitor_page.set_needs_attention(False)
                           if self.pages.get_visible_child_name() == "monitor" else None)
        body = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        self.pages.set_vexpand(True)
        body.append(self.pages)
        body.append(Gtk.Separator())
        body.append(self.status)
        self.toasts = Adw.ToastOverlay(child=body)
        view = Adw.ToolbarView(content=self.toasts)
        view.add_top_bar(header)
        self.set_content(view)

        GLib.idle_add(lambda: (self.scan(), False)[1])
        GLib.timeout_add_seconds(3, self._check_running)

    def toast(self, text):
        self.toasts.add_toast(Adw.Toast(title=text))

    def monitor_connected(self, name):
        """The live monitor found a running game (name), or lost it (None)."""
        if name:
            if self.pages.get_visible_child_name() != "monitor":
                self.monitor_page.set_needs_attention(True)
                self.toast("Live monitor connected to " + name)
        else:
            self.monitor_page.set_needs_attention(False)

    # ------------------------------------------------------------ finding the games
    def scan(self):
        if self.busy or self.scanning:
            return
        self.scanning = True
        self.rescan.set_sensitive(False)
        self.status.set_label("Looking for games…")

        def work():
            games = ins.find_games()
            shortcuts.sync_games(games)
            return games

        def done(games, err):
            self.scanning = False
            self.rescan.set_sensitive(not self.busy)
            if err:
                self.status.set_label("Looking for games failed: %s" % err)
                return
            self._render(games)
            found = [g for g in games if g.dir]
            set_up = [g for g in found if g.state != ins.ORIGINAL]
            self.status.set_label("No supported game found. Use the folder button to add one installed somewhere else." if not found else
                                  "%d supported game%s found, UnhobbleX set up in %d. Settings: %s"
                                  % (len(found), "" if len(found) == 1 else "s", len(set_up), data_root()))
        _background(work, done)

    def _banner(self, text):
        b = Adw.Banner(title=text, revealed=True)
        b.set_use_markup(False)
        self.banners.append(b)

    def _render(self, games):
        for box in (self.list, self.banners):
            child = box.get_first_child()
            while child:
                nxt = child.get_next_sibling()
                box.remove(child)
                child = nxt
        self.cards = []
        if ins.our_loader() is None:
            self._banner("UnhobbleX's PhysX loader was not found (%s/loader/PhysXLoader.dll next to the program): games can be checked, not set up."
                         % APP_FILES)
        if shutil.which("msiextract") is None and any(g.dir and ins._wants_pin(g) and not ins._pinned_current(g) for g in games):
            self._banner("Setup needs msitools to unpack the PhysX that came with the game. Install it with: sudo apt install msitools")
        for g in games:
            if g.dir:
                card = GameCard(self, g)
                self.cards.append(card)
                self.list.append(card)
        missing = [g for g in games if not g.dir]
        if missing:
            inner = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4, margin_top=6, margin_start=12)
            for g in missing:
                inner.append(_label("• " + g.d.name + ("  (not on Steam: use the folder button to add it)" if not g.d.app_id else ""), "dim-label"))
            inner.append(_label("Installed but not listed? Native Linux versions (Borderlands 2, Metro Redux) have no Windows PhysX to speed up: "
                                "in Steam choose Properties → Compatibility → Proton, let it download, then Rescan.", "dim-label", "caption"))
            exp = Gtk.Expander(label="Not found on this PC (%d)" % len(missing), child=inner, margin_top=6)
            self.list.append(exp)
        self._update_remove_all()

    def _update_remove_all(self):
        self.remove_all_action.set_enabled(not self.busy and any(c.game.state != ins.ORIGINAL for c in self.cards))

    def _check_running(self):
        """A game that starts or stops: its card follows within a few seconds (one pass over /proc for all of them)."""
        if self.busy or self.scanning or not self.cards:
            return True
        cards = list(self.cards)

        def work():
            running = steam.running_programs()
            return [(c, ins.inspect(c.game)) for c in cards if (c.game.d.exe.lower() in running) != c.game.running]

        def done(changed, err):
            for card, g in changed or []:
                if card in self.cards and not self.busy:
                    card.show_game(g)
        _background(work, done)
        return True

    def choose_folder(self):
        if self.busy:
            return
        dialog = Gtk.FileDialog(title="Choose the game's folder")

        def picked(d, result):
            try:
                f = d.select_folder_finish(result)
            except GLib.Error:
                return
            path = f.get_path() if f else None
            if not path:
                self.status.set_label("That folder isn't on this computer's disks.")
                return

            def done(g, err):
                if err or g is None:
                    self.status.set_label("No supported game in %s. Choose the folder that holds the game's .exe, or the one above it." % path)
                    return
                try:
                    ins.remember_folder(path)
                except OSError as ex:
                    self.status.set_label("Found %s, but the folder couldn't be remembered: %s" % (g.d.name, ex))
                self.scan()
            _background(lambda: ins.identify(path), done)
        dialog.select_folder(self, None, picked)

    # ------------------------------------------------------------ changes, one at a time
    def _set_busy(self, on):
        self.busy = on
        self.rescan.set_sensitive(not on)
        self.add_folder.set_sensitive(not on)
        for c in self.cards:
            c.set_enabled(not on)
        self._update_remove_all()

    def change(self, card, working, action, done_text, after=None):
        """action() on a worker thread, then the game's new state and the outcome on its card; after(error) when it has finished."""
        if self.busy:
            return
        self._set_busy(True)
        card.set_message(working, "accent")

        def work():
            err = None
            try:
                action()
            except Exception as ex:      # noqa: BLE001
                err = ex
            return ins.inspect(card.game), err

        def done(result, crash):
            g, err = result if result else (card.game, crash)
            self._set_busy(False)
            card.show_game(g)
            card.set_message(done_text if err is None else str(err), "success" if err is None else "error")
            if after:
                after(err)
        _background(work, done)

    def ask(self, heading, body, items, yes, on_yes, destructive=False):
        dialog = Adw.AlertDialog(heading=heading, body=body)
        if items:
            box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6)
            for i in items:
                box.append(_label("•  " + i))
            dialog.set_extra_child(box)
        dialog.add_response("cancel", "Cancel")
        dialog.add_response("yes", yes)
        dialog.set_response_appearance("yes", Adw.ResponseAppearance.DESTRUCTIVE if destructive else Adw.ResponseAppearance.SUGGESTED)
        dialog.set_default_response("yes")
        dialog.set_close_response("cancel")
        dialog.connect("response", lambda _d, r: on_yes() if r == "yes" else None)
        dialog.present(self)

    def install(self, card):
        g = card.game
        name = ins.title(g)

        def go():
            verb = "Set up" if g.state == ins.ORIGINAL else "Update" if g.state == ins.OUTDATED else "Reinstall"
            effects = g.effects == 0

            def show(plan, err):
                if err:
                    card.set_message(str(err), "error")
                    return
                if effects:
                    plan.append("Turn the game's PhysX effects on (a copy of its settings file is kept as .unhobblex.bak).")
                if not plan:
                    plan = ["Nothing to change: the files are already in place. Reinstall checks them again."]

                def run():
                    ins.install(g)
                    if effects:
                        ins.turn_on_physx_effects(g)
                launch = "Press Play, or start it from Steam as usual." if g.steam else "Start it from its launcher as usual."
                self.ask("%s %s?" % (verb, name), "UnhobbleX will make these changes in\n" + g.dir, plan, verb,
                         lambda: self.change(card, verb + "… Keep the game closed until this finishes.", run,
                                             "Done: %s is set up. %s F5/F6 switch modes in the game, F8 shows the overlay." % (name, launch)))
            _background(lambda: ins.install_plan(g), show)

        if not g.core_ok:
            self.ask("Set up %s?" % name, g.core_text + "\n\nThe game will still run normally with UnhobbleX in place, it just won't be any faster.",
                     None, "Set up anyway", go)
        else:
            go()

    def remove(self, card):
        g = card.game
        name = ins.title(g)

        def verify():
            self.ask("Verify with Steam?", "Let Steam verify %s now, so it puts the game's own PhysXLoader.dll back?" % name, None, "Verify",
                     lambda: steam.verify(g.d.app_id))

        def anyway(err):
            if not isinstance(err, ins.NoBackup):
                return
            self.ask("Remove anyway?", "There is no backup of %s's original PhysXLoader.dll in its folder. UnhobbleX can delete its own loader, "
                     "but the game then has no PhysXLoader.dll until %s." % (name, "Steam verifies its files" if g.steam else "it is reinstalled"),
                     None, "Remove anyway",
                     lambda: self.change(card, "Removing UnhobbleX…", lambda: ins.remove(g, True), name + ": UnhobbleX's loader deleted.",
                                         lambda e: verify() if e is None and g.steam else None), destructive=True)

        self.ask("Remove UnhobbleX?", "Remove UnhobbleX from %s and put the game's original files back?" % name,
                 ["The original PhysXLoader.dll goes back (or UnhobbleX's added one is deleted).",
                  "UnhobbleX's settings, log and unpacked PhysX in the game folder are deleted.",
                  "PhysX effects stay on; the previous settings file is kept as .unhobblex.bak."], "Remove",
                 lambda: self.change(card, "Removing UnhobbleX…", lambda: ins.remove(g),
                                     name + ": UnhobbleX removed, the original files are back.", anyway), destructive=True)

    def turn_on_effects(self, card):
        g = card.game
        self.change(card, "Turning on PhysX effects…", lambda: ins.turn_on_physx_effects(g),
                    ins.title(g) + ": PhysX effects are on (a copy of the old settings file was kept).")

    def remove_all(self):
        if self.busy:
            return
        targets = [c for c in self.cards if c.game.state != ins.ORIGINAL]
        running = [c for c in targets if c.game.running]
        targets = [c for c in targets if not c.game.running]
        lines = [ins.title(c.game) for c in targets]
        if running:
            lines.append("Not %s: running. Close it first." % ", ".join(ins.title(c.game) for c in running))
        if not targets:
            return
        failed = []

        def step(i):
            if i == len(targets):
                self.status.set_label("Not removed: " + "; ".join(failed) if failed else
                                      "UnhobbleX removed from %d game%s." % (len(targets), "" if len(targets) == 1 else "s"))
                return
            c = targets[i]

            def after(err):
                if err:
                    failed.append("%s: %s" % (ins.title(c.game), err))
                step(i + 1)
            self.change(c, "Removing UnhobbleX…", lambda: ins.remove(c.game), ins.title(c.game) + ": removed.", after)
        self.ask("Remove from all games?", "Put the original files back in these games?", lines, "Remove", lambda: step(0), destructive=True)

    def play(self, card):
        try:
            steam.run(card.game.d.app_id)
            self.toasts.add_toast(Adw.Toast(title="Starting %s through Steam…" % ins.title(card.game)))
        except Exception as ex:      # noqa: BLE001
            card.set_message(str(ex), "error")

    def _open_settings(self):
        os.makedirs(data_root(), exist_ok=True)
        _open(data_root())

    def _about(self):
        about = Adw.AboutDialog(application_name="UnhobbleX", application_icon="applications-games-symbolic",
                                developer_name="villevu and contributors", website="https://github.com/villevu/UnhobbleX",
                                comments="Multithreaded CPU PhysX for older PhysX games. This is the native Linux panel; the loader it installs "
                                         "runs inside the game under Proton.")
        about.present(self)


class App(Adw.Application):
    def __init__(self):
        super().__init__(application_id=APP_ID, flags=Gio.ApplicationFlags.DEFAULT_FLAGS)

    def do_startup(self):
        Adw.Application.do_startup(self)
        css = Gtk.CssProvider()
        css.load_from_data(CSS, len(CSS))
        from gi.repository import Gdk
        Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)

    def do_activate(self):
        win = self.get_active_window() or MainWindow(self)
        win.present()


def run(args):
    return App().run([__file__] + list(args))
