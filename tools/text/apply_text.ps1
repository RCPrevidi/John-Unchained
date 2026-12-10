param([string]$Game = '', [switch]$Undo, [string]$Out = '', [string]$Base = '', [string]$Tsv = '', [switch]$NoPause)
$ErrorActionPreference = 'Stop'
$src = @"
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Security.Cryptography;
using System.Text;

public class JuFail : Exception { public JuFail(string m) : base(m) {} }

public static class JuText {
    const int Align = 2048;
    const int NamesMax = 4 << 20;
    const long KeyHint = 0x2293500;

    static void Fail(string m) { throw new JuFail(m); }

    public static uint Joaat(string s) {
        uint h = 0;
        foreach (byte c in Encoding.GetEncoding(28591).GetBytes(s.ToLowerInvariant())) { h += c; h += h << 10; h ^= h >> 6; }
        h += h << 3; h ^= h >> 11; h += h << 15;
        return h;
    }
    static uint BE(byte[] b, int o) { return (uint)(b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]); }
    static void PutBE(byte[] b, int o, uint v) { b[o] = (byte)(v >> 24); b[o + 1] = (byte)(v >> 16); b[o + 2] = (byte)(v >> 8); b[o + 3] = (byte)v; }
    static uint LE(byte[] b, int o) { return BitConverter.ToUInt32(b, o); }

    // ---- the crypto: AES-256-ECB, 16 rounds, the key from the player's RDR.exe
    static byte[] Aes16(byte[] buf, byte[] key, bool enc) {
        using (var aes = new AesCryptoServiceProvider()) {
            aes.Mode = CipherMode.ECB; aes.Padding = PaddingMode.None; aes.KeySize = 256;
            int n = buf.Length / 16 * 16; byte[] b = new byte[n]; Buffer.BlockCopy(buf, 0, b, 0, n);
            using (var t = enc ? aes.CreateEncryptor(key, new byte[16]) : aes.CreateDecryptor(key, new byte[16])) {
                for (int r = 0; r < 16; r++) { byte[] o = new byte[n]; t.TransformBlock(b, 0, n, o, 0); b = o; }
            }
            return b;
        }
    }
    static bool KeyFits(byte[] exe, long off, byte[] blk, AesCryptoServiceProvider aes) {
        byte[] key = new byte[32]; Buffer.BlockCopy(exe, (int)off, key, 0, 32);
        byte[] b = (byte[])blk.Clone();
        using (var t = aes.CreateDecryptor(key, new byte[16])) {
            for (int r = 0; r < 16; r++) { byte[] o = new byte[16]; t.TransformBlock(b, 0, 16, o, 0); b = o; }
        }
        // the root folder record: name hash 0, a 0, b 0x80000001
        byte[] root = { 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0, 1 };
        for (int i = 0; i < 12; i++) if (b[i] != root[i]) return false;
        return true;
    }
    static byte[] FindKey(string exePath, byte[] firstBlock) {
        byte[] exe = File.ReadAllBytes(exePath);
        using (var aes = new AesCryptoServiceProvider()) {
            aes.Mode = CipherMode.ECB; aes.Padding = PaddingMode.None; aes.KeySize = 256;
            long found = -1;
            if (KeyHint + 32 <= exe.Length && KeyFits(exe, KeyHint, firstBlock, aes)) found = KeyHint;
            if (found < 0) {
                Console.WriteLine("Finding the game's archive key in RDR.exe (up to about a minute)...");
                bool[] seen = new bool[256];
                for (long off = 0; off + 32 <= exe.Length && found < 0; off += 4) {
                    Array.Clear(seen, 0, 256); int distinct = 0;
                    for (int i = 0; i < 32; i++) { int v = exe[off + i]; if (!seen[v]) { seen[v] = true; distinct++; } }
                    if (distinct >= 24 && KeyFits(exe, off, firstBlock, aes)) found = off;
                }
            }
            if (found < 0) Fail("The archive key was not found in RDR.exe.");
            byte[] key = new byte[32]; Buffer.BlockCopy(exe, (int)found, key, 0, 32);
            return key;
        }
    }

    // ---- the archive (RPF6): header, table, names
    class Arc {
        public int N; public long NamesAt; public byte[] Enc; public byte[] Toc; public uint[][] Raw; public Dictionary<uint, string> Names;
    }
    static Arc Read(string path, byte[] key, out byte[] firstBlock) {
        var a = new Arc();
        using (var f = File.OpenRead(path)) {
            byte[] h = new byte[16]; f.Read(h, 0, 16);
            if (h[0] != 'R' || h[1] != 'P' || h[2] != 'F' || h[3] != '6') Fail(path + ": not an RPF6 archive");
            a.N = (int)BE(h, 4); a.NamesAt = (long)BE(h, 8) * 8;
            if (BE(h, 12) != 0xfffffffd) Fail(path + ": not an encrypted archive");
            int tl = (a.N * 20 + 15) / 16 * 16;
            a.Enc = new byte[tl]; f.Read(a.Enc, 0, tl);
            firstBlock = new byte[16]; Buffer.BlockCopy(a.Enc, 0, firstBlock, 0, 16);
            if (key == null) return a;
            long nl = Math.Min(NamesMax, f.Length - a.NamesAt) / 16 * 16;
            byte[] nm = new byte[nl]; f.Position = a.NamesAt; f.Read(nm, 0, (int)nl);
            a.Toc = Aes16(a.Enc, key, false);
            a.Raw = new uint[a.N][];
            for (int i = 0; i < a.N; i++) a.Raw[i] = new uint[] { BE(a.Toc, 20 * i), BE(a.Toc, 20 * i + 4), BE(a.Toc, 20 * i + 8), BE(a.Toc, 20 * i + 12), BE(a.Toc, 20 * i + 16) };
            if (a.Raw[0][0] != 0 || a.Raw[0][1] != 0 || a.Raw[0][2] != 0x80000001) Fail("the archive table did not decrypt (wrong key)");
            byte[] names = Aes16(nm, key, false);
            a.Names = new Dictionary<uint, string>();
            int s = 0;
            for (int i = 0; i < names.Length; i++) {
                byte c = names[i];
                if (c == 0) {
                    int len = i - s;
                    if (len >= 1 && len <= 255) { string n = Encoding.ASCII.GetString(names, s, len); a.Names[Joaat(n)] = n; }
                    s = i + 1;
                } else if (c < 0x20 || c > 0x7e) { s = i + 1; }
            }
        }
        return a;
    }
    static int FindEntry(Arc a, string want) {
        var hits = new List<int>();
        Walk(a, 0, "", want.ToLowerInvariant(), hits);
        if (hits.Count != 1) Fail(want + ": " + hits.Count + " entries in the archive, need exactly one");
        return hits[0];
    }
    static void Walk(Arc a, int i, string prefix, string want, List<int> hits) {
        uint[] r = a.Raw[i];
        string name; if (!a.Names.TryGetValue(r[0], out name)) name = "#" + r[0].ToString("x8");
        if ((r[2] & 0x80000000) != 0) {
            int first = (int)(r[2] & 0x7fffffff);
            for (int j = first; j < first + (int)r[3] && j < a.N; j++) Walk(a, j, i != 0 ? prefix + name + "/" : "", want, hits);
        } else if ((prefix + name).ToLowerInvariant() == want) hits.Add(i);
    }

    // ---- the string table (.strtbl): u32 nlang, u32 offset[nlang], u32 512, u32 nkeys, keys; per language a block of
    //      entries: u32 hash (joaat of the key), 6 fixed bytes, u32 nchars (NUL included), UTF-16LE text, 10 fixed bytes
    static Dictionary<uint, int[]>[] ParseTable(byte[] t, out uint[] offs) {
        int n = (int)LE(t, 0);
        offs = new uint[n];
        for (int i = 0; i < n; i++) offs[i] = LE(t, 4 + 4 * i);
        var ends = new SortedSet<uint>(offs); ends.Add((uint)t.Length);
        var blocks = new Dictionary<uint, int[]>[n];
        for (int b = 0; b < n; b++) {
            uint end = 0; foreach (uint e in ends) if (e > offs[b]) { end = e; break; }
            int cnt = (int)LE(t, (int)offs[b]); int q = (int)offs[b] + 4;
            var ents = new Dictionary<uint, int[]>();
            for (int k = 0; k < cnt; k++) {
                uint h = LE(t, q); int nc = (int)LE(t, q + 10);
                ents[h] = new int[] { q, nc };
                q += 14 + 2 * nc + 10;
            }
            if (q != end) Fail("a string table has an unknown layout (it does not parse exactly)");
            blocks[b] = ents;
        }
        return blocks;
    }
    static byte[] SetText(byte[] t, int block, string key, string text) {
        uint[] offs; var blocks = ParseTable(t, out offs);
        int[] e; if (!blocks[block].TryGetValue(Joaat(key), out e)) Fail(key + ": not in this table");
        int q = e[0], nc = e[1];
        byte[] enc = Encoding.Unicode.GetBytes(text + "\0");
        int tail = q + 14 + 2 * nc;
        byte[] o = new byte[q + 14 + enc.Length + (t.Length - tail)];
        Buffer.BlockCopy(t, 0, o, 0, q + 10);
        BitConverter.GetBytes((uint)(text.Length + 1)).CopyTo(o, q + 10);
        Buffer.BlockCopy(enc, 0, o, q + 14, enc.Length);
        Buffer.BlockCopy(t, tail, o, q + 14 + enc.Length, t.Length - tail);
        int delta = enc.Length - 2 * nc;
        for (int i = 0; i < offs.Length; i++)
            if (offs[i] > offs[block]) BitConverter.GetBytes((uint)(offs[i] + delta)).CopyTo(o, 4 + 4 * i);
        return o;
    }

    static bool GameRunning() { return Process.GetProcessesByName("RDR").Length > 0; }
    static string Sha(string path) {
        using (var s = SHA256.Create()) using (var f = File.OpenRead(path)) return BitConverter.ToString(s.ComputeHash(f)).Replace("-", "").ToLowerInvariant();
    }
    // the marker: "sha256=<hex>" of the file this script wrote. Its file still that one = ours (a rerun rebuilds from the
    // backup); changed since (a game update, another mod) = theirs now
    static bool StillOurs(string outp, string mark) {
        if (!File.Exists(mark) || !File.Exists(outp)) return false;
        foreach (string l in File.ReadAllLines(mark)) if (l.StartsWith("sha256=")) return l.Substring(7).Trim() == Sha(outp);
        return false;
    }

    public static int Run(string game, string tsv, string outPath, string basePath, bool undo) {
        try { return RunInner(game, tsv, outPath, basePath, undo); }
        catch (JuFail f) { Console.WriteLine("STOPPED: " + f.Message); return 1; }
        catch (Exception e) { Console.WriteLine("STOPPED (an error, nothing installed): " + e.Message); return 2; }
    }
    static int RunInner(string game, string tsv, string outPath, string basePath, bool undo) {
        string exe = Path.Combine(game, "RDR.exe");
        if (!File.Exists(exe)) Fail(exe + " not found: give the game folder (the one with RDR.exe)");
        if (GameRunning()) Fail("The game is running: close it first.");
        string outp = Path.GetFullPath(outPath != "" ? outPath : Path.Combine(game, "update", "game", "strings_d11generic.rpf"));
        string bak = outp + ".before-ju-text.bak", mark = outp + ".ju-text";
        if (undo) {
            // only this script's own file is removed (its marker says so): in game\ that file is the edited original
            if (!File.Exists(mark)) { Console.WriteLine("nothing of John Unchained's at " + outp); return 0; }
            if (File.Exists(outp) && !StillOurs(outp, mark)) {
                Console.WriteLine(outp + " changed since John Unchained wrote it (a game update?): left alone");
                return 0;
            }
            if (File.Exists(outp)) { File.Delete(outp); Console.WriteLine("removed " + outp); }
            if (File.Exists(bak)) { File.Move(bak, outp); Console.WriteLine("put back " + outp + " (from the backup)"); }
            if (File.Exists(mark)) File.Delete(mark);
            Console.WriteLine("Undone: the game reads its own text again.");
            return 0;
        }
        string bas = basePath; bool keepExisting = false;
        if (bas == "") {
            if (File.Exists(mark) && File.Exists(outp) && !StillOurs(outp, mark)) {
                // changed since our run (a game update, another mod): it is the base now; an old backup is set aside, kept
                if (File.Exists(bak)) {
                    string aside = bak + "." + DateTime.Now.ToString("yyyyMMdd-HHmmss");
                    File.Move(bak, aside);
                    Console.WriteLine(outp + " changed since the last run: built on it; the older backup kept as " + Path.GetFileName(aside));
                }
                bas = outp; keepExisting = true;
            }
            else if (File.Exists(bak)) bas = bak;
            else if (File.Exists(outp) && !File.Exists(mark)) { bas = outp; keepExisting = true; }
            else bas = Path.Combine(game, "game", "strings_d11generic.rpf");
        }
        Console.WriteLine("base: " + bas);
        byte[] first; Read(bas, null, out first);
        byte[] key = FindKey(exe, first);
        Arc a = Read(bas, key, out first);

        // the edits: table <TAB> block <TAB> key <TAB> text (UTF-8,
        var order = new List<string>(); var edits = new Dictionary<string, List<string[]>>();
        int ln = 0;
        foreach (string raw in File.ReadAllLines(tsv, Encoding.UTF8)) {
            ln++;
            string line = raw.TrimEnd('\r', '\n');
            if (line.Length == 0 || line.StartsWith("#")) continue;
            string[] p = line.Split('\t');
            if (p.Length != 4) Fail(tsv + " line " + ln + ": need 4 tab-separated columns (table, language block, key, text)");
            if (!edits.ContainsKey(p[0])) { edits[p[0]] = new List<string[]>(); order.Add(p[0]); }
            edits[p[0]].Add(p);
        }

        long size = new FileInfo(bas).Length, end = size;
        byte[] newToc = (byte[])a.Toc.Clone();
        var changed = new SortedDictionary<int, KeyValuePair<long, byte[]>>();
        var placed = new List<KeyValuePair<long, byte[]>>();  // the tables in the order they are appended (rising offsets)
        int texts = 0;
        foreach (string path in order) {
            int i = FindEntry(a, path);
            uint[] r = a.Raw[i];
            if ((r[2] & 0x80000000) != 0 || (r[3] & 0x80000000) != 0 || (r[3] & 0x40000000) != 0) Fail(path + ": not a plain, uncompressed file");
            byte[] t = new byte[r[1] & 0x7fffffff];
            using (var f = File.OpenRead(bas)) { f.Position = (long)(r[2] & 0x7fffffff) * 8; f.Read(t, 0, t.Length); }
            foreach (string[] e in edits[path]) {
                t = SetText(t, int.Parse(e[1]), e[2], e[3]);
                texts++;
                Console.WriteLine("  " + path + ": " + e[2] + " -> " + (e[3].Length > 70 ? e[3].Substring(0, 70) + "..." : e[3]));
            }
            uint[] dummy; ParseTable(t, out dummy);  // the edited table must still parse exactly
            long off = (end + Align - 1) / Align * Align;
            PutBE(newToc, 20 * i, r[0]);
            PutBE(newToc, 20 * i + 4, (r[1] & 0x80000000) | (uint)t.Length);
            PutBE(newToc, 20 * i + 8, (uint)(off / 8));
            PutBE(newToc, 20 * i + 12, (uint)t.Length);
            PutBE(newToc, 20 * i + 16, r[4]);
            changed[i] = new KeyValuePair<long, byte[]>(off, t);
            placed.Add(changed[i]);
            end = off + t.Length;
        }

        byte[] encNew = Aes16(newToc, key, true);
        var okBlocks = new HashSet<int>();
        foreach (int i in changed.Keys) for (int k = 20 * i / 16; k <= (20 * i + 19) / 16; k++) okBlocks.Add(k);
        for (int k = 0; k < a.Enc.Length / 16; k++) {
            bool diff = false;
            for (int j = 0; j < 16; j++) if (encNew[16 * k + j] != a.Enc[16 * k + j]) { diff = true; break; }
            if (diff && !okBlocks.Contains(k)) Fail("the re-encrypted table differs outside the edited records: nothing written");
        }

        string tmp = outp + ".tmp";
        Directory.CreateDirectory(Path.GetDirectoryName(outp));
        Console.WriteLine("writing " + tmp + " ...");
        try {
        File.Copy(bas, tmp, true);
        using (var f = new FileStream(tmp, FileMode.Open, FileAccess.ReadWrite)) {
            long pos = size;
            foreach (var kv in placed) {
                f.Position = pos; f.Write(new byte[kv.Key - pos], 0, (int)(kv.Key - pos));
                f.Write(kv.Value, 0, kv.Value.Length); pos = kv.Key + kv.Value.Length;
            }
            long padTo = (pos + Align - 1) / Align * Align;
            f.Write(new byte[padTo - pos], 0, (int)(padTo - pos));
            f.Position = 16; f.Write(encNew, 0, encNew.Length);
        }

        // check the copy: its table decrypts, only the edited records differ, each table reads back, the rest identical
            byte[] f2; Arc b2 = Read(tmp, key, out f2);
            var diffRec = new List<int>();
            for (int i = 0; i < a.N; i++)
                for (int j = 0; j < 5; j++) if (a.Raw[i][j] != b2.Raw[i][j]) { diffRec.Add(i); break; }
            if (string.Join(",", diffRec) != string.Join(",", changed.Keys)) Fail("check failed: other records changed; nothing installed");
            using (var f = File.OpenRead(tmp)) {
                foreach (var kv in changed) {
                    uint[] r = b2.Raw[kv.Key];
                    byte[] got = new byte[r[1] & 0x7fffffff];
                    f.Position = (long)(r[2] & 0x7fffffff) * 8; f.Read(got, 0, got.Length);
                    if (got.Length != kv.Value.Value.Length) Fail("check failed: a table does not read back; nothing installed");
                    for (int j = 0; j < got.Length; j++) if (got[j] != kv.Value.Value[j]) Fail("check failed: a table does not read back; nothing installed");
                }
            }
            using (var f1 = File.OpenRead(bas)) using (var f2s = File.OpenRead(tmp)) {
                long from = 16 + a.Enc.Length;
                f1.Position = from; f2s.Position = from;
                byte[] x = new byte[1 << 20], y = new byte[1 << 20];
                long left = size - from;
                while (left > 0) {
                    int k = (int)Math.Min(left, x.Length);
                    f1.Read(x, 0, k); f2s.Read(y, 0, k);
                    for (int j = 0; j < k; j++) if (x[j] != y[j]) Fail("check failed: the copy differs from the base outside the table; nothing installed");
                    left -= k;
                }
            }
        } catch (Exception) {  // (any failure from the copy on: the half-made copy goes, nothing else was touched)
            if (File.Exists(tmp)) File.Delete(tmp);
            throw;
        }
        if (keepExisting) { File.Move(outp, bak); Console.WriteLine("kept the existing " + outp + " as " + Path.GetFileName(bak)); }
        if (File.Exists(outp)) File.Delete(outp);
        File.Move(tmp, outp);
        File.WriteAllText(mark, "John Unchained text: " + outp + " was built by apply_text.ps1 from " + bas + "\r\nsha256=" + Sha(outp) + "\r\n",
                          new UTF8Encoding(false));
        Console.WriteLine("Done: " + outp + " (" + changed.Count + " table(s), " + texts + " text(s)).");
        Console.WriteLine("Undo: double-click Uninstall_Text.bat.");
        return 0;
    }
}
"@
Add-Type -TypeDefinition $src

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Tsv) { $Tsv = Join-Path $here 'text_changes.tsv' }
if (-not $Game) {
    $try = @()
    $d = $here
    for ($i = 0; $i -lt 4 -and $d; $i++) { $try += $d; $d = Split-Path -Parent $d }
    $try += 'C:\Games\Red Dead Redemption', "${env:ProgramFiles(x86)}\Steam\steamapps\common\Red Dead Redemption",
            "$env:ProgramFiles\Rockstar Games\Red Dead Redemption", "$env:ProgramFiles\Epic Games\RedDeadRedemption"
    foreach ($t in $try) { if ($t -and (Test-Path (Join-Path $t 'RDR.exe'))) { $Game = $t; break } }
    if (-not $Game) { $Game = (Read-Host 'Red Dead Redemption folder (the one with RDR.exe)').Trim('"', ' ') }
}
Write-Host "John Unchained game text -> $Game"
$updOut = Join-Path $Game 'update\game\strings_d11generic.rpf'
$gameOut = Join-Path $Game 'game\strings_d11generic.rpf'
$loader = Get-ChildItem $Game -Filter *.dll -ErrorAction SilentlyContinue | Where-Object {
    "$($_.VersionInfo.ProductName) $($_.VersionInfo.FileDescription)" -match 'Ultimate.?ASI.?Loader' } | Select-Object -First 1
if ($Undo -and -not $Out) {
    $rc = 0
    foreach ($o in @($updOut, $gameOut)) { $r = [JuText]::Run($Game, $Tsv, $o, $Base, $true); if ($r -ne 0) { $rc = $r } }
} else {
    if (-not $Out) {
        if ($loader) { $Out = $updOut; Write-Host "Ultimate ASI Loader found ($($loader.Name)): the edited copy goes to update\game\" }
        else { $Out = $gameOut; Write-Host "No Ultimate ASI Loader: the game's own archive is edited (the original kept as .before-ju-text.bak)" }
    }
    $rc = [JuText]::Run($Game, $Tsv, $Out, $Base, [bool]$Undo)
}
if (-not $NoPause) { Read-Host 'Press Enter to close' | Out-Null }
exit $rc
