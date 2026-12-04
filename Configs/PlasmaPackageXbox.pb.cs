// #pl-version 1
//
// Locates a PC Microsoft GDK to build against.
//
// This package ships no GDK binaries. The GDK is distributed by Microsoft under its own licence,
// so the package carries Plasma's plugin code only; headers and libraries come from the GDK the
// developer installed. Only the public PC ("windows") half of the GDK is used - nothing console.
//
// Consequence at runtime: plXboxPlugin.dll imports from libHttpClient.dll and XCurl.dll, so it
// will not load unless both sit beside the executable. That is stated in the package description
// rather than left to be discovered as a load failure. The GDK runtime itself (xgameruntime) ships
// with Gaming Services on the PC.

using System;
using System.IO;
using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

public static class PlasmaPackageXbox
{
    /// \brief Finds the PC half of the GDK: the directory holding include/XGameRuntime.h and lib/x64/xgameruntime.lib.
    public static bool TryGetGdk(out string gdkWindowsRoot, out string reason)
    {
        gdkWindowsRoot = string.Empty;
        reason = string.Empty;

        // GDK_ROOT wins so a developer can pin a release; GameDKCoreLatest is what the October 2026+ installer sets.
        // GameDKLatest is deliberately not consulted: on machines that also have an older GDK it points at the legacy
        // GRDK/GXDK layout, which this package does not build against.
        foreach (var variable in new[] { "GDK_ROOT", "GameDKCoreLatest" })
        {
            var value = Environment.GetEnvironmentVariable(variable);
            if (string.IsNullOrWhiteSpace(value))
            {
                continue;
            }

            value = Path.GetFullPath(value.Trim());

            // Accept the release folder ("...\261000") or its "windows" subfolder.
            foreach (var candidate in new[] { Path.Combine(value, "windows"), value })
            {
                if (HasGdkFiles(candidate))
                {
                    gdkWindowsRoot = candidate;
                    return true;
                }
            }

            reason = $"{variable} is '{value}', but no PC Microsoft GDK was found there. It should name a GDK release " +
                     "folder whose windows/include holds XGameRuntime.h and whose windows/lib/x64 holds xgameruntime.lib.";
            return false;
        }

        reason = "No Microsoft GDK found. Install the PC Microsoft GDK (October 2026 or newer), which sets GameDKCoreLatest, " +
                 "or set GDK_ROOT to a GDK release folder. This package ships no GDK binaries by design.";
        return false;
    }

    /// \brief Include path, import libraries and the platform define. Deliberately copies no runtime DLLs.
    public static void ConfigureConsumer(ModuleRules rules, BuildContext context)
    {
        if (context.Platform != TargetPlatform.Windows)
        {
            throw new PlatformNotSupportedException("The Xbox (GDK) plugin is only supported on Windows desktop.");
        }

        if (context.Architecture == TargetArchitecture.X86)
        {
            throw new PlatformNotSupportedException("The Microsoft GDK has no 32-bit x86 libraries.");
        }

        if (!TryGetGdk(out var gdkRoot, out var reason))
        {
            throw new DirectoryNotFoundException(reason);
        }

        var arch = context.Architecture == TargetArchitecture.ARM64 ? "arm64" : "x64";
        var libDir = Path.Combine(gdkRoot, "lib", arch);

        rules.PublicIncludePaths.Add(Path.Combine(gdkRoot, "include"));

        // libHttpClient picks its platform from this define; without it the headers select the generic Win32
        // backend and the XSAPI calls fail to link.
        rules.PrivateDefinitions.Add("_GAMING_DESKTOP");

        // The engine builds every configuration against the release CRT, so the release XSAPI library is used for
        // all of them - the Debug variant links the debug CRT.
        rules.PublicLibraries.Add(Path.Combine(libDir, "Microsoft.Xbox.Services.143.C.lib"));
        rules.PublicLibraries.Add(Path.Combine(libDir, "libHttpClient.lib"));
        rules.PublicLibraries.Add(Path.Combine(libDir, "XCurl.lib"));
        rules.PublicLibraries.Add(Path.Combine(libDir, "xgameruntime.lib"));
        rules.PublicLibraries.Add("Appnotify.lib");
        rules.PublicLibraries.Add("winhttp.lib");
        rules.PublicLibraries.Add("crypt32.lib");
        rules.PublicLibraries.Add("advapi32.lib"); // xgameruntime.lib reads the registry
    }

    private static bool HasGdkFiles(string gdkWindowsRoot)
    {
        return File.Exists(Path.Combine(gdkWindowsRoot, "include", "XGameRuntime.h")) &&
               File.Exists(Path.Combine(gdkWindowsRoot, "lib", "x64", "xgameruntime.lib"));
    }
}
