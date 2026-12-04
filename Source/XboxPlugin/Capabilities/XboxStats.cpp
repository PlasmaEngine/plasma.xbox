#include <XboxPlugin/XboxPluginPCH.h>

#include <Foundation/Utilities/ConversionUtils.h>
#include <GameEngine/PlatformServices/PlatformDefinitions.h>
#include <XboxPlugin/XboxPlatformBackend.h>

// Stats and leaderboards through Xbox title-managed stats: the game writes the values, the service keeps them, and a
// leaderboard is a ranking over one stat. Nothing has to be configured in Partner Center beyond enabling them, which
// suits a project that declares its stats in PlatformDefinitions.ddl.
//
// The XSAPI C functions copy their arguments before returning, so the strings passed in only have to outlive the call.

/// Starts reading one user's values of the named stats; CollectUserStats reads the answer.
static HRESULT StartReadUserStats(XblContextHandle hContext, plUInt64 uiXuid, const plString& sScid, const plDynamicArray<plString>& names, XAsyncBlock* pBlock)
{
  plHybridArray<const char*, 16> nameTexts;
  for (const plString& sName : names)
    nameTexts.PushBack(sName.GetData());

  return XblUserStatisticsGetSingleUserStatisticsAsync(hContext, uiXuid, sScid.GetData(), nameTexts.GetData(), nameTexts.GetCount(), pBlock);
}

/// Copies the values out of a finished XblUserStatisticsGetSingleUserStatisticsAsync block.
static HRESULT CollectUserStats(XAsyncBlock* pBlock, plMap<plString, plString>& out_values)
{
  size_t uiSize = 0;
  HRESULT hr = XblUserStatisticsGetSingleUserStatisticsResultSize(pBlock, &uiSize);
  if (FAILED(hr))
    return hr;

  plDynamicArray<plUInt8> buffer;
  buffer.SetCountUninitialized(static_cast<plUInt32>(uiSize));
  XblUserStatisticsResult* pResult = nullptr;
  hr = XblUserStatisticsGetSingleUserStatisticsResult(pBlock, uiSize, buffer.GetData(), &pResult, nullptr);
  if (FAILED(hr) || pResult == nullptr)
    return FAILED(hr) ? hr : E_FAIL;

  for (plUInt32 s = 0; s < pResult->serviceConfigStatisticsCount; ++s)
  {
    const XblServiceConfigurationStatistic& config = pResult->serviceConfigStatistics[s];
    for (plUInt32 i = 0; i < config.statisticsCount; ++i)
    {
      const XblStatistic& stat = config.statistics[i];
      if (stat.statisticName != nullptr && stat.value != nullptr)
        out_values[stat.statisticName] = stat.value;
    }
  }

  return S_OK;
}

static double ParseNumber(plStringView sText)
{
  double fValue = 0.0;
  plConversionUtils::StringToFloat(sText, fValue).IgnoreResult();
  return fValue;
}

