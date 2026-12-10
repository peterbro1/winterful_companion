using System.Media;

namespace ESP32Companion.Controls;

/// <summary>
/// The PC's sound for pages, so a "wanna play?" is heard from the next room too. Synthesized (a soft
/// bell arpeggio), so there's no sound file to ship: <c>"play"</c> is a friend paging (rings twice),
/// <c>"ok"</c> a friend answering "I'm in" (a short two-note ding).
/// </summary>
public static class PagerChime
{
    private const int Rate = 44100;
    private static readonly object Gate = new();
    private static SoundPlayer? _player;  // kept alive while it plays
    private static readonly Dictionary<string, byte[]> Cache = new();

    public static void Play(string kind)
    {
        try
        {
            lock (Gate)
            {
                if (!Cache.TryGetValue(kind, out var wav)) Cache[kind] = wav = Build(kind);
                _player?.Stop();
                _player = new SoundPlayer(new MemoryStream(wav));
                _player.Play();  // async; returns at once
            }
        }
        catch (Exception)
        {
            // No audio device: nothing to do.
        }
    }

    private static byte[] Build(string kind)
    {
        // (start s, frequency Hz, decay s) per bell strike.
        var notes = new List<(double t, double f, double decay)>();
        if (kind == "ok")
        {
            notes.Add((0.00, 987.77, 0.55));   // B5
            notes.Add((0.13, 1318.51, 0.9));   // E6
        }
        else
        {
            double[] arp = { 659.25, 830.61, 987.77, 1318.51 };  // E5 G#5 B5 E6
            foreach (var start in new[] { 0.0, 1.25 })
                for (int i = 0; i < arp.Length; i++)
                    notes.Add((start + i * 0.15, arp[i], i == arp.Length - 1 ? 1.1 : 0.7));
        }
        double length = notes.Max(n => n.t + n.decay * 4);
        var samples = new double[(int)(length * Rate)];
        foreach (var (t0, f, decay) in notes)
        {
            int s0 = (int)(t0 * Rate);
            for (int i = 0; s0 + i < samples.Length; i++)
            {
                double t = (double)i / Rate;
                double env = Math.Exp(-t / decay) * Math.Min(1.0, t / 0.004);  // 4 ms attack: no click
                if (env < 1e-4 && t > 0.01) break;
                // A bell: the note, a quieter octave, and a faint inharmonic shimmer that dies fast.
                double v = Math.Sin(2 * Math.PI * f * t)
                         + 0.35 * Math.Sin(2 * Math.PI * f * 2 * t) * Math.Exp(-t / (decay * 0.5))
                         + 0.12 * Math.Sin(2 * Math.PI * f * 4.2 * t) * Math.Exp(-t / (decay * 0.2));
                samples[s0 + i] += v * env;
            }
        }
        double peak = samples.Max(Math.Abs);
        double gain = peak > 0 ? 0.8 / peak : 0;

        using var ms = new MemoryStream();
        using var w = new BinaryWriter(ms);
        int dataBytes = samples.Length * 2;
        w.Write("RIFF"u8); w.Write(36 + dataBytes); w.Write("WAVE"u8);
        w.Write("fmt "u8); w.Write(16); w.Write((short)1); w.Write((short)1);
        w.Write(Rate); w.Write(Rate * 2); w.Write((short)2); w.Write((short)16);
        w.Write("data"u8); w.Write(dataBytes);
        foreach (var s in samples) w.Write((short)Math.Clamp(s * gain * short.MaxValue, short.MinValue, short.MaxValue));
        w.Flush();
        return ms.ToArray();
    }
}
