using System.Diagnostics;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace DncDbg.Remote.Apple;

[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
public sealed record MacCatalystAppOptions
{
    public required string ApplicationId { get; init; }
    public required string AppPath { get; init; }
    public string? RuntimeVersion { get; init; }
}

public sealed class MacCatalystAppProvider : IRemoteTargetProvider
{
    private readonly MacCatalystAppOptions options;
    private readonly string app, outputRoot;
    private readonly ApplicationPackageIdentity package;
    private readonly SemaphoreSlim closeGate = new(1, 1);
    private Process? process;
    private Task<int>? exit;
    private Task? logs;
    public TargetProfile Profile { get; }
    public string Name => options.ApplicationId;
    public string ExpectedPlatform => Profile.Runtime.Platform;
    public string ExpectedArchitecture => Profile.Runtime.Architecture;
    public string? ArtifactsPath { get; private set; }

    public MacCatalystAppProvider(MacCatalystAppOptions options, string agentManifest, string outputRoot)
    {
        if (!OperatingSystem.IsMacOS() || System.Runtime.InteropServices.RuntimeInformation.ProcessArchitecture !=
            System.Runtime.InteropServices.Architecture.Arm64)
            throw new PlatformNotSupportedException("The Mac Catalyst provider requires a macOS arm64 adapter.");
        if (string.IsNullOrWhiteSpace(options.ApplicationId) || !Directory.Exists(options.AppPath) ||
            !options.AppPath.EndsWith(".app", StringComparison.OrdinalIgnoreCase))
            throw new ArgumentException("Mac Catalyst targets require an application ID and a local sealed .app bundle.");
        this.options = options;
        app = Path.GetFullPath(options.AppPath);
        this.outputRoot = Path.GetFullPath(outputRoot);
        Profile = ApplicationProfiles.ForRid("maccatalyst-arm64", agentManifest, options.RuntimeVersion);
        package = ApplicationPackagePolicy.Read(agentManifest);
    }

    public async Task AcquireAsync(string sessionId, CancellationToken token)
    {
        await ApplicationPackagePolicy.VerifyAsync(app, options.ApplicationId, Profile.Agent, package, token);
        string directory = Path.Combine(outputRoot, sessionId, "app");
        if (Path.Exists(directory))
            throw new IOException("Mac Catalyst session output already exists.");
        if (!OperatingSystem.IsMacOS())
            throw new PlatformNotSupportedException("Mac Catalyst requires macOS.");
        Directory.CreateDirectory(directory, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
        ArtifactsPath = directory;
        var start = new ProcessStartInfo(Path.Combine(app, package.ImagePath))
        {
            UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true,
            WorkingDirectory = directory,
        };
        start.Environment["DNCDBG_SESSION_ID"] = sessionId;
        start.Environment["DNCDBG_APP_SESSION_DIRECTORY"] = directory;
        token.ThrowIfCancellationRequested();
        process = Process.Start(start) ?? throw new IOException("The Mac Catalyst executable did not start.");
        exit = ObserveExitAsync(process);
        logs = Task.WhenAll(
            CopyLogAsync(process.StandardOutput.BaseStream, Path.Combine(directory, "launcher-stdout.log")),
            CopyLogAsync(process.StandardError.BaseStream, Path.Combine(directory, "launcher-stderr.log")));
        await File.WriteAllTextAsync(Path.Combine(directory, "process.json"),
            JsonSerializer.Serialize(new { pid = process.Id, sessionId }), CancellationToken.None);
    }

    public async Task<string?> ReadDescriptorAsync(CancellationToken token)
    {
        string error = Path.Combine(ArtifactsPath!, "dncdbg-startup-error.json");
        if (File.Exists(error))
            throw new PlatformNotSupportedException("Target agent startup failed: " + await File.ReadAllTextAsync(error, token));
        if (process!.HasExited)
            throw new IOException($"Mac Catalyst target exited before publishing its descriptor ({process.ExitCode}). See launcher-stderr.log in the session output.");
        string path = Path.Combine(ArtifactsPath!, "dncdbg-remote.json");
        if (!File.Exists(path)) return null;
        string descriptor = await File.ReadAllTextAsync(path, token);
        if (TargetManifestPolicy.Read(descriptor).Process.Id != process.Id)
            throw new InvalidDataException("Mac Catalyst descriptor does not belong to the executable started by this session.");
        return descriptor;
    }

    public async Task<int?> WaitForExitAsync(CancellationToken token) =>
        exit == null ? null : await exit.WaitAsync(token);

    private static async Task<int> ObserveExitAsync(Process target)
    {
        await target.WaitForExitAsync();
        return target.ExitCode;
    }

    private static async Task CopyLogAsync(Stream source, string path)
    {
        await using FileStream destination = File.Create(path);
        await source.CopyToAsync(destination);
    }

    public async Task CloseAsync(bool terminate, CancellationToken token)
    {
        await closeGate.WaitAsync(token);
        try
        {
            if (process is not { } target) return;
            if (terminate && !target.HasExited)
            {
                try { target.Kill(); }
                catch (InvalidOperationException) when (target.HasExited) { }
            }
            if (terminate || target.HasExited)
            {
                await exit!.WaitAsync(token);
                try { await logs!.WaitAsync(token); }
                finally { target.Dispose(); process = null; }
            }
            else _ = ReapDetachedAsync(target, Task.WhenAll(exit!, logs!));
            File.Delete(Path.Combine(ArtifactsPath!, "dncdbg-remote.json"));
            File.Delete(Path.Combine(ArtifactsPath!, "dncdbg-remote.pending"));
        }
        finally { closeGate.Release(); }
    }

    private async Task ReapDetachedAsync(Process target, Task observation)
    {
        try { await observation; }
        finally
        {
            await closeGate.WaitAsync();
            try
            {
                if (ReferenceEquals(process, target))
                {
                    target.Dispose();
                    process = null;
                }
            }
            finally { closeGate.Release(); }
        }
    }
}
