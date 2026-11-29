# Generates the window counter sounds resources/sfx/cue_1.wav .. cue_9.wav (one per window group:
# 0-1, 2, 3, 4, 5-6, 7-8, 9-12, 13-16, 17+). Everything is synthesized here - no recorded audio is used.
#  - cue_1 (0-1 frames): a low, dull "thunk" (a cluster of detuned tones that beat against each other)
#  - cue_2 .. cue_9: a bell "ding" (main tone + overtones at 2.6x and 5.75x, slowly beating main tone).
#    Pitch relative to the 4 frame sound: 2 = -6 semitones, 3 = -1, 4 = 0, 5-6 = +1, 7 and up = +2.
param([string]$Out = (Join-Path $PSScriptRoot '..\resources\sfx'))

Add-Type -TypeDefinition @'
using System;
using System.IO;
public static class CueSynth {
    const int SR = 44100;
    static void WriteWav(string path, double[] s) {
        double peak = 0;
        foreach (var v in s) peak = Math.Max(peak, Math.Abs(v));
        double gain = peak > 0 ? 0.72 / peak : 1;
        using (var bw = new BinaryWriter(File.Create(path))) {
            int n = s.Length;
            bw.Write(new[] { (byte)'R', (byte)'I', (byte)'F', (byte)'F' }); bw.Write(36 + n * 2);
            bw.Write(new[] { (byte)'W', (byte)'A', (byte)'V', (byte)'E', (byte)'f', (byte)'m', (byte)'t', (byte)' ' });
            bw.Write(16); bw.Write((short)1); bw.Write((short)1); bw.Write(SR); bw.Write(SR * 2);
            bw.Write((short)2); bw.Write((short)16);
            bw.Write(new[] { (byte)'d', (byte)'a', (byte)'t', (byte)'a' }); bw.Write(n * 2);
            foreach (var v in s) bw.Write((short)Math.Round(Math.Max(-1, Math.Min(1, v * gain)) * 32767));
        }
    }
    static double Env(double t, double len) {
        double a = Math.Min(1.0, t / 0.003);                       // 3 ms attack
        double r = t > len - 0.08 ? Math.Max(0, (len - t) / 0.08) : 1; // short fade at the end
        return a * r;
    }
    // decay times and overtone levels were fitted to the loudness curve of the reference (every 25 ms over 0.8 s)
    public static void Ding(string path, double f1) {
        double len = 0.9;
        int n = (int)(SR * len);
        var s = new double[n];
        for (int i = 0; i < n; i++) {
            double t = (double)i / SR, w = 2 * Math.PI * t;
            double main = Math.Sin(w * f1) + 0.1 * Math.Sin(w * (f1 + 2.0) + 2.0);   // slowly beating main tone
            double v = main * Math.Exp(-t / 0.31);
            v += 0.65 * Math.Sin(w * f1 * 2.6 + 0.4) * Math.Exp(-t / 0.045);         // bright strike
            double f3 = f1 * 5.75;
            if (f3 < 18000) v += 0.18 * Math.Sin(w * f3 + 0.9) * Math.Exp(-t / 0.045);
            s[i] = v * Env(t, len);
        }
        WriteWav(path, s);
    }
    public static void Thunk(string path) {
        double len = 1.05;
        int n = (int)(SR * len);
        var s = new double[n];
        // frequency, amplitude: a low cluster, every tone with a detuned twin so they beat
        double[,] p = {
            { 151, 0.028 }, { 495, 0.095 }, { 732, 0.190 }, { 1012, 0.238 },
            { 1314, 0.085 }, { 1658, 0.070 }, { 2024, 0.036 },
        };
        for (int i = 0; i < n; i++) {
            double t = (double)i / SR, w = 2 * Math.PI * t, v = 0;
            double env = 0.72 * Math.Exp(-t / 0.12) + 0.28 * Math.Exp(-t / 0.8);   // quick drop, long soft tail
            for (int k = 0; k < p.GetLength(0); k++) {
                double f = p[k, 0], a = p[k, 1];
                v += a * env * (0.7 * Math.Sin(w * f + k) + 0.3 * Math.Sin(w * (f + 2.5 * (1 + k * 0.15)) + 2 * k));
            }
            s[i] = v * Env(t, len);
        }
        WriteWav(path, s);
    }
}
'@

New-Item -ItemType Directory -Force $Out | Out-Null
$four = 2492.0
$semis = @{ 2 = -6; 3 = -1; 4 = 0; 5 = 1; 6 = 2; 7 = 2; 8 = 2; 9 = 2 }
[CueSynth]::Thunk((Join-Path $Out 'cue_1.wav'))
foreach ($k in 2..9) {
    [CueSynth]::Ding((Join-Path $Out "cue_$k.wav"), $four * [Math]::Pow(2, $semis[$k] / 12.0))
}
Write-Host "cue sounds written to $Out"
