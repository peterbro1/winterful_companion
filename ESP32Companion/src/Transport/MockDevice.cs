using System.Security.Cryptography;
using ESP32Companion.Models;

namespace ESP32Companion.Transport;

/// <summary>
/// Simulates the ESP32-S3 device on the far end of a <see cref="LoopbackTransport"/>.
/// It performs the firmware side of the handshake (replies to Probe / boot-sends Hello),
/// decodes the stats/media/display/settings/friends frames the PC sends (recording the latest of
/// each for assertions), accepts a firmware update over USB like firmware 1.4 does (checking the
/// MD5), and can emit rotary/button/touch/NFC input and status reports on demand.
///
/// Used by the self-test and the "mock device" tray mode so the app can be exercised
/// end-to-end with no hardware present.
/// </summary>
public sealed class MockDevice
{
    private readonly LoopbackTransport _link;
    private readonly FrameParser _parser = new();

    public string FirmwareVersion { get; set; } = "1.0.0-mock";
    public string Model { get; set; } = "Elecrow-CrowPanel-1.28-mock";

    // Latest decoded messages from the PC — handy for tests.
    public StatsMessage? LastStats { get; private set; }
    public MediaMessage? LastMedia { get; private set; }
    public DisplayMessage? LastDisplay { get; private set; }
    public MenuMessage? LastMenu { get; private set; }
    public SettingsMessage? LastSettings { get; private set; }
    public FriendsMessage? LastFriends { get; private set; }
    /// <summary>The last firmware image received over USB and accepted (MD5 matched).</summary>
    public byte[]? InstalledImage { get; private set; }
    /// <summary>Test hook: drop the ack of this many chunks, to exercise the PC's resend.</summary>
    public int DropChunkAcks { get; set; }
    public bool HandshakeComplete { get; private set; }

    public event Action<MessageType, byte[]>? FrameFromPc;

    public MockDevice(LoopbackTransport link)
    {
        _link = link;
        _link.DeviceReceived += OnBytesFromPc;
        _link.Opened += SendBootHello;
    }

    private void SendBootHello()
    {
        // Real firmware announces itself as soon as the USB host opens the port.
        Send(MessageType.Hello, new HelloMessage
        {
            Proto = FrameCodec.ProtocolVersion,
            Fw = FirmwareVersion,
            Dev = Model,
            Id = "mock-0001",
        });
    }

    private void OnBytesFromPc(byte[] bytes)
    {
        foreach (var frame in _parser.Push(bytes))
        {
            var type = (MessageType)frame.Type;
            FrameFromPc?.Invoke(type, frame.Payload);
            switch (type)
            {
                case MessageType.Probe:
                    SendBootHello();
                    break;
                case MessageType.HelloAck:
                    HandshakeComplete = true;
                    break;
                case MessageType.Ping:
                    Send(MessageType.Ack, new AckMessage { Ok = true, Re = (int)MessageType.Ping });
                    break;
                case MessageType.Stats:
                    LastStats = ProtocolJson.Deserialize<StatsMessage>(frame.Payload);
                    break;
                case MessageType.Media:
                    LastMedia = ProtocolJson.Deserialize<MediaMessage>(frame.Payload);
                    break;
                case MessageType.Display:
                    LastDisplay = ProtocolJson.Deserialize<DisplayMessage>(frame.Payload);
                    break;
                case MessageType.Menu:
                    LastMenu = ProtocolJson.Deserialize<MenuMessage>(frame.Payload);
                    break;
                case MessageType.Settings:
                    LastSettings = ProtocolJson.Deserialize<SettingsMessage>(frame.Payload);
                    break;
                case MessageType.Friends:
                    LastFriends = ProtocolJson.Deserialize<FriendsMessage>(frame.Payload);
                    break;
                case MessageType.FwBegin:
                case MessageType.FwChunk:
                case MessageType.FwEnd:
                    OnFirmwareFrame(type, frame.Payload);
                    break;
            }
        }
    }

    // ---- firmware update over USB (what firmware 1.4 does) ----

    private FwBeginMessage? _fwBegin;
    private MemoryStream? _fwImage;

    private void OnFirmwareFrame(MessageType type, byte[] payload)
    {
        switch (type)
        {
            case MessageType.FwBegin:
                _fwBegin = ProtocolJson.Deserialize<FwBeginMessage>(payload);
                _fwImage = new MemoryStream();
                Send(MessageType.Ack, new AckMessage { Ok = _fwBegin is { Size: > 0 }, Re = (int)type });
                break;

            case MessageType.FwChunk:
                if (_fwImage is null || payload.Length < 4) { Send(MessageType.Ack, new AckMessage { Ok = false, Re = (int)type, Err = "no update" }); return; }
                int offset = BitConverter.ToInt32(payload, 0);
                if (offset == _fwImage.Length) _fwImage.Write(payload, 4, payload.Length - 4); // else: ask for what we expect
                if (DropChunkAcks > 0) { DropChunkAcks--; return; }
                Send(MessageType.Ack, new AckMessage { Ok = true, Re = (int)type, Off = (int)_fwImage.Length });
                break;

            case MessageType.FwEnd:
                var image = _fwImage?.ToArray() ?? Array.Empty<byte>();
                bool ok = _fwBegin is not null && image.Length == _fwBegin.Size &&
                          Convert.ToHexString(MD5.HashData(image)).Equals(_fwBegin.Md5, StringComparison.OrdinalIgnoreCase);
                if (ok) { InstalledImage = image; FirmwareVersion = _fwBegin!.Version; }
                Send(MessageType.Ack, new AckMessage { Ok = ok, Re = (int)type, Err = ok ? null : "md5 mismatch" });
                _fwImage = null;
                break;
        }
    }

    private void Send<T>(MessageType type, T payload)
        => _link.DeviceWrite(FrameCodec.Encode((byte)type, ProtocolJson.Serialize(payload)));

    // ---- input emitters (what a user turning/pressing the knob produces) ----

    public void EmitRotary(int delta, int pos = 0)
        => Send(MessageType.Input, new InputMessage { Src = "rotary", Delta = delta, Pos = pos });

    public void EmitButton(string action)
        => Send(MessageType.Input, new InputMessage { Src = "button", Action = action });

    public void EmitTouchTap(int x, int y)
        => Send(MessageType.Input, new InputMessage { Src = "touch", Action = "tap", X = x, Y = y });

    public void EmitTouchSwipe(string dir)
        => Send(MessageType.Input, new InputMessage { Src = "touch", Action = "swipe", Dir = dir });

    public void EmitNfc(string uid, string? menu = null)
        => Send(MessageType.Input, new InputMessage { Src = "nfc", Uid = uid, Menu = menu });

    public void EmitStatus(DeviceStatusMessage status) => Send(MessageType.Status, status);
}
