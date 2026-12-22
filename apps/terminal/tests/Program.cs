// Copyright (c) 2026 Sulaiman Alshammari. License: ../../../LICENSE.
// Drives the real window without a screen: real shells on real pseudo terminals and, with --model, a real model.
// usage: NativeTerminal.Tests OUTPUT_FOLDER [--model]
using System.Diagnostics;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Headless;
using Avalonia.Threading;
using Iciclecreek.Terminal;
using NativeTerminal;

var failures = 0;
var output = args[0];
Directory.CreateDirectory(output);

void Check(bool ok, string what)
{
    Console.WriteLine($"{(ok ? "pass" : "FAIL")}  {what}");
    if (!ok) ++failures;
}

Check(LocalModel.ParseDevice("Available devices:\n  CUDA0: NVIDIA GeForce RTX 3060 (11927 MiB, 10746 MiB free)\n") == "NVIDIA GeForce RTX 3060", "device line");
Check(LocalModel.ParseDevice("Available devices:\n") is null, "no device");
Check(LocalModel.ParseChunk("data: {\"choices\":[{\"delta\":{\"content\":\"a\\n\"}}]}") == "a\n", "answer chunk");
Check(LocalModel.ParseChunk("data: {\"choices\":[{\"delta\":{\"role\":\"assistant\",\"content\":null}}]}") is null, "chunk without text");
Check(LocalModel.ParseChunk("data: {\"choices\":[]}") is null && LocalModel.ParseChunk("data: [DONE]") is null && LocalModel.ParseChunk("") is null, "stream end");
Check(LocalModel.FirstCommand("Use:\n```bash\nls -la | wc -l\n```\nok") == "ls -la | wc -l", "one command");
Check(LocalModel.FirstCommand("```sh\nls\nrm -rf x\n```") is null, "two lines are not typed");
Check(LocalModel.FirstCommand("```sh\nls\u001b[A\n```") is null && LocalModel.FirstCommand("no code") is null && LocalModel.FirstCommand("```sh\nls") is null, "control characters and open blocks");

var folder = Directory.CreateTempSubdirectory("native-terminal-test-").FullName;
try
{
    void Sparse(string name, long size) { using var f = File.Create(Path.Combine(folder, name)); f.SetLength(size); }
    Sparse("chat.gguf", 400_000_000);
    Sparse("mmproj-chat.gguf", 400_000_000);
    Sparse("embeddinggemma.gguf", 400_000_000);
    Sparse("tiny.gguf", 1_000);
    File.CreateSymbolicLink(Path.Combine(folder, "same.gguf"), Path.Combine(folder, "chat.gguf"));
    Check(Machine.ScanModels([folder, "/nonexistent"]).Count == 1, "chat models only, each once");
    var entry = Path.Combine(folder, "a.desktop");
    File.WriteAllText(entry, "[Desktop Entry]\nName=Writer\nCategories=Office;WordProcessor;\n[Desktop Action new]\nName=New\n");
    Check(Machine.ReadDesktopEntry(entry) is { Name: "Writer", Kind: "office" }, "desktop entry");
    File.WriteAllText(entry, "[Desktop Entry]\nName=Helper\nNoDisplay=true\n");
    Check(Machine.ReadDesktopEntry(entry) is null, "hidden entry");
}
finally { Directory.Delete(folder, recursive: true); }

AppBuilder.Configure<App>().UseSkia().UseHeadless(new AvaloniaHeadlessPlatformOptions { UseHeadlessDrawing = false }).SetupWithoutStarting();
var machine = Machine.Scan();
Console.WriteLine($"found {machine.Tools.Count} commands, {machine.Apps.Count} apps ({string.Join(", ", machine.Apps.Where(a => a.Kind == "office").Select(a => a.Name))}), {machine.Models.Count} models");
Check(machine.Tools.Any(t => t.Name == "bash") && machine.PowerShell is not null, "bash and PowerShell found");
var window = new MainWindow(machine);
window.Show();

