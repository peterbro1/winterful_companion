using System.Windows.Forms;
using ESP32Companion.App;
using ESP32Companion.Firmware;

namespace ESP32Companion;

internal static class Program
{
    internal const string SingleInstanceMutex = "ESP32Companion.SingleInstance";

    /// <summary>Set by a second launch so the running instance opens its Settings window.</summary>
    internal const string ShowSettingsEvent = "ESP32Companion.ShowSettings";

    [STAThread]
    private static void Main(string[] args)
    {
        // After a self-update the new exe is started while the old one is still shutting down (and
        // still holds the mutex), so wait for it rather than exiting as a "second instance".
        bool updated = args.Any(a => string.Equals(a, GitHubReleases.UpdatedArg, StringComparison.OrdinalIgnoreCase));

        using var mutex = new Mutex(initiallyOwned: false, SingleInstanceMutex);
        bool owned;
        try
        {
            owned = mutex.WaitOne(updated ? TimeSpan.FromSeconds(20) : TimeSpan.Zero, exitContext: false);
        }
        catch (AbandonedMutexException)
        {
            // The previous owner died without releasing; we now hold it.
            owned = true;
        }
        if (!owned)
        {
            // Already running (in the tray): starting the exe again opens its Settings window.
            try { using var show = EventWaitHandle.OpenExisting(ShowSettingsEvent); show.Set(); } catch { }
            return;
        }

        // A previous self-update leaves the replaced exe behind as ".old"; remove it once it's unlocked.
        ThreadPool.QueueUserWorkItem(_ => GitHubReleases.CleanUpOldExe());

        AppLog.Write($"--- ESP32Companion {Application.ProductVersion.Split('+')[0]} starting");
        Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
        Application.ThreadException += (_, e) =>
        {
            AppLog.Write($"UI error: {e.Exception}");
            MessageBox.Show($"Something went wrong: {e.Exception.Message}\n\nDetails are in {AppLog.FilePath}",
                "Dial Companion", MessageBoxButtons.OK, MessageBoxIcon.Error);
        };
        AppDomain.CurrentDomain.UnhandledException += (_, e) => AppLog.Write($"Fatal error: {e.ExceptionObject}");

        try
        {
            ApplicationConfiguration.Initialize();
            // `using` so the context is disposed (tray icon removed, serial port closed) before we
            // release the mutex below.
            using var context = new TrayApplicationContext(updated);
            Application.Run(context);
        }
        finally
        {
            try { mutex.ReleaseMutex(); } catch { /* not owned / already released */ }
        }
    }
}
