using System.IO.Ports;

namespace ESP32Companion.Transport;

/// <summary>
/// Real USB CDC serial transport over a Windows COM port.
///
/// ASSUMPTION: the Elecrow 1.28" ESP32-S3 board enumerates as a USB CDC ACM device, so it
/// appears as a standard COM port and the baud rate is nominal (USB CDC ignores it, but the
/// value is still configurable for adapters that care). This is the default for ESP32-S3
/// "USB CDC On Boot" firmware. See LIMITATIONS.md.
/// </summary>
public sealed class SerialTransport : ISerialTransport
{
    private readonly string _portName;
    private readonly int _baud;
    private SerialPort? _port;
    private readonly byte[] _readBuffer = new byte[4096];

    public SerialTransport(string portName, int baud)
    {
        _portName = portName;
        _baud = baud;
    }

    public string Description => $"{_portName} @ {_baud}";
    public bool IsOpen => _port?.IsOpen == true;

    public event Action<byte[]>? DataReceived;
    public event Action<Exception?>? Disconnected;

    public void Open()
    {
        var port = new SerialPort(_portName, _baud)
        {
            ReadTimeout = 500,
            WriteTimeout = 1000,
            // Do NOT assert DTR/RTS. On ESP32-S3 boards in USB Serial/JTAG (HWCDC) mode these
            // control lines are wired to the chip's reset (EN) and boot (GPIO0) pins, so asserting
            // them on open resets the board into the bootloader (black screen + ROM-banner loop).
            // HWCDC does not need DTR to detect the host, so leaving them low is correct here.
            DtrEnable = false,
            RtsEnable = false,
        };
        port.DataReceived += OnDataReceived;
        port.ErrorReceived += OnErrorReceived;
        port.Open();
        port.DiscardInBuffer();
        _port = port;
    }

    private void OnDataReceived(object sender, SerialDataReceivedEventArgs e)
    {
        try
        {
            var port = _port;
            if (port is null || !port.IsOpen) return;
            int available = port.BytesToRead;
            while (available > 0)
            {
                int n = port.Read(_readBuffer, 0, Math.Min(available, _readBuffer.Length));
                if (n <= 0) break;
                var chunk = new byte[n];
                Array.Copy(_readBuffer, chunk, n);
                DataReceived?.Invoke(chunk);
                available = port.BytesToRead;
            }
        }
        catch (Exception ex)
        {
            RaiseDisconnected(ex);
        }
    }

    private void OnErrorReceived(object sender, SerialErrorReceivedEventArgs e)
        => RaiseDisconnected(new IOException($"Serial error: {e.EventType}"));

    public void Write(byte[] data)
    {
        var port = _port ?? throw new InvalidOperationException("Port not open.");
        try
        {
            port.Write(data, 0, data.Length);
        }
        catch (Exception ex)
        {
            RaiseDisconnected(ex);
            throw;
        }
    }

    private void RaiseDisconnected(Exception? ex)
    {
        // Fire once; closing the port suppresses further noise.
        try { Disconnected?.Invoke(ex); } catch { /* ignore */ }
    }

    public void Close()
    {
        var port = _port;
        _port = null;
        if (port is null) return;
        try
        {
            port.DataReceived -= OnDataReceived;
            port.ErrorReceived -= OnErrorReceived;
            if (port.IsOpen) port.Close();
        }
        catch { /* ignore */ }
        finally { port.Dispose(); }
    }

    public void Dispose() => Close();
}
