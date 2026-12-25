// Overlay.cs - the panel's side of the in-game overlay switch (loader/par_overlay_gfx.c, docs/OVERLAY.md).  Pure logic, no controls: what the switch shows for the values
// in the control block, and how the startup default is stored in par_overlay.txt.  Compiled with the panel, and on its own by minisim/overlay_config_test.cs.
// Keep this C# 5 compatible like the rest of the panel (the build uses the compiler that ships with .NET Framework 4).
using System;
using System.IO;
using System.Text;

namespace UnhobbleX
{
    // ParCtl.overlay_status (loader/par_ctl.h): PC_OVL_SUPPORTED | code.  A loader from before the overlay existed leaves the whole word 0.
    static class OvlStatus
    {
        public const int Supported = 0x100, Waiting = 0, Active = 1, NoDxgi = 2, NoFps = 3, Failed = 4, NoHook = 5, NoApi = 6;
    }

    // Where the overlay sits: ParCtl.overlay_pos (0x138, both sides write it) and the words of par_overlay.txt (loader/par_overlay.h OVL_POS_*, par_overlay_state.h).  A position is two numbers,
    // x (across) and y (down), in permille (0..1000) of the room the card has on that axis: 0 is against the left / top margin, 1000 against the right / bottom margin, 500 centred.  The eight
    // anchors are the corners and the middle of each edge; anything else is a free position.  One word in the block, so the loader never reads the x of one position with the y of another.
    static class OvlPos
    {
        public const uint Set = 0x80000000u;               // the word is a position (0 = a loader without positions)
        public const int Max = 1000, Slack = 25;           // Slack: how near (permille, each axis) counts as being at an anchor
        public const int TL = 0, TR = 1, BL = 2, BR = 3, TM = 4, BM = 5, ML = 6, MR = 7, Count = 8;      // the loader's OVL_POS_*
        static readonly int[] AX = { 0, Max, 0, Max, Max / 2, Max / 2, 0, Max }, AY = { 0, 0, Max, Max, 0, Max, Max / 2, Max / 2 };
        static readonly string[] Words = { "tl", "tr", "bl", "br", "tm", "bm", "ml", "mr" };
        static readonly string[] Names = { "Top-left", "Top-right", "Bottom-left", "Bottom-right", "Top middle", "Bottom middle", "Left side", "Right side" };
        static readonly int[] Clockwise = { TL, TM, TR, MR, BR, BM, BL, ML };      // the in-game key's order

        public static int Clamp(int v) { return v < 0 ? 0 : (v > Max ? Max : v); }
        public static uint Pack(int x, int y) { return Set | ((uint)Clamp(y) << 16) | (uint)Clamp(x); }
        // false for anything that is not a position: 0, a word without the set bit, a coordinate beyond 1000
        public static bool TryUnpack(uint w, out int x, out int y)
        {
            x = (int)(w & 0xFFFFu); y = (int)((w >> 16) & 0x7FFFu);
            bool ok = (w & Set) != 0 && x <= Max && y <= Max;
            if (!ok) { x = 0; y = 0; }
            return ok;
        }

        public static void Anchor(int i, out int x, out int y) { if (i < 0 || i >= Count) i = TL; x = AX[i]; y = AY[i]; }
        public static string AnchorName(int i) { return Names[i < 0 || i >= Count ? TL : i]; }
        // the anchor the position is at, within the slack (-1: a free position)
        public static int Match(int x, int y)
        {
            for (int i = 0; i < Count; i++) if (Math.Abs(x - AX[i]) <= Slack && Math.Abs(y - AY[i]) <= Slack) return i;
            return -1;
        }
        static int Exact(int x, int y) { for (int i = 0; i < Count; i++) if (x == AX[i] && y == AY[i]) return i; return -1; }

        // "Top-left" ... "Right side", "Centre", else "42% across, 60% down" (as the loader's log says it)
        public static string Name(int x, int y)
        {
            int at = Match(x, y);
            if (at >= 0) return Names[at];
            if (Math.Abs(x - Max / 2) <= Slack && Math.Abs(y - Max / 2) <= Slack) return "Centre";
            return (Clamp(x) + 5) / 10 + "% across, " + (Clamp(y) + 5) / 10 + "% down";
        }

