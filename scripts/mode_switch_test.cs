// mode_switch_test.cs - checks the panel's mode switch logic (tools/UnhobbleX/Modes.cs): which of Off / Exact / Enhanced effects / Pro Max the connected game offers, which one is in effect for the control block
// values, the note under the switch, what a choice writes (and in which order), and that the numbers the panel repeats are the loader's.  No game, no window.  Build and run (from this folder):
//   csc /nologo /out:mode_switch_test.exe mode_switch_test.cs ..\tools\UnhobbleX\Modes.cs && mode_switch_test.exe
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text.RegularExpressions;
using UnhobbleX;

static class ModeSwitchTest
{
    static int checks, failed;
    static void Check(bool ok, string what) { checks++; if (!ok) { failed++; Console.WriteLine("FAIL: " + what); } }
    static void Eq(string expect, string got, string what)
    {
        checks++;
        if (expect != got) { failed++; Console.WriteLine("FAIL: " + what + "\n   expected \"" + expect.Replace("\n", "\\n") + "\"\n   got      \"" + got.Replace("\n", "\\n") + "\""); }
    }

    static EffectsTelemetry Sample()
    {
        return new EffectsTelemetry { Backend = 1, ActiveCaps = 12, PerfFlags = 1, SpriteModules = 118, GooLods = 7, Multiplier = 3.2f, ControllerMs = 0.21f, ApplyMs = 0.04f, BatchEmitters = 14, ParameterWrites = 42, SmoothedFrameMs = 19.4f };
    }

    static List<PhysMode> Modes(ModeView v) { var l = new List<PhysMode>(); foreach (ModeChoice c in v.Choices) l.Add(c.Mode); return l; }
    static string Names(ModeView v) { var s = new List<string>(); foreach (ModeChoice c in v.Choices) s.Add(c.Mode.ToString()); return string.Join(",", s.ToArray()); }

    // ---- what is offered, for every combination of what the control block can hold
    static void TestEveryCombination()
    {
        int[] games = { -1, 0, 1, 2, 3, 4, 6, 7, 99 }, enabled = { 0, 1, 2, -1 }, effectsMode = { 0, 1, 2, -1 }, status = { -1, 0, 1, 2, 3, 4 };
        int cases = 0;
        foreach (bool connected in new[] { false, true })
        foreach (bool hookOk in new[] { false, true })
        foreach (int game in games) foreach (int en in enabled) foreach (int fx in effectsMode) foreach (int st in status) foreach (bool withTele in new[] { false, true }) foreach (int pm in new[] { 0, 1 })
        {
            ModeView v = ModeView.From(connected, hookOk, game, en, fx, st, withTele ? Sample() : null, pm);
            string id = "connected " + connected + ", hook " + hookOk + ", game " + game + ", enabled " + en + ", effects_mode " + fx + ", status " + st + ", promax " + pm;
            cases++;
            Check(v.Note != null && v.Note.Length > 0, id + ": there is always a note");
            if (!connected)
            {
                Check(!v.Usable && v.Choices.Count == 0 && v.Placeholder == "Waiting for a game" && v.Note.StartsWith("Set up in Games / install"), id + ": nothing is offered without a game");
                continue;
            }
            if (!hookOk)
            {
                Check(!v.Usable && v.Choices.Count == 0 && v.Placeholder == "PhysX hook not active" && !v.Warn, id + ": nothing is offered without a hook");
                continue;
            }
            bool offered = (game == 2 || game == 4 || ((game == 1 || game == 3 || game == 6 || game == 7) && (st == 1 || st == 2)));
            Check(v.Usable && v.Placeholder == "", id + ": usable");
            bool proMax = offered && (game == 4 || game == 2);
            Check(v.Choices.Count == (proMax ? 4 : offered ? 3 : 2) && v.Choices[0].Mode == PhysMode.Off && v.Choices[1].Mode == PhysMode.Exact && (!offered || v.Choices[2].Mode == PhysMode.Enhanced) && (!proMax || v.Choices[3].Mode == PhysMode.ProMax), id + ": offers " + Names(v));
            Check(v.Offers(PhysMode.Off) && v.Offers(PhysMode.Exact) && v.Offers(PhysMode.Enhanced) == offered && v.Offers(PhysMode.ProMax) == proMax, id + ": Offers() agrees with the list");
            Check(v.IndexOf(v.Selected) >= 0, id + ": the selected mode is one of the choices (" + v.Selected + ")");
            Check((v.Selected == PhysMode.Off) == (en == 0), id + ": Off exactly when the hook is switched off");
            Check((v.Selected == PhysMode.ProMax) == (en != 0 && fx == 1 && pm == 1 && proMax), id + ": Pro Max exactly when requested and offered");
            Check((v.Selected == PhysMode.Enhanced) == (en != 0 && fx == 1 && offered && !(pm == 1 && proMax)), id + ": Enhanced exactly when requested and offered (and not Pro Max)");
            if (!offered && game != 2 && game != 4 && game != 6) Check(v.Note.IndexOf("UnhobbleX+", StringComparison.Ordinal) < 0 && v.Note.IndexOf("Mode 3", StringComparison.Ordinal) < 0 && !v.Warn, id + ": a game without the enhanced effects hears nothing about them");
            bool warn = (game == 2 || (game == 4 && v.Selected == PhysMode.ProMax)) && st == 3;
            Check(v.Warn == warn, id + ": warning exactly when the bridge failed (" + v.Warn + ")");
            if (game == 2 && st == 0) Check(v.Note.Contains("once you are in a level") && v.Note.Contains("physx_loader.log"), id + ": says when the enhanced effects start");
            if (game == 2 && st == 3) Check(v.Note.Contains("stopped with an error"), id + ": says the bridge failed");
            if (game == 4 && v.Selected == PhysMode.Enhanced) Check(!v.Note.Contains("flight") && !v.Note.Contains("Space"), id + ": Mirror's Edge Enhanced does not offer flight");
            if ((game == 4 || game == 2) && v.Selected == PhysMode.ProMax) Check(v.Note.StartsWith("UnhobbleX Max"), id + ": Pro Max note");
            if (game == 2 && v.Selected == PhysMode.Enhanced) Check(!v.Note.Contains("ammo") && !v.Note.Contains("fly"), id + ": Borderlands 2 Enhanced has no cheats");
            if (game == 2 && v.Selected == PhysMode.Enhanced && st == 2) Check(v.Note.StartsWith("UnhobbleX+: original particle budgets") && v.Note.Contains("ms/tick") == withTele, id + ": active enhanced note");
            if (game == 2 && v.Selected == PhysMode.Enhanced && st == 1) Check(v.Note.Contains("waiting for the optimized goo physics bridge"), id + ": requested, not carried out yet");
            if (v.Selected < PhysMode.Enhanced && game == 2 && st == 2) Check(v.Note.Contains("Restoring the original effects"), id + ": restoring");
            if (!(v.Selected < PhysMode.Enhanced && game == 2 && st == 2)) Check(!v.Note.Contains("Restoring"), id + ": not restoring");
        }
        Check(cases == 13824, "the table covered " + cases + " cases");
    }

