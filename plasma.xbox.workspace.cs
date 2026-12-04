// #pl-version 1

using PlasmaBuild.Core.Configuration;
using PlasmaBuild.Core.Rules;

public class PlasmaXboxWorkspace : WorkspaceRules
{
    public PlasmaXboxWorkspace(BuildContext context) : base(context)
    {
        TargetNames.Add("XboxPlugin");
    }
}
