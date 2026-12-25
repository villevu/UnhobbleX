"""The live monitor page: connects to the game that is running with UnhobbleX through the loader's live interface (livemon.py), shows its frame
rate, parallel physics calls and the CPU load, and changes its mode and thread count while it runs."""
import math

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, GLib, Gtk  # noqa: E402

from . import installer as ins  # noqa: E402
from . import livemon as lm  # noqa: E402

MODE_RGB = {lm.OFF: (0.78, 0.27, 0.24), lm.EXACT: (0.18, 0.63, 0.35), lm.ENHANCED: (0.48, 0.33, 0.75), lm.PROMAX: (0.84, 0.43, 0.12),
            lm.GPU: (0.34, 0.55, 0.08)}
WINDOWS = [("10 s", 10), ("30 s", 30), ("1 min", 60), ("5 min", 300)]


def _label(text="", *classes, xalign=0.0, wrap=True):
    lb = Gtk.Label(label=text, xalign=xalign, wrap=wrap)
    for c in classes:
        lb.add_css_class(c)
    return lb


def _nice(v):
    """A round axis maximum at or above v."""
    if v <= 0:
        return 1.0
    e = 10 ** math.floor(math.log10(v))
    for m in (1, 2, 2.5, 5, 10):
        if v <= m * e:
            return m * e
    return 10 * e


class Chart(Gtk.DrawingArea):
    def __init__(self, height, painter):
        super().__init__(content_height=height, hexpand=True)
        self.painter = painter
        self.set_draw_func(self._draw)

    def _draw(self, area, cr, w, h):
        fg = self.get_color()
        cr.set_source_rgba(fg.red, fg.green, fg.blue, 0.05)
        cr.rectangle(0, 0, w, h)
        cr.fill()
        self.painter(cr, w, h, fg)


def _axis(cr, w, h, fg, top, unit, left=34, lines=4):
    cr.set_font_size(10)
    for k in range(lines + 1):
        y = 6 + (h - 18) * k / lines
        cr.set_source_rgba(fg.red, fg.green, fg.blue, 0.12)
        cr.move_to(left, y)
        cr.line_to(w - 4, y)
        cr.set_line_width(1)
        cr.stroke()
        cr.set_source_rgba(fg.red, fg.green, fg.blue, 0.55)
        v = top * (lines - k) / lines
        cr.move_to(2, y + 4)
        cr.show_text(("%g" % round(v, 2)) + (unit if k == 0 else ""))


def _series(samples, k, since):
    """[(t, per second, mode)] between consecutive samples newer than since."""
    out = []
    for a, b in zip(samples, samples[1:]):
        if b[0] < since:
            continue
        dt = b[0] - a[0]
        if dt > 0 and b[k] >= a[k]:
            out.append((b[0], (b[k] - a[k]) / dt, b[3]))
    return out