    // ---- what a choice writes
    static void TestRequest()
    {
        int en, fx, pm;
        ModeView.Request(PhysMode.Off, out en, out fx, out pm); Check(en == 0 && fx == 0 && pm == 0, "Off writes enabled 0, effects_mode 0, promax 0");
        ModeView.Request(PhysMode.Exact, out en, out fx, out pm); Check(en == 1 && fx == 0 && pm == 0, "Exact writes enabled 1, effects_mode 0, promax 0");
        ModeView.Request(PhysMode.Enhanced, out en, out fx, out pm); Check(en == 1 && fx == 1 && pm == 0, "Enhanced writes enabled 1, effects_mode 1, promax 0");
        ModeView.Request(PhysMode.ProMax, out en, out fx, out pm); Check(en == 1 && fx == 1 && pm == 1, "Pro Max writes enabled 1, effects_mode 1, promax 1");
        ModeView.Request(PhysMode.ProMax, out en, out fx); Check(en == 1 && fx == 1, "the two-value Request still reads Pro Max as an effects request");
        PhysMode[] all = { PhysMode.Off, PhysMode.Exact, PhysMode.Enhanced, PhysMode.ProMax };
        foreach (PhysMode m in all)
        {
            KeyValuePair<int, int>[] w = ModeView.Writes(m, 0x18, 0xCC, 0x134); int e2, f2, p2; ModeView.Request(m, out e2, out f2, out p2);
            var got = new Dictionary<int, int>(); foreach (var kv in w) got[kv.Key] = kv.Value;
            Check(w.Length == 3 && got.Count == 3 && got.ContainsKey(0x18) && got[0x18] == e2 && got.ContainsKey(0xCC) && got[0xCC] == f2 && got.ContainsKey(0x134) && got[0x134] == p2, m + ": three writes, to the three offsets given, with the requested values");
            Check(w[0].Key == (m == PhysMode.ProMax ? 0x18 : 0x134), m + ": " + (m == PhysMode.ProMax ? "enabled" : "promax") + " is written first");
            if (m == PhysMode.ProMax) Check(w[2].Key == 0x134, "Pro Max: promax is written last");
            if (m == PhysMode.Enhanced) Check(w[1].Key == 0x18, "Enhanced: enabled before effects_mode");
            if (m == PhysMode.Off || m == PhysMode.Exact) Check(w[1].Key == 0xCC, m + ": effects_mode before enabled");
        }

        // every choice reads back as itself where it is offered (and the transitions never pass through a state the bridge would reset)
        foreach (PhysMode to in all)
        {
            ModeView.Request(to, out en, out fx, out pm);
            int game = to == PhysMode.ProMax ? GameId.MirrorsEdge : GameId.Borderlands2;
            ModeView v = ModeView.From(true, true, game, en, fx, EffectsStatus.Ready, null, pm);
            Check(v.Selected == to, "game " + game + " with the bridge ready: " + to + " reads back as " + v.Selected);
            v = ModeView.From(true, true, game, en, fx, EffectsStatus.Active, Sample(), pm);
            Check(v.Selected == to, "game " + game + " with the bridge active: " + to + " reads back as " + v.Selected);
            if (to != PhysMode.Enhanced && to != PhysMode.ProMax) foreach (int g in new[] { GameId.Metro, GameId.Arkham, GameId.Cryostasis })
            {
                v = ModeView.From(true, true, g, en, fx, EffectsStatus.Absent, null, pm);
                Check(v.Selected == to, "game " + g + ": " + to + " reads back as " + v.Selected);
            }
        }
        ModeView.Request(PhysMode.ProMax, out en, out fx, out pm);
        Check(ModeView.From(true, true, GameId.Mafia2, en, fx, EffectsStatus.Active, null, pm).Selected == PhysMode.Enhanced, "Mafia II has no Pro Max: the request reads as Enhanced");
        Check(ModeView.AdaptiveDefault(GameId.Borderlands2, PhysMode.Enhanced) == 1 && ModeView.AdaptiveDefault(GameId.Borderlands2, PhysMode.ProMax) == 0, "Borderlands 2: Adaptive 60 on entering Enhanced, off entering Pro Max");
        Check(ModeView.AdaptiveDefault(GameId.Borderlands2, PhysMode.Exact) == -1 && ModeView.AdaptiveDefault(GameId.Borderlands2, PhysMode.Off) == -1 && ModeView.AdaptiveDefault(GameId.MirrorsEdge, PhysMode.ProMax) == -1, "Adaptive 60 is left alone otherwise");
        // The bridge acts on "enabled and effects_mode == 1" and, when there is no request, puts effects_mode back to 0 itself.  A write order that leaves (enabled 0, effects_mode 1) for a moment
        // would let it undo the request half-written: no transition, in either direction, passes through that pair.  Nor does a transition that neither starts nor ends at Pro Max read as Pro Max.
        foreach (PhysMode from in all)
        foreach (PhysMode to in all)
        {
            int e0, f0, p0; ModeView.Request(from, out e0, out f0, out p0);
            int enabled = e0, effects = f0, promax = p0; bool bad = false, passedProMax = false;
            foreach (KeyValuePair<int, int> w in ModeView.Writes(to, 0x18, 0xCC, 0x134))
            {
                if (w.Key == 0x18) enabled = w.Value; else if (w.Key == 0xCC) effects = w.Value; else promax = w.Value;
                if (enabled == 0 && effects == 1) bad = true;
                if (enabled == 1 && effects == 1 && promax == 1 && from != PhysMode.ProMax && to != PhysMode.ProMax) passedProMax = true;
            }
            int e1, f1, p1; ModeView.Request(to, out e1, out f1, out p1);
            Check(!bad, from + " -> " + to + ": the pair never reads (enabled 0, effects_mode 1) on the way");
            Check(!passedProMax, from + " -> " + to + ": never reads as Pro Max on the way");
            Check(enabled == e1 && effects == f1 && promax == p1, from + " -> " + to + ": all values end up written");
        }
    }

