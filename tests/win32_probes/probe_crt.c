/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../../LICENSE.
 *
 * Process entry for the probes: what a C runtime's startup does, reduced to
 * the calls the shim serves. Console programs get argc/argv from
 * __getmainargs; GUI programs get the module handle and the command line
 * after the program name, as WinMain does. Built once per subsystem:
 * PROBE_GUI selects the WinMain entry. */
#include "probe_win32.h"

#ifndef PROBE_GUI
int main(int argc, char **argv);

void mainCRTStartup(void)
{
    int argc = 0;
    char **argv = NULL;
    char **envp = NULL;
    _startupinfo si = { 0 };
    if (__getmainargs(&argc, &argv, &envp, 0, &si) != 0) {
        exit(255);
    }
    exit(main(argc, argv));
}
#else
int WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show);

void WinMainCRTStartup(void)
{
    char *cmd = GetCommandLineA();
    int quoted = 0;
    while (*cmd != '\0' && (quoted || (*cmd != ' ' && *cmd != '\t'))) {
        if (*cmd == '"') {
            quoted = !quoted;
        }
        ++cmd;
    }
    while (*cmd == ' ' || *cmd == '\t') {
        ++cmd;
    }
    exit(WinMain(GetModuleHandleA(NULL), NULL, cmd, SW_SHOWDEFAULT));
}
#endif
