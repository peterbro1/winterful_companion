namespace ESP32Companion.Transport;

/// <summary>
/// A decoded protocol frame: a version, a message-type byte, and a payload.
/// </summary>
public readonly record struct Frame(byte Version, byte Type, byte[] Payload);

/// <summary>
/// Encodes and decodes the length-prefixed, versioned wire frames described in
/// <c>docs/PROTOCOL.md</c>.
///
/// Wire layout (little-endian):
/// <code>
///   0  1  SOF0        = 0xA5
///   1  1  SOF1        = 0x5A
///   2  1  version
///   3  1  type
///   4  2  payloadLen  (u16)
///   6  N  payload
///   6+N 1 checksum    = XOR over bytes [2 .. 6+N-1]  (version..payload)
/// </code>
/// The two sync bytes let a receiver resynchronize after a hot-plug or line noise.
/// </summary>
public static class FrameCodec
{
    public const byte Sof0 = 0xA5;
    public const byte Sof1 = 0x5A;
    public const byte ProtocolVersion = 1;
    public const int HeaderSize = 6;         // SOF0, SOF1, version, type, lenLo, lenHi
    public const int MaxPayload = 8 * 1024;  // generous ceiling; guards against bad lengths

    public static byte[] Encode(byte type, ReadOnlySpan<byte> payload, byte version = ProtocolVersion)
    {
        if (payload.Length > MaxPayload)
            throw new ArgumentOutOfRangeException(nameof(payload), "Payload exceeds MaxPayload.");

        var frame = new byte[HeaderSize + payload.Length + 1];
        frame[0] = Sof0;
        frame[1] = Sof1;
        frame[2] = version;
        frame[3] = type;
        frame[4] = (byte)(payload.Length & 0xFF);
        frame[5] = (byte)((payload.Length >> 8) & 0xFF);
        payload.CopyTo(frame.AsSpan(HeaderSize));
        frame[^1] = Checksum(version, type, payload);
        return frame;
    }

    /// <summary>XOR of version, type, the two length bytes, and the payload.</summary>
    public static byte Checksum(byte version, byte type, ReadOnlySpan<byte> payload)
    {
        byte c = (byte)(version ^ type);
        c ^= (byte)(payload.Length & 0xFF);
        c ^= (byte)((payload.Length >> 8) & 0xFF);
        foreach (var b in payload) c ^= b;
        return c;
    }
}

/// <summary>
/// Incremental, allocation-light frame parser. Bytes arrive in arbitrary chunks from
/// the serial layer; <see cref="Push"/> buffers them and returns any whole frames found.
/// Invalid frames (bad checksum, oversized length) are dropped and the parser resynchronizes
/// on the next SOF marker — a corrupt frame never wedges the stream.
/// </summary>
public sealed class FrameParser
{
    private readonly List<byte> _buffer = new();

    /// <summary>Raised for each malformed frame (diagnostics only).</summary>
    public event Action<string>? FrameError;

    public IReadOnlyList<Frame> Push(ReadOnlySpan<byte> incoming)
    {
        foreach (var b in incoming) _buffer.Add(b);

        var frames = new List<Frame>();
        while (TryExtractOne(out var frame))
            frames.Add(frame);
        return frames;
    }

    private bool TryExtractOne(out Frame frame)
    {
        frame = default;

        // Find the SOF marker, discarding any leading junk.
        int sof = FindSof();
        if (sof < 0)
        {
            // Keep only a trailing partial SOF0 so a split marker isn't lost.
            if (_buffer.Count > 0 && _buffer[^1] == FrameCodec.Sof0)
            {
                var last = _buffer[^1];
                _buffer.Clear();
                _buffer.Add(last);
            }
            else
            {
                _buffer.Clear();
            }
            return false;
        }
        if (sof > 0)
            _buffer.RemoveRange(0, sof); // drop junk before the marker

        if (_buffer.Count < FrameCodec.HeaderSize)
            return false; // header not fully arrived yet

        int len = _buffer[4] | (_buffer[5] << 8);
        if (len > FrameCodec.MaxPayload)
        {
            // Implausible length — treat this SOF as noise and skip past it.
            FrameError?.Invoke($"payload length {len} exceeds max; resyncing");
            _buffer.RemoveRange(0, 2);
            return TryExtractOne(out frame);
        }

        int total = FrameCodec.HeaderSize + len + 1;
        if (_buffer.Count < total)
            return false; // whole frame not here yet

        byte version = _buffer[2];
        byte type = _buffer[3];
        var payload = new byte[len];
        _buffer.CopyTo(FrameCodec.HeaderSize, payload, 0, len);
        byte checksum = _buffer[total - 1];

        byte expected = FrameCodec.Checksum(version, type, payload);
        if (checksum != expected)
        {
            FrameError?.Invoke($"checksum mismatch (got {checksum:X2}, want {expected:X2}); resyncing");
            _buffer.RemoveRange(0, 2); // skip this SOF, try to resync on the next one
            return TryExtractOne(out frame);
        }

        _buffer.RemoveRange(0, total);
        frame = new Frame(version, type, payload);
        return true;
    }

    private int FindSof()
    {
        for (int i = 0; i + 1 < _buffer.Count; i++)
            if (_buffer[i] == FrameCodec.Sof0 && _buffer[i + 1] == FrameCodec.Sof1)
                return i;
        return -1;
    }

    public void Reset() => _buffer.Clear();
}
