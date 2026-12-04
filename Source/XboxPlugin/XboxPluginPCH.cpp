#include <XboxPlugin/XboxPluginPCH.h>

#include <Foundation/Configuration/Plugin.h>
#include <XboxPlugin/XboxPluginDLL.h>

PL_STATICLINK_LIBRARY(XboxPlugin)
{
  if (bReturn)
    return;

  PL_STATICLINK_REFERENCE(XboxPlugin_XboxPlugin);
}