        // The picker's snapping: within `tolerance` of an edge or of the middle on one axis, that axis goes exactly there, so that the corners, the edge middles and the lines through the
        // middle are easy to hit and anything between stays free.
        public static int Snap(int v, int tolerance)
        {
            v = Clamp(v);
            if (v <= tolerance) return 0;
            if (v >= Max - tolerance) return Max;
            if (Math.Abs(v - Max / 2) <= tolerance) return Max / 2;
            return v;
        }

        // The next place round the screen for the in-game key (loader ovl_pos_next): clockwise from an anchor, the nearest anchor first from a free position.
        public static void Next(int x, int y, out int nx, out int ny)
        {
            int at = Match(x, y), target = TL;
            if (at >= 0) target = Clockwise[(Array.IndexOf(Clockwise, at) + 1) % Count];
            else
            {
                long best = -1;
                foreach (int a in Clockwise)
                {
                    long dx = x - AX[a], dy = y - AY[a], d = dx * dx + dy * dy;
                    if (best < 0 || d < best) { best = d; target = a; }
                }
            }
            Anchor(target, out nx, out ny);
        }

        // The words that put the card there in par_overlay.txt: "pos=tr" for an anchor, "pos=center" for the middle, else "x=37.5 y=60" (percent, decimals only when needed).
        public static string FileWords(int x, int y)
        {
            x = Clamp(x); y = Clamp(y);
            int at = Exact(x, y);
            if (at >= 0) return "pos=" + Words[at];
            if (x == Max / 2 && y == Max / 2) return "pos=center";
            return "x=" + Percent(x) + " y=" + Percent(y);
        }
        static string Percent(int permille) { return permille % 10 == 0 ? (permille / 10).ToString() : (permille / 10) + "." + (permille % 10); }
        public static bool IsDefault(string words) { return words == null || words == "pos=tl"; }

        // "tr", "bottom middle", "center", or "30,60" (percent across, down): the demo's --ovl-pos.  False when it is none of these.
        public static bool TryParse(string s, out int x, out int y)
        {
            x = 0; y = 0;
            if (string.IsNullOrEmpty(s)) return false;
            string t = s.Trim().ToLowerInvariant().Replace(" ", ""), word = t.Replace("-", "");      // (word: for the names, which have a hyphen in them; the numbers must keep their minus sign)
            for (int i = 0; i < Count; i++) if (word == Words[i] || word == Names[i].ToLowerInvariant().Replace("-", "").Replace(" ", "")) { Anchor(i, out x, out y); return true; }
            if (word == "center" || word == "centre" || word == "middle") { x = y = Max / 2; return true; }
            string[] p = t.Split(',');
            double dx, dy;
            if (p.Length == 2 && double.TryParse(p[0], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out dx)
                              && double.TryParse(p[1], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out dy)
                              && dx >= 0 && dx <= 100 && dy >= 0 && dy <= 100)
            { x = (int)Math.Round(dx * 10); y = (int)Math.Round(dy * 10); return true; }
            return false;
        }
    }

    // What the position picker shows for the values in the control block: whether it can be used, where the card is, and the line of text under it.
    sealed class OvlPosView
    {
        public bool Usable;                // the picker takes clicks and drags
        public int X, Y;                   // permille, as ParCtl.overlay_pos holds them (0, 0 while unknown)
        public string Caption = "";

        // connected: a game (or the demo) is connected.  overlayUsable: OverlayView.Usable (the overlay can work in that game).  word: ParCtl.overlay_pos.
        public static OvlPosView From(bool connected, bool overlayUsable, uint word)
        {
            var v = new OvlPosView();
            int x, y;
            bool known = OvlPos.TryUnpack(word, out x, out y);
            if (!connected) { v.Caption = "Position: available when a game is connected."; return v; }
            if (known) { v.X = x; v.Y = y; }
            if (!overlayUsable) { v.Caption = "Position: " + (known ? OvlPos.Name(x, y) + " (the overlay cannot be shown in this game)." : "not available."); return v; }
            if (!known) { v.Caption = "Position: this game’s loader is older than the panel and cannot move the overlay. Update it on the “Games / install…” page and restart the game."; return v; }
            v.Usable = true;
            v.Caption = "Position: " + OvlPos.Name(x, y);
            return v;
        }
    }

