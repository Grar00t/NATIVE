// Copyright (c) 2026 Sulaiman Alshammari. License: ../../LICENSE.
using System.Diagnostics;

namespace NativeTerminal;

/// <summary>Something found on this machine that the window can start.</summary>
public sealed record Tool(string Name, string Kind, string Path);

public sealed record Model(string Name, string Path, long Bytes)
{
    public override string ToString() => $"{Name}  ({Bytes / 1e9:0.0} GB)";
}

/// <summary>What is installed here. Reads folders and names; opens no network connection.</summary>
public sealed class Machine
{
    private const long SmallestModel = 300_000_000;
    private const int ModelFolderDepth = 6;
    private static readonly string Home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);

    public required IReadOnlyList<Tool> Tools { get; init; }
    public required IReadOnlyList<Tool> Apps { get; init; }
    public required IReadOnlyList<Model> Models { get; init; }
    public string? PowerShell { get; init; }

    public static Machine Scan()
    {
        var tools = ScanPath();
        return new Machine
        {
            Tools = tools,
            Apps = ScanApps(),
            Models = ScanModels([Path.Combine(Home, ".cache/huggingface/hub"), Path.Combine(Home, "models"),
                                 Path.Combine(Home, "niyah-data"), "/workspace"]),
            PowerShell = FirstFile([tools.FirstOrDefault(t => t.Name == "pwsh")?.Path,
                                    Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "native-terminal/pwsh/pwsh")]),
        };
    }

    public static string? FirstFile(IEnumerable<string?> paths) => paths.FirstOrDefault(p => p is not null && File.Exists(p));

    /// <summary>Every program PATH reaches; the first folder that has a name wins, as in a shell.</summary>
    private static List<Tool> ScanPath()
    {
        var found = new SortedDictionary<string, Tool>(StringComparer.Ordinal);
        foreach (var folder in (Environment.GetEnvironmentVariable("PATH") ?? "").Split(':', StringSplitOptions.RemoveEmptyEntries))
        {
            if (!Directory.Exists(folder)) continue;
            foreach (var file in Files(folder, "*", 0))
                if (!found.ContainsKey(Path.GetFileName(file)) && Executable(file))
                    found[Path.GetFileName(file)] = new Tool(Path.GetFileName(file), "command", file);
        }
        return [.. found.Values];
    }

    private static bool Executable(string file)
    {
        try { return (File.GetUnixFileMode(file) & (UnixFileMode.UserExecute | UnixFileMode.GroupExecute | UnixFileMode.OtherExecute)) != 0; }
        catch (IOException) { return false; }
        catch (UnauthorizedAccessException) { return false; }
    }

    private static List<Tool> ScanApps()
    {
        var found = new SortedDictionary<string, Tool>(StringComparer.CurrentCultureIgnoreCase);
        foreach (var folder in new[] { Path.Combine(Home, ".local/share/applications"), "/usr/local/share/applications",
                                       "/usr/share/applications", "/var/lib/snapd/desktop/applications" })
        {
            if (!Directory.Exists(folder)) continue;
            foreach (var file in Files(folder, "*.desktop", 0))
                if (ReadDesktopEntry(file) is { } tool) found.TryAdd(tool.Name, tool);
        }
        return [.. found.Values];
    }

    /// <summary>A visible application from a .desktop file, or null.</summary>
    public static Tool? ReadDesktopEntry(string file)
    {
        string? name = null, categories = "";
        var main = false;
        foreach (var line in File.ReadLines(file))
        {
            if (line.StartsWith('[')) main = line == "[Desktop Entry]";
            else if (!main) continue;
            else if (line.StartsWith("Name=", StringComparison.Ordinal)) name = line[5..];
            else if (line.StartsWith("Categories=", StringComparison.Ordinal)) categories = line[11..];
            else if (line is "NoDisplay=true" or "Hidden=true" or "Terminal=true") return null;
        }
        return name is null ? null : new Tool(name, categories.Split(';').Contains("Office") ? "office" : "app", file);
    }

    /// <summary>GGUF models that can chat: no projectors, no embedding models, each file once.</summary>
    public static List<Model> ScanModels(IEnumerable<string> roots)
    {
        var found = new Dictionary<string, Model>();
        foreach (var root in roots.Where(Directory.Exists))
            foreach (var file in Files(root, "*.gguf", ModelFolderDepth))
            {
                var name = Path.GetFileNameWithoutExtension(file);
                if (name.Contains("mmproj", StringComparison.OrdinalIgnoreCase) ||
                    name.Contains("embed", StringComparison.OrdinalIgnoreCase) ||
                    name.Contains("madlad", StringComparison.OrdinalIgnoreCase)) continue; // translation only
                var target = new FileInfo(file).ResolveLinkTarget(returnFinalTarget: true)?.FullName ?? file;
                if (File.Exists(target) && new FileInfo(target).Length is var size and >= SmallestModel)
                    found.TryAdd(target, new Model(name, file, size));
            }
        return [.. found.Values.OrderByDescending(m => m.Bytes)];
    }

    private static IEnumerable<string> Files(string folder, string pattern, int depth) =>
        Directory.EnumerateFiles(folder, pattern, new EnumerationOptions
        {
            IgnoreInaccessible = true, RecurseSubdirectories = depth > 0, MaxRecursionDepth = depth,
            AttributesToSkip = FileAttributes.None,
        });

    /// <summary>Starts a desktop application through its own launcher entry.</summary>
    public static void Open(Tool app)
    {
        var start = new ProcessStartInfo("gio") { UseShellExecute = false };
        start.ArgumentList.Add("launch");
        start.ArgumentList.Add(app.Path);
        using var _ = Process.Start(start);
    }
}
