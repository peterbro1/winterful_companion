using ESP32Companion.Models;
using Windows.Media.Control;

namespace ESP32Companion.Monitoring;

/// <summary>
/// Reads the system "now playing" session via the Windows Runtime
/// GlobalSystemMediaTransportControls API — the same source the volume flyout uses, so it
/// works for Spotify, browser media, Groove, etc. without any per-app integration.
///
/// All WinRT access is wrapped: on an older OS or a transient failure it simply reports
/// "nothing playing" instead of throwing.
/// </summary>
public sealed class MediaInfoProvider
{
    private GlobalSystemMediaTransportControlsSessionManager? _manager;

    public MediaMessage Current()
    {
        try
        {
            _manager ??= GlobalSystemMediaTransportControlsSessionManager
                .RequestAsync().AsTask().GetAwaiter().GetResult();

            var session = _manager?.GetCurrentSession();
            if (session is null) return new MediaMessage { Playing = false };

            var props = session.TryGetMediaPropertiesAsync().AsTask().GetAwaiter().GetResult();
            var playback = session.GetPlaybackInfo();
            bool playing = playback.PlaybackStatus ==
                GlobalSystemMediaTransportControlsSessionPlaybackStatus.Playing;

            return new MediaMessage
            {
                Playing = playing,
                Title = string.IsNullOrWhiteSpace(props.Title) ? null : props.Title,
                Artist = string.IsNullOrWhiteSpace(props.Artist) ? null : props.Artist,
                App = session.SourceAppUserModelId,
            };
        }
        catch
        {
            return new MediaMessage { Playing = false };
        }
    }
}