    // What the panel's overlay switch looks like for the values in the control block.
    sealed class OverlayView
    {
        public bool Usable;                // the check box can be clicked
        public bool On;                    // and is checked
        public bool Full;                  // on, and the full card (mode 2) rather than the simple one
        public bool Warn;                  // the hint reports a problem (shown in red)
        public string Hint = "";           // the sentences under the check box (not shown in the compact window)
        public string Tip = "";            // the short form, as a tool tip

        // connected: a game (or the demo) is connected.  mode / status: ParCtl.overlay_mode / overlay_status.  fpsState: ParCtl.fps_state (bit0 Direct3D 9 Present hooked,
        // bit1 DXGI hooked, bit4 par_nokeys.txt: the in-game hotkeys are off).  frames: ParCtl.frames_total (frames the counter has seen).
        public static OverlayView From(bool connected, int mode, int status, int fpsState, int frames)
        {
            var v = new OverlayView();
            string keys = (fpsState & 16) != 0 ? "" : " F8 toggles the overlay; F7 toggles full details.";
            v.Tip = "Shows the frame rate in a corner of the game." + keys;
            if (!connected)
            {
                v.Hint = "Shows the frame rate in a corner of the game (Direct3D 9, 10 and 11 games). Available when a game is connected.";
                return v;
            }
            // Only a status of exactly the shape SUPPORTED | code and a mode of 0, 1 or 2 is this protocol.  An older loader leaves both words 0 (or at whatever the block held), and a loader
            // built while 0xB8 / 0xBC held other counters (the BL2 workload counters were there before they moved to 0xC0) fills them with numbers: both are "an older loader".
            if ((status & OvlStatus.Supported) == 0 || (status & ~(OvlStatus.Supported | 0xFF)) != 0 || mode < 0 || mode > 2)
            {
                v.Hint = "This game runs an older loader, without the overlay switch. Update it on the “Games / install…” page and restart the game.";
                return v;
            }
            if ((status & 0xFF) > OvlStatus.NoApi)
            {
                v.Hint = "Not available: the loader reports an overlay state this panel does not know (0x" + (status & 0xFF).ToString("X") + "). Update the panel.";
                return v;
            }
            switch (status & 0xFF)
            {
                case OvlStatus.NoDxgi:
                    v.Hint = "Overlay unavailable: the game's render target format or multisampling is incompatible with D3D10/11 overlay hooks. See physx_loader.log for technical details.";
                    return v;
                case OvlStatus.NoFps:
                    v.Hint = "Not available: par_nofps.txt turns off the frame hooks the overlay needs. Delete that file and restart the game.";
                    return v;
                case OvlStatus.NoHook:
                    v.Hint = "Not available: the frame hook could not be installed on this system (see physx_loader.log)."; v.Warn = true;
                    return v;
                case OvlStatus.NoApi:
                    v.Hint = "Not available in this game: it renders with OpenGL, and the overlay draws with Direct3D only. The frame counter here works.";
                    return v;
                case OvlStatus.Failed:
                    v.Hint = "Switched off after an error in the game's Direct3D calls (details in physx_loader.log). Restart the game to try again."; v.Warn = true;
                    return v;
            }
            v.Usable = true; v.On = mode != 0; v.Full = mode == 2;
            if (!v.On) v.Hint = "Shows the frame rate in a corner of the game." + keys;
            else if ((status & 0xFF) == OvlStatus.Active) v.Hint = (v.Full ? "Showing in the game, full: the mode's info, the threads hauling the physics, CPU bars and the last physics steps." : "Showing in the game.") + keys;
            else if ((fpsState & 3) == 0) v.Hint = "On. It appears as soon as the frame counter is running (some seconds after the game starts rendering)." + keys;
            else if (frames == 0) v.Hint = "On. The frame counter has not seen a frame yet and the card needs one: the game may still be loading, or it presents in a way the counter does not see (it follows Direct3D 9, 10 and 11)." + keys;
            else v.Hint = "On. It appears with the game's next frame." + keys;
            return v;
        }
    }

    // par_overlay.txt, next to the loader: the overlay is on without it and when the file names no mode, a mode word in it says simple / full / off (loader/par_overlay.c ovl_parse_config).
    static class OverlayConfig
    {
        public const string FileName = "par_overlay.txt";
        const int LoaderMaxChars = 2000, LoaderMaxLine = 500;      // the loader reads the first 2047 bytes of the file and 511 characters of a line: a mode word beyond that would not count

