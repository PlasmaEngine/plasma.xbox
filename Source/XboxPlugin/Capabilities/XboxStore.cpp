#include <XboxPlugin/XboxPluginPCH.h>

#include <XboxPlugin/XboxPlatformBackend.h>

// Licences, DLC and the system UI.
//
// Ownership comes from XStore: the game licence says whether the title is owned (or a trial), the add-on licences
// list the DLC. A DLC's backend id is its 12-character Store ID; the full SKU id is accepted as well. Both answers
// are cached and re-read on Refresh() and whenever the store reports a licence change.
//
// The "overlay" on PC is the Xbox app's system UI: achievements, the profile card and the Store pages. Each opens in
// its own window and completes when it closes; IsVisible() is true while one is open.

// A Store ID is the first 12 characters of a SKU's id ("9NBLGGH4R315/0010" -> "9NBLGGH4R315").
static constexpr plUInt32 s_uiStoreIdLength = 12;

void plXboxPlatformBackend::RefreshLicences(const plPlatformOperationPtr& pOp)
{
  if (m_hStore == nullptr)
  {
    if (pOp != nullptr)
      pOp->Complete(plPlatformError::Unsupported);
    return;
  }

  // Step 2: add-on licences, after the game licence.
  auto queryAddOns = [this, pOp]()
  {
    XAsyncBlock* pBlock = BeginCall([this, pOp](XAsyncBlock* pBlock)
      {
        uint32_t uiCount = 0;
        HRESULT hr = XStoreQueryAddOnLicensesResultCount(pBlock, &uiCount);

        plDynamicArray<XStoreAddonLicense> licences;
        if (SUCCEEDED(hr) && uiCount > 0)
        {
          licences.SetCount(uiCount);
          hr = XStoreQueryAddOnLicensesResult(pBlock, uiCount, licences.GetData());
        }

        if (SUCCEEDED(hr))
        {
          m_OwnedAddOns.Clear();
          for (const XStoreAddonLicense& licence : licences)
          {
            if (!licence.isActive)
              continue;

            plStringView sSku = licence.skuStoreId;
            m_OwnedAddOns.Insert(sSku);
            if (sSku.GetElementCount() > s_uiStoreIdLength)
              m_OwnedAddOns.Insert(plString(plStringView(sSku.GetStartPointer(), s_uiStoreIdLength)));
          }

          plPlatformEvent event;
          event.m_Type = plPlatformEvent::Type::EntitlementsChanged;
          Emit(event);
        }
        else
        {
          plLog::Warning("Xbox: reading add-on licences failed (0x{0}).", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
        }

        if (pOp != nullptr)
        {
          pOp->MutableResult().m_bFlag = m_bGameLicenseActive;
          pOp->Complete(MapHResult(hr));
        }
      });

    const HRESULT hr = XStoreQueryAddOnLicensesAsync(m_hStore, pBlock);
    if (FAILED(hr))
      FailStart(pOp, pBlock, hr, "XStoreQueryAddOnLicensesAsync");
  };

  // Step 1: the game licence.
  XAsyncBlock* pBlock = BeginCall([this, pOp, queryAddOns](XAsyncBlock* pBlock)
    {
      XStoreGameLicense licence = {};
      const HRESULT hr = XStoreQueryGameLicenseResult(pBlock, &licence);
      if (FAILED(hr))
      {
        plLog::Warning("Xbox: reading the game licence failed (0x{0}).", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
        if (pOp != nullptr)
          pOp->Complete(MapHResult(hr));
        return;
      }

      m_bGameLicenseActive = licence.isActive;
      queryAddOns();
    });

  const HRESULT hr = XStoreQueryGameLicenseAsync(m_hStore, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XStoreQueryGameLicenseAsync");
}

void CALLBACK plXboxPlatformBackend::OnGameLicenseChanged(void* pContext)
{
  static_cast<plXboxPlatformBackend*>(pContext)->RefreshLicences(nullptr);
}

bool plXboxPlatformBackend::OwnsDlc(plStringView sBackendId) const
{
  return !sBackendId.IsEmpty() && m_OwnedAddOns.Contains(plString(sBackendId));
}

plPlatformOperationPtr plXboxPlatformBackend::Refresh()
{
  plPlatformOperationPtr pOp = plPlatformOperation::Create("Entitlements.Refresh");
  RefreshLicences(pOp);
  return pOp;
}

//////////////////////////////////////////////////////////////////////////
// System UI

void plXboxPlatformBackend::TrackSystemUi(HRESULT hrStart, XAsyncBlock* pBlock)
{
  if (FAILED(hrStart))
  {
    FailStart(nullptr, pBlock, hrStart, "system UI");
    return;
  }

  if (m_uiOpenSystemUi++ == 0)
  {
    plPlatformEvent event;
    event.m_Type = plPlatformEvent::Type::OverlayToggled;
    event.m_bFlag = true;
    Emit(event);
  }
}

void plXboxPlatformBackend::OnSystemUiClosed()
{
  if (m_uiOpenSystemUi > 0 && --m_uiOpenSystemUi == 0)
  {
    plPlatformEvent event;
    event.m_Type = plPlatformEvent::Type::OverlayToggled;
    event.m_bFlag = false;
    Emit(event);
  }
}

plResult plXboxPlatformBackend::Show(plPlatformOverlayPage page)
{
  switch (page)
  {
    case plPlatformOverlayPage::Achievements:
    {
      if (m_hUser == nullptr)
        return PL_FAILURE;

      XAsyncBlock* pBlock = BeginCall([this](XAsyncBlock*) { OnSystemUiClosed(); });
      TrackSystemUi(XGameUiShowAchievementsAsync(pBlock, m_hUser, m_uiTitleId), pBlock);
      return PL_SUCCESS;
    }

    case plPlatformOverlayPage::Profile:
      return ShowUser(m_LocalUser.m_Id);

    case plPlatformOverlayPage::Store:
    {
      if (m_hStore == nullptr || m_sStoreId.IsEmpty())
        return PL_FAILURE;

      XAsyncBlock* pBlock = BeginCall([this](XAsyncBlock*) { OnSystemUiClosed(); });
      TrackSystemUi(XStoreShowProductPageUIAsync(m_hStore, m_sStoreId.GetData(), pBlock), pBlock);
      return PL_SUCCESS;
    }

    default:
      // The Xbox app has no friends, community or settings page a game can open.
      return PL_FAILURE;
  }
}

plResult plXboxPlatformBackend::ShowUser(const plPlatformUserId& user)
{
  const plUInt64 uiXuid = ParseUserId(user);
  if (m_hUser == nullptr || uiXuid == 0)
    return PL_FAILURE;

  XAsyncBlock* pBlock = BeginCall([this](XAsyncBlock*) { OnSystemUiClosed(); });
  TrackSystemUi(XGameUiShowPlayerProfileCardAsync(pBlock, m_hUser, uiXuid), pBlock);
  return PL_SUCCESS;
}

plResult plXboxPlatformBackend::ShowInviteDialog(const plPlatformLobbyId& lobby)
{
  // Invites need multiplayer activity, which this backend does not provide yet.
  PL_IGNORE_UNUSED(lobby);
  return PL_FAILURE;
}

plResult plXboxPlatformBackend::ShowStore(plStringView sDlcBackendId)
{
  if (m_hStore == nullptr)
    return PL_FAILURE;

  const plString sStoreId = sDlcBackendId.IsEmpty() ? m_sStoreId : plString(sDlcBackendId);
  if (sStoreId.IsEmpty())
    return PL_FAILURE;

  XAsyncBlock* pBlock = BeginCall([this](XAsyncBlock*) { OnSystemUiClosed(); });
  TrackSystemUi(XStoreShowPurchaseUIAsync(m_hStore, sStoreId.GetData(), nullptr, nullptr, pBlock), pBlock);
  return PL_SUCCESS;
}