plPlatformOperationPtr plXboxPlatformBackend::Store(plArrayPtr<const plPlatformStatValue> values)
{
  if (plPlatformOperationPtr pFailed = RequireUser("Stats.Store", true))
    return pFailed;

  if (values.IsEmpty())
    return plPlatformOperation::CreateFinished("Stats.Store", plPlatformError::Success);

  // Keeps string values alive across the call. Reserved up front so no element moves while pointers into it exist.
  plDynamicArray<plString> texts;
  texts.Reserve(values.GetCount());

  plDynamicArray<XblTitleManagedStatistic> stats;
  for (const plPlatformStatValue& value : values)
  {
    XblTitleManagedStatistic& stat = stats.ExpandAndGetRef();
    stat.statisticName = value.m_sId.GetData();

    if (value.m_Value.IsNumber() || value.m_Value.IsA<bool>())
    {
      stat.statisticType = XblTitleManagedStatType::Number;
      stat.numberValue = value.m_Value.ConvertTo<double>();
    }
    else
    {
      stat.statisticType = XblTitleManagedStatType::String;
      plString& sText = texts.ExpandAndGetRef();
      sText = value.m_Value.ConvertTo<plString>();
      stat.stringValue = sText.GetData();
    }
  }

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Stats.Store");

  XAsyncBlock* pBlock = BeginCall([pOp](XAsyncBlock* pBlock)
    { pOp->Complete(MapHResult(XAsyncGetStatus(pBlock, false))); });

  const HRESULT hr = XblTitleManagedStatsUpdateStatsAsync(m_hXblContext, stats.GetData(), stats.GetCount(), pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblTitleManagedStatsUpdateStatsAsync");

  return pOp;
}

plPlatformOperationPtr plXboxPlatformBackend::QueryStats()
{
  if (plPlatformOperationPtr pFailed = RequireUser("Stats.Query", true))
    return pFailed;

  // The service answers by name only, so the names come from the project's stat definitions.
  plDynamicArray<plString> names;
  plMap<plString, plPlatformStatType> types;
  for (const plPlatformStatDef& def : m_pHost->GetDefinitions().m_Stats)
  {
    const plString sName = def.m_Backend.Resolve("xbox", def.m_sId);
    names.PushBack(sName);
    types[sName] = def.m_Type;
  }

  if (names.IsEmpty())
    return plPlatformOperation::CreateFinished("Stats.Query", plPlatformError::Success);

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Stats.Query");

  XAsyncBlock* pBlock = BeginCall([pOp, types](XAsyncBlock* pBlock)
    {
      plMap<plString, plString> values;
      const HRESULT hr = CollectUserStats(pBlock, values);

      for (auto it : values)
      {
        plPlatformStatValue& stat = pOp->MutableResult().m_Stats.ExpandAndGetRef();
        stat.m_sId = it.Key();

        auto typeIt = types.Find(it.Key());
        const double fValue = ParseNumber(it.Value());
        if (typeIt.IsValid() && typeIt.Value() == plPlatformStatType::Float)
          stat.m_Value = fValue;
        else
          stat.m_Value = static_cast<plInt64>(fValue);
      }

      pOp->Complete(MapHResult(hr));
    });

  const HRESULT hr = StartReadUserStats(m_hXblContext, m_uiXuid, m_sScid, names, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblUserStatisticsGetSingleUserStatisticsAsync");

  return pOp;
}

//////////////////////////////////////////////////////////////////////////
// Leaderboards

plPlatformLeaderboardSort plXboxPlatformBackend::FindLeaderboardSort(plStringView sBackendId) const
{
  for (const plPlatformLeaderboardDef& def : m_pHost->GetDefinitions().m_Leaderboards)
  {
    if (def.m_Backend.Resolve("xbox", def.m_sId) == sBackendId)
      return def.m_Sort;
  }

  return plPlatformLeaderboardSort::Descending;
}

void plXboxPlatformBackend::WriteScore(plStringView sBackendId, plInt64 iScore, const plPlatformOperationPtr& pOp)
{
  plString sName = sBackendId;

  XblTitleManagedStatistic stat = {};
  stat.statisticName = sName.GetData();
  stat.statisticType = XblTitleManagedStatType::Number;
  stat.numberValue = static_cast<double>(iScore);

  XAsyncBlock* pBlock = BeginCall([pOp](XAsyncBlock* pBlock)
    { pOp->Complete(MapHResult(XAsyncGetStatus(pBlock, false))); });

  const HRESULT hr = XblTitleManagedStatsUpdateStatsAsync(m_hXblContext, &stat, 1, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblTitleManagedStatsUpdateStatsAsync");
}

plPlatformOperationPtr plXboxPlatformBackend::UploadScore(plStringView sBackendId, plInt64 iScore, plPlatformLeaderboardUpload method, plArrayPtr<const plInt32> details)
{
  PL_IGNORE_UNUSED(details); // title-managed leaderboards rank one number; details have nowhere to go

  if (plPlatformOperationPtr pFailed = RequireUser("Leaderboards.Upload", true))
    return pFailed;

  if (sBackendId.IsEmpty())
    return plPlatformOperation::CreateFinished("Leaderboards.Upload", plPlatformError::InvalidArgument);

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Leaderboards.Upload");

  if (method == plPlatformLeaderboardUpload::ForceUpdate)
  {
    WriteScore(sBackendId, iScore, pOp);
    return pOp;
  }

  // Keep-best: the service stores whatever it is sent, so read the current value first.
  const plPlatformLeaderboardSort sort = FindLeaderboardSort(sBackendId);
  plString sName = sBackendId;

  XAsyncBlock* pBlock = BeginCall([this, pOp, sName, iScore, sort](XAsyncBlock* pBlock)
    {
      plMap<plString, plString> values;
      const HRESULT hr = CollectUserStats(pBlock, values);

      auto it = values.Find(sName);
      if (SUCCEEDED(hr) && it.IsValid())
      {
        const plInt64 iCurrent = static_cast<plInt64>(ParseNumber(it.Value()));
        const bool bBetter = sort == plPlatformLeaderboardSort::Descending ? iScore > iCurrent : iScore < iCurrent;
        if (!bBetter)
        {
          pOp->MutableResult().m_iNumber = iCurrent;
          pOp->Succeed();
          return;
        }
      }

      // No value yet, or reading it failed: writing is the safe side of keep-best.
      WriteScore(sName, iScore, pOp);
    });

  plDynamicArray<plString> names;
  names.PushBack(sName);
  const HRESULT hr = StartReadUserStats(m_hXblContext, m_uiXuid, m_sScid, names, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblUserStatisticsGetSingleUserStatisticsAsync");

  return pOp;
}

plPlatformOperationPtr plXboxPlatformBackend::Read(plStringView sBackendId, const plPlatformLeaderboardQuery& query)
{
  if (plPlatformOperationPtr pFailed = RequireUser("Leaderboards.Read", true))
    return pFailed;

  if (sBackendId.IsEmpty())
    return plPlatformOperation::CreateFinished("Leaderboards.Read", plPlatformError::InvalidArgument);

  plString sName = sBackendId;

  XblLeaderboardQuery request = {};
  strncpy_s(request.scid, m_sScid.GetData(), _TRUNCATE);
  request.statName = sName.GetData();
  request.order = FindLeaderboardSort(sBackendId) == plPlatformLeaderboardSort::Ascending ? XblLeaderboardSortOrder::Ascending : XblLeaderboardSortOrder::Descending;
  request.xboxUserId = m_uiXuid;

  switch (query.m_Window)
  {
    case plPlatformLeaderboardWindow::Global:
    {
      const plInt32 iStart = plMath::Max(1, query.m_iRangeStart);
      const plInt32 iEnd = plMath::Max(iStart, query.m_iRangeEnd);
      request.queryType = XblLeaderboardQueryType::TitleManagedStatBackedGlobal;
      request.skipResultToRank = static_cast<uint32_t>(iStart);
      request.maxItems = static_cast<uint32_t>(iEnd - iStart + 1);
      break;
    }

    case plPlatformLeaderboardWindow::Friends:
      request.queryType = XblLeaderboardQueryType::TitleManagedStatBackedSocial;
      request.socialGroup = XblSocialGroupType::People;
      request.maxItems = 100;
      break;

    case plPlatformLeaderboardWindow::AroundUser:
      // The service returns the page that holds the user rather than a window centred on them.
      request.queryType = XblLeaderboardQueryType::TitleManagedStatBackedGlobal;
      request.skipToXboxUserId = m_uiXuid;
      request.maxItems = static_cast<uint32_t>(plMath::Max(0, query.m_iRangeStart) + plMath::Max(0, query.m_iRangeEnd) + 1);
      break;
  }

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Leaderboards.Read");

  XAsyncBlock* pBlock = BeginCall([pOp](XAsyncBlock* pBlock)
    {
      size_t uiSize = 0;
      HRESULT hr = XblLeaderboardGetLeaderboardResultSize(pBlock, &uiSize);

      plDynamicArray<plUInt8> buffer;
      XblLeaderboardResult* pResult = nullptr;
      if (SUCCEEDED(hr))
      {
        buffer.SetCountUninitialized(static_cast<plUInt32>(uiSize));
        hr = XblLeaderboardGetLeaderboardResult(pBlock, uiSize, buffer.GetData(), &pResult, nullptr);
      }

      if (FAILED(hr) || pResult == nullptr)
      {
        pOp->Complete(FAILED(hr) ? MapHResult(hr) : plPlatformError::BackendFailure);
        return;
      }

      for (size_t i = 0; i < pResult->rowsCount; ++i)
      {
        const XblLeaderboardRow& row = pResult->rows[i];

        plPlatformLeaderboardEntry& entry = pOp->MutableResult().m_LeaderboardEntries.ExpandAndGetRef();
        entry.m_User = MakeUserId(row.xboxUserId);
        entry.m_sDisplayName = row.uniqueModernGamertag[0] != '\0' ? row.uniqueModernGamertag : row.gamertag;
        entry.m_iRank = static_cast<plInt32>(row.rank);
        if (row.columnValuesCount > 0 && row.columnValues[0] != nullptr)
          entry.m_iScore = static_cast<plInt64>(ParseNumber(row.columnValues[0]));
      }

      pOp->Succeed();
    });

  const HRESULT hr = XblLeaderboardGetLeaderboardAsync(m_hXblContext, request, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblLeaderboardGetLeaderboardAsync");

  return pOp;
}