        // the loader's separators; '#' starts a comment that runs to the end of the line
        static bool Sep(char c) { return c == ' ' || c == '\t' || c == '\r' || c == ',' || c == ';'; }
        static bool IsOn(string t) { return t == "1" || t == "2" || string.Equals(t, "simple", StringComparison.OrdinalIgnoreCase) || string.Equals(t, "full", StringComparison.OrdinalIgnoreCase); }
        static bool IsOff(string t) { return t == "0" || string.Equals(t, "off", StringComparison.OrdinalIgnoreCase); }
        static bool IsFull(string t) { return t == "2" || string.Equals(t, "full", StringComparison.OrdinalIgnoreCase); }
        public const int Off = 0, Simple = 1, Full = 2;      // the modes Save and WithMode take (the values of ParCtl.overlay_mode)
        const int Keep = -2;                                  // Rewrite: leave the mode word (and its absence) as it is

        // on: the first mode word becomes "simple" unless it already says on in some way (an existing "full" stays "full"); off: "off".
        public static string WithMode(string text, bool on) { return Rewrite(text, on ? -1 : Off, null); }
        // Off, Simple or Full: the first mode word says exactly that (a word that already does, such as "1" or "FULL", is kept as it is).
        public static string WithMode(string text, int mode) { return Rewrite(text, mode == Full ? Full : mode == Off ? Off : Simple, null); }
        // The position words (OvlPos.FileWords: "pos=tr" or "x=37.5 y=60") replace the file's own pos= / x= / y= words, the first one in place and the others dropped; with none in the file they go on a line
        // of their own at the end - unless they are the default place, top-left, which needs no word.  The mode word is left alone.
        public static string WithPosition(string text, string words) { return Rewrite(text, Keep, words); }

        static bool IsPosWord(string t)
        {
            return t.StartsWith("pos=", StringComparison.OrdinalIgnoreCase) || t.StartsWith("x=", StringComparison.OrdinalIgnoreCase) || t.StartsWith("y=", StringComparison.OrdinalIgnoreCase);
        }

        static string Word(string part, int mode)            // what the first mode word becomes (mode -1: on, whichever kind)
        {
            if (mode == Keep) return part;
            if (mode == Off) return IsOff(part) ? part : "off";
            if (mode == Full) return IsFull(part) ? part : "full";
            if (mode == Simple) return IsOn(part) && !IsFull(part) ? part : "simple";
            return IsOn(part) ? part : "simple";
        }

        // The text with its mode word set and, when `pos` is given, its position words.  The first mode word is changed in place, later ones are dropped (the last one would win in the loader), and when
        // there is none the word goes on a line of its own at the end.  Position words are handled the same way.  Options, comments and layout are kept.
        static string Rewrite(string text, int mode, string pos)
        {
            if (text == null) text = "";
            string bom = "";
            if (text.StartsWith("ï»¿", StringComparison.Ordinal)) { bom = text.Substring(0, 3); text = text.Substring(3); }   // a UTF-8 mark read as Latin-1: kept as it is
            string nl = text.IndexOf('\n') < 0 || text.IndexOf("\r\n", StringComparison.Ordinal) >= 0 ? "\r\n" : "\n";
            var sb = new StringBuilder(bom); bool placed = false, posPlaced = false;
            string[] lines = text.Split('\n');
            for (int li = 0; li < lines.Length; li++)
            {
                string line = lines[li], comment = "";
                int hash = line.IndexOf('#');
                if (hash >= 0) { comment = line.Substring(hash); line = line.Substring(0, hash); }
                int i = 0;
                while (i < line.Length)
                {
                    int j = i; bool sep = Sep(line[i]);
                    while (j < line.Length && Sep(line[j]) == sep) j++;
                    string part = line.Substring(i, j - i); i = j;
                    bool posWord = !sep && pos != null && IsPosWord(part);
                    if (posWord && !posPlaced) { posPlaced = true; sb.Append(pos); }
                    else if (sep || (!posWord && (mode == Keep || !(IsOn(part) || IsOff(part))))) sb.Append(part);     // (Keep: the mode words, however many, stay as they are)
                    else if (!posWord && !placed) { placed = true; sb.Append(Word(part, mode)); }
                    else if (sb.Length > 0 && (sb[sb.Length - 1] == ' ' || sb[sb.Length - 1] == '\t')) sb.Length--;      // a repeated mode or position word goes, with the space before it
                }
                sb.Append(comment);
                if (li < lines.Length - 1) sb.Append('\n');
            }
            if (pos != null && !posPlaced && !OvlPos.IsDefault(pos))
            {
                if (sb.Length > bom.Length && sb[sb.Length - 1] != '\n') sb.Append(nl);
                sb.Append(pos).Append(nl);
            }
            if (!placed && mode != Keep)
            {
                if (sb.Length > bom.Length && sb[sb.Length - 1] != '\n') sb.Append(nl);
                sb.Append(Word("", mode)).Append(nl);
            }
            return sb.ToString();
        }

