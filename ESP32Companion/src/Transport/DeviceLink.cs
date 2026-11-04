using ESP32Companion.Models;

namespace ESP32Companion.Transport;

/// <summary>
/// The device connection as the rest of the app sees it: it opens a transport (a real COM
/// port, an auto-detected one, or the in-memory mock), runs the versioned handshake, decodes
/// inbound frames into typed events, exposes send helpers for the outbound messages, and
/// transparently reconnects after an unplug.
///
/// Events may fire on background threads; UI subscribers must marshal to the UI thread.
/// </summary>
public sealed class DeviceLink : IDisposable
{
    private readonly SerialConfig _cfg;
    private readonly bool _useMock;

    private readonly object _sync = new();
    private ISerialTransport? _transport;
    private FrameParser _parser = new();

    private Thread? _worker;
    private volatile bool _running;
    private volatile bool _connected;
    private readonly ManualResetEventSlim _reconnectSignal = new(false);

    // Handshake gate: set when a Hello arrives during a probe.
    private volatile HelloMessage? _pendingHello;
    private ManualResetEventSlim? _helloGate;

    /// <summary>Non-null when running in mock mode — lets the UI drive simulated input.</summary>
    public MockDevice? Mock { get; private set; }

    public bool IsConnected => _connected;
    public string Status { get; private set; } = "Disconnected";
    public HelloMessage? Device { get; private set; }

    public event Action<HelloMessage>? Connected;
    public event Action? ConnectionLost;
    public event Action<string>? StatusChanged;
    public event Action<InputMessage>? InputReceived;
    public event Action<LogMessage>? DeviceLog;
    public event Action<AckMessage>? AckReceived;
    public event Action<DeviceStatusMessage>? DeviceStatusReceived;

    public DeviceLink(SerialConfig cfg, bool useMock)
    {
        _cfg = cfg;
        _useMock = useMock;
    }

    public void Start()
    {
        if (_running) return;
        _running = true;
        _worker = new Thread(RunLoop) { IsBackground = true, Name = "DeviceLink" };
        _worker.Start();
    }

    public void Stop()
    {
        _running = false;
        _reconnectSignal.Set();
        lock (_sync) { CloseTransportLocked(); }
        _worker?.Join(2000);
    }

    // ---- connection loop ----------------------------------------------

    private void RunLoop()
    {
        while (_running)
        {
            if (!_connected)
            {
                try
                {
                    if (TryConnect()) { /* stay connected, wait for a drop */ }
                    else SetStatus(_useMock ? "Mock unavailable" : "No device found");
                }
                catch (Exception ex)
                {
                    SetStatus($"Connect error: {ex.Message}");
                }

                if (!_connected)
                {
                    // Wait before retrying, but wake immediately on Stop().
                    _reconnectSignal.Wait(Math.Max(500, _cfg.ReconnectIntervalMs));
                    _reconnectSignal.Reset();
                    continue;
                }
            }

            // Connected: block until a disconnect wakes us.
            _reconnectSignal.Wait(1000);
            _reconnectSignal.Reset();
        }
    }

    private bool TryConnect()
    {
        if (_useMock)
        {
            var loop = new LoopbackTransport();
            Mock = new MockDevice(loop);
            return Attach(loop, probe: false); // mock boot-sends Hello on Open()
        }

        // An explicitly configured port is AUTHORITATIVE: use only it, and accept it even if the
        // firmware doesn't answer the probe (the user asserted this is the device). We never scan
        // other ports in this case, so the app can't wander onto an unrelated COM port.
        if (!string.IsNullOrWhiteSpace(_cfg.PortName))
            return TryPort(_cfg.PortName, requireHandshake: false);

        if (!_cfg.AutoDetect) { SetStatus("No COM port set and auto-detect is off."); return false; }

        // Auto-detect: probe ONLY ports whose USB VID/PID matches (Bluetooth and unrelated ports
        // are excluded). A match still has to complete the handshake to be selected.
        var candidates = SerialPortEnumerator.CandidatesFor(_cfg.VidPidFilters);
        if (candidates.Count == 0) { SetStatus("Searching… no matching USB serial device found."); return false; }

        SetStatus("Searching for device…");
        string? matchedButSilent = null;
        foreach (var candidate in candidates)
        {
            if (!_running) return false;
            if (TryPort(candidate.PortName, requireHandshake: true)) return true;
            matchedButSilent = candidate.PortName;
        }
        if (matchedButSilent is not null)
            SetStatus($"Found a device on {matchedButSilent} but it didn't respond — is the companion firmware flashed?");
        return false;
    }

