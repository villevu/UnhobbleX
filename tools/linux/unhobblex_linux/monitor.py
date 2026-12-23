"""The live monitor page: connects to the game that is running with UnhobbleX, shows its frame rate, physics steps and CPU load, and changes its
mode, thread count, overlay and mode sounds while it runs, as the Windows panel's monitor does (tools/UnhobbleX/UnhobbleX.cs)."""
import math

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, GLib, Gtk  # noqa: E402

from . import installer as ins  # noqa: E402
from . import livemon as lm  # noqa: E402

MODE_RGB = {lm.OFF: (0.78, 0.27, 0.24), lm.EXACT: (0.18, 0.63, 0.35), lm.ENHANCED: (0.48, 0.33, 0.75), lm.PROMAX: (0.84, 0.43, 0.12),
            lm.GPU: (0.34, 0.55, 0.08)}
STEP_RGB = {lm.FLAG_PAR: MODE_RGB[lm.EXACT], lm.FLAG_OFF: MODE_RGB[lm.OFF], lm.FLAG_SMALL: (0.55, 0.57, 0.61)}
WINDOWS = [("10 s", 10), ("30 s", 30), ("1 min", 60), ("5 min", 300)]
OVERLAY_NOTE = {lm.OVL_NO_DXGI: "this game's back buffer can't take the overlay", lm.OVL_NO_FPS: "par_nofps.txt switches it off",
                lm.OVL_FAILED: "it stopped after an error (see physx_loader.log)", lm.OVL_NO_HOOK: "the frame hook could not be installed",
                lm.OVL_NO_API: "this game renders with OpenGL, and the overlay draws with Direct3D only"}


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


