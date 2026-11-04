namespace ESP32Companion.Transport;

/// <summary>
/// An in-memory transport for testing and the mock-device mode. It has two sides:
/// the <b>app side</b> (this <see cref="ISerialTransport"/>) and a <b>device side</b>
/// reached through <see cref="DeviceWrite"/>, <see cref="DeviceReceived"/>, and
/// <see cref="SimulateUnplug"/>. Bytes the app writes surface on <see cref="DeviceReceived"/>;
/// bytes the device writes surface on the app's <see cref="DataReceived"/>.
///
/// This is what lets the whole serial stack — handshake, framing, reconnect, stats/input —
/// be verified on a machine with no device attached.
/// </summary>
public sealed class LoopbackTransport : ISerialTransport
{
    private bool _open;

    public string Description => "loopback (mock)";
    public bool IsOpen => _open;

    public event Action<byte[]>? DataReceived;
    public event Action<Exception?>? Disconnected;

    /// <summary>Raised with bytes the app wrote — i.e. what the device would receive.</summary>
    public event Action<byte[]>? DeviceReceived;

    public void Open()
    {
        if (_open) throw new InvalidOperationException("Already open.");
        _open = true;
        Opened?.Invoke();
    }

    /// <summary>Raised when the app opens the link, so a mock device can send its boot Hello.</summary>
    public event Action? Opened;

    public void Write(byte[] data)
    {
        if (!_open) throw new InvalidOperationException("Port not open.");
        DeviceReceived?.Invoke(data);
    }

    /// <summary>Device side: push bytes toward the app (as if the device transmitted them).</summary>
    public void DeviceWrite(byte[] data)
    {
        if (_open) DataReceived?.Invoke(data);
    }

    /// <summary>Simulate a physical unplug: drop the link and notify the app.</summary>
    public void SimulateUnplug(Exception? cause = null)
    {
        if (!_open) return;
        _open = false;
        Disconnected?.Invoke(cause ?? new IOException("Mock device unplugged."));
    }

    public void Close() => _open = false;

    public void Dispose() => Close();
}
