using System.Net.Sockets;
using System.Text;
using System.Text.Json;

namespace ESP32Companion.Integrations;

/// <summary>Players on a game server, or null fields when it didn't answer.</summary>
public sealed record ServerStatus(bool Up, int Players, int MaxPlayers);

/// <summary>
/// Direct status queries for game servers, no third-party service in between:
/// <list type="bullet">
///   <item>Minecraft (Java) "Server List Ping" over TCP;</item>
///   <item>Source-engine <c>A2S_INFO</c> over UDP (CS2, TF2, Garry's Mod, Rust, ARK, …).</item>
/// </list>
/// Both give up after <see cref="TimeoutMs"/> and report the server as down.
/// </summary>
public static class GameServerQuery
{
    public const int TimeoutMs = 3000;

    public static ServerStatus Query(string kind, string host, int port)
    {
        try
        {
            return string.Equals(kind, "source", StringComparison.OrdinalIgnoreCase)
                ? QuerySource(host, port)
                : QueryMinecraft(host, port);
        }
        catch
        {
            return new ServerStatus(false, 0, 0);
        }
    }

    // ---- Minecraft: https://wiki.vg/Server_List_Ping ----------------------

    private static ServerStatus QueryMinecraft(string host, int port)
    {
        using var tcp = new TcpClient { ReceiveTimeout = TimeoutMs, SendTimeout = TimeoutMs };
        if (!tcp.ConnectAsync(host, port).Wait(TimeoutMs)) return new ServerStatus(false, 0, 0);
        using var stream = tcp.GetStream();

        // Handshake (id 0x00): protocol version (-1 = "any"), address, port, next state 1 (status).
        var handshake = new List<byte>();
        WriteVarInt(handshake, 0x00);
        WriteVarInt(handshake, -1);
        var hostBytes = Encoding.UTF8.GetBytes(host);
        WriteVarInt(handshake, hostBytes.Length);
        handshake.AddRange(hostBytes);
        handshake.Add((byte)(port >> 8));
        handshake.Add((byte)port);
        WriteVarInt(handshake, 1);
        WritePacket(stream, handshake);
        WritePacket(stream, new List<byte> { 0x00 }); // status request

        ReadVarInt(stream);                       // packet length
        if (ReadVarInt(stream) != 0x00) return new ServerStatus(false, 0, 0);
        int jsonLength = ReadVarInt(stream);
        var json = new byte[jsonLength];
        for (int read = 0; read < jsonLength;)
        {
            int n = stream.Read(json, read, jsonLength - read);
            if (n <= 0) throw new EndOfStreamException();
            read += n;
        }

        using var doc = JsonDocument.Parse(json);
        var players = doc.RootElement.GetProperty("players");
        return new ServerStatus(true, players.GetProperty("online").GetInt32(), players.GetProperty("max").GetInt32());
    }

    private static void WritePacket(Stream stream, List<byte> body)
    {
        var packet = new List<byte>();
        WriteVarInt(packet, body.Count);
        packet.AddRange(body);
        stream.Write(packet.ToArray());
    }

    private static void WriteVarInt(List<byte> buffer, int value)
    {
        uint v = unchecked((uint)value);
        do
        {
            byte b = (byte)(v & 0x7F);
            v >>= 7;
            if (v != 0) b |= 0x80;
            buffer.Add(b);
        } while (v != 0);
    }

    private static int ReadVarInt(Stream stream)
    {
        int value = 0;
        for (int shift = 0; shift < 35; shift += 7)
        {
            int b = stream.ReadByte();
            if (b < 0) throw new EndOfStreamException();
            value |= (b & 0x7F) << shift;
            if ((b & 0x80) == 0) return value;
        }
        throw new InvalidDataException("VarInt too long.");
    }

    // ---- Source: https://developer.valvesoftware.com/wiki/Server_queries#A2S_INFO ----

    private static ServerStatus QuerySource(string host, int port)
    {
        using var udp = new UdpClient();
        udp.Client.ReceiveTimeout = TimeoutMs;
        udp.Connect(host, port);

        var request = new List<byte> { 0xFF, 0xFF, 0xFF, 0xFF, 0x54 };
        request.AddRange(Encoding.ASCII.GetBytes("Source Engine Query\0"));
        udp.Send(request.ToArray());

        var remote = new System.Net.IPEndPoint(System.Net.IPAddress.Any, 0);
        var reply = udp.Receive(ref remote);

        // Newer servers first answer with a challenge ('A' + 4 bytes) that must be appended.
        if (reply.Length >= 9 && reply[4] == 0x41)
        {
            request.AddRange(reply.AsSpan(5, 4).ToArray());
            udp.Send(request.ToArray());
            reply = udp.Receive(ref remote);
        }
        if (reply.Length < 6 || reply[4] != 0x49) return new ServerStatus(false, 0, 0);

        // 'I', protocol, then name, map, folder, game (null-terminated), app id (short), players, max.
        int i = 6;
        for (int field = 0; field < 4; field++)
        {
            while (i < reply.Length && reply[i] != 0) i++;
            i++;
        }
        i += 2; // app id
        if (i + 1 >= reply.Length) return new ServerStatus(true, 0, 0);
        return new ServerStatus(true, reply[i], reply[i + 1]);
    }
}
