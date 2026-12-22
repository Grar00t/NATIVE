// Copyright (c) 2026 Sulaiman Alshammari. License: ../../LICENSE.
using System.Diagnostics;
using System.Net;
using System.Net.Http.Headers;
using System.Net.Http.Json;
using System.Net.Sockets;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace NativeTerminal;

public sealed record ChatMessage(string role, string content);

/// <summary>One llama-server process of llama.cpp, reachable from this machine only.</summary>
public sealed class LocalModel : IAsyncDisposable
{
    private const int ContextTokens = 8192;
    private const int AnswerTokens = 1024;
    private const int AllLayers = 999;
    private static readonly TimeSpan LoadLimit = TimeSpan.FromMinutes(5);

    private readonly Process _process;
    private readonly HttpClient _http;
    private readonly StringBuilder _log = new();

    private LocalModel(Process process, HttpClient http)
    {
        _process = process;
        _http = http;
    }

    /// <summary>The llama-server to use and the GPU it can use; a build with a GPU comes first.</summary>
    public static async Task<(string Path, string? Gpu)?> FindServerAsync(Machine machine)
    {
        var home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        string? fallback = null;
        foreach (var path in new[] { Path.Combine(home, "llama.cpp/build-cuda/bin/llama-server"),
                                     Path.Combine(home, "llama.cpp/build/bin/llama-server"),
                                     machine.Tools.FirstOrDefault(t => t.Name == "llama-server")?.Path })
        {
            if (path is null || !File.Exists(path)) continue;
            var start = new ProcessStartInfo(path, "--list-devices") { RedirectStandardOutput = true, RedirectStandardError = true };
            using var process = Process.Start(start);
            if (process is null) continue;
            var errors = process.StandardError.ReadToEndAsync();
            var text = await process.StandardOutput.ReadToEndAsync() + await errors;
            await process.WaitForExitAsync();
            if (process.ExitCode != 0) continue;
            if (ParseDevice(text) is { } gpu) return (path, gpu);
            fallback ??= path;
        }
        return fallback is null ? null : (fallback, null);
    }

    /// <summary>"NVIDIA GeForce RTX 3060" from "  CUDA0: NVIDIA GeForce RTX 3060 (11927 MiB, ...)", or null.</summary>
    public static string? ParseDevice(string listing)
    {
        foreach (var line in listing.Split('\n'))
            if (line.StartsWith("  ", StringComparison.Ordinal) && line.IndexOf(": ", StringComparison.Ordinal) is var at and > 0)
                return line[(at + 2)..].Split(" (")[0].Trim();
        return null;
    }

    public static async Task<LocalModel> StartAsync(string server, string modelPath, CancellationToken cancel)
    {
        var key = Convert.ToHexString(RandomNumberGenerator.GetBytes(16));
        var port = FreePort();
        var start = new ProcessStartInfo(server) { RedirectStandardOutput = true, RedirectStandardError = true };
        foreach (var argument in new[] { "-m", modelPath, "--host", "127.0.0.1", "--port", $"{port}",
                                         "-c", $"{ContextTokens}", "-ngl", $"{AllLayers}", "-np", "1" })
            start.ArgumentList.Add(argument);
        start.Environment["LLAMA_API_KEY"] = key; // not on the command line, where other users could read it
        var process = Process.Start(start) ?? throw new InvalidOperationException("llama-server did not start");
        var http = new HttpClient { BaseAddress = new Uri($"http://127.0.0.1:{port}"), Timeout = Timeout.InfiniteTimeSpan };
        http.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("Bearer", key);
        var model = new LocalModel(process, http);
        process.OutputDataReceived += (_, e) => model.Log(e.Data);
        process.ErrorDataReceived += (_, e) => model.Log(e.Data);
        process.BeginOutputReadLine();
        process.BeginErrorReadLine();
        try
        {
            await model.WaitUntilLoadedAsync(cancel);
            return model;
        }
        catch
        {
            await model.DisposeAsync();
            throw;
        }
    }