    // ---- what the switch repaints on
    static void TestSameSwitch()
    {
        ModeView a = ModeView.From(true, true, GameId.Borderlands2, 1, 1, EffectsStatus.Active, Sample());
        ModeView b = ModeView.From(true, true, GameId.Borderlands2, 1, 1, EffectsStatus.Active, new EffectsTelemetry { Backend = 1, SpriteModules = 5 });
        Check(a.Note != b.Note && a.SameSwitch(b) && b.SameSwitch(a), "a different note is the same switch");
        Check(a.SameSwitch(ModeView.From(true, true, GameId.Borderlands2, 1, 1, EffectsStatus.Ready, null)), "ready or active: the same switch");
        Check(!a.SameSwitch(ModeView.From(true, true, GameId.Borderlands2, 1, 0, EffectsStatus.Active, null)), "another selection is another switch");
        Check(a.SameSwitch(ModeView.From(true, true, GameId.Borderlands2, 1, 1, EffectsStatus.Failed, null)), "bridge errors keep the switch stable");
        foreach (int game in new[] { GameId.Borderlands2, GameId.MirrorsEdge })
        foreach (int status in new[] { EffectsStatus.Absent, EffectsStatus.Ready, EffectsStatus.Active, EffectsStatus.Failed })
            Check(ModeView.From(true, true, game, 1, 1, EffectsStatus.Active, null).SameSwitch(ModeView.From(true, true, game, 1, 1, status, null)), "menu/loading status keeps all three modes and selection stable");
        Check(!a.SameSwitch(ModeView.From(true, true, GameId.Metro, 1, 1, EffectsStatus.Active, null)), "another game is another switch");
        Check(!a.SameSwitch(ModeView.From(false, false, 0, 0, 0, 0, null)) && !a.SameSwitch(null), "no game / null");
        Check(ModeView.From(false, false, 0, 0, 0, 0, null).SameSwitch(ModeView.From(false, false, 0, 0, 0, 0, null)), "no game is the same switch as no game");
        Check(!ModeView.From(false, false, 0, 0, 0, 0, null).SameSwitch(ModeView.From(true, false, 0, 0, 0, 0, null)), "waiting for a game is not 'no hook'");
    }

