# usb_check.ps1 [-Port COM25] [-Seconds 60] [-Dump DIR] [-StopOnError] [-ProgressSeconds 300]
#
# USB stream integrity check, independent of latency_probe.py (no pyserial, no shared code):
# Regression tool for Issue #1 (resolved in default 63-byte mode; see docs/usb-packet-loss.md).
# raw Win32 CreateFile/ReadFile on the drive's CDC port, timeouts set once. It alternates:
#  - SourceBytes (Greaseweazle command 18), 512 KB: every byte is known from the seed (the LFSR
#    of greaseweazle/tools/bandwidth.py), so each hole is located exactly: its stream offset
#    (counting the 2-byte ack), size, and whether it is whole 64-byte packets.
#  - ReadFlux of 2 revolutions on a random track: own decoder; consecutive index pulses must be
#    exactly one revolution apart. Corrupt streams are saved in -Dump DIR.
# Needs a disk in the drive; the emulator must be closed (it holds the port). See TEST_PLAN L3.
# Exit code: 0 clean, 1 corrupt data, 2 cannot open the port.
# Diagnostic -SourcePauseMs 100 delays the host reader after each SourceBytes ACK (L3-S).
param([string]$Port = "COM25", [double]$Seconds = 60, [string]$Dump = "", [switch]$StopOnError,
      [ValidateRange(1, 3600)][int]$ProgressSeconds = 300,
      [ValidateRange(0, 1000)][int]$SourcePauseMs = 0)

Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class UsbCheck {
  public static bool StopOnError;
  public static int ProgressSeconds = 300;
  public static int SourcePauseMs;
  [StructLayout(LayoutKind.Sequential)] struct COMMTIMEOUTS {
    public uint ReadIntervalTimeout, ReadTotalTimeoutMultiplier, ReadTotalTimeoutConstant,
                WriteTotalTimeoutMultiplier, WriteTotalTimeoutConstant; }
  [StructLayout(LayoutKind.Sequential)] struct DCB {
    public uint DCBlength, BaudRate, Flags; public ushort wReserved, XonLim, XoffLim;
    public byte ByteSize, Parity, StopBits, XonChar, XoffChar, ErrorChar, EofChar, EvtChar;
    public ushort wReserved1; }
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr sa, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool ReadFile(SafeFileHandle h, byte[] b, int n, out int r, IntPtr o);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool WriteFile(SafeFileHandle h, byte[] b, int n, out int w, IntPtr o);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool SetCommTimeouts(SafeFileHandle h, ref COMMTIMEOUTS t);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool GetCommState(SafeFileHandle h, ref DCB d);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool SetCommState(SafeFileHandle h, ref DCB d);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool PurgeComm(SafeFileHandle h, uint f);

  static SafeFileHandle h;
  static byte[] tmp = new byte[65536];
  static Stopwatch clock = Stopwatch.StartNew();
  static string T() { return (clock.ElapsedMilliseconds / 1000.0).ToString("F1") + " s"; }
  static void Log(string s) { Console.WriteLine(s); Console.Out.Flush(); }

  static void Write(params byte[] b) {
    int w; if (!WriteFile(h, b, b.Length, out w, IntPtr.Zero) || w != b.Length) throw new Exception("write failed");
  }
  // Read up to n bytes into dst at off; stops early only when 2.2 s pass with nothing.
  static int ReadUpTo(byte[] dst, int off, int n) {
    int got = 0;
    while (got < n) {
      int r; if (!ReadFile(h, tmp, Math.Min(tmp.Length, n - got), out r, IntPtr.Zero)) throw new Exception("read failed");
      if (r == 0) break;
      Buffer.BlockCopy(tmp, 0, dst, off + got, r); got += r;
    }
    return got;
  }
  static byte[] Cmd(byte[] req, int payload) {
    Write(req);
    byte[] b = new byte[2 + payload];
    if (ReadUpTo(b, 0, 2) < 2) throw new Exception("no reply to command " + req[0]);
    if (b[0] != req[0] || b[1] != 0) throw new Exception("command " + req[0] + ": reply " + b[0] + "," + b[1]);
    if (payload > 0 && ReadUpTo(b, 2, payload) < payload) throw new Exception("short payload");
    return b;
  }
  static byte[] U32(uint v) { return BitConverter.GetBytes(v); }
  static byte[] Cat(params byte[][] parts) { var m = new MemoryStream(); foreach (var p in parts) m.Write(p, 0, p.Length); return m.ToArray(); }

  // SourceBytes stats
  static long sbRuns, sbBytes, sbBad; static List<string> sbHoles = new List<string>();
  static Dictionary<long,int> sbSizes = new Dictionary<long,int>();
  static int sbAligned, sbUnaligned;
  // ReadFlux stats
  static long rfRuns, rfBytes, rfBad; static List<string> rfErr = new List<string>();
  static uint sampleFreq;
  static Random rng = new Random();

  static void SourceBytes(int n, string dump) {
    uint seed = (uint)rng.Next() | 1u;
    byte[] exp = new byte[n]; uint r = seed;
    for (int i = 0; i < n; i++) { exp[i] = (byte)r; r = (r & 1) != 0 ? (r >> 1) ^ 0x80000062u : r >> 1; }
    Write(Cat(new byte[] {18, 10}, U32((uint)n), U32(seed)));
    byte[] ack = new byte[2];
    if (ReadUpTo(ack, 0, 2) < 2 || ack[0] != 18 || ack[1] != 0) throw new Exception("SourceBytes: bad ack");
    // Diagnostic only: fill the host receive queue before draining the known-byte stream.
    if (SourcePauseMs > 0) System.Threading.Thread.Sleep(SourcePauseMs);
    byte[] got = new byte[n];
    int g = ReadUpTo(got, 0, n);
    sbRuns++; sbBytes += g;
    if (g == n && BytesEqual(got, exp, n)) return;
    sbBad++;
    // Walk both: on a mismatch, find how many expected bytes were skipped (hole) or how many
    // received bytes are extra, by matching the next 64 bytes.
    int ri = 0, ei = 0; var notes = new List<string>();
    while (ri < g && ei < n) {
      if (got[ri] == exp[ei]) { ri++; ei++; continue; }
      int k = 0;
      for (int s = 1; s <= 65536 && ei + s < n; s++) if (Match(got, ri, exp, ei + s, Math.Min(64, Math.Min(g - ri, n - ei - s)))) { k = s; break; }
      if (k > 0) {
        long so = 2 + ei;  // reply offset, including the two-byte ACK
        notes.Add(k + " bytes missing at expected reply byte " + so + " / data byte " + ei +
            "; received data byte " + ri + " (mod 4096: expected " + (ei % 4096) +
            ", received " + (ri % 4096) + "; mod 64: reply " + (so % 64) + ", data " + (ei % 64) + ")");
        int c; sbSizes.TryGetValue(k, out c); sbSizes[k] = c + 1;
        // Firmware may send the ACK separately (as real Greaseweazle), or coalesce it.
        if ((so % 64 == 0 || ei % 64 == 0) && k % 64 == 0) sbAligned++; else sbUnaligned++;
        ei += k; continue;
      }
      int x = 0;
      for (int s = 1; s <= 4096 && ri + s < g; s++) if (Match(got, ri + s, exp, ei, Math.Min(64, Math.Min(g - ri - s, n - ei)))) { x = s; break; }
      if (x > 0) { notes.Add(x + " extra bytes at stream byte " + (2 + ri)); ri += x; sbUnaligned++; continue; }
      notes.Add("garbled from stream byte " + (2 + ri)); sbUnaligned++; break;
    }
    if (notes.Count == 0) notes.Add("received " + g + " of " + n + " bytes, all matching (truncated)");
    string line = T() + ": SourceBytes " + n + " seed " + seed.ToString("x8") + ": " + string.Join("; ", notes);
    sbHoles.Add(line); Log(line);
    if (dump != "") {
      Directory.CreateDirectory(dump);
      string path = Path.Combine(dump, "source" + sbBad.ToString("D3") + "_" + seed.ToString("x8") + ".bin");
      using (var f = File.Create(path)) f.Write(got, 0, g);
      File.WriteAllText(Path.ChangeExtension(path, ".txt"), DateTime.UtcNow.ToString("O") + "\n" +
          "seed=0x" + seed.ToString("x8") + " expected=" + n + " received=" + g + "\n" + line + "\n");
    }
  }
  static bool BytesEqual(byte[] a, byte[] b, int n) { for (int i = 0; i < n; i++) if (a[i] != b[i]) return false; return true; }
  static bool Match(byte[] a, int ai, byte[] b, int bi, int len) {
    if (len < 16) return false;
    for (int i = 0; i < len; i++) if (a[ai + i] != b[bi + i]) return false; return true;
  }

  static int curCyl = 0;
  static void ReadFlux(string dump) {
    int cyl = rng.Next(80), head = rng.Next(2);
    Cmd(new byte[] {2, 3, (byte)cyl}, 0); curCyl = cyl;
    Cmd(new byte[] {3, 3, (byte)head}, 0);
    uint linger = (uint)(sampleFreq * 500e-6);
    Write(Cat(new byte[] {7, 12}, U32(0), BitConverter.GetBytes((ushort)3), U32(linger)));
    byte[] ack = new byte[2];
    if (ReadUpTo(ack, 0, 2) < 2 || ack[0] != 7 || ack[1] != 0) throw new Exception("ReadFlux: bad ack");
    var s = new MemoryStream();
    while (true) {
      int r; if (!ReadFile(h, tmp, tmp.Length, out r, IntPtr.Zero)) throw new Exception("read failed");
      if (r == 0) throw new Exception("ReadFlux: stream silent for 2.2 s");
      s.Write(tmp, 0, r);
      if (tmp[r - 1] == 0) break;
    }
    byte[] d = s.ToArray(); rfRuns++; rfBytes += d.Length;
    string bad = CheckFlux(d);
    if (bad != null) {
      rfBad++; string line = T() + ": ReadFlux cyl " + cyl + " head " + head + ": " + bad;
      rfErr.Add(line); Log(line);
      if (dump != "") { Directory.CreateDirectory(dump); File.WriteAllBytes(Path.Combine(dump, "flux" + rfBad.ToString("D3") + "_c" + cyl + "h" + head + ".bin"), d); }
    }
    Cmd(new byte[] {9, 2}, 0);  // GetFluxStatus
  }
  static string CheckFlux(byte[] d) {
    long ticks = 0; var idx = new List<long>(); int i = 0, end = d.Length - 1;
    Func<int,long> n28 = j => ((d[j] & 254) >> 1) + ((long)(d[j+1] & 254) << 6) + ((long)(d[j+2] & 254) << 13) + ((long)(d[j+3] & 254) << 20);
    try {
      while (i < end) {
        int b = d[i];
        if (b == 255) { int op = d[i+1]; if (op == 1) idx.Add(ticks + n28(i+2)); else if (op == 2) ticks += n28(i+2); else if (op != 3) return "bad opcode " + op; i += 6; }
        else if (b < 250) { ticks += b; i++; }
        else { ticks += 250 + (b - 250) * 255 + d[i+1] - 1; i += 2; }
      }
    } catch (IndexOutOfRangeException) { return "stream ends inside a value"; }
    long rev = (long)Math.Round(sampleFreq * 0.2);
    if (idx.Count < 3) return "only " + idx.Count + " index pulses";
    for (int k = 1; k < idx.Count; k++) if (idx[k] - idx[k-1] != rev) return "revolution of " + (idx[k] - idx[k-1]) + " ticks, not " + rev + " (" + (rev - (idx[k] - idx[k-1])) + " short)";
    return null;
  }

  public static int Run(string port, double seconds, string dump) {
    h = CreateFileW(@"\\.\" + port, 0xC0000000u, 0, IntPtr.Zero, 3, 0, IntPtr.Zero);
    if (h.IsInvalid) { Log("cannot open " + port + " (error " + Marshal.GetLastWin32Error() + ")"); return 2; }
    // Greaseweazle "clear comms": 10000 baud then back to 9600.
    DCB dcb = new DCB(); dcb.DCBlength = (uint)Marshal.SizeOf(typeof(DCB));
    GetCommState(h, ref dcb); dcb.BaudRate = 10000; SetCommState(h, ref dcb); dcb.BaudRate = 9600; SetCommState(h, ref dcb);
    // Set once: a read returns what has arrived, or waits up to 2.2 s for the first byte.
    var to = new COMMTIMEOUTS { ReadIntervalTimeout = 0xFFFFFFFF, ReadTotalTimeoutMultiplier = 0xFFFFFFFF, ReadTotalTimeoutConstant = 2200, WriteTotalTimeoutConstant = 2200 };
    SetCommTimeouts(h, ref to);
    System.Threading.Thread.Sleep(100);
    PurgeComm(h, 0xC);
    byte[] info = Cmd(new byte[] {0, 3, 0}, 32);
    sampleFreq = BitConverter.ToUInt32(info, 2 + 4);
    Cmd(new byte[] {16, 2}, 0);           // Reset
    Cmd(new byte[] {14, 3, 1}, 0);        // SetBusType IBM-PC
    Cmd(new byte[] {12, 3, 0}, 0);        // Select 0
    Cmd(new byte[] {6, 4, 0, 1}, 0);      // Motor 0 on
    Cmd(new byte[] {2, 3, 0}, 0);         // Seek 0
    Log(port + ": firmware " + info[2] + "." + info[3] + ", " + sampleFreq / 1e6 + " MHz; SourceBytes 512 KB + ReadFlux, alternating, for " + seconds + " s");
    if (SourcePauseMs > 0) Log("Diagnostic host read pause after each SourceBytes ACK: " + SourcePauseMs + " ms");
    double end = seconds * 1000; long nextReport = ProgressSeconds * 1000L;
    while (clock.ElapsedMilliseconds < end) {
      SourceBytes(512 * 1024, dump);
      if (StopOnError && sbBad + rfBad > 0) break;
      ReadFlux(dump);
      if (StopOnError && sbBad + rfBad > 0) break;
      if (clock.ElapsedMilliseconds > nextReport) { Log(T() + ": " + sbRuns + " SourceBytes (" + sbBad + " bad), " + rfRuns + " ReadFlux (" + rfBad + " bad)"); nextReport = clock.ElapsedMilliseconds + ProgressSeconds * 1000L; }
    }
    Cmd(new byte[] {6, 4, 0, 0}, 0); Cmd(new byte[] {13, 2}, 0);  // motor off, deselect
    Log("");
    Log("SourceBytes: " + sbRuns + " transfers, " + (sbBytes / 1e6).ToString("F1") + " MB, corrupt " + sbBad);
    foreach (var kv in sbSizes) Log("  holes of " + kv.Key + " bytes: " + kv.Value);
    Log("  whole-packet holes aligned with a separate or coalesced ACK: " + sbAligned + "; other: " + sbUnaligned);
    Log("ReadFlux:    " + rfRuns + " reads, " + (rfBytes / 1e6).ToString("F1") + " MB, corrupt " + rfBad);
    h.Dispose();
    return (sbBad + rfBad) == 0 ? 0 : 1;
  }
}
'@
[UsbCheck]::StopOnError = $StopOnError.IsPresent
[UsbCheck]::ProgressSeconds = $ProgressSeconds
[UsbCheck]::SourcePauseMs = $SourcePauseMs
exit [UsbCheck]::Run($Port, $Seconds, $Dump)