class MonitorPage(Gtk.Box):
    def __init__(self, win):
        super().__init__(orientation=Gtk.Orientation.VERTICAL)
        self.win = win
        self.state, self.view, self.game_info, self.session = None, None, None, None
        self.samples = []
        self.cpu, self.cpu_now = lm.CpuLoad(), None
        self.updating = False
        self.mode_sig = None
        self.thread_timer = 0
        self.ticks = 0
        self.link = lm.Link()

        self.stack = Gtk.Stack(vexpand=True)
        waiting = Adw.StatusPage(icon_name="applications-games-symbolic", title="Waiting for a game",
                                 description="Start a game that has UnhobbleX set up: the monitor connects by itself.\n"
                                             "Games set up before this version need Update on the Games page once.")
        self.stack.add_named(waiting, "waiting")

        live = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=14, margin_top=14, margin_bottom=18, margin_start=14, margin_end=14)
        titles = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2, hexpand=True)
        self.title = _label("", "title-2")
        self.subtitle = _label("", "dim-label")
        titles.append(self.title)
        titles.append(self.subtitle)
        live.append(titles)

        # mode
        self.mode_box = Gtk.Box(spacing=0, homogeneous=True)
        self.mode_box.add_css_class("linked")
        self.mode_note = _label("", "dim-label")
        live.append(self.mode_box)
        live.append(self.mode_note)

        # threads
        tbox = Gtk.Box(spacing=8)
        tbox.append(_label("Threads", wrap=False))
        self.threads = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 2, 32, 1)
        self.threads.set_hexpand(True)
        self.threads.set_draw_value(False)
        self.threads.set_tooltip_text("CPU threads used for physics, including the calling thread. Changes apply at once and become the game's "
                                      "start setting. Too many threads can leave less CPU time for the game.")
        self.threads_text = _label("", wrap=False)
        self.threads.connect("value-changed", lambda *_: self._threads_changed())
        tbox.append(self.threads)
        tbox.append(self.threads_text)
        live.append(tbox)

        # frame rate and physics calls
        tiles = Gtk.Box(spacing=10, homogeneous=False)
        self.tiles = {}
        for key, name in (("now", "FPS NOW"), ("avg", "FPS AVERAGE"), ("calls", "PARALLEL PHYSICS CALLS / S")):
            t = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0, hexpand=True)
            t.add_css_class("card")
            value = _label("–", "title-1", xalign=0.5)
            value.set_margin_top(8)
            cap = _label(name, "dim-label", "caption", xalign=0.5)
            cap.set_margin_bottom(8)
            t.append(value)
            t.append(cap)
            tiles.append(t)
            self.tiles[key] = value
        win_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4, valign=Gtk.Align.CENTER)
        win_box.append(_label("Window", "dim-label", "caption"))
        self.window = Gtk.DropDown.new_from_strings([n for n, _ in WINDOWS])
        self.window.set_selected(2)
        self.window.set_tooltip_text("How much recent history the averages and charts cover.")
        win_box.append(self.window)
        tiles.append(win_box)
        live.append(tiles)
        self.fps_note = _label("", "dim-label", "caption")
        live.append(self.fps_note)
        self.fps_chart = Chart(170, self._paint_fps)
        self.fps_chart.set_tooltip_text("Frame rate, coloured by the mode in effect: red Original PhysX, green UnhobbleX, violet UnhobbleX+, orange Max.")
        live.append(self.fps_chart)

        row = Gtk.Box(spacing=14, homogeneous=True)
        left = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        left.append(_label("PARALLEL PHYSICS CALLS PER SECOND", "dim-label", "caption"))
        self.calls_chart = Chart(150, self._paint_calls)
        self.calls_chart.set_tooltip_text("Physics calls the loader ran on several threads, per second. None while Original PhysX runs.")
        left.append(self.calls_chart)
        right = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        self.cpu_title = _label("CPU", "dim-label", "caption")
        right.append(self.cpu_title)
        self.cpu_chart = Chart(150, self._paint_cpu)
        self.cpu_chart.set_tooltip_text("Load of each logical processor.")
        right.append(self.cpu_chart)
        row.append(left)
        row.append(right)
        live.append(row)

        self.stats = _label("", "monospace", "caption")
        self.stats.set_selectable(True)
        live.append(self.stats)

        clamp = Adw.Clamp(maximum_size=1100, child=live)
        self.stack.add_named(Gtk.ScrolledWindow(child=clamp), "live")
        self.append(self.stack)

        GLib.timeout_add(250, self._tick)

    # ------------------------------------------------------------ reading
    def _tick(self):
        self.ticks += 1
        try:
            if self.ticks % 4 == 1:
                c = self.cpu.sample()
                if c:
                    self.cpu_now = c
            state, error = self.link.snapshot()
            if error:
                self.win.toast("The game refused the change: %s." % error)
            if not state:
                if self.state:
                    self._disconnect()
            else:
                if not self.state or state["session"] != self.session:
                    self._connected(state)
                elif self.game_info is None and self.ticks % 4 == 1:     # connected before the game scan had finished
                    self.game_info = lm.game_of(state, [c.game for c in self.win.cards])
                self.state = state
                self.samples = list(self.link.samples)
                self._refresh()
        except Exception:            # noqa: BLE001 - an error must not stop the refresh for good (GTK drops a timer whose callback raised)
            import sys
            import traceback
            print("unhobblex: live monitor error:", file=sys.stderr)
            traceback.print_exc()
        return True

    def _connected(self, state):
        self.session = state["session"]
        self.game_info = lm.game_of(state, [c.game for c in self.win.cards])
        self.mode_sig = None
        self.stack.set_visible_child_name("live")
        self.win.monitor_connected(self._name(state))

    def _disconnect(self):
        self.state, self.game_info, self.session = None, None, None
        self.stack.set_visible_child_name("waiting")
        self.win.monitor_connected(None)

    def _name(self, s):
        return self.game_info.d.name if self.game_info else lm.GAME_NAMES.get(s["game"], "PhysX game")

    def _refresh(self):
        s = self.state
        self.updating = True
        try:
            where = "  ·  PhysX on the graphics card" if s["mode"] == lm.GPU else ""
            self.title.set_label(self._name(s))
            self.subtitle.set_label(("Connected" if s["modes"] or s["mode"] == lm.GPU else "PhysX core not recognised (see physx_loader.log)")
                                    + "  ·  session %s%s" % (s["session"], where))
            self._show_mode(s)
            top = max(2, s["limit"])
            self.threads.set_range(2, top)
            n = max(2, min(top, s["threads"]))
            if not self.thread_timer and int(self.threads.get_value()) != n:
                self.threads.set_value(n)
            self.threads_text.set_label("%d / %d" % (int(self.threads.get_value()), top))
            self.threads.set_sensitive(self.view.usable and self.view.selected != lm.GPU and not s["locked"])

            r = lm.rates(self.samples, WINDOWS[self.window.get_selected()][1])
            if r:
                now, avg, calls = r
                self.tiles["now"].set_label("%.0f" % now if s["frames"] else "–")
                self.tiles["avg"].set_label("%.0f" % avg if s["frames"] else "–")
                self.tiles["calls"].set_label("%.0f" % calls)
            self.fps_note.set_label("" if s["frames"] else
                                    "No frames counted yet. The counter starts a few seconds after the game's PhysX, and needs the loader's frame "
                                    "hook (see physx_loader.log). Everything else works without it.")
            self.stats.set_label("Frames counted: %d  ·  parallel physics calls: %d  ·  threads %d of at most %d"
                                 % (s["frames"], s["parallel_calls"], s["threads"], s["limit"]))
            self.fps_chart.queue_draw()
            self.calls_chart.queue_draw()
            if self.ticks % 4 == 1:
                self.cpu_chart.queue_draw()
        finally:
            self.updating = False

    def _show_mode(self, s):
        v = self.view = lm.ModeView(s)
        sig = (v.usable, v.selected, tuple(c[0] for c in v.choices), v.placeholder, s["locked"])
        if sig != self.mode_sig:
            self.mode_sig = sig
            child = self.mode_box.get_first_child()
            while child:
                nxt = child.get_next_sibling()
                self.mode_box.remove(child)
                child = nxt
            if not v.usable:
                self.mode_box.append(Gtk.Button(label=v.placeholder, sensitive=False))
            group = None
            for i, (m, text, tip) in enumerate(v.choices):
                t = Gtk.ToggleButton(label="%d · %s" % (i + 1, text) if m != lm.GPU else text, tooltip_text=tip)
                if group:
                    t.set_group(group)
                group = group or t
                t.add_css_class("mode-%d" % lm.MODE_LEVEL[m])
                t.set_active(m == v.selected)
                t.set_sensitive(m != lm.GPU and not s["locked"])
                t.connect("toggled", lambda btn, mode=m: self._mode_clicked(btn, mode))
                self.mode_box.append(t)
        self.mode_note.set_label(v.note)

    # ------------------------------------------------------------ writing
    def _mode_clicked(self, btn, mode):
        if self.updating or not btn.get_active() or not self.state:
            return
        self.link.request(mode=mode)
        self.mode_sig = None

    def _threads_changed(self):
        if self.updating or not self.state:
            return
        n = int(self.threads.get_value())
        self.threads_text.set_label("%d / %d" % (n, max(2, self.state["limit"])))
        if self.thread_timer:
            GLib.source_remove(self.thread_timer)
        self.thread_timer = GLib.timeout_add(400, self._send_threads)

    def _send_threads(self):
        """The count chosen here goes to the game, and is what it starts with next time (physx_par.txt), as in the Windows panel."""
        self.thread_timer = 0
        n = int(self.threads.get_value())
        self.link.request(threads=n)
        g = self.game_info
        if g is not None:
            try:
                ins.save_startup(g, g.start_enabled, n)
            except Exception as ex:      # noqa: BLE001
                self.win.toast("Thread count not saved as the start setting: %s" % ex)
        return False

    # ------------------------------------------------------------ charts
    def _paint_series(self, cr, w, h, fg, k, unit, colour_by_mode):
        if not self.samples:
            return
        window = WINDOWS[self.window.get_selected()][1]
        now = self.samples[-1][0]
        pts = _series(self.samples, k, now - window)
        if not pts:
            return
        top = _nice(max(p[1] for p in pts) * 1.1)
        _axis(cr, w, h, fg, top, unit)
        left, plot_w, plot_h = 34, w - 38, h - 18
        cr.set_line_width(2)
        prev = None
        for t, v, mode in pts:
            x, y = left + plot_w * (1 - (now - t) / window), 6 + plot_h * (1 - v / top)
            cr.set_source_rgb(*(MODE_RGB.get(mode, MODE_RGB[lm.EXACT]) if colour_by_mode else (0.21, 0.52, 0.89)))
            if prev and t - prev[0] < 2.0:
                cr.move_to(prev[1], prev[2])
                cr.line_to(x, y)
                cr.stroke()
            else:
                cr.arc(x, y, 1.2, 0, 2 * math.pi)
                cr.fill()
            prev = (t, x, y)

    def _paint_fps(self, cr, w, h, fg):
        if self.state and self.state["frames"]:
            self._paint_series(cr, w, h, fg, 1, " fps", True)

    def _paint_calls(self, cr, w, h, fg):
        self._paint_series(cr, w, h, fg, 2, "", False)

    def _paint_cpu(self, cr, w, h, fg):
        if not self.cpu_now:
            return
        total, cores = self.cpu_now
        self.cpu_title.set_label("CPU  ·  %.0f%% in total, %d logical processors" % (total * 100, len(cores)))
        _axis(cr, w, h, fg, 100, "%")
        left, plot_w, plot_h = 34, w - 38, h - 18
        bw = plot_w / max(1, len(cores))
        for i, load in enumerate(cores):
            cr.set_source_rgb(*(MODE_RGB[lm.OFF] if load > 0.9 else (0.21, 0.52, 0.89)))
            bh = plot_h * load
            cr.rectangle(left + i * bw + 1, 6 + plot_h - bh, max(1.0, bw - 2), bh)
            cr.fill()
