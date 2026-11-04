using System.Text.Json;
using ESP32Companion.Models;

namespace ESP32Companion.Integrations;

/// <summary>
/// Feeds the Dial's Friends menu: which Steam friends are online (and what they're playing) and
/// whether your game servers are up. Polls on <see cref="FriendsConfig.RefreshSeconds"/> in the
/// background and raises <see cref="Updated"/> only when something changed, or when a friend just
/// came online (<see cref="FriendsMessage.Joined"/>, which the Dial pops up once). Does nothing
/// while neither Steam nor any server is configured.
/// </summary>
public sealed class FriendsService : IDisposable
{
    private const int MaxEntries = 8, MaxNameLength = 16;

    private static readonly HttpClient Http = new() { Timeout = TimeSpan.FromSeconds(10) };
    private readonly FriendsConfig _cfg;
    private System.Threading.Timer? _timer;
    private int _polling;

    private HashSet<string>? _onlineBefore;   // friend names online at the previous poll (null = first poll)
    private string? _lastContent;
    private bool _warnedPrivateList;

    /// <summary>The latest list, for re-sending when the Dial reconnects.</summary>
    public FriendsMessage? Latest { get; private set; }

    public event Action<FriendsMessage>? Updated;
    public event Action<string>? Log;

    public FriendsService(FriendsConfig cfg) => _cfg = cfg;

    private bool SteamConfigured => !string.IsNullOrWhiteSpace(_cfg.SteamApiKey) && !string.IsNullOrWhiteSpace(_cfg.SteamId);
    public bool Configured => SteamConfigured || _cfg.Servers.Any(s => !string.IsNullOrWhiteSpace(s.Host));

    public void Start()
    {
        if (!Configured) return;
        _timer = new System.Threading.Timer(_ => Poll(), null,
            dueTime: TimeSpan.FromSeconds(3), period: TimeSpan.FromSeconds(Math.Max(15, _cfg.RefreshSeconds)));
    }

    /// <summary>One poll; skipped if the previous one is still running (slow server timeouts).</summary>
    public void Poll()
    {
        if (Interlocked.Exchange(ref _polling, 1) == 1) return;
        try
        {
            var names = new List<string>();
            var info = new List<string>();

            var friends = SteamConfigured ? GetSteamFriendsOnline() : new List<(string Name, string Info)>();
            foreach (var (name, game) in friends) { names.Add(Short(name)); info.Add(game); }

            foreach (var server in _cfg.Servers.Where(s => !string.IsNullOrWhiteSpace(s.Host)))
            {
                var status = GameServerQuery.Query(server.Kind, server.Host.Trim(), server.Port);
                names.Add(Short(string.IsNullOrWhiteSpace(server.Name) ? server.Host : server.Name));
                info.Add(status.Up ? $"{status.Players}/{status.MaxPlayers}" : "down");
            }

            // Who came online since last time (never on the first poll, so startup isn't a flood).
            var online = friends.Select(f => f.Name).ToHashSet();
            string? joined = _onlineBefore is null ? null : friends.Select(f => f.Name).FirstOrDefault(n => !_onlineBefore.Contains(n));
            _onlineBefore = online;

            var message = new FriendsMessage
            {
                Names = names.Take(MaxEntries).ToList(),
                Info = info.Take(MaxEntries).ToList(),
                Online = friends.Count,
                Joined = joined is null ? null : Short(joined),
            };
            var content = string.Join("\u0001", message.Names.Concat(message.Info)) + "|" + message.Online;
            Latest = new FriendsMessage { Names = message.Names, Info = message.Info, Online = message.Online };
            if (content == _lastContent && joined is null) return;
            _lastContent = content;
            Updated?.Invoke(message);
        }
        catch (Exception ex)
        {
            Log?.Invoke($"Friends: {ex.Message}");
        }
        finally
        {
            Volatile.Write(ref _polling, 0);
        }
    }

    /// <summary>Online Steam friends as (name, game or "online"), playing first.</summary>
    private List<(string Name, string Info)> GetSteamFriendsOnline()
    {
        var key = Uri.EscapeDataString(_cfg.SteamApiKey.Trim());
        var me = Uri.EscapeDataString(_cfg.SteamId.Trim());
        List<string> ids;
        try
        {
            using var list = JsonDocument.Parse(Http.GetStringAsync(
                $"https://api.steampowered.com/ISteamUser/GetFriendList/v1/?key={key}&steamid={me}&relationship=friend")
                .GetAwaiter().GetResult());
            ids = list.RootElement.GetProperty("friendslist").GetProperty("friends").EnumerateArray()
                .Select(f => f.GetProperty("steamid").GetString()!).ToList();
        }
        catch (HttpRequestException ex) when (ex.StatusCode == System.Net.HttpStatusCode.Unauthorized)
        {
            // Steam answers 401 for a private friends list (and for a bad key).
            if (!_warnedPrivateList)
            {
                _warnedPrivateList = true;
                Log?.Invoke("Friends: Steam refused the friends list — check the API key and make your friends list public.");
            }
            return new();
        }

        var result = new List<(string Name, string Info, bool Playing)>();
        foreach (var batch in ids.Chunk(100))
        {
            using var summaries = JsonDocument.Parse(Http.GetStringAsync(
                $"https://api.steampowered.com/ISteamUser/GetPlayerSummaries/v2/?key={key}&steamids={string.Join(',', batch)}")
                .GetAwaiter().GetResult());
            foreach (var p in summaries.RootElement.GetProperty("response").GetProperty("players").EnumerateArray())
            {
                if (!p.TryGetProperty("personastate", out var state) || state.GetInt32() == 0) continue; // offline
                var name = p.TryGetProperty("personaname", out var n) ? n.GetString() ?? "?" : "?";
                var game = p.TryGetProperty("gameextrainfo", out var g) ? g.GetString() : null;
                result.Add((name, game ?? "online", game is not null));
            }
        }
        return result.OrderByDescending(f => f.Playing).ThenBy(f => f.Name, StringComparer.OrdinalIgnoreCase)
            .Select(f => (f.Name, f.Info)).ToList();
    }

    private static string Short(string s) => s.Length <= MaxNameLength ? s : s[..MaxNameLength];

    public void Dispose() => _timer?.Dispose();
}