    static void TestOnlyNumbersChanged()
    {
        string a = "Mode 3 active · CPU effects\n118 sprite modules · 19.4 ms\nBridge 0.21 ms";
        Check(ModeView.OnlyNumbersChanged(a, "Mode 3 active · CPU effects\n118 sprite modules · 19.9 ms\nBridge 0.25 ms"), "same state, other numbers");
        Check(!ModeView.OnlyNumbersChanged(a, a) && !ModeView.OnlyNumbersChanged(null, a) && !ModeView.OnlyNumbersChanged(a, null), "identical or missing: not a number change");
        Check(!ModeView.OnlyNumbersChanged(a, "Mode 3 active · GPU effects\n118 sprite modules · 19.4 ms\nBridge 0.21 ms"), "another word is a change of state");
        Check(!ModeView.OnlyNumbersChanged(a, "Mode 3 active · CPU effects\n118 sprite modules · 19.4 ms"), "another number of lines is a change of state");
        Check(ModeView.OnlyNumbersChanged("118 sprite modules · 3.2× · 19.4 ms", "119 sprite modules · 3,25× · 120 ms"), "counts, decimals with a point or a comma: numbers");
        Check(!ModeView.OnlyNumbersChanged("Exact: fluid/particle collision runs on several CPU threads.\nEnhanced effects (experimental): enable Mode 3 under Games / install, then restart the game.\nCtrl+Alt+P toggles in-game.",
                                           "Exact: fluid/particle collision runs on several CPU threads.\nEnhanced effects stopped with an error and the original effects are back. Restart the game to try again.\nCtrl+Alt+P toggles in-game."), "a line that changes while the line count and the first line stay: a change of state");
        Check(!ModeView.OnlyNumbersChanged(ModeView.From(true, true, GameId.Borderlands2, 1, 0, EffectsStatus.Absent, null).Note, ModeView.From(true, true, GameId.Borderlands2, 1, 0, EffectsStatus.Failed, null).Note), "the bridge failing is a change of state");
        Check(!ModeView.OnlyNumbersChanged("Exact: x\nCtrl+Alt+P toggles in-game.", "Exact: x\nCtrl+Alt+P toggles in-game.  [hotkey taken by another program]"), "the hotkey warning appearing is a change of state");
        Check(!ModeView.OnlyNumbersChanged("Exact: fluid/particle collision runs on several CPU threads.\nCtrl+Alt+P", "Off: the game's original single-threaded PhysX code runs.\nCtrl+Alt+P"), "Exact to Off is a change of state");
        // the real notes: telemetry that moves is a number change, everything else is a state change
        ModeView x = ModeView.From(true, true, GameId.Borderlands2, 1, 1, EffectsStatus.Active, Sample());
        ModeView y = ModeView.From(true, true, GameId.Borderlands2, 1, 1, EffectsStatus.Active, new EffectsTelemetry { Backend = 1, ActiveCaps = 12, PerfFlags = 1, SpriteModules = 118, GooLods = 7, Multiplier = 3.0f, ControllerMs = 0.30f, ApplyMs = 0.05f, BatchEmitters = 9, ParameterWrites = 12, SmoothedFrameMs = 20.1f });
        Check(ModeView.OnlyNumbersChanged(x.Note, y.Note), "the bridge's telemetry moving: numbers only");
        Check(!ModeView.OnlyNumbersChanged(x.Note, ModeView.From(true, true, GameId.Borderlands2, 1, 0, EffectsStatus.Active, null).Note), "leaving Enhanced is a change of state");
    }

    // ---- the telemetry text (the wording the bridge's panel has always used)
    static void TestTelemetry()
    {
        CultureInfo old = CultureInfo.CurrentCulture;
        try
        {
            CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
            Eq("UnhobbleX Max active · CPU effects · CPU PhysX hook enabled\n118 sprite modules / 7 goo LODs · 3.2× · 19.4 ms smoothed frame\nBridge 0.21 ms/tick · apply 0.04 ms · last batch 14 emitters / 42 writes · GPU compute/render timing unavailable.",
               Sample().Describe(), "telemetry text");
            var t = new EffectsTelemetry { Backend = 3, ActiveCaps = 0, PerfFlags = 6, Multiplier = float.NaN, ControllerMs = float.PositiveInfinity, ApplyMs = float.NegativeInfinity, SmoothedFrameMs = float.NaN };
            string d = t.Describe();
            Check(d.Contains("hybrid effects · CPU PhysX hook unavailable") && d.Contains("frame time pending") && d.Contains("GPU timing active") && !d.Contains("NaN") && !d.Contains("Infinity") && !d.Contains("∞"), "NaN and infinity never reach the text: " + d.Replace("\n", " / "));
            Check(new EffectsTelemetry { Backend = 2 }.Describe().Contains("GPU effects"), "GPU backend");
            Check(new EffectsTelemetry { Backend = 9 }.Describe().Contains("unknown effects"), "unknown backend");
        }
        finally { CultureInfo.CurrentCulture = old; }
    }

