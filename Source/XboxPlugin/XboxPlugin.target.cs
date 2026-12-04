using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

public class XboxPluginTarget : TargetRules
{
    public XboxPluginTarget(BuildContext context) : base(context)
    {
        Type = TargetType.SharedLibrary;
        OutputName = "plXboxPlugin";
        OutputDirectory = PlasmaPackageSdk.PackageBinaryDirectory(context);

        UsePCHFiles = true;
        // One translation unit per capability keeps the GDK async plumbing readable; the module is small enough
        // that a unity build buys nothing.
        UseUnityBuild = false;
        UseIncrementalLinking = true;

        ExtraModules.Add("XboxPluginModule");
    }
}
