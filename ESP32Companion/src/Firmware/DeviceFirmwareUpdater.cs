using System.Collections.Concurrent;
using System.Reflection;
using System.Security.Cryptography;
using ESP32Companion.Models;
using ESP32Companion.Transport;

namespace ESP32Companion.Firmware;

/// <summary>A firmware image for the Dial plus its version.</summary>
public sealed record FirmwareImage(byte[] Data, string Version, string Source);

/// <summary>
/// Updates the Dial's firmware over the existing USB link (protocol <c>FwBegin</c> / <c>FwChunk</c> /
/// <c>FwEnd</c>, firmware 1.4+), so no esptool or Arduino IDE is needed. Every chunk waits for the
/// device's ack, which carries the next offset it expects; a mismatch resends from there. The
/// device only switches to the new image after it has checked the MD5, so a failure at any point
/// leaves the running firmware untouched.
///
/// This app carries the firmware it was built with (<see cref="Embedded"/>) as the offline source.
/// </summary>
public sealed class DeviceFirmwareUpdater
{
    private const int ChunkSize = 1000;
    private const int BeginTimeoutMs = 5000, ChunkTimeoutMs = 3000, EndTimeoutMs = 10000;
    private const int ChunkRetries = 3, BeginRetries = 3;
    private const int RestartWaitMs = 20000;  // a restarted Dial reconnects and says hello within a few seconds

    private readonly DeviceLink _link;
    private readonly BlockingCollection<AckMessage> _acks = new();

    public event Action<string>? Log;

    /// <summary>Raised with the percentage done (0-100) as chunks are acknowledged.</summary>
    public event Action<int>? Progress;

    public DeviceFirmwareUpdater(DeviceLink link) => _link = link;

    /// <summary>The firmware image built into this app, or null if the build didn't include one.</summary>
    public static FirmwareImage? Embedded { get; } = LoadEmbedded();

    private static FirmwareImage? LoadEmbedded()
    {
        try
        {
            var asm = Assembly.GetExecutingAssembly();
            using var bin = asm.GetManifestResourceStream("m5dial.bin");
            using var ver = asm.GetManifestResourceStream("m5dial.version");
            if (bin is null || ver is null) return null;
            using var ms = new MemoryStream();
            bin.CopyTo(ms);
            var version = new StreamReader(ver).ReadToEnd().Trim();
            return ms.Length > 0 && version.Length > 0 ? new FirmwareImage(ms.ToArray(), version, "built-in") : null;
        }
        catch
        {
            return null;
        }
    }

    /// <summary>Push <paramref name="image"/> to the connected Dial. Blocks until done; returns null on success, else why it failed.</summary>
    public string? Push(FirmwareImage image)
    {
        if (!_link.IsConnected) return "Dial not connected.";

        while (_acks.TryTake(out _)) { }
        _link.AckReceived += OnAck;
        try
        {
            var md5 = Convert.ToHexString(MD5.HashData(image.Data)).ToLowerInvariant();
            Log?.Invoke($"Updating Dial firmware to {image.Version} ({image.Source}, {image.Data.Length:N0} bytes).");

            // The Dial drops a reply rather than block when its USB send buffer is full, so the begin is
            // retried; a repeated begin just starts the update over on the device.
            AckMessage? begin = null;
            for (int attempt = 0; attempt < BeginRetries && begin is null; attempt++)
            {
                if (!_link.IsConnected) return "The Dial disconnected before the update started.";
                _link.SendFwBegin(new FwBeginMessage { Size = image.Data.Length, Md5 = md5, Version = image.Version });
                begin = WaitAck(MessageType.FwBegin, BeginTimeoutMs);
            }
            if (begin is null) return "The Dial didn't answer the update request (its firmware may be older than 1.4; if so, flash 1.4+ once by USB).";
            if (!begin.Ok) return $"The Dial refused the update: {begin.Err ?? "unknown error"}";

            int offset = 0, retries = 0, lastPercent = -1;
            while (offset < image.Data.Length)
            {
                int len = Math.Min(ChunkSize, image.Data.Length - offset);
                _link.SendFwChunk(offset, image.Data.AsSpan(offset, len));
                var ack = WaitAck(MessageType.FwChunk, ChunkTimeoutMs);

                if (ack is null || ack.Off is null)
                {
                    if (!_link.IsConnected) return "The Dial disconnected during the update.";
                    if (++retries > ChunkRetries) return $"No answer from the Dial at offset {offset:N0}.";
                    continue; // resend the same chunk
                }
                if (!ack.Ok) return $"The Dial reported an error at offset {offset:N0}: {ack.Err ?? "unknown"}";

                // The device says where it wants to continue: normally right after this chunk.
                retries = ack.Off.Value == offset + len ? 0 : retries + 1;
                if (retries > ChunkRetries) return $"The Dial kept asking for offset {ack.Off.Value:N0}.";
                offset = Math.Clamp(ack.Off.Value, 0, image.Data.Length);

                int percent = (int)(100L * offset / image.Data.Length);
                if (percent != lastPercent) { lastPercent = percent; Progress?.Invoke(percent); }
            }

            // After a good FwEnd the Dial acks and restarts at once, so that ack is the easiest one to
            // lose. If it doesn't arrive, the Dial coming back with the new version is proof enough.
            using var cameBack = new ManualResetEventSlim();
            void OnHello(HelloMessage h) { if (h.Fw == image.Version) cameBack.Set(); }
            _link.Connected += OnHello;
            try
            {
                _link.SendFwEnd();
                var end = WaitAck(MessageType.FwEnd, EndTimeoutMs);
                if (end is { Ok: false }) return $"The Dial rejected the image: {end.Err ?? "checksum mismatch"}";
                if (end is null && !cameBack.Wait(RestartWaitMs))
                    return "The Dial didn't confirm the new firmware and didn't come back with it.";
            }
            finally
            {
                _link.Connected -= OnHello;
            }

            Log?.Invoke($"Dial firmware {image.Version} installed; the Dial is restarting.");
            return null;
        }
        catch (Exception ex)
        {
            return $"Update failed: {ex.Message}";
        }
        finally
        {
            _link.AckReceived -= OnAck;
        }
    }

    private void OnAck(AckMessage ack) => _acks.Add(ack);

    /// <summary>Wait for the ack to <paramref name="type"/>, skipping unrelated ones (e.g. Ping acks).</summary>
    private AckMessage? WaitAck(MessageType type, int timeoutMs)
    {
        var deadline = Environment.TickCount64 + timeoutMs;
        while (true)
        {
            var left = (int)(deadline - Environment.TickCount64);
            if (left <= 0 || !_acks.TryTake(out var ack, left)) return null;
            if (ack.Re == (int)type) return ack;
        }
    }
}
