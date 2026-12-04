#pragma once

#include <Foundation/Basics.h>

// The GDK headers are third-party code compiled at the engine's warning level. Only the public PC half of the GDK is
// used; _GAMING_DESKTOP comes from the module rules so libHttpClient selects its GDK platform.
#if PL_ENABLED(PL_COMPILER_MSVC)
#  pragma warning(push)
#  pragma warning(disable : 4996) // deprecated CRT calls inside the SDK
#  pragma warning(disable : 4127) // conditional expression is constant
#  pragma warning(disable : 4100) // unreferenced formal parameter
#  pragma warning(disable : 4201) // nameless struct/union
#endif

#include <Foundation/Basics/Platform/Win/IncludeWindows.h>

#include <XGameRuntime.h>
#include <xsapi-c/services_c.h>

#if PL_ENABLED(PL_COMPILER_MSVC)
#  pragma warning(pop)
#endif

// Plain C structs the plugin keeps in plDynamicArray.
PL_DEFINE_AS_POD_TYPE(XblUserProfile);
PL_DEFINE_AS_POD_TYPE(XblTitleManagedStatistic);
PL_DEFINE_AS_POD_TYPE(XStoreAddonLicense);
