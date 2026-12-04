#include <XboxPlugin/XboxPluginPCH.h>

#include <Foundation/Utilities/ConversionUtils.h>
#include <XboxPlugin/XboxPlatformBackend.h>

// Achievements through the Xbox services achievements API. An unlock is a progress update to 100 percent; the service
// unlocks once the value reaches it. Achievements configured as event-based in Partner Center ignore these calls and
// unlock from stat events instead - title-managed achievements are what this backend drives.

// The service answers 304 Not Modified when the achievement already has that progress or is unlocked.
static constexpr HRESULT s_hrHttpNotModified = static_cast<HRESULT>(0x80190130);

plPlatformOperationPtr plXboxPlatformBackend::Unlock(plStringView sBackendId)
{
  return SetProgress(sBackendId, 1, 1);
}

plPlatformOperationPtr plXboxPlatformBackend::SetProgress(plStringView sBackendId, plUInt32 uiCurrent, plUInt32 uiTarget)
{
  const plStringView sKind = uiCurrent >= uiTarget ? "Achievements.Unlock" : "Achievements.SetProgress";

  if (plPlatformOperationPtr pFailed = RequireUser(sKind, true))
    return pFailed;

  if (sBackendId.IsEmpty() || uiTarget == 0)
    return plPlatformOperation::CreateFinished(sKind, plPlatformError::InvalidArgument);

  const plUInt32 uiPercent = plMath::Min<plUInt32>(100, static_cast<plUInt32>((static_cast<plUInt64>(uiCurrent) * 100) / uiTarget));

  // Zero percent is the starting state; sending it would only cost a request.
  if (uiPercent == 0)
    return plPlatformOperation::CreateFinished(sKind, plPlatformError::Success);

  plPlatformOperationPtr pOp = plPlatformOperation::Create(sKind);
  plString sId = sBackendId;

  XAsyncBlock* pBlock = BeginCall([this, pOp, sId, uiPercent, uiCurrent, uiTarget](XAsyncBlock* pBlock)
    {
      HRESULT hr = XAsyncGetStatus(pBlock, false);
      if (hr == s_hrHttpNotModified)
        hr = S_OK;

      if (SUCCEEDED(hr))
      {
        plPlatformEvent event;
        event.m_sId = sId;
        if (uiPercent >= 100)
        {
          event.m_Type = plPlatformEvent::Type::AchievementUnlocked;
        }
        else
        {
          event.m_Type = plPlatformEvent::Type::AchievementProgress;
          event.m_Value = uiCurrent;
          event.m_uiExtra = uiTarget;
        }
        Emit(event);
      }

      pOp->Complete(MapHResult(hr));
    });

  const HRESULT hr = XblAchievementsUpdateAchievementAsync(m_hXblContext, m_uiXuid, sId.GetData(), uiPercent, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblAchievementsUpdateAchievementAsync");

  return pOp;
}

plPlatformOperationPtr plXboxPlatformBackend::QueryAchievements()
{
  if (plPlatformOperationPtr pFailed = RequireUser("Achievements.Query", true))
    return pFailed;

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Achievements.Query");

  XAsyncBlock* pBlock = BeginCall([pOp](XAsyncBlock* pBlock)
    {
      XblAchievementsResultHandle hResult = nullptr;
      HRESULT hr = XblAchievementsGetAchievementsForTitleIdResult(pBlock, &hResult);
      if (FAILED(hr))
      {
        pOp->Complete(MapHResult(hr));
        return;
      }

      const XblAchievement* pAchievements = nullptr;
      size_t uiCount = 0;
      hr = XblAchievementsResultGetAchievements(hResult, &pAchievements, &uiCount);

      for (size_t i = 0; SUCCEEDED(hr) && i < uiCount; ++i)
      {
        const XblAchievement& achievement = pAchievements[i];

        plPlatformAchievementState& state = pOp->MutableResult().m_Achievements.ExpandAndGetRef();
        state.m_sId = achievement.id;
        state.m_bUnlocked = achievement.progressState == XblAchievementProgressState::Achieved;

        if (state.m_bUnlocked)
          state.m_iUnlockTimeUtcMicroseconds = static_cast<plInt64>(achievement.progression.timeUnlocked) * 1000000;

        // Title-managed achievements carry one requirement whose values are the percentage.
        if (achievement.progression.requirementsCount > 0)
        {
          const XblAchievementRequirement& requirement = achievement.progression.requirements[0];
          plInt64 iCurrent = 0, iTarget = 0;
          if (requirement.currentProgressValue != nullptr && plConversionUtils::StringToInt64(requirement.currentProgressValue, iCurrent).Succeeded() &&
              requirement.targetProgressValue != nullptr && plConversionUtils::StringToInt64(requirement.targetProgressValue, iTarget).Succeeded())
          {
            state.m_uiProgress = static_cast<plUInt32>(plMath::Max<plInt64>(0, iCurrent));
            state.m_uiProgressTarget = static_cast<plUInt32>(plMath::Max<plInt64>(0, iTarget));
          }
        }
      }

      XblAchievementsResultCloseHandle(hResult);
      pOp->Complete(MapHResult(hr));
    });

  // One page holds every achievement a title can have (Partner Center caps a base game well below this).
  const HRESULT hr = XblAchievementsGetAchievementsForTitleIdAsync(m_hXblContext, m_uiXuid, m_uiTitleId, XblAchievementType::All, false,
    XblAchievementOrderBy::DefaultOrder, 0, 1000, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblAchievementsGetAchievementsForTitleIdAsync");

  return pOp;
}
