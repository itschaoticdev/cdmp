// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
namespace Cdmp.Launcher;

/// <summary>Entry the shell (launcher.shell/Program.cs) calls by reflection, after ApplicationConfiguration.Initialize.</summary>
public static class Program
{
    public static void Run(string[] args) => Application.Run(new MainForm());
}