class MonitorPage(Gtk.Box):
    def __init__(self, win):
        super().__init__(orientation=Gtk.Orientation.VERTICAL)
        self.win = win
        self.block, self.view, self.game_info = None, None, None
        self.frames, self.cpu = lm.FrameLog(), lm.CpuLoad()
        self.cpu_now = None
        self.hist = []
        self.updating = False
        self.mode_sig = None
        self.thread_timer = 0
        self.ticks = 0

        self.stack = Gtk.Stack(vexpand=True)
        waiting = Adw.StatusPage(icon_name="applications-games-symbolic", title="Waiting for a game",
                                 description="Start a game that has UnhobbleX set up: the monitor connects by itself.\n"
                                             "Games set up before this version need Update on the Games page once.")
        self.stack.add_named(waiting, "waiting")

        live = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=14, margin_top=14, margin_bottom=18, margin_start=14, margin_end=14)
        head = Gtk.Box(spacing=12)
        titles = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2, hexpand=True)
        self.title = _label("", "title-2")
        self.subtitle = _label("", "dim-label")
        titles.append(self.title)
        titles.append(self.subtitle)
        head.append(titles)
        live.append(head)

        # mode
        self.mode_box = Gtk.Box(spacing=0, homogeneous=True)
        self.mode_box.add_css_class("linked")
        self.mode_note = _label("", "dim-label")
        live.append(self.mode_box)
        live.append(self.mode_note)

        # threads, overlay, sounds
        ctl = Gtk.Box(spacing=18)
        tbox = Gtk.Box(spacing=8, hexpand=True)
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
        ctl.append(tbox)
        obox = Gtk.Box(spacing=8)
        obox.append(_label("Overlay", wrap=False))
        self.overlay = Gtk.DropDown.new_from_strings(["Off", "Simple", "Full"])
        self.overlay.set_tooltip_text("The in-game overlay (F8 on/off, F7 simple/full in the game).")
        self.overlay.connect("notify::selected", lambda *_: self._overlay_changed())
        obox.append(self.overlay)
        ctl.append(obox)
        self.sound_box = Gtk.Box(spacing=8)
        self.sound_box.append(_label("Mode sounds", wrap=False))
        self.sound = Gtk.Switch(valign=Gtk.Align.CENTER)
        self.sound.connect("notify::active", lambda *_: self._sound_changed())
        self.sound_box.append(self.sound)
        ctl.append(self.sound_box)
        live.append(ctl)
        self.overlay_note = _label("", "dim-label", "caption")
        live.append(self.overlay_note)

        # frame rate
        tiles = Gtk.Box(spacing=10, homogeneous=False)
        self.tiles = {}
        for key, name in (("now", "NOW"), ("avg", "AVERAGE"), ("low", "1% LOW"), ("ms", "FRAME TIME")):
            t = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0, hexpand=True)
            t.add_css_class("card")
            t.set_margin_top(0)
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
        self.window.set_tooltip_text("How much recent frame history the average, 1% low and chart cover.")
        win_box.append(self.window)
        tiles.append(win_box)
        live.append(tiles)
        self.fps_note = _label("", "dim-label", "caption")
        live.append(self.fps_note)
        self.fps_chart = Chart(170, self._paint_fps)
        self.fps_chart.set_tooltip_text("Frame rate, coloured by the mode in effect: red Original PhysX, green UnhobbleX, violet UnhobbleX+, orange Max.")
        live.append(self.fps_chart)

        # physics steps and CPU
        row = Gtk.Box(spacing=14, homogeneous=True)
        left = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        left.append(_label("PHYSICS STEPS", "dim-label", "caption"))
        self.step_chart = Chart(150, self._paint_steps)
        self.step_chart.set_tooltip_text("Time of each recent physics step: green parallel, grey light (serial), red hook off. Lower is faster.")
        left.append(self.step_chart)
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

    # ------------------------------------------------------------ connecting
    def _connect(self):
        live = lm.find_live()
        if self.block and self.block.path in live and self.block.current():
            return
        if self.block:
            self._disconnect()
        for path, (pid, exe) in sorted(live.items(), key=lambda kv: -kv[1][0]):
            try:
                b = lm.Block(path, pid, exe)
            except (OSError, ValueError):
                continue
            if not b.valid:
                b.close()
                continue
            self.block, self.frames = b, lm.FrameLog()
            self.game_info = lm.windows_dir_to_game(b.windows_dir, [c.game for c in self.win.cards])
            self.mode_sig = None
            self.stack.set_visible_child_name("live")
            self.win.monitor_connected(b.name)
            return

    def _disconnect(self):
        if self.block:
            self.block.close()
        self.block, self.game_info = None, None
        self.stack.set_visible_child_name("waiting")
        self.win.monitor_connected(None)

    def _tick(self):
        self.ticks += 1
        try:
            if self.ticks % 4 == 1:                       # once a second: a game that started or ended, and the CPU load
                self._connect()
                c = self.cpu.sample()
                if c:
                    self.cpu_now = c
            if self.block:
                self._refresh()
        except (ValueError, OSError, struct_error()):
            self._disconnect()
        except Exception:            # noqa: BLE001 - an error must not stop the refresh for good (GTK drops a timer whose callback raised)
            import sys
            import traceback
            print("unhobblex: live monitor error:", file=sys.stderr)
            traceback.print_exc()
            self._disconnect()
        return True

    # ------------------------------------------------------------ reading
    def _refresh(self):
        b = self.block
        if not b.valid:
            self._disconnect()
            return
        self.updating = True
        try:
            proc = b.u("physx_processor")
            where = "" if not proc & 0x100 else ("  ·  PhysX on the graphics card" if (proc & 3) == 1 else "  ·  PhysX on the CPU")
            fst = b.u("fps_state")
            src = "  ·  frames via Direct3D 9" if fst & 1 else "  ·  frames via DXGI" if fst & 2 else "  ·  frames via OpenGL" if fst & 256 else ""
            self.title.set_label(b.name)
            self.subtitle.set_label(("Connected" if b.u("hook_ok") else "PhysX core not recognised (see physx_loader.log)")
                                    + "  ·  process %d%s%s" % (b.pid, where, src))
            self._show_mode(b)
            hw = b.i("hw_threads") or 2
            top = max(2, min(b.i("max_threads") or 32, hw))
            self.threads.set_range(2, top)
            n = max(2, min(top, b.i("threads")))
            if not self.thread_timer and int(self.threads.get_value()) != n:
                self.threads.set_value(n)
            self.threads_text.set_label("%d / %d" % (int(self.threads.get_value()), hw))
            self.threads.set_sensitive(self.view.usable and self.view.selected != lm.GPU)
            self._show_overlay(b)
            self.sound_box.set_visible(b.u("sound_schema") == 1)
            if b.u("sound_schema") == 1:
                self.sound.set_active(not b.u("sound_muted"))

            self.frames.pull(b)
            window = WINDOWS[self.window.get_selected()][1]
            s = self.frames.stats(b.u("clock_ms"), window)
            if s:
                now, avg, low, frame_ms, _ = s
                for key, v in (("now", "%.0f" % now), ("avg", "%.0f" % avg if avg else "–"), ("low", "%.0f" % low if low else "–"),
                               ("ms", "%.1f" % frame_ms)):
                    self.tiles[key].set_label(v)
            if fst & 4 and not fst & 3:
                self.fps_note.set_label("The frame counter could not be installed (see physx_loader.log). Everything else works.")
            elif not self.frames.t:
                self.fps_note.set_label("Waiting for frames… the counter starts a few seconds after the game's PhysX started and needs the game to be rendering.")
            else:
                self.fps_note.set_label("")
            self.hist = b.history()
            self.stats.set_label(self._stats_text(b))
            self.fps_chart.queue_draw()
            self.step_chart.queue_draw()
            if self.ticks % 4 == 1:
                self.cpu_chart.queue_draw()
        finally:
            self.updating = False

    def _stats_text(self, b):
        kind = {1: "cloths", 2: "effect samplers"}.get(b.u("last_kind"), "packets")
        if b.u("enabled"):
            last = ["Last parallel step: %d %s, %d particles → %d tasks, %d helper threads"
                    % (b.u("last_packets"), kind, b.u("last_particles"), b.u("last_tasks"), b.u("last_woken")),
                    "That step: %.2f ms of work finished in %.2f ms" % (b.f("last_work_ms"), b.f("last_wall_ms"))]
        else:   # Original: the last-step numbers are from before the switch
            last = ["Last parallel step: n/a (original PhysX is running)", "That step: n/a"]
        lines = last + [
                 lm.step_stats(self.hist) if self.hist else "No physics steps yet.",
                 "Thread efficiency %.0f%%   (busiest thread: %.2f ms)" % (b.f("avg_eff"), b.f("last_maxthr_ms")),
                 "Steps: %d parallel, %d light (serial), %d with hook off, %d serial because the pool was busy"
                 % (b.u("calls_par"), b.u("calls_small"), b.u("calls_off"), b.u("calls_busy"))]
        if b.u("game") == lm.GAME_ARKHAM:
            lines.append("Light steps: %d single cloth, %d below threshold, %d not scaling, %d unsupported  ·  %d parallel steps shared the workers"
                         % (b.u("cloth_single"), b.u("cloth_below"), b.u("cloth_noscale"), b.u("cloth_unsup"), b.u("cloth_shared")))
        if b.u("game") == lm.GAME_BL2:
            lines.append("Fluids created by the game: %d no-interaction, %d SPH, %d other (%d flagged hardware)"
                         % (b.u("fluids_nopi"), b.u("fluids_sph"), b.u("fluids_other"), b.u("fluids_hw")))
        return "\n".join(lines)

    def _show_mode(self, b):
        v = self.view = lm.ModeView(b)
        sig = (v.usable, v.selected, tuple(c[0] for c in v.choices), v.placeholder)
        if sig != self.mode_sig:
            self.mode_sig = sig
            child = self.mode_box.get_first_child()
            while child:
                nxt = child.get_next_sibling()
                self.mode_box.remove(child)
                child = nxt
            if not v.usable:
                ph = Gtk.Button(label=v.placeholder, sensitive=False)
                self.mode_box.append(ph)
            group = None
            for i, (m, text, tip) in enumerate(v.choices):
                t = Gtk.ToggleButton(label="%d · %s" % (i + 1, text) if m != lm.GPU else text, tooltip_text=tip)
                if group:
                    t.set_group(group)
                group = group or t
                t.add_css_class("mode-%d" % m)
                t.set_active(m == v.selected)
                t.connect("toggled", lambda btn, mode=m: self._mode_clicked(btn, mode))
                self.mode_box.append(t)
        self.mode_note.set_label(v.note)
        if v.warn:
            self.mode_note.add_css_class("warning")
        else:
            self.mode_note.remove_css_class("warning")

    def _show_overlay(self, b):
        status = b.u("overlay_status")
        code = status & 0xFF
        supported = bool(status & lm.OVL_SUPPORTED)
        inert = code in OVERLAY_NOTE
        self.overlay.set_sensitive(supported and not inert)
        mode = min(2, b.u("overlay_mode"))
        if self.overlay.get_selected() != mode:
            self.overlay.set_selected(mode)
        self.overlay_note.set_label("" if supported and not inert else
                                    "Overlay unavailable: " + OVERLAY_NOTE[code] + "." if inert else "This loader has no overlay: Update the game.")
        self.overlay_note.set_visible(bool(self.overlay_note.get_label()))

    # ------------------------------------------------------------ writing
    def _mode_clicked(self, btn, mode):
        if self.updating or not btn.get_active() or not self.block:
            return
        if not lm.select_mode(self.block, mode):
            self.win.toast("The mode is held while a benchmark records." if self.block.u("benchmark_mode_lock") else "This game doesn't offer that mode right now.")
        self.mode_sig = None
        self._refresh()

    def _threads_changed(self):
        if self.updating or not self.block:
            return
        n = int(self.threads.get_value())
        self.block.set("threads", n)
        self.threads_text.set_label("%d / %d" % (n, self.block.i("hw_threads") or 2))
        if self.thread_timer:
            GLib.source_remove(self.thread_timer)
        self.thread_timer = GLib.timeout_add(600, self._save_threads)

    def _save_threads(self):
        """The count chosen here is also what the game starts with next time (physx_par.txt), as in the Windows panel."""
        self.thread_timer = 0
        g = self.game_info
        if g is not None:
            try:
                ins.save_startup(g, g.start_enabled, int(self.threads.get_value()))
            except Exception as ex:      # noqa: BLE001
                self.win.toast("Thread count not saved as the start setting: %s" % ex)
        return False

    def _overlay_changed(self):
        if self.updating or not self.block:
            return
        self.block.set("overlay_mode", self.overlay.get_selected())

    def _sound_changed(self):
        if self.updating or not self.block:
            return
        self.block.set("sound_muted", 0 if self.sound.get_active() else 1)

    # ------------------------------------------------------------ charts
    def _paint_fps(self, cr, w, h, fg):
        f = self.frames
        if not self.block or not f.t:
            return
        window = WINDOWS[self.window.get_selected()][1] * 1000
        now = self.block.u("clock_ms")
        start = f.lower_bound(now - window)
        left, plot_w = 34, w - 38
        cols = max(1, int(plot_w / 3))
        bucket = [[0.0, 0, {}] for _ in range(cols)]
        for k in range(start, len(f.t)):
            ms = f.ms[k]
            if ms <= 0 or ms > 2000:
                continue
            c = min(cols - 1, int((f.t[k] - (now - window)) / window * cols))
            if c < 0:
                continue
            b = bucket[c]
            b[0] += ms
            b[1] += 1
            b[2][f.mode[k]] = b[2].get(f.mode[k], 0) + 1
        pts = [(i, 1000.0 / (b[0] / b[1]), max(b[2], key=b[2].get)) for i, b in enumerate(bucket) if b[1]]
        if not pts:
            return
        top = _nice(max(p[1] for p in pts) * 1.1)
        _axis(cr, w, h, fg, top, " fps")
        plot_h = h - 18
        cr.set_line_width(2)
        prev = None
        for i, fps, mode in pts:
            x, y = left + (i + 0.5) * plot_w / cols, 6 + plot_h * (1 - fps / top)
            r, g, bl = MODE_RGB.get(mode, MODE_RGB[lm.EXACT])
            cr.set_source_rgb(r, g, bl)
            if prev and i - prev[0] <= 3:
                cr.move_to(prev[1], prev[2])
                cr.line_to(x, y)
                cr.stroke()
            else:
                cr.arc(x, y, 1.2, 0, 2 * math.pi)
                cr.fill()
            prev = (i, x, y)

    def _paint_steps(self, cr, w, h, fg):
        hist = self.hist
        if not hist:
            return
        top = _nice(max(ms for ms, _ in hist) * 1.05)
        _axis(cr, w, h, fg, top, " ms")
        left, plot_w, plot_h = 34, w - 38, h - 18
        bw = plot_w / len(hist)
        for i, (ms, fl) in enumerate(hist):
            r, g, b = STEP_RGB.get(fl & 3, STEP_RGB[lm.FLAG_SMALL])
            cr.set_source_rgb(r, g, b)
            bh = plot_h * min(1.0, ms / top)
            cr.rectangle(left + i * bw, 6 + plot_h - bh, max(1.0, bw - (1 if bw > 3 else 0)), bh)
            cr.fill()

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


def struct_error():
    import struct
    return struct.error
