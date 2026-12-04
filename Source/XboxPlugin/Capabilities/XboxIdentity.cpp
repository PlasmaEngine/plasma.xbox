#include <XboxPlugin/XboxPluginPCH.h>

#include <XboxPlugin/XboxPlatformBackend.h>

// Xbox sign-in through XUser. One user: the default user of the PC, added silently at startup and with the account
// picker from SignIn(). Once the user is known, the Xbox services context, the friends' avoid list and the cloud save
// provider are opened for them; signing out releases all three.

void plXboxPlatformBackend::AddUser(bool bAllowUi, const plPlatformOperationPtr& pOp)
{
  if (pOp != nullptr)
    m_SignInWaiters.PushBack(pOp);

  if (m_bSignInInFlight)
    return;

  m_bSignInInFlight = true;

  XAsyncBlock* pBlock = BeginCall([this, bAllowUi](XAsyncBlock* pBlock)
    {
      m_bSignInInFlight = false;

      XUserHandle hUser = nullptr;
      const HRESULT hr = XUserAddResult(pBlock, &hUser);

      plDynamicArray<plPlatformOperationPtr> waiters;
      waiters.Swap(m_SignInWaiters);

      if (FAILED(hr))
      {
        if (bAllowUi || hr != E_GAMEUSER_NO_DEFAULT_USER)
          plLog::Warning("Xbox: sign-in failed (0x{0}).", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
        else
          plLog::Info("Xbox: no default user to sign in silently; SignIn() shows the account picker.");

        for (const plPlatformOperationPtr& pWaiter : waiters)
          pWaiter->Complete(MapHResult(hr));
        return;
      }

      OnUserAdded(hUser);

      for (const plPlatformOperationPtr& pWaiter : waiters)
      {
        pWaiter->MutableResult().m_User = m_LocalUser;
        pWaiter->Succeed();
      }
    });

  const XUserAddOptions options = bAllowUi ? XUserAddOptions::AddDefaultUserAllowingUI : XUserAddOptions::AddDefaultUserSilently;
  const HRESULT hr = XUserAddAsync(options, pBlock);
  if (FAILED(hr))
  {
    m_bSignInInFlight = false;
    AbandonCall(pBlock);

    plLog::Warning("Xbox: XUserAddAsync failed (0x{0}).", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
    for (const plPlatformOperationPtr& pWaiter : m_SignInWaiters)
      pWaiter->Complete(MapHResult(hr));
    m_SignInWaiters.Clear();
  }
}

void plXboxPlatformBackend::OnUserAdded(XUserHandle hUser)
{
  // A second add (SignIn while signed in) hands back the same person; keep one handle.
  if (m_hUser != nullptr)
  {
    if (XUserCompare(m_hUser, hUser) == 0)
    {
      XUserCloseHandle(hUser);
      return;
    }

    ReleaseUser(true);
  }

  m_hUser = hUser;
  XUserGetLocalId(m_hUser, &m_UserLocalId);
  XUserGetId(m_hUser, &m_uiXuid);
  RefreshLocalUser();

  if (m_bXblInitialized)
  {
    const HRESULT hr = XblContextCreateHandle(m_hUser, &m_hXblContext);
    if (FAILED(hr))
    {
      plLog::Warning("Xbox: XblContextCreateHandle failed (0x{0}); Xbox services are unavailable for this user.", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
      m_hXblContext = nullptr;
    }
    else
    {
      RefreshAvoidList();
      InitializeGameSaves();
    }
  }

  plLog::Info("Xbox: signed in as '{0}' ({1}).", m_LocalUser.m_sDisplayName, m_LocalUser.m_Id.m_sCanonical);

  plPlatformEvent signedIn;
  signedIn.m_Type = plPlatformEvent::Type::SignedIn;
  signedIn.m_User = m_LocalUser.m_Id;
  Emit(signedIn);

  plPlatformEvent online;
  online.m_Type = plPlatformEvent::Type::OnlineStateChanged;
  online.m_Value = static_cast<plInt32>(plPlatformOnlineState::Online);
  Emit(online);
}

void plXboxPlatformBackend::ReleaseUser(bool bEmitSignedOut)
{
  if (m_hUser == nullptr)
    return;

  {
    PL_LOCK(m_CloudMutex);
    if (m_hGameSaves != nullptr)
    {
      XGameSaveCloseProvider(m_hGameSaves);
      m_hGameSaves = nullptr;
    }
  }

  if (m_hXblContext != nullptr)
  {
    XblContextCloseHandle(m_hXblContext);
    m_hXblContext = nullptr;
  }

  XUserCloseHandle(m_hUser);
  m_hUser = nullptr;
  m_UserLocalId = {};
  m_uiXuid = 0;
  m_AvoidList.Clear();

  const plPlatformUserId previous = m_LocalUser.m_Id;
  m_LocalUser = plPlatformUser();

  if (bEmitSignedOut)
  {
    plPlatformEvent signedOut;
    signedOut.m_Type = plPlatformEvent::Type::SignedOut;
    signedOut.m_User = previous;
    Emit(signedOut);

    plPlatformEvent offline;
    offline.m_Type = plPlatformEvent::Type::OnlineStateChanged;
    offline.m_Value = static_cast<plInt32>(plPlatformOnlineState::Offline);
    Emit(offline);
  }
}

void plXboxPlatformBackend::RefreshLocalUser()
{
  if (m_hUser == nullptr)
    return;

  char szGamertag[XUserGamertagComponentUniqueModernMaxBytes] = {};
  size_t uiUsed = 0;
  if (FAILED(XUserGetGamertag(m_hUser, XUserGamertagComponent::UniqueModern, sizeof(szGamertag), szGamertag, &uiUsed)))
  {
    szGamertag[0] = '\0';
  }

  m_LocalUser.m_Id = MakeUserId(m_uiXuid);
  m_LocalUser.m_sDisplayName = szGamertag;
  m_LocalUser.m_Status = plPlatformPresenceStatus::Online;
  m_LocalUser.m_bInSameGame = true;
}

void CALLBACK plXboxPlatformBackend::OnUserChanged(void* pContext, XUserLocalId userLocalId, XUserChangeEvent event)
{
  plXboxPlatformBackend* pThis = static_cast<plXboxPlatformBackend*>(pContext);
  if (pThis->m_hUser == nullptr || userLocalId.value != pThis->m_UserLocalId.value)
    return;

  switch (event)
  {
    case XUserChangeEvent::SignedOut:
      plLog::Info("Xbox: '{0}' signed out.", pThis->m_LocalUser.m_sDisplayName);
      pThis->ReleaseUser(true);
      break;

    case XUserChangeEvent::Gamertag:
    {
      pThis->RefreshLocalUser();

      plPlatformEvent changed;
      changed.m_Type = plPlatformEvent::Type::UserChanged;
      changed.m_User = pThis->m_LocalUser.m_Id;
      pThis->Emit(changed);
      break;
    }

    default:
      break;
  }
}

plPlatformOperationPtr plXboxPlatformBackend::SignIn()
{
  if (m_hUser != nullptr)
  {
    plPlatformOperationPtr pOp = plPlatformOperation::Create("Identity.SignIn");
    pOp->MutableResult().m_User = m_LocalUser;
    pOp->Succeed();
    return pOp;
  }

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Identity.SignIn");
  AddUser(true, pOp);
  return pOp;
}

plPlatformOperationPtr plXboxPlatformBackend::SignOut()
{
  // A PC game cannot sign the Windows Xbox account out; it only lets go of the user.
  ReleaseUser(true);
  return plPlatformOperation::CreateFinished("Identity.SignOut", plPlatformError::Success);
}

HRESULT plXboxPlatformBackend::CollectProfiles(XAsyncBlock* pBlock, plDynamicArray<plPlatformUser>& out_users)
{
  size_t uiCount = 0;
  HRESULT hr = XblProfileGetUserProfilesResultCount(pBlock, &uiCount);

  plDynamicArray<XblUserProfile> profiles;
  if (SUCCEEDED(hr) && uiCount > 0)
  {
    profiles.SetCount(static_cast<plUInt32>(uiCount));
    hr = XblProfileGetUserProfilesResult(pBlock, uiCount, profiles.GetData());
  }

  if (FAILED(hr))
    return hr;

  for (const XblUserProfile& profile : profiles)
  {
    plPlatformUser& user = out_users.ExpandAndGetRef();
    user.m_Id = MakeUserId(profile.xboxUserId);
    user.m_sDisplayName = profile.uniqueModernGamertag[0] != '\0' ? profile.uniqueModernGamertag : profile.gamertag;
    user.m_Status = plPlatformPresenceStatus::Offline;
  }

  return S_OK;
}

plPlatformOperationPtr plXboxPlatformBackend::QueryUser(const plPlatformUserId& user)
{
  if (plPlatformOperationPtr pFailed = RequireUser("Identity.QueryUser", true))
    return pFailed;

  const plUInt64 uiXuid = ParseUserId(user);
  if (uiXuid == 0)
    return plPlatformOperation::CreateFinished("Identity.QueryUser", plPlatformError::InvalidArgument);

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Identity.QueryUser");

  if (uiXuid == m_uiXuid)
  {
    pOp->MutableResult().m_User = m_LocalUser;
    pOp->Succeed();
    return pOp;
  }

  FillProfiles(plMakeArrayPtr(&uiXuid, 1), [pOp](HRESULT hr, plDynamicArray<plPlatformUser>& users)
    {
      if (FAILED(hr))
      {
        pOp->Complete(MapHResult(hr));
        return;
      }

      if (users.IsEmpty())
      {
        pOp->Complete(plPlatformError::NotFound);
        return;
      }

      pOp->MutableResult().m_User = users[0];
      pOp->Succeed();
    });

  return pOp;
}

plPlatformOperationPtr plXboxPlatformBackend::QueryAvatar(const plPlatformUserId& user)
{
  if (plPlatformOperationPtr pFailed = RequireUser("Identity.QueryAvatar", false))
    return pFailed;

  // XUser only hands out the signed-in user's picture; other players' pictures are URLs on their profile.
  if (ParseUserId(user) != m_uiXuid)
    return plPlatformOperation::CreateFinished("Identity.QueryAvatar", plPlatformError::Unsupported);

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Identity.QueryAvatar");

  XAsyncBlock* pBlock = BeginCall([pOp](XAsyncBlock* pBlock)
    {
      size_t uiSize = 0;
      HRESULT hr = XUserGetGamerPictureResultSize(pBlock, &uiSize);
      if (SUCCEEDED(hr))
      {
        plDynamicArray<plUInt8>& bytes = pOp->MutableResult().m_Bytes;
        bytes.SetCountUninitialized(static_cast<plUInt32>(uiSize));
        size_t uiUsed = 0;
        hr = XUserGetGamerPictureResult(pBlock, uiSize, bytes.GetData(), &uiUsed);
        bytes.SetCount(static_cast<plUInt32>(uiUsed));
      }

      pOp->Complete(MapHResult(hr));
    });

  const HRESULT hr = XUserGetGamerPictureAsync(m_hUser, XUserGamerPictureSize::Medium, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XUserGetGamerPictureAsync");

  return pOp;
}
