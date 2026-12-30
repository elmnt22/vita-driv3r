// SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
using System; using System.Collections.Generic; using System.Globalization; using System.IO; using System.Linq; using System.Text;
/// Driv3r in the prep window's line format (LINE_FORMAT.md). The exe must be one of the two the port knows (disc_exe.c), every file there; other contents are only a warning. Nothing is converted.
static class Driv3r {
    static string here = AppDomain.CurrentDomain.BaseDirectory, game = "", work = "";
    static void Say(string l) { Console.Out.Write(l + "\n"); Console.Out.Flush(); }
    static string T(string s) { return s.Replace('|', '/'); }
    static int Main(string[] a) { Console.OutputEncoding = new UTF8Encoding(false); string verb = a.Length > 0 ? a[0] : ""; for (int i = 1; i + 1 < a.Length; i += 2) if (a[i] == "--game") game = a[i + 1].TrimEnd('\\', '/'); else if (a[i] == "--work") work = a[i + 1]; return verb == "check" ? Check() : verb == "run" ? Run() : 2; }
    const long Updated = 13324288; /* what the European Update puts in its place: another build, which the port can't use */
    /// The exe the port takes to the card: the folder's own, or, where the update has replaced that one, an original the player kept (see Kept). Its place is in Entry.Path.
    static bool Exe(FileList l) {
        Entry e = l.All.First(x => x.Name == "Driv3r.exe"); string p = game + "\\Driv3r.exe"; if (!File.Exists(p)) { Say("@bad Driv3r.exe isn't in this folder|Choose the folder the game is installed in: Driv3r.exe, Cities, FMV and Vehicles are in it."); return false; }
        List<Entry> m = new List<Entry>(), o = new List<Entry>(); try { l.Check(game, new[] { e }, m, o, delegate { }); } catch (IOException) { Say("@bad Driv3r.exe can't be read|Close the game if it is running, then check again."); return false; }
        if (e.Is != null) { Say("@good Right version|PC, European version 1.0" + (e.Is == e ? "" : ", as the disc installs it")); return true; }
        long s = new FileInfo(p).Length; string kept = Kept(e);
        if (kept != null) { e.Path = kept; Say("@good Right version, from a copy you kept|The Driv3r.exe in the game folder is another version. The tool uses the original 1.0 file instead: " + T(kept)); return true; }
        if (s == Updated) Say("@bad The European Update has replaced your Driv3r.exe|The port can't use the updated one, only the original. The easiest way: install the game again from the disc, without the update, and choose that folder. The update isn't needed. If you still have the original Driv3r.exe, you can also copy it into this folder as Driv3r 1.0.exe and check again.");
        else Say("@bad This version of Driv3r.exe isn't supported|The port works only with the PC version 1.0 from Europe. " + (e.Fits(s) != null ? "Yours has the right size but other contents." : "Its Driv3r.exe has " + Sizes(e) + " bytes, yours has " + N(s) + ".")); return false;
    }
    static string Sizes(Entry e) { List<string> n = new List<string>(); for (Entry k = e; k != null; k = k.Or) n.Add(N(k.Size)); return string.Join(" or ", n.ToArray()); }
    /// An original exe the player kept: any file in the game folder, or Driv3r.exe in a folder inside it or beside it. Only files of the right size are read.
    static string Kept(Entry e) {
        List<string> at = new List<string>(); try { at.AddRange(Directory.GetFiles(game).OrderBy(x => x, StringComparer.OrdinalIgnoreCase)); } catch (Exception x) { if (!(x is IOException || x is UnauthorizedAccessException)) throw; }
        foreach (string d in new[] { game, game.Length < 3 ? null : Path.GetDirectoryName(Path.GetFullPath(game)) }) if (d != null) try { foreach (string q in Directory.GetDirectories(d).OrderBy(x => x, StringComparer.OrdinalIgnoreCase)) at.Add(q + "\\Driv3r.exe"); } catch (Exception x) { if (!(x is IOException || x is UnauthorizedAccessException)) throw; }
        foreach (string f in at) try { FileInfo i = new FileInfo(f); if (!i.Exists || e.Fits(i.Length) == null) continue; uint c = Sum(f); for (Entry k = e; k != null; k = k.Or) if (k.Size == i.Length && k.Crc == c) { e.Is = k; return i.FullName; } } catch (Exception x) { if (!(x is IOException || x is UnauthorizedAccessException)) throw; }
        return null;
    }
    static uint Sum(string f) { byte[] b = new byte[1 << 20]; uint c = 0; int n; using (FileStream i = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) while ((n = i.Read(b, 0, b.Length)) > 0) c = Crc.Add(c, b, n); return c; }
    static string N(long n) { return n.ToString("N0", CultureInfo.InvariantCulture); }
    static int Check() {
        FileList l = new FileList(here + "files.txt", work); if (!Exe(l)) return 1; double all = l.All.Sum(e => e.Size), done = 0; int last = -1; List<Entry> missing = new List<Entry>(), other = new List<Entry>();
        try { l.Check(game, l.All.Where(e => e.Name != "Driv3r.exe"), missing, other, delegate(long n) { done += n; int p = (int)(done / all * 200); if (p != last) { last = p; Say("@part 1 " + Math.Min(1, done / all).ToString("0.000", CultureInfo.InvariantCulture)); } }); }
        catch (IOException e) { Say("@bad A game file can't be read|Close the game if it is running, then check again. If it happens again, the drive may be damaged. (" + T(e.Message) + ")"); return 1; }
        if (missing.Count > 0) { Say("@bad " + missing.Count + (missing.Count == 1 ? " game file is" : " game files are") + " missing|" + T(FileList.Names(missing)) + ". Install the game again, in full, then check again."); return 1; }
        if (other.Count > 0) Say("@warn " + other.Count + (other.Count == 1 ? " file differs" : " files differ") + " from the tested version|" + T(FileList.Names(other)) + ". That can be a mod or a damaged file. You can go on, but if the game doesn't work, install it again without mods.");
        else Say("@good All " + N(l.All.Count) + " game files are there and whole");
        // files.txt: first line of a name = 1.0, second = after the European Update; for Driv3r.exe: the second = as the disc installs it
        List<Entry> two = l.All.Where(e => e.Name != "Driv3r.exe" && e.Or != null && e.Is != null).ToList(); int old = two.Count(e => e.Is == e), now = two.Count - old;
        if (old > 0 && now > 0) Say("@warn The European Update is only half installed|Some files are from before it, some from after. Install the update again."); else if (old > 0) Say("@good Without the European Update|That's fine: the update is optional, and you can go on."); else if (now > 0) Say("@good The European Update is installed");
        Say("@card " + (int)(l.All.Sum(e => new FileInfo(e.Path ?? Path.Combine(game, e.Name)).Length) / 1e6 + l.All.Count * .02)); Say("@done"); return 0;
    }
    static int Run() {
        FileList l = new FileList(here + "files.txt", work); if (!Exe(l)) return 1; foreach (Entry e in l.All) { string p = e.Name == "Driv3r.exe" ? e.Path : Path.Combine(game, e.Name.Replace('/', '\\')); if (!File.Exists(p)) { Say("@bad A game file is missing|" + T(e.Name) + ". Check the game again."); return 1; } Say("@copy " + p + "|" + e.Name); }
        Say("@done"); return 0;
    }
}
