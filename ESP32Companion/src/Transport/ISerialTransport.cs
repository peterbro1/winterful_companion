namespace ESP32Companion.Transport;

/// <summary>
/// The byte-level link to the device, abstracted so the rest of the app never touches
/// a concrete COM port. Two implementations exist: <see cref="SerialTransport"/> (a real
/// USB CDC port) and <see cref="LoopbackTransport"/> (in-memory, for tests and the mock device).
///
/// Implementations must be safe to <see cref="Open"/> again after a <see cref="Close"/>.
/// </summary>
public interface ISerialTransport : IDisposable
{
    /// <summary>Human-readable description of the endpoint, e.g. "COM5 @ 115200" or "loopback".</summary>
    string Description { get; }

    bool IsOpen { get; }

    /// <summary>Open the link. Throws on failure (port busy, missing, etc.).</summary>
    void Open();

    void Close();

    /// <summary>Write raw bytes to the device. May throw if the link dropped.</summary>
    void Write(byte[] data);

    /// <summary>Raised on the arrival of raw bytes (not necessarily frame-aligned).</summary>
    event Action<byte[]>? DataReceived;

    /// <summary>Raised when the link drops unexpectedly (unplug, I/O error).</summary>
    event Action<Exception?>? Disconnected;
}
