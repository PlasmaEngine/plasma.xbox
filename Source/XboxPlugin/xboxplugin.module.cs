using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

public class XboxPluginModule : ModuleRules
{
    public XboxPluginModule(BuildContext context) : base(context)
    {
        PlasmaPackageSdk.ConfigurePackageModule(this, context, "Source/XboxPlugin", "XboxPluginPCH.h",
            "BUILDSYSTEM_BUILDING_XBOXPLUGIN_LIB");

        // Headers and libraries from the developer's own PC Microsoft GDK. No GDK binaries are copied into this
        // package - see Configs/PlasmaPackageXbox.pb.cs.
        PlasmaPackageXbox.ConfigureConsumer(this, context);
    }
}