    // ---- fixed wording
    static void TestWording()
    {
        ModeView v = ModeView.From(true, true, GameId.Metro, 1, 0, 0, null);
        Eq("Multithreaded CPU PhysX with stock effects. The physics give the same results as the original wherever this has been tested.", v.Note, "Exact note");
        Eq("Threaded CPU PhysX", v.Choices[1].Caption, "Exact caption");
        Eq(v.Note, v.Choices[1].Tip, "Exact note and tooltip use the same scope");
        Eq("1 · Original PhysX|2 · UnhobbleX", v.Choices[0].Label + "|" + v.Choices[1].Label, "labels");
        v = ModeView.From(true, true, GameId.Metro, 0, 0, 0, null);
        Eq("Stock PhysX (single-threaded). Runs the original, unmodified physics engine.", v.Note, "Off note");
        v = ModeView.From(true, true, GameId.Borderlands2, 1, 1, EffectsStatus.Ready, null);
        Eq("3 · UnhobbleX+|3 · UnhobbleX+|Experimental", v.Choices[2].Label + "|" + v.Choices[2].ShortLabel + "|" + v.Choices[2].Caption, "the enhanced choice's texts");
        Check(!v.Note.Contains("FPS"), "the BL2 status leaves the configured adaptive target to the monitor");
        Check(v.Choices[3].Tip.Contains("Hold the configured rise key to take off"), "the Max tooltip describes how to take off");
        foreach (ModeChoice c in v.Choices) Check(c.Label.Length > 0 && c.ShortLabel.Length > 0 && c.Caption.Length > 0 && c.Tip.Length > 0 && c.ShortLabel.Length <= c.Label.Length, "texts of " + c.Mode);
        Eq("Off,Exact,Enhanced,ProMax", Names(v), "order");
        v = ModeView.From(true, true, GameId.Borderlands2, 1, 0, EffectsStatus.Absent, null);
        Check(v.Note.StartsWith("Multithreaded CPU PhysX") && v.Note.Contains("once you are in a level") && !v.Note.Contains("SDK") && v.Note.EndsWith("see physx_loader.log."), "Borderlands 2 before the bridge is ready says when it starts");
        v = ModeView.From(true, true, GameId.Borderlands2, 1, 0, EffectsStatus.Failed, null);
        Check(v.Warn && v.Note.EndsWith("Restart the game to try again."), "Borderlands 2, bridge failed");
        v = ModeView.From(true, true, GameId.Borderlands2, 1, 0, EffectsStatus.Active, null);
        Eq("Multithreaded CPU PhysX with stock effects. The physics give the same results as the original wherever this has been tested.\nRestoring the original effects…", v.Note, "asked to go back to the original effects, the bridge has not finished");
    }

    // ---- the numbers the panel repeats are the loader's (loader/par_ctl.h): the game ids, the effects words, and the control block version
    static string Root()
    {
        string d = AppDomain.CurrentDomain.BaseDirectory;
        for (int i = 0; i < 8 && d != null; i++) { if (File.Exists(Path.Combine(d, "loader", "par_ctl.h")) && File.Exists(Path.Combine(d, "tools", "UnhobbleX", "UnhobbleX.cs"))) return d; d = Path.GetDirectoryName(d); }
        string cwd = Directory.GetCurrentDirectory();
        for (int i = 0; i < 8 && cwd != null; i++) { if (File.Exists(Path.Combine(cwd, "loader", "par_ctl.h")) && File.Exists(Path.Combine(cwd, "tools", "UnhobbleX", "UnhobbleX.cs"))) return cwd; cwd = Path.GetDirectoryName(cwd); }
        return null;
    }

    static string Snake(string camel) { return Regex.Replace(camel, "(?<=[a-z0-9])(?=[A-Z])", "_").ToLowerInvariant(); }

