// Crimson Desert Multiplayer launcher shell. SPDX-License-Identifier: GPL-3.0-only
using System.Reflection;
using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;
using System.Runtime.Loader;
using Cdmp.Launcher;

namespace Cdmp.Shell;

internal static class Program
{
    [STAThread]
    private static void Main(string[] args)
    {
        ApplicationConfiguration.Initialize();
        var me = typeof(Program).Assembly.GetName().Version ?? new Version(0, 0, 0);
        AppContext.SetData("CDMP_SHELL_VERSION", $"{me.Major}.{me.Minor}.{Math.Max(me.Build, 0)}");
        AppContext.SetData("CDMP_SHELL_API", AppPacks.ShellApi.ToString());

        var builtin = Builtin();
        var dir = AppPacks.Dir();
        (byte[] Dll, Version Version)? pack = null;
        try { pack = AppPacks.Choose(dir, VersionOf(builtin), UpdateKey.PublicKey); }
        catch (Exception) { pack = null; }

        if (pack is { } p)
        {
            var v = p.Version.ToString(3);
            AppContext.SetData("CDMP_PACK_VERSION", v);
            try { Run(p.Dll, args, "app-pack"); return; }
            catch (Exception) when (AppPacks.Load(dir).Trial != 0)
            {
                // It failed before its window ever opened: drop it and run the exe's own copy now.
                AppPacks.MarkBad(dir, v);
                AppContext.SetData("CDMP_PACK_VERSION", null);
            }
        }
        Run(builtin, args, "app-builtin");
    }

    private static byte[] Builtin()
    {
        using var s = typeof(Program).Assembly.GetManifestResourceStream("app.dll")
                      ?? throw new InvalidOperationException("the launcher's code is missing from this exe");
        using var m = new MemoryStream();
        s.CopyTo(m);
        return m.ToArray();
    }

    private static Version VersionOf(byte[] dll)
    {
        using var pe = new PEReader(new MemoryStream(dll));
        var v = pe.GetMetadataReader().GetAssemblyDefinition().Version;
        return new Version(v.Major, v.Minor, Math.Max(v.Build, 0));
    }

    /// <summary>Loads the code in its own context (a dropped pack and the exe's copy never clash) and runs it.</summary>
    private static void Run(byte[] dll, string[] args, string context)
    {
        var alc = new AssemblyLoadContext(context);
        var asm = alc.LoadFromStream(new MemoryStream(dll));
        var run = asm.GetType("Cdmp.Launcher.Program")?.GetMethod("Run", BindingFlags.Public | BindingFlags.Static)
                  ?? throw new InvalidOperationException("the launcher's code has no entry");
        try { run.Invoke(null, new object[] { args }); }
        catch (TargetInvocationException e) when (e.InnerException != null)
        {
            System.Runtime.ExceptionServices.ExceptionDispatchInfo.Capture(e.InnerException).Throw();
        }
    }
}
