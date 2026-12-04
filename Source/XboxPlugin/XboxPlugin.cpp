#include <XboxPlugin/XboxPluginPCH.h>

#include <Foundation/Configuration/Startup.h>
#include <GameEngine/PlatformServices/PlatformServices.h>
#include <XboxPlugin/XboxPlatformBackend.h>
#include <XboxPlugin/XboxPluginDLL.h>

// The backend registers itself as the plPlatformBackend singleton in its constructor; the hub finds it through
// plSingletonRegistry and drives Initialize/Tick/Shutdown. Tool processes (editor, engine process, command-line
// tools) never get a store backend, so nothing is created there.
static plXboxPlatformBackend* s_pXboxBackend = nullptr;

// clang-format off
PL_BEGIN_SUBSYSTEM_DECLARATION(Xbox, XboxPlugin)

  BEGIN_SUBSYSTEM_DEPENDENCIES
    "Foundation",
    "Core"
  END_SUBSYSTEM_DEPENDENCIES

  ON_CORESYSTEMS_STARTUP
  {
    if (plPlatformServices::IsToolProcess())
    {
      plLog::Dev("Xbox: tool process, backend not created.");
      return;
    }

    s_pXboxBackend = PL_DEFAULT_NEW(plXboxPlatformBackend);
  }

  ON_CORESYSTEMS_SHUTDOWN
  {
    if (s_pXboxBackend != nullptr)
    {
      PL_DEFAULT_DELETE(s_pXboxBackend);
      s_pXboxBackend = nullptr;
    }
  }

PL_END_SUBSYSTEM_DECLARATION;
// clang-format on

PL_PLUGIN_ON_LOADED()
{
}

PL_PLUGIN_ON_UNLOADED()
{
}

PL_STATICLINK_FILE(XboxPlugin, XboxPlugin_XboxPlugin);