    static void TestProtocolDrift()
    {
        string root = Root();
        if (root == null) { Console.WriteLine("(protocol drift check skipped: the repository's loader and tools folders were not found from here)"); return; }
        string header = File.ReadAllText(Path.Combine(root, "loader", "par_ctl.h")), panel = File.ReadAllText(Path.Combine(root, "tools", "UnhobbleX", "UnhobbleX.cs"));

        // game ids
        var ids = new Dictionary<string, int>();
        foreach (Match m in Regex.Matches(header, @"#define\s+PC_GAME_(\w+)\s+(\d+)")) ids[m.Groups[1].Value] = int.Parse(m.Groups[2].Value);
        Check(ids.ContainsKey("NONE") && ids["NONE"] == GameId.None && ids["METRO"] == GameId.Metro && ids["BL2"] == GameId.Borderlands2 && ids["ARKHAM"] == GameId.Arkham
              && ids.ContainsKey("MIRRORS") && ids["MIRRORS"] == GameId.MirrorsEdge && ids.ContainsKey("CRYO") && ids["CRYO"] == GameId.Cryostasis && ids.ContainsKey("ARKHAM_CITY") && ids["ARKHAM_CITY"] == GameId.ArkhamCity, "GameId matches PC_GAME_* in par_ctl.h");

        // offsets: the struct walked field by field (4 bytes each until the first array), against the constants of the panel's Off class
        Match st = Regex.Match(header, @"typedef struct ParCtl \{(.*?)\} ParCtl;", RegexOptions.Singleline);
        Check(st.Success, "found struct ParCtl");
        var offs = new Dictionary<string, int>(); int off = 0;
        foreach (string raw in st.Groups[1].Value.Split('\n'))
        {
            string line = Regex.Replace(raw, @"//.*$", "").Trim();
            if (line.Length == 0) continue;
            if (line.Contains("[")) break;                                       // the first array: everything the panel reads by name is in front of it
            Match d = Regex.Match(line, @"^(?:volatile\s+)?(unsigned|int|float)\s+([A-Za-z_]\w*(\s*,\s*[A-Za-z_]\w*)*)\s*;$");
            if (!d.Success) { Check(false, "par_ctl.h: cannot read the declaration '" + line + "' (4-byte unsigned / int / float names on one line, before the first array): teach this test about it"); continue; }
            foreach (string name in d.Groups[2].Value.Split(',')) { offs[name.Trim()] = off; off += 4; }
        }
        Check(offs.ContainsKey("effects_smoothed_frame_ms") && offs["effects_smoothed_frame_ms"] == 0x110, "walked the struct to effects_smoothed_frame_ms at 0x110 (got " + (offs.ContainsKey("effects_smoothed_frame_ms") ? offs["effects_smoothed_frame_ms"].ToString("X") : "none") + ")");
        Match offClass = Regex.Match(panel, @"static class Off\s*\{(.*?)\n    \}", RegexOptions.Singleline);
        Check(offClass.Success, "found the panel's Off class");
        string[] names = { "Game", "HookOk", "Enabled", "Threads", "OverlayMode", "OverlayStatus", "EffectsMode", "EffectsStatus", "EffectsMultiplier", "EffectsSchema", "EffectsBackend", "EffectsCaps", "EffectsActiveCaps",
                           "EffectsPerfFlags", "EffectsControllerMs", "EffectsApplyMs", "EffectsDiscoverMs", "EffectsGpuSimMs", "EffectsGpuRenderMs", "EffectsSpriteModules", "EffectsGooLods", "EffectsBatchEmitters",
                           "EffectsParameterWrites", "EffectsSmoothedFrameMs", "SoundSchema", "SoundMuted", "EffectsPromax", "PhysXProcessor",
                           "RateSchema", "RatePolicy", "RateBench", "RateApplied", "RateEngine", "RateSync" };
        foreach (string n in names)
        {
            Match c = Regex.Match(offClass.Groups[1].Value, @"\b" + n + @"\s*=\s*0x([0-9A-Fa-f]+)");
            string cname = n == "PhysXProcessor" ? "physx_processor" : Snake(n);
            Check(c.Success, "the panel has Off." + n);
            Check(offs.ContainsKey(cname), "par_ctl.h has " + cname);
            if (c.Success && offs.ContainsKey(cname)) Check(Convert.ToInt32(c.Groups[1].Value, 16) == offs[cname], "Off." + n + " = 0x" + c.Groups[1].Value + " is " + cname + " at 0x" + offs[cname].ToString("X") + " in par_ctl.h");
        }

        // the processor field's bits: Modes.cs Processor against PC_PROC_* in par_ctl.h
        var proc = new Dictionary<string, int>();
        foreach (Match m in Regex.Matches(header, @"#define\s+PC_PROC_(\w+)\s+(0x[0-9A-Fa-f]+|\d+)u")) proc[m.Groups[1].Value] = Convert.ToInt32(m.Groups[2].Value, m.Groups[2].Value.StartsWith("0x") ? 16 : 10);
        Check(proc.ContainsKey("KNOWN") && proc["KNOWN"] == Processor.Known && proc["GPU"] == Processor.Gpu && proc["REQ_AUTO"] == Processor.RequestAuto && proc["REQ_CPU"] == Processor.RequestCpu && proc["REQ_GPU"] == Processor.RequestGpu,
              "Modes.cs Processor matches PC_PROC_* in par_ctl.h");

        // the block version: the loader writes PARCTL_VERSION, the panel connects to exactly that
        Match ver = Regex.Match(header, @"#define\s+PARCTL_VERSION\s+(\d+)"), pv = Regex.Match(panel, @"b\.I\(Off\.Version\)\s*!=\s*(\d+)");
        Check(ver.Success && pv.Success && ver.Groups[1].Value == pv.Groups[1].Value, "the panel's block version (" + pv.Groups[1].Value + ") is the loader's PARCTL_VERSION (" + ver.Groups[1].Value + ")");
    }