// Runs the interface until done holds or the time is over.
bool Until(Func<bool> done, int seconds)
{
    var clock = Stopwatch.StartNew();
    while (clock.Elapsed.TotalSeconds < seconds)
    {
        Dispatcher.UIThread.RunJobs();
        AvaloniaHeadlessPlatform.ForceRenderTimerTick();
        if (done()) return true;
        Thread.Sleep(15);
    }
    return done();
}
string Screen() => window.Current is { } t && t.IsLive ? MainWindow.ScreenText(t, 200) : "";
void Send(string text) => window.Current!.SendInputAsync(text).Wait(1000);
void Shot(string name) { Until(() => false, 1); window.CaptureRenderedFrame()!.Save(Path.Combine(output, name + ".png"), new Avalonia.Media.Imaging.PngBitmapEncoderOptions()); }

Check(Until(() => Screen().Contains("PS "), 60), "PowerShell prompt");
// The test's commands are not the user's history; nor is this line, as PSReadLine keeps none with "secret" in it.
Send("Set-PSReadLineOption -HistorySaveStyle SaveNothing # secret\r");
Send("$PSVersionTable.PSEdition + '-' + (40 + 2)\r");
Check(Until(() => Screen().Contains("Core-42"), 20), "PowerShell runs an expression");
Send("Get-Process | Where-Object WorkingSet -gt 100MB | Sort-Object WorkingSet -Descending | Select-Object -First 3 Id, ProcessName\r");
Check(Until(() => Screen().Contains("ProcessName", StringComparison.Ordinal) && Screen().Split("ProcessName").Length > 2, 20), "PowerShell passes objects down a pipe");
Send("(1..100 | ForEach-Object { $_ * $_ } | Measure-Object -Sum).Sum\r");
Check(Until(() => Screen().Contains("338350"), 20), "PowerShell measures a pipe");
Send("\"env:$env:POWERSHELL_TELEMETRY_OPTOUT/$env:POWERSHELL_UPDATECHECK\"\r");
Check(Until(() => Screen().Contains("env:1/Off"), 20), "telemetry is off");
Shot("powershell");

window.OpenBash();
Check(Until(() => Screen().Contains('$'), 20), "Bash prompt");
Send("unset HISTFILE\r"); // the test's commands are not the user's history
Send("printf 'b\\na\\nc\\n' | sort | tr '\\n' '-'; tty; stty size\r");
Check(Until(() => Screen().Contains("a-b-c-/dev/pts/"), 20), "Bash pipes on a real terminal");
Send("sleep 30\r");
Until(() => false, 1);
Send("\u0003");
Send("echo stopped-$?\r");
Check(Until(() => Screen().Contains("stopped-130"), 10), "Ctrl+C interrupts a program");
Send("ls --color /\r");
Shot("bash");
Send("exit\r");
Check(Until(() => window.FindControl<TabStrip>("Tabs")!.Items.Count == 1, 10) && Screen().Contains("338350"), "a finished shell closes its tab; the other kept its text");

if (args.Contains("--model"))
{
    var state = window.FindControl<TextBlock>("ModelState")!;
    Check(Until(() => window.FindControl<Button>("ModelSwitch")!.IsEnabled, 60), "a server and a model were found");
    Console.WriteLine(state.Text);
    var choice = args.SkipWhile(a => a != "--model").Skip(1).FirstOrDefault();
    if (choice is not null)
        window.FindControl<ComboBox>("ModelChoice")!.SelectedItem = machine.Models.First(m => m.Name.Contains(choice));
    var clock = Stopwatch.StartNew();
    _ = window.SwitchModelAsync();
    Check(Until(() => state.Text!.StartsWith("Ready") || !state.Text.StartsWith("Loading"), 300) && state.Text!.StartsWith("Ready"), $"model loaded in {clock.Elapsed.TotalSeconds:0} s: {state.Text}");
    window.FindControl<TextBox>("Question")!.Text = "PowerShell command to list the five largest files in this folder";
    clock.Restart();
    _ = window.AskAsync();
    var ask = window.FindControl<Button>("Ask")!;
    Check(Until(() => ask.IsEnabled, 180), $"answered in {clock.Elapsed.TotalSeconds:0} s");
    Console.WriteLine(window.FindControl<SelectableTextBlock>("Answer")!.Text);
    Check(window.FindControl<Button>("Insert")!.IsEnabled, "the answer holds one command");
    Shot("model");
    _ = window.SwitchModelAsync();
    Check(Until(() => state.Text!.StartsWith("Stopped"), 20), "model stopped");
}
window.Close();
Until(() => false, 1);
Console.WriteLine(failures == 0 ? "native-terminal: passed" : $"native-terminal: {failures} FAILED");
return failures == 0 ? 0 : 1;