    private bool TryPort(string portName, bool requireHandshake)
    {
        SetStatus(requireHandshake ? $"Probing {portName}…" : $"Connecting to {portName}…");
        var transport = new SerialTransport(portName, _cfg.BaudRate);
        try
        {
            return Attach(transport, probe: true, requireHandshake);
        }
        catch (Exception)
        {
            transport.Dispose();
            return false;
        }
    }

    /// <summary>
    /// Wire up a transport, open it, and (if required) complete the handshake. When
    /// <paramref name="requireHandshake"/> is false, a port that opens is accepted even without a
    /// Hello (used for an explicitly chosen port). Returns true on success.
    /// </summary>
    private bool Attach(ISerialTransport transport, bool probe, bool requireHandshake = true)
    {
        _parser = new FrameParser();
        _pendingHello = null;
        _helloGate = new ManualResetEventSlim(false);

        transport.DataReceived += OnBytes;
        transport.Disconnected += OnDisconnected;

        lock (_sync) { _transport = transport; }
        transport.Open();

        if (probe)
            SendRaw(MessageType.Probe, new { });

        // Wait for the device's Hello (boot-sent or probe-triggered).
        bool gotHello = _helloGate.Wait(_cfg.HandshakeTimeoutMs);
        if (!gotHello && requireHandshake)
        {
            // No handshake and one was required — not our device (or silent). Tear down quietly.
            transport.DataReceived -= OnBytes;
            transport.Disconnected -= OnDisconnected;
            try { transport.Close(); } catch { }
            lock (_sync) { if (ReferenceEquals(_transport, transport)) _transport = null; }
            return false;
        }

        // Use the real Hello if we got one; otherwise a placeholder for the user-chosen port.
        var hello = _pendingHello ?? new HelloMessage
        {
            Proto = FrameCodec.ProtocolVersion,
            Dev = "(manual port)",
            Fw = null,
        };
        Device = hello;
        _connected = true;
        SendRaw(MessageType.HelloAck, new HelloAckMessage { Proto = FrameCodec.ProtocolVersion });
        SetStatus(gotHello
            ? $"Connected: {hello.Dev ?? "device"} fw {hello.Fw ?? "?"} on {transport.Description}"
            : $"Connected (no handshake) on {transport.Description}");
        Connected?.Invoke(hello);
        return true;
    }

    private void OnDisconnected(Exception? ex)
    {
        if (!_connected && _helloGate is { IsSet: false })
        {
            // Dropped mid-probe; let the probe time out.
            return;
        }
        if (!_connected) return;
        _connected = false;
        Device = null;
        lock (_sync) { CloseTransportLocked(); }
        SetStatus(ex is null ? "Disconnected" : $"Disconnected: {ex.Message}");
        ConnectionLost?.Invoke();
        _reconnectSignal.Set(); // kick the loop to start reconnecting
    }

    // ---- inbound frame handling ---------------------------------------

    private void OnBytes(byte[] bytes)
    {
        IReadOnlyList<Frame> frames;
        lock (_sync) { frames = _parser.Push(bytes); }
        foreach (var f in frames)
            Dispatch(f);
    }

