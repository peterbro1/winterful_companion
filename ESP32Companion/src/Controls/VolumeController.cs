using System.Runtime.InteropServices;

namespace ESP32Companion.Controls;

/// <summary>
/// System volume control via the Core Audio <c>IAudioEndpointVolume</c> COM interface on the
/// default render device, plus the same for the default microphone. No extra dependency — the three small COM interfaces and the
/// MMDeviceEnumerator CoClass are declared inline.
///
/// All calls are best-effort: if the audio endpoint can't be obtained they no-op rather than throw.
/// </summary>
public sealed class VolumeController
{
    public void VolumeUp(float step = 0.02f) => Nudge(step);
    public void VolumeDown(float step = 0.02f) => Nudge(-step);

    private static void Nudge(float delta)
    {
        WithEndpoint(EDataFlow.eRender, ERole.eMultimedia, ep =>
        {
            ep.GetMasterVolumeLevelScalar(out float cur);
            float next = Math.Clamp(cur + delta, 0f, 1f);
            var empty = Guid.Empty;
            ep.SetMasterVolumeLevelScalar(next, ref empty);
            if (next > 0f) ep.SetMute(false, ref empty); // raising volume unmutes, like the OS does
        });
    }

    public void ToggleMute()
    {
        WithEndpoint(EDataFlow.eRender, ERole.eMultimedia, ep =>
        {
            ep.GetMute(out bool muted);
            var empty = Guid.Empty;
            ep.SetMute(!muted, ref empty);
        });
    }

    public void SetMute(bool mute)
    {
        WithEndpoint(EDataFlow.eRender, ERole.eMultimedia, ep => { var empty = Guid.Empty; ep.SetMute(mute, ref empty); });
    }

    /// <summary>Whether the default output is muted (false if unavailable).</summary>
    public bool IsMuted()
    {
        bool result = false;
        WithEndpoint(EDataFlow.eRender, ERole.eMultimedia, ep => { ep.GetMute(out bool muted); result = muted; });
        return result;
    }

    /// <summary>Current master volume 0-100, or -1 if unavailable.</summary>
    public int GetVolumePercent()
    {
        int result = -1;
        WithEndpoint(EDataFlow.eRender, ERole.eMultimedia, ep => { ep.GetMasterVolumeLevelScalar(out float v); result = (int)Math.Round(v * 100); });
        return result;
    }

    // ---- microphone (default capture device) -------------------------
    // Chat apps often record from the default *communications* device, which can differ from the
    // default one; mute changes go to both so the Dial's mic button mutes you everywhere.

    public void MicVolumeUp(float step = 0.02f) => NudgeMic(step);
    public void MicVolumeDown(float step = 0.02f) => NudgeMic(-step);

    private static void NudgeMic(float delta)
    {
        // Unlike the speakers, raising the mic level does not unmute it: muted should stay muted.
        WithEndpoint(EDataFlow.eCapture, ERole.eConsole, ep =>
        {
            ep.GetMasterVolumeLevelScalar(out float cur);
            var empty = Guid.Empty;
            ep.SetMasterVolumeLevelScalar(Math.Clamp(cur + delta, 0f, 1f), ref empty);
        });
    }

    public void ToggleMicMute() => SetMicMute(!IsMicMuted());

    public void SetMicMute(bool mute)
    {
        foreach (var role in new[] { ERole.eConsole, ERole.eCommunications })
            WithEndpoint(EDataFlow.eCapture, role, ep => { var empty = Guid.Empty; ep.SetMute(mute, ref empty); });
    }

    /// <summary>Whether the default microphone is muted (false if there is none).</summary>
    public bool IsMicMuted()
    {
        bool result = false;
        WithEndpoint(EDataFlow.eCapture, ERole.eConsole, ep => { ep.GetMute(out bool muted); result = muted; });
        return result;
    }

    /// <summary>Default microphone level 0-100, or -1 if there is no microphone.</summary>
    public int GetMicVolumePercent()
    {
        int result = -1;
        WithEndpoint(EDataFlow.eCapture, ERole.eConsole, ep => { ep.GetMasterVolumeLevelScalar(out float v); result = (int)Math.Round(v * 100); });
        return result;
    }

    private static void WithEndpoint(EDataFlow flow, ERole role, Action<IAudioEndpointVolume> action)
    {
        IMMDeviceEnumerator? enumerator = null;
        IMMDevice? device = null;
        IAudioEndpointVolume? endpoint = null;
        try
        {
            enumerator = (IMMDeviceEnumerator)new MMDeviceEnumerator();
            if (enumerator.GetDefaultAudioEndpoint(flow, role, out device) != 0 || device is null) return; // no such device
            var iid = typeof(IAudioEndpointVolume).GUID;
            device.Activate(ref iid, CLSCTX_ALL, IntPtr.Zero, out object epObj);
            endpoint = (IAudioEndpointVolume)epObj;
            action(endpoint);
        }
        catch
        {
            // Audio service down — ignore.
        }
        finally
        {
            if (endpoint is not null) Marshal.ReleaseComObject(endpoint);
            if (device is not null) Marshal.ReleaseComObject(device);
            if (enumerator is not null) Marshal.ReleaseComObject(enumerator);
        }
    }

    private const uint CLSCTX_ALL = 23;

    private enum EDataFlow { eRender, eCapture, eAll }
    private enum ERole { eConsole, eMultimedia, eCommunications }

    [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")]
    private class MMDeviceEnumerator { }

    [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMMDeviceEnumerator
    {
        int NotImpl1();
        [PreserveSig] int GetDefaultAudioEndpoint(EDataFlow dataFlow, ERole role, out IMMDevice ppDevice);
        // remaining methods unused
    }

    [ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMMDevice
    {
        [PreserveSig] int Activate(ref Guid iid, uint dwClsCtx, IntPtr pActivationParams,
            [MarshalAs(UnmanagedType.IUnknown)] out object ppInterface);
        // remaining methods unused
    }

    [ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"),
     InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IAudioEndpointVolume
    {
        int NotImpl1();
        int NotImpl2();
        [PreserveSig] int GetChannelCount(out uint pnChannelCount);
        [PreserveSig] int SetMasterVolumeLevel(float fLevelDB, ref Guid pguidEventContext);
        [PreserveSig] int SetMasterVolumeLevelScalar(float fLevel, ref Guid pguidEventContext);
        [PreserveSig] int GetMasterVolumeLevel(out float pfLevelDB);
        [PreserveSig] int GetMasterVolumeLevelScalar(out float pfLevel);
        [PreserveSig] int SetChannelVolumeLevel(uint nChannel, float fLevelDB, ref Guid pguidEventContext);
        [PreserveSig] int SetChannelVolumeLevelScalar(uint nChannel, float fLevel, ref Guid pguidEventContext);
        [PreserveSig] int GetChannelVolumeLevel(uint nChannel, out float pfLevelDB);
        [PreserveSig] int GetChannelVolumeLevelScalar(uint nChannel, out float pfLevel);
        [PreserveSig] int SetMute([MarshalAs(UnmanagedType.Bool)] bool bMute, ref Guid pguidEventContext);
        [PreserveSig] int GetMute(out bool pbMute);
        // remaining methods unused
    }
}
