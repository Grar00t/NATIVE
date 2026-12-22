// Copyright (c) 2026 Sulaiman Alshammari. License: ../../LICENSE.
using Avalonia;

namespace NativeTerminal;

internal static class Program
{
    [STAThread]
    public static int Main(string[] args) =>
        AppBuilder.Configure<App>().UsePlatformDetect().StartWithClassicDesktopLifetime(args);
}