    private void Dispatch(Frame f)
    {
        if (f.Version != FrameCodec.ProtocolVersion)
        {
            // Unknown protocol major version — ignore but surface once via status.
            SetStatus($"Ignoring frame: unsupported protocol v{f.Version}");
            return;
        }

        switch ((MessageType)f.Type)
        {
            case MessageType.Hello:
                var hello = ProtocolJson.Deserialize<HelloMessage>(f.Payload);
                if (hello is not null)
                {
                    _pendingHello = hello;
                    _helloGate?.Set();
                    // A Hello on an open link means the Dial restarted (after a firmware update, or a
                    // reset that doesn't drop USB): the port never closed, so re-run the handshake to
                    // give it its settings, shortcuts and friends again. Off the read thread.
                    if (_connected)
                        ThreadPool.QueueUserWorkItem(_ =>
                        {
                            Device = hello;
                            SendRaw(MessageType.HelloAck, new HelloAckMessage { Proto = FrameCodec.ProtocolVersion });
                            SetStatus($"Connected: {hello.Dev ?? "device"} fw {hello.Fw ?? "?"} (restarted)");
                            Connected?.Invoke(hello);
                        });
                }
                break;

            case MessageType.Input:
                var input = ProtocolJson.Deserialize<InputMessage>(f.Payload);
                if (input is not null) InputReceived?.Invoke(input);
                break;

            case MessageType.Log:
                var log = ProtocolJson.Deserialize<LogMessage>(f.Payload);
                if (log is not null) DeviceLog?.Invoke(log);
                break;

            case MessageType.Ack:
                // Most acks are advisory; the firmware updater waits on its own.
                var ack = ProtocolJson.Deserialize<AckMessage>(f.Payload);
                if (ack is not null) AckReceived?.Invoke(ack);
                break;

            case MessageType.Status:
                var status = ProtocolJson.Deserialize<DeviceStatusMessage>(f.Payload);
                if (status is not null) DeviceStatusReceived?.Invoke(status);
                break;
        }
    }

    // ---- outbound helpers ---------------------------------------------

    public void SendStats(StatsMessage m) => SendRaw(MessageType.Stats, m);
    public void SendMedia(MediaMessage m) => SendRaw(MessageType.Media, m);
    public void SendDisplay(DisplayMessage m) => SendRaw(MessageType.Display, m);
    public void SendPing() => SendRaw(MessageType.Ping, new { });
    public void SendMenu(MenuMessage m) => SendRaw(MessageType.Menu, m);
    public void SendSettings(SettingsMessage m) => SendRaw(MessageType.Settings, m);
    public void SendFriends(FriendsMessage m) => SendRaw(MessageType.Friends, m);
    public void SendFwBegin(FwBeginMessage m) => SendRaw(MessageType.FwBegin, m);
    public void SendFwEnd() => SendRaw(MessageType.FwEnd, new { });

    /// <summary>One firmware chunk: 4-byte little-endian offset, then the image bytes (binary, not JSON).</summary>
    public void SendFwChunk(int offset, ReadOnlySpan<byte> data)
    {
        var payload = new byte[4 + data.Length];
        BitConverter.TryWriteBytes(payload.AsSpan(0, 4), offset); // x86/x64 are little-endian
        data.CopyTo(payload.AsSpan(4));
        SendBytes(MessageType.FwChunk, payload);
    }

    private void SendRaw<T>(MessageType type, T payload) => SendBytes(type, ProtocolJson.Serialize(payload));

    private void SendBytes(MessageType type, ReadOnlySpan<byte> payload)
    {
        ISerialTransport? t;
        lock (_sync) { t = _transport; }
        if (t is null || !t.IsOpen) return;
        try
        {
            t.Write(FrameCodec.Encode((byte)type, payload));
        }
        catch
        {
            // Write failures are reported via the transport's Disconnected event.
        }
    }

    private void CloseTransportLocked()
    {
        if (_transport is null) return;
        try
        {
            _transport.DataReceived -= OnBytes;
            _transport.Disconnected -= OnDisconnected;
            _transport.Close();
        }
        catch { }
        _transport = null;
        Mock = null;
    }

    private void SetStatus(string s)
    {
        Status = s;
        StatusChanged?.Invoke(s);
    }

    public void Dispose() => Stop();
}