        // Why a text cannot be edited safely (null when it can): the loader would not see a mode word placed beyond what it reads (checked on the bytes that would be written).
        static string TooLong(string text, Encoding enc)
        {
            if (enc.GetByteCount(text) > LoaderMaxChars) return FileName + " is longer than the 2 KB the loader reads. Shorten it first.";
            foreach (string line in text.Split('\n')) if (enc.GetByteCount(line) > LoaderMaxLine) return FileName + " has a line longer than the loader reads (about 500 characters). Shorten it first.";
            return null;
        }

        // Stores the mode in par_overlay.txt in `dir` (the loader's folder), keeping what else is in the file.  Without a file the simple card is the default and needs none.
        // The file is handled as bytes (Latin-1) so that everything in it except the mode word comes back unchanged, also a UTF-8 mark and any non-ASCII comment; a UTF-16 file
        // (PowerShell's > writes one) is read as such and written back as plain text, the only kind the loader reads reliably; a file with other binary content is left alone.
        // The new content goes into a temporary file first and replaces the old one in one step.  Returns null on success, otherwise what went wrong.
        public static string Save(string dir, bool on) { return Save(dir, on ? -1 : Off, null); }
        public static string Save(string dir, int mode) { return Save(dir, mode, null); }
        // Off, Simple or Full (-1: on, keeping a "full" the file has); positionWords: OvlPos.FileWords, or null to leave the file's position alone.
        public static string Save(string dir, int mode, string positionWords)
        {
            string tmp = null;
            try
            {
                string path = Path.Combine(dir, FileName);
                bool exists = File.Exists(path);
                if (!exists && (mode == Simple || mode == -1) && OvlPos.IsDefault(positionWords)) return null;
                Encoding latin1 = Encoding.GetEncoding(28591), outEnc = latin1;
                string text;
                if (exists)
                {
                    byte[] raw = File.ReadAllBytes(path);
                    if (raw.Length >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) { text = Encoding.Unicode.GetString(raw, 2, raw.Length - 2); outEnc = new UTF8Encoding(false); }
                    else if (raw.Length >= 2 && raw[0] == 0xFE && raw[1] == 0xFF) { text = Encoding.BigEndianUnicode.GetString(raw, 2, raw.Length - 2); outEnc = new UTF8Encoding(false); }
                    else if (Array.IndexOf(raw, (byte)0) >= 0) return FileName + " is not a plain text file (it contains binary data), so it was left alone.";
                    else
                    {
                        text = latin1.GetString(raw);
                        int eof = text.IndexOf('\u001A');                 // the loader reads the file in text mode, where Ctrl+Z (what "copy con" ends a file with) is the end of it: nothing after it counts
                        if (eof >= 0) text = text.Substring(0, eof);
                    }
                }
                else text = "# In-game overlay: simple, full or off, plus options such as pos=tr scale=1.5 (see docs/OVERLAY.md)\r\n";
                string next = Rewrite(text, mode < 0 ? -1 : mode, positionWords);
                string problem = TooLong(next, outEnc);
                if (problem != null) return problem;
                byte[] bytes = outEnc.GetBytes(next);
                tmp = path + ".tmp";
                File.WriteAllBytes(tmp, bytes);
                if (exists)
                {
                    try { File.Replace(tmp, path, null, true); }
                    catch (Exception) { File.WriteAllBytes(path, bytes); }          // where Replace is not possible (some volumes and shares, a scanner holding the new file): write in place after all
                }
                else File.Move(tmp, path);
                tmp = null;
                return null;
            }
            catch (Exception ex) { return ex.Message; }
            finally { if (tmp != null) { try { File.Delete(tmp); } catch (Exception) { } } }
        }
    }
}