    // ---- NVIDIA GPU PhysX follows the NVIDIA setting: on the GPU the switch shows only GPU PhysX (UnhobbleX has no effect there), on the CPU only the CPU modes; nothing is switched
    static void TestGpu()
    {
        const int known = Processor.Known, gpu = Processor.Known | Processor.Gpu;
        foreach (int game in new[] { GameId.Metro, GameId.Borderlands2, GameId.Arkham, GameId.ArkhamCity, GameId.Mafia2, GameId.MirrorsEdge, GameId.Cryostasis, GameId.Alice })
        foreach (int status in new[] { EffectsStatus.Absent, EffectsStatus.Ready, EffectsStatus.Active, EffectsStatus.Failed })
        foreach (int mode in new[] { 0, 1, 2, 3 })
        {
            int enabled = mode == 0 ? 0 : 1, fx = mode >= 2 ? 1 : 0, pm = mode == 3 ? 1 : 0;
            var cpuView = ModeView.From(true, true, game, enabled, fx, status, null, pm, known, false);
            var plain = ModeView.From(true, true, game, enabled, fx, status, null, pm);
            Check(!cpuView.Offers(PhysMode.Gpu) && !cpuView.OnGpu && cpuView.Selected == plain.Selected && Names(cpuView) == Names(plain), "CPU setting: no GPU choice, everything else as before");
            var cpuWithGpuSetting = ModeView.From(true, true, game, enabled, fx, status, null, pm, known, true, -1, "Card");
            Check(!cpuWithGpuSetting.Offers(PhysMode.Gpu) && cpuWithGpuSetting.Selected == plain.Selected && Names(cpuWithGpuSetting) == Names(plain) && cpuWithGpuSetting.Note.Contains("created its PhysX on the CPU"),
                  "GPU setting but a CPU game: the CPU modes, explained, no GPU switch");
            var unhooked = ModeView.From(true, false, game, enabled, fx, status, null, pm, gpu, true, -1, "Card");      // NVIDIA's current core, which the CPU hook does not know
            Check(unhooked.Usable && unhooked.OnGpu && unhooked.Selected == PhysMode.Gpu && unhooked.Choices.Count == 1, "GPU without the CPU hook: GPU PhysX only");
            Check(!ModeView.From(true, false, game, enabled, fx, status, null, pm, known, true).Usable, "no hook on the CPU: nothing to switch");
            var onGpu = ModeView.From(true, true, game, enabled, fx, status, null, pm, gpu, true, -1, "Card");
            Check(onGpu.OnGpu && onGpu.Selected == PhysMode.Gpu && onGpu.Choices.Count == 1 && !onGpu.Offers(PhysMode.Exact) && onGpu.Note.Contains("graphics card (Card)"), "on the GPU: GPU PhysX only, card named");
            Check(onGpu.Note.Contains("shows and records") && onGpu.Note.Contains("NVIDIA Control Panel") && !onGpu.RestartPending, "on the GPU: says UnhobbleX only shows and records and where to change it");
            Check(onGpu.Step(1) == PhysMode.Gpu && onGpu.Step(-1) == PhysMode.Gpu, "on the GPU the keys have nowhere to go");
            var settingNowCpu = ModeView.From(true, true, game, 1, 0, status, null, 0, gpu, false);
            Check(settingNowCpu.Selected == PhysMode.Gpu && settingNowCpu.RestartPending && settingNowCpu.Note.Contains("restart the game"), "the game's own report wins; a CPU setting waits for a restart");
        }
        // RTX 50 (Blackwell): NVIDIA's driver 591.44 runs GPU PhysX only for its list of games; every older card runs them all
        foreach (string card in new[] { "NVIDIA GeForce RTX 5050", "NVIDIA GeForce RTX 5060 Ti", "NVIDIA GeForce RTX 5070", "NVIDIA GeForce RTX 5080", "NVIDIA GeForce RTX 5090" })
        {
            Check(GpuPhysXSupport.IsBlackwell(card), card + " is Blackwell");
            foreach (string listed in new[] { "ArkhamCity", "BL2", "Mafia2", "Metro2033", "MetroLL", "ME" })
                Check(GpuPhysXSupport.CanRun(card, listed), card + " runs " + listed + " on the GPU");
            foreach (string unlisted in new[] { "Cryo", "Mafia2Demo", "Arkham" })
                Check(!GpuPhysXSupport.CanRun(card, unlisted), card + " does not run " + unlisted + " on the GPU");
        }
        foreach (string card in new[] { "NVIDIA GeForce RTX 3090", "NVIDIA GeForce RTX 4090", "NVIDIA GeForce GTX 1080 Ti", "NVIDIA GeForce RTX 3050", null })
        {
            Check(!GpuPhysXSupport.IsBlackwell(card), (card ?? "(no card name)") + " is not Blackwell");
            foreach (string any in new[] { "ArkhamCity", "BL2", "Mafia2", "Metro2033", "MetroLL", "ME", "Cryo", "Mafia2Demo", "Arkham" })
                Check(GpuPhysXSupport.CanRun(card, any), (card ?? "(no card name)") + " runs " + any + " on the GPU");
        }
        var blackwellCpuGame = ModeView.From(true, true, GameId.Cryostasis, 1, 0, 0, null, 0, Processor.Known, true, -1, "NVIDIA GeForce RTX 5080");
        Check(!blackwellCpuGame.OnGpu && blackwellCpuGame.Offers(PhysMode.Exact) && blackwellCpuGame.Note.Contains("RTX 50-series") && blackwellCpuGame.Note.Contains("UnhobbleX works here"),
              "RTX 50 with the setting on GPU and a game outside NVIDIA's list: the CPU modes, with the reason");
        var blackwellGpuGame = ModeView.From(true, false, GameId.ArkhamCity, 1, 0, 0, null, 0, Processor.Known | Processor.Gpu, true, -1, "NVIDIA GeForce RTX 5080");
        Check(blackwellGpuGame.OnGpu && blackwellGpuGame.Selected == PhysMode.Gpu && blackwellGpuGame.Choices.Count == 1 && !blackwellGpuGame.RestartPending, "RTX 50 with a listed game that really got the GPU: GPU PhysX, no warning");
        int en, ef, pmx; ModeView.Request(PhysMode.Gpu, out en, out ef, out pmx);
        Check(en == 0 && ef == 0 && pmx == 0, "GPU PhysX keeps the CPU hooks off");
        var unknown = ModeView.From(true, true, GameId.Metro, 1, 0, 0, null, 0, 0, true, -1);
        Check(!unknown.OnGpu && !unknown.Offers(PhysMode.Gpu) && !unknown.Note.Contains("created its PhysX"), "an older loader (no processor report) is read as CPU without claims");
    }