    private static int FreePort()
    {
        using var listener = new TcpListener(IPAddress.Loopback, 0);
        listener.Start();
        return ((IPEndPoint)listener.LocalEndpoint).Port;
    }

    private void Log(string? line)
    {
        if (line is null) return;
        lock (_log)
        {
            if (_log.Length > 16_000) _log.Remove(0, 8_000);
            _log.AppendLine(line);
        }
    }

    private string LastLog()
    {
        lock (_log) return string.Join('\n', _log.ToString().TrimEnd().Split('\n').TakeLast(4));
    }

    private async Task WaitUntilLoadedAsync(CancellationToken cancel)
    {
        var clock = Stopwatch.StartNew();
        while (clock.Elapsed < LoadLimit)
        {
            cancel.ThrowIfCancellationRequested();
            if (_process.HasExited) throw new InvalidOperationException($"llama-server stopped:\n{LastLog()}");
            try
            {
                using var health = await _http.GetAsync("/health", cancel);
                if (health.IsSuccessStatusCode) return;
            }
            catch (HttpRequestException) { } // not listening yet
            await Task.Delay(250, cancel);
        }
        throw new TimeoutException($"the model did not load within {LoadLimit.TotalMinutes:0} minutes:\n{LastLog()}");
    }

    /// <summary>The answer, piece by piece as the model writes it.</summary>
    public async IAsyncEnumerable<string> AskAsync(IReadOnlyList<ChatMessage> messages, [EnumeratorCancellation] CancellationToken cancel)
    {
        using var request = new HttpRequestMessage(HttpMethod.Post, "/v1/chat/completions")
        {
            Content = JsonContent.Create(new
            {
                messages, stream = true, max_tokens = AnswerTokens, temperature = 0.3,
                chat_template_kwargs = new { enable_thinking = false },
            }),
        };
        using var response = await _http.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancel);
        if (!response.IsSuccessStatusCode)
            throw new InvalidOperationException($"llama-server: {(int)response.StatusCode} {await response.Content.ReadAsStringAsync(cancel)}");
        using var reader = new StreamReader(await response.Content.ReadAsStreamAsync(cancel));
        while (await reader.ReadLineAsync(cancel) is { } line)
            if (ParseChunk(line) is { Length: > 0 } text) yield return text;
    }

    /// <summary>The text in one line of a streamed answer, or null when it carries none.</summary>
    public static string? ParseChunk(string line)
    {
        if (!line.StartsWith("data: {", StringComparison.Ordinal)) return null;
        using var json = JsonDocument.Parse(line.AsMemory(6));
        if (!json.RootElement.TryGetProperty("choices", out var choices) || choices.GetArrayLength() == 0) return null;
        return choices[0].TryGetProperty("delta", out var delta) && delta.TryGetProperty("content", out var content)
            ? content.GetString() : null;
    }

    /// <summary>The first command of an answer's first code block: one line, no control characters. Null when
    /// the block holds more than one line or there is none.</summary>
    public static string? FirstCommand(string answer)
    {
        var open = answer.IndexOf("```", StringComparison.Ordinal);
        if (open < 0) return null;
        var from = answer.IndexOf('\n', open);
        var to = from < 0 ? -1 : answer.IndexOf("```", from, StringComparison.Ordinal);
        if (to < 0) return null;
        var command = answer[(from + 1)..to].Trim();
        return command.Length == 0 || command.Any(char.IsControl) ? null : command;
    }

    public async ValueTask DisposeAsync()
    {
        _http.Dispose();
        try
        {
            if (!_process.HasExited)
            {
                _process.Kill(entireProcessTree: true);
                await _process.WaitForExitAsync();
            }
        }
        catch (InvalidOperationException) { } // it ended in between
        _process.Dispose();
    }
}
