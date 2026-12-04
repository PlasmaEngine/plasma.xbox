#include <XboxPlugin/XboxPluginPCH.h>

#include <XboxPlugin/XboxPlatformBackend.h>

// Friends and rich presence through the Xbox services social, profile, presence and privacy APIs.
//
// The friends list is the people the user follows. Building it takes three requests: the relationships, then the
// profiles for their gamertags, then their presence. The avoid list (people the user blocked) is read once at
// sign-in and answers IsBlocked without a request.

// One profile or presence request takes at most this many users.
static constexpr plUInt32 s_uiMaxUsersPerRequest = 100;

static plPlatformPresenceStatus MapPresence(XblPresenceUserState state)
{
  switch (state)
  {
    case XblPresenceUserState::Online:
      return plPlatformPresenceStatus::Online;
    case XblPresenceUserState::Away:
      return plPlatformPresenceStatus::Away;
    default:
      return plPlatformPresenceStatus::Offline;
  }
}

void plXboxPlatformBackend::RefreshAvoidList()
{
  if (m_hXblContext == nullptr)
    return;

  XAsyncBlock* pBlock = BeginCall([this](XAsyncBlock* pBlock)
    {
      size_t uiCount = 0;
      HRESULT hr = XblPrivacyGetAvoidListResultCount(pBlock, &uiCount);

      plDynamicArray<uint64_t> xuids;
      if (SUCCEEDED(hr) && uiCount > 0)
      {
        xuids.SetCount(static_cast<plUInt32>(uiCount));
        hr = XblPrivacyGetAvoidListResult(pBlock, uiCount, xuids.GetData());
      }

      if (FAILED(hr))
      {
        plLog::Warning("Xbox: reading the avoid list failed (0x{0}); IsBlocked answers false.", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
        return;
      }

      m_AvoidList.Clear();
      for (uint64_t uiXuid : xuids)
        m_AvoidList.Insert(uiXuid);
    });

  const HRESULT hr = XblPrivacyGetAvoidListAsync(m_hXblContext, pBlock);
  if (FAILED(hr))
    FailStart(nullptr, pBlock, hr, "XblPrivacyGetAvoidListAsync");
}

bool plXboxPlatformBackend::IsBlocked(const plPlatformUserId& user) const
{
  const plUInt64 uiXuid = ParseUserId(user);
  return uiXuid != 0 && m_AvoidList.Contains(uiXuid);
}

plPlatformOperationPtr plXboxPlatformBackend::QueryFriends()
{
  if (plPlatformOperationPtr pFailed = RequireUser("Friends.Query", true))
    return pFailed;

  plPlatformOperationPtr pOp = plPlatformOperation::Create("Friends.Query");

  // Step 3: presence for the users the profile step found.
  auto queryPresence = [this, pOp]()
  {
    plDynamicArray<plPlatformUser>& users = pOp->MutableResult().m_Users;
    if (users.IsEmpty())
    {
      pOp->Succeed();
      return;
    }

    plDynamicArray<uint64_t> xuids;
    for (const plPlatformUser& user : users)
      xuids.PushBack(ParseUserId(user.m_Id));

    XAsyncBlock* pBlock = BeginCall([pOp](XAsyncBlock* pBlock)
      {
        size_t uiCount = 0;
        HRESULT hr = XblPresenceGetPresenceForMultipleUsersResultCount(pBlock, &uiCount);

        plDynamicArray<XblPresenceRecordHandle> records;
        if (SUCCEEDED(hr) && uiCount > 0)
        {
          records.SetCount(static_cast<plUInt32>(uiCount));
          hr = XblPresenceGetPresenceForMultipleUsersResult(pBlock, records.GetData(), uiCount);
        }

        // Presence is decoration on the list; without it everyone shows offline and the list still succeeds.
        if (FAILED(hr))
        {
          plLog::Dev("Xbox: friends' presence unavailable (0x{0}).", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
          records.Clear();
        }

        for (XblPresenceRecordHandle hRecord : records)
        {
          uint64_t uiXuid = 0;
          XblPresenceUserState state = XblPresenceUserState::Unknown;
          if (SUCCEEDED(XblPresenceRecordGetXuid(hRecord, &uiXuid)) && SUCCEEDED(XblPresenceRecordGetUserState(hRecord, &state)))
          {
            const plPlatformUserId id = MakeUserId(uiXuid);
            for (plPlatformUser& user : pOp->MutableResult().m_Users)
            {
              if (user.m_Id == id)
                user.m_Status = MapPresence(state);
            }
          }
          XblPresenceRecordCloseHandle(hRecord);
        }

        pOp->Succeed();
      });

    const HRESULT hr = XblPresenceGetPresenceForMultipleUsersAsync(m_hXblContext, xuids.GetData(), xuids.GetCount(), nullptr, pBlock);
    if (FAILED(hr))
    {
      AbandonCall(pBlock);
      pOp->Succeed();
    }
  };

  // Step 1: the relationships; step 2 (profiles) runs from its completion.
  XAsyncBlock* pBlock = BeginCall([this, pOp, queryPresence](XAsyncBlock* pBlock)
    {
      XblSocialRelationshipResultHandle hResult = nullptr;
      HRESULT hr = XblSocialGetSocialRelationshipsResult(pBlock, &hResult);
      if (FAILED(hr))
      {
        pOp->Complete(MapHResult(hr));
        return;
      }

      const XblSocialRelationship* pRelationships = nullptr;
      size_t uiCount = 0;
      hr = XblSocialRelationshipResultGetRelationships(hResult, &pRelationships, &uiCount);

      plDynamicArray<plUInt64> xuids;
      for (size_t i = 0; SUCCEEDED(hr) && i < uiCount && xuids.GetCount() < s_uiMaxUsersPerRequest; ++i)
        xuids.PushBack(pRelationships[i].xboxUserId);

      if (uiCount > s_uiMaxUsersPerRequest)
        plLog::Dev("Xbox: friends list truncated to the first {0} of {1}.", s_uiMaxUsersPerRequest, uiCount);

      XblSocialRelationshipResultCloseHandle(hResult);

      if (FAILED(hr))
      {
        pOp->Complete(MapHResult(hr));
        return;
      }

      if (xuids.IsEmpty())
      {
        pOp->Succeed();
        return;
      }

      FillProfiles(xuids, [pOp, queryPresence](HRESULT hr, plDynamicArray<plPlatformUser>& users)
        {
          if (FAILED(hr))
          {
            pOp->Complete(MapHResult(hr));
            return;
          }

          pOp->MutableResult().m_Users = std::move(users);
          queryPresence();
        });
    });

  const HRESULT hr = XblSocialGetSocialRelationshipsAsync(m_hXblContext, m_uiXuid, XblSocialRelationshipFilter::All, 0, 0, pBlock);
  if (FAILED(hr))
    FailStart(pOp, pBlock, hr, "XblSocialGetSocialRelationshipsAsync");

  return pOp;
}

//////////////////////////////////////////////////////////////////////////
// Presence

plResult plXboxPlatformBackend::Set(plStringView sKey, plStringView sValue)
{
  // Xbox rich presence is a string id configured in Partner Center (with optional tokens), not free key/value text.
  // The value names that id; the key is accepted for symmetry with other stores and otherwise ignored.
  PL_IGNORE_UNUSED(sKey);

  if (m_hXblContext == nullptr || sValue.IsEmpty())
    return PL_FAILURE;

  plString sPresenceId = sValue;

  XblPresenceRichPresenceIds ids = {};
  strncpy_s(ids.scid, m_sScid.GetData(), _TRUNCATE);
  ids.presenceId = sPresenceId.GetData();

  XAsyncBlock* pBlock = BeginCall([sPresenceId](XAsyncBlock* pBlock)
    {
      const HRESULT hr = XAsyncGetStatus(pBlock, false);
      if (FAILED(hr))
        plLog::Warning("Xbox: setting rich presence '{0}' failed (0x{1}).", sPresenceId, plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
    });

  const HRESULT hr = XblPresenceSetPresenceAsync(m_hXblContext, true, &ids, pBlock);
  if (FAILED(hr))
  {
    FailStart(nullptr, pBlock, hr, "XblPresenceSetPresenceAsync");
    return PL_FAILURE;
  }

  return PL_SUCCESS;
}

plResult plXboxPlatformBackend::SetJoinString(plStringView sConnect)
{
  // Joinable sessions on Xbox go through multiplayer activity, which this backend does not provide yet.
  PL_IGNORE_UNUSED(sConnect);
  return PL_FAILURE;
}

void plXboxPlatformBackend::Clear()
{
  if (m_hXblContext == nullptr)
    return;

  // Active in the title with no rich presence string: the shell shows the title name alone.
  XAsyncBlock* pBlock = BeginCall([](XAsyncBlock*) {});
  const HRESULT hr = XblPresenceSetPresenceAsync(m_hXblContext, true, nullptr, pBlock);
  if (FAILED(hr))
    FailStart(nullptr, pBlock, hr, "XblPresenceSetPresenceAsync");
}