    static int Main()
    {
        foreach (int game in new[] { GameId.Metro, GameId.Borderlands2, GameId.Arkham, GameId.ArkhamCity, GameId.Mafia2, GameId.MirrorsEdge, GameId.Cryostasis, GameId.Alice })
        foreach (int status in new[] { EffectsStatus.Absent, EffectsStatus.Ready, EffectsStatus.Active, EffectsStatus.Failed })
        foreach (int mode in new[] { 0, 1, 2, 3 }) {
            bool enhanced = ModeView.OffersEnhanced(game, status), proMax = enhanced && ModeView.OffersProMax(game);
            var view = ModeView.From(true, true, game, mode == 0 ? 0 : 1, mode >= 2 ? 1 : 0, status, null, mode == 3 ? 1 : 0);
            int selected = mode == 0 ? 0 : mode == 3 && proMax ? 3 : mode >= 2 && enhanced ? 2 : 1;
            Check((int)view.Step(1) == Math.Min(proMax ? 3 : enhanced ? 2 : 1, selected + 1), "F6 advances only to an available mode");
            Check((int)view.Step(-1) == Math.Max(0, selected - 1), "F5 retreats and stops at Off");
        }
        Check(ModeView.From(false, false, 0, 0, 0, 0, null).Step(1) == PhysMode.Off, "no game: hotkeys do nothing");
        TestEveryCombination(); TestRequest(); TestSameSwitch(); TestOnlyNumbersChanged(); TestTelemetry(); TestWording(); TestProtocolDrift(); TestGpu();
        var me = ModeView.From(true, true, GameId.MirrorsEdge, 1, 1, EffectsStatus.Active, Sample());
        Check(me.Offers(PhysMode.Enhanced) && me.Selected == PhysMode.Enhanced && me.Note.Contains("stock effects and particle budgets") && !me.Note.Contains("barges"), "Mirror's Edge Enhanced keeps stock effects and budgets");
        var meMax = ModeView.From(true, true, GameId.MirrorsEdge, 1, 1, EffectsStatus.Active, null, 1);
        Check(meMax.Selected == PhysMode.ProMax && meMax.Note.Contains("no-clip") && meMax.Step(1) == PhysMode.ProMax && meMax.Step(-1) == PhysMode.Enhanced, "Mirror's Edge Pro Max: flight note, top of the switch, F5 to Enhanced");
        Check(ModeView.OffersProMax(GameId.Borderlands2) && !ModeView.OffersProMax(GameId.Mafia2) && !ModeView.OffersProMax(GameId.Metro) && ModeView.OffersProMax(GameId.MirrorsEdge), "Pro Max: Mirror's Edge and Borderlands 2");
        Check(!me.Note.Contains("goo") && !me.Note.Contains("50 FPS"), "Mirror's Edge does not advertise BL2 telemetry or an unimplemented frame target");
        var arkham = ModeView.From(true, true, GameId.Arkham, 1, 1, EffectsStatus.Active, Sample());
        Check(arkham.Offers(PhysMode.Enhanced) && arkham.Selected == PhysMode.Enhanced && arkham.Note.Contains("adaptive cloth"), "Arkham exposes its native cloth preview");
        Check(!arkham.Note.Contains("goo") && !arkham.Note.Contains("debris") && !arkham.Note.Contains("50 FPS"), "Arkham does not advertise other games' effects");
        Check(!ModeView.OffersEnhanced(GameId.Arkham, EffectsStatus.Absent) && !ModeView.OffersEnhanced(GameId.Arkham, EffectsStatus.Failed), "Arkham requires validated native capability");
        foreach (int batman in new[] { GameId.Arkham, GameId.ArkhamCity }) {
            var top = ModeView.From(true, true, batman, 1, 1, EffectsStatus.Active, null, 1);
            Check(!top.Offers(PhysMode.ProMax) && top.Selected == PhysMode.Enhanced && top.Step(1) == PhysMode.Enhanced,
                  "Both Batman games stop at UnhobbleX+ even with a stale Max request");
        }
        var city = ModeView.From(true, true, GameId.ArkhamCity, 1, 1, EffectsStatus.Active, Sample());
        Check(city.Offers(PhysMode.Enhanced) && city.Selected == PhysMode.Enhanced && city.Note.Contains("experimental") && city.Note.Contains("dense smoke") && city.Note.Contains("reduces cloth update frequency when frame rate allows") && city.Note.Contains("gameplay can change"), "Arkham City explains the experimental smoke, cloth and gameplay changes");
        Check(!ModeView.OffersEnhanced(GameId.ArkhamCity, EffectsStatus.Absent) && !ModeView.OffersEnhanced(GameId.ArkhamCity, EffectsStatus.Failed) && !ModeView.OffersProMax(GameId.ArkhamCity), "Arkham City requires a ready cloth hook and does not offer Max");
        var alice = ModeView.From(true, true, GameId.Alice, 1, 1, EffectsStatus.Ready, null, 1);
        Check(alice.Offers(PhysMode.Enhanced) && alice.Selected == PhysMode.Enhanced && !alice.Offers(PhysMode.ProMax) && alice.Note.Contains("black goo") && alice.Note.Contains("unified physics core") && alice.Note.Contains("30 FPS limit"), "Alice offers UnhobbleX+ for the frame rate and the goo, and names the switch the goo needs");
        Check(!ModeView.OffersEnhanced(GameId.Alice, EffectsStatus.Absent), "Alice without its createFluid hook stops at UnhobbleX");
        Console.WriteLine(failed == 0 ? "mode_switch_test: " + checks + " checks passed" : "mode_switch_test: " + failed + " of " + checks + " checks FAILED");
        return failed == 0 ? 0 : 1;
    }
}
