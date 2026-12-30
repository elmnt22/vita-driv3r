// SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
using System; using System.Collections.Generic; using System.IO; using System.Linq; using System.Text;
/// Checks a game folder against a list of names, sizes and CRC-32 sums. For ports whose game files go to the Vita as they are.
/// LIST: one file a line, GROUP|NAME|SIZE|CRC. The same group and name again: another original print of that file, just as good. What matched is noted in the work folder (name, size, date), so the next check is quick.
class Entry { public string Group, Name; public long Size; public uint Crc; public string Path; public Entry Or; /* the print that was found, after Check */ public Entry Is; public Entry Fits(long size) { for (Entry e = this; e != null; e = e.Or) if (e.Size == size) return e; return null; } }
class FileList {
    public readonly List<Entry> All = new List<Entry>(); readonly string book; readonly HashSet<string> good = new HashSet<string>();
    public FileList(string list, string work) {
        Dictionary<string, Entry> at = new Dictionary<string, Entry>(); foreach (string l in File.ReadAllLines(list, Encoding.UTF8)) { string[] a = l.Split('|'); if (a.Length != 4) continue; Entry n = new Entry { Group = a[0], Name = a[1], Size = long.Parse(a[2]), Crc = Convert.ToUInt32(a[3], 16) }, o; if (at.TryGetValue(a[0] + "|" + a[1], out o)) { n.Or = o.Or; o.Or = n; } else { at[a[0] + "|" + a[1]] = n; All.Add(n); } }
        if (work != "") { Directory.CreateDirectory(work); book = System.IO.Path.Combine(work, "checked.txt"); if (File.Exists(book)) foreach (string l in File.ReadAllLines(book, Encoding.UTF8)) good.Add(l); }
    }
    static string Stamp(uint crc, FileInfo f) { return f.FullName.ToLowerInvariant() + "|" + f.Length + "|" + f.LastWriteTimeUtc.Ticks + "|" + crc.ToString("x8"); }
    /// missing: not there; other: another size or content
    public void Check(string folder, IEnumerable<Entry> what, List<Entry> missing, List<Entry> other, Action<long> read) {
        byte[] b = new byte[1 << 20]; StreamWriter w = book == null ? null : new StreamWriter(book, true, new UTF8Encoding(false));
        try { foreach (Entry e in what) {
            e.Path = System.IO.Path.Combine(folder, e.Name.Replace('/', '\\')); FileInfo f = new FileInfo(e.Path); if (!f.Exists) { missing.Add(e); read(e.Size); continue; } Entry fit = e.Fits(f.Length); if (fit == null) { other.Add(e); read(e.Size); continue; }
            // several prints can have the same size: compare with every one of them
            Entry known = null; for (Entry k = e; k != null && known == null; k = k.Or) if (k.Size == f.Length && good.Contains(Stamp(k.Crc, f))) known = k; if (known != null) { e.Is = known; read(e.Size); continue; }
            uint c = 0; int n; using (FileStream i = new FileStream(e.Path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1 << 16, FileOptions.SequentialScan)) while ((n = i.Read(b, 0, b.Length)) > 0) { c = Crc.Add(c, b, n); read(n); }
            for (Entry k = e; k != null; k = k.Or) if (k.Size == f.Length && k.Crc == c) { e.Is = k; break; } if (e.Is == null) other.Add(e); else if (w != null) { string s = Stamp(c, f); good.Add(s); w.WriteLine(s); }
        } } finally { if (w != null) w.Dispose(); }
    }
    public static string Names(List<Entry> l) { return string.Join(", ", l.Take(3).Select(e => e.Name).ToArray()) + (l.Count > 3 ? " and " + (l.Count - 3) + " more" : ""); }
}
