#pragma once

#include <Foundation/Configuration/Singleton.h>
#include <Foundation/Containers/Set.h>
#include <Foundation/Threading/Mutex.h>
#include <GameEngine/PlatformServices/PlatformBackend.h>
#include <GameEngine/PlatformServices/PlatformDefinitions.h>
#include <GameEngine/SaveGame/SaveGameCloud.h>
#include <XboxPlugin/XboxIncludes.h>
#include <XboxPlugin/XboxPluginDLL.h>

class plXboxPlatformBackend;

/// One outstanding GDK async call. The XAsyncBlock lives inside it, so its address stays valid until the completion
/// callback has run; the backend deletes the call right after that.
class plXboxCall
{
public:
  virtual ~plXboxCall() = default;
  virtual void OnComplete(XAsyncBlock* pBlock) = 0;

  XAsyncBlock m_Block = {};
  plXboxPlatformBackend* m_pBackend = nullptr;
};

template <typename Func>
class plXboxLambdaCall final : public plXboxCall
{
public:
  explicit plXboxLambdaCall(Func&& func)
    : m_Func(std::move(func))
  {
  }

  void OnComplete(XAsyncBlock* pBlock) override { m_Func(pBlock); }

private:
  Func m_Func;
};

/// The Xbox backend, built on the public PC Microsoft GDK: Xbox sign-in through XUser, achievements, title-managed
/// stats and leaderboards, friends and presence through the Xbox services C API, licences and DLC through XStore, the
/// system UI through XGameUI and cloud saves through XGameSave. Registered as the plPlatformBackend singleton by its
/// constructor; the hub calls Initialize once the project config names "xbox".
///
/// Lobbies, matchmaking, sessions, transport and voice are not provided: Xbox multiplayer goes through PlayFab and
/// multiplayer activity, which are out of scope for this backend.
///
/// All provider calls arrive on the main thread. GDK work runs on the thread pool; completions are queued on a
/// manual completion port that Tick drains, so every callback below runs on the main thread too. The cloud provider
/// is the exception: the save system calls it from an I/O task, and XGameSave's synchronous calls are meant for that.
class PL_XBOXPLUGIN_DLL plXboxPlatformBackend final
  : public plPlatformBackend,
    public plPlatformIdentityProvider,
    public plPlatformAchievementsProvider,
    public plPlatformStatsProvider,
    public plPlatformLeaderboardsProvider,
    public plPlatformFriendsProvider,
    public plPlatformPresenceProvider,
    public plPlatformEntitlementsProvider,
    public plPlatformOverlayProvider,
    public plSaveGameCloudProvider
{
  PL_DECLARE_SINGLETON_OF_INTERFACE(plXboxPlatformBackend, plPlatformBackend);

public:
  plXboxPlatformBackend();
  ~plXboxPlatformBackend();

  /// \name plPlatformBackend
  ///@{
  plStringView GetId() const override { return "xbox"; }
  plResult Initialize(plPlatformBackendHost& ref_host) override;
  void Shutdown() override;
  void Tick() override;
  plBitflags<plPlatformCapability> GetCapabilities() const override;
  plPlatformOnlineState GetOnlineState() const override;
  plPlatformIdentityProvider& GetIdentity() override { return *this; }
  plPlatformAchievementsProvider* GetAchievements() override { return this; }
  plPlatformStatsProvider* GetStats() override { return this; }
  plPlatformLeaderboardsProvider* GetLeaderboards() override { return this; }
  plPlatformFriendsProvider* GetFriends() override { return this; }
  plPlatformPresenceProvider* GetPresence() override { return this; }
  plPlatformEntitlementsProvider* GetEntitlements() override { return this; }
  plPlatformOverlayProvider* GetOverlay() override { return this; }
  plSaveGameCloudProvider* GetCloudSaveProvider() override { return this; }
  ///@}

  /// \name Identity
  ///@{
  bool IsSignedIn() const override { return m_hUser != nullptr; }
  const plPlatformUser& GetLocalUser() const override { return m_LocalUser; }
  plPlatformOperationPtr SignIn() override;
  plPlatformOperationPtr SignOut() override;
  plPlatformOperationPtr QueryUser(const plPlatformUserId& user) override;
  plPlatformOperationPtr QueryAvatar(const plPlatformUserId& user) override;
  ///@}

  /// \name Achievements
  ///@{
  plPlatformOperationPtr Unlock(plStringView sBackendId) override;
  plPlatformOperationPtr SetProgress(plStringView sBackendId, plUInt32 uiCurrent, plUInt32 uiTarget) override;
  plPlatformOperationPtr QueryAchievements() override;
  ///@}

  /// \name Stats
  ///@{
  plPlatformOperationPtr Store(plArrayPtr<const plPlatformStatValue> values) override;
  plPlatformOperationPtr QueryStats() override;
  ///@}

  /// \name Leaderboards
  ///@{
  plPlatformOperationPtr UploadScore(plStringView sBackendId, plInt64 iScore, plPlatformLeaderboardUpload method, plArrayPtr<const plInt32> details) override;
  plPlatformOperationPtr Read(plStringView sBackendId, const plPlatformLeaderboardQuery& query) override;
  ///@}

  /// \name Friends
  ///@{
  plPlatformOperationPtr QueryFriends() override;
  bool IsBlocked(const plPlatformUserId& user) const override;
  ///@}

  /// \name Presence
  ///@{
  plResult Set(plStringView sKey, plStringView sValue) override;
  plResult SetJoinString(plStringView sConnect) override;
  void Clear() override;
  ///@}

  /// \name Entitlements
  ///@{
  bool OwnsApp() const override { return m_bGameLicenseActive; }
  bool OwnsDlc(plStringView sBackendId) const override;
  plPlatformOperationPtr Refresh() override;
  ///@}

  /// \name Overlay
  ///@{
  bool IsVisible() const override { return m_uiOpenSystemUi > 0; }
  plResult Show(plPlatformOverlayPage page) override;
  plResult ShowUser(const plPlatformUserId& user) override;
  plResult ShowInviteDialog(const plPlatformLobbyId& lobby) override;
  plResult ShowStore(plStringView sDlcBackendId) override;
  ///@}

  /// \name Cloud saves
  ///@{
  plSaveGameError Read(const plSaveGameCloudKey& key, plSaveGameCloudRecord& out_record) override;
  plSaveGameError Publish(const plSaveGameCloudKey& key, const plSaveGameCloudRecord& record, const plUuid& expectedRemoteRevision) override;
  plSaveGameError Enumerate(plStringView sProject, const plUuid& profile, plDynamicArray<plSaveGameCloudKey>& out_keys) override;
  ///@}

  /// \name Id conversions
  ///@{
  static plPlatformUserId MakeUserId(plUInt64 uiXuid);
  /// 0 when the id is not an "xbox:<xuid>" id.
  static plUInt64 ParseUserId(const plPlatformUserId& user);
  static plPlatformError MapHResult(HRESULT hr);
  ///@}

private:
  /// Wraps func in a call whose block completes on the backend's queue. The returned block goes straight into a GDK
  /// *Async function; when that function fails, hand the block to AbandonCall.
  template <typename Func>
  XAsyncBlock* BeginCall(Func&& func)
  {
    plXboxCall* pCall = PL_DEFAULT_NEW(plXboxLambdaCall<Func>, std::move(func));
    pCall->m_pBackend = this;
    pCall->m_Block.queue = m_hQueue;
    pCall->m_Block.context = pCall;
    pCall->m_Block.callback = &plXboxPlatformBackend::OnAsyncComplete;
    m_LiveCalls.Insert(pCall);
    return &pCall->m_Block;
  }

  /// For a block whose *Async function returned a failure: the callback will never run.
  void AbandonCall(XAsyncBlock* pBlock);
  static void CALLBACK OnAsyncComplete(XAsyncBlock* pBlock);
  void CancelLiveCalls();

  /// A finished failure for a call that needs the signed-in user (and, with bServices, an Xbox services context);
  /// null when everything it needs is there.
  plPlatformOperationPtr RequireUser(plStringView sKind, bool bServices) const;
  /// Completes pOp with the error of a failed *Async start and abandons the block.
  void FailStart(const plPlatformOperationPtr& pOp, XAsyncBlock* pBlock, HRESULT hr, plStringView sWhat);

  void Emit(const plPlatformEvent& event);
  plString BuildInlineGameConfig() const;
  void ReadSettings();

  // Identity
  void AddUser(bool bAllowUi, const plPlatformOperationPtr& pOp);
  void OnUserAdded(XUserHandle hUser);
  void ReleaseUser(bool bEmitSignedOut);
  void RefreshLocalUser();
  static void CALLBACK OnUserChanged(void* pContext, XUserLocalId userLocalId, XUserChangeEvent event);

  /// Looks up gamertags; calls onDone(HRESULT, plDynamicArray<plPlatformUser>&) on the main thread, also when the
  /// request could not start.
  template <typename Func>
  void FillProfiles(plArrayPtr<const plUInt64> xuids, const Func& onDone)
  {
    plDynamicArray<uint64_t> ids;
    ids.PushBackRange(xuids);

    XAsyncBlock* pBlock = BeginCall([onDone](XAsyncBlock* pBlock)
      {
        plDynamicArray<plPlatformUser> users;
        const HRESULT hr = CollectProfiles(pBlock, users);
        onDone(hr, users);
      });

    const HRESULT hr = XblProfileGetUserProfilesAsync(m_hXblContext, ids.GetData(), ids.GetCount(), pBlock);
    if (FAILED(hr))
    {
      AbandonCall(pBlock);
      plDynamicArray<plPlatformUser> none;
      onDone(hr, none);
    }
  }

  static HRESULT CollectProfiles(XAsyncBlock* pBlock, plDynamicArray<plPlatformUser>& out_users);

  // Friends
  void RefreshAvoidList();

  // Entitlements
  void RefreshLicences(const plPlatformOperationPtr& pOp);
  static void CALLBACK OnGameLicenseChanged(void* pContext);

  // System UI
  /// Opens the visibility bracket for a system UI call that started; OnSystemUiClosed (its completion) closes it.
  void TrackSystemUi(HRESULT hrStart, XAsyncBlock* pBlock);
  void OnSystemUiClosed();

  // Leaderboards
  plPlatformLeaderboardSort FindLeaderboardSort(plStringView sBackendId) const;
  void WriteScore(plStringView sBackendId, plInt64 iScore, const plPlatformOperationPtr& pOp);

  // Cloud
  void InitializeGameSaves();
  plString ContainerName(const plSaveGameCloudKey& key) const;
  plString ContainerPrefix(plStringView sProject, const plUuid& profile) const;
  plSaveGameError ReadContainer(XGameSaveProviderHandle hProvider, const char* szContainer, plSaveGameCloudRecord& out_record) const;

  plPlatformBackendHost* m_pHost = nullptr;
  bool m_bInitialized = false;
  bool m_bRuntimeInitialized = false;
  bool m_bXblInitialized = false;

  // Settings from the 'xbox' block of PlatformServices.ddl.
  plString m_sScid;
  plString m_sMsaAppId;
  plString m_sStoreId;
  plString m_sGameConfigFile;
  plUInt32 m_uiTitleId = 0;
  bool m_bSignInSilently = true;
  bool m_bSyncSavesOnDemand = false;

  XTaskQueueHandle m_hQueue = nullptr;
  plSet<plXboxCall*> m_LiveCalls;

  // Identity
  XUserHandle m_hUser = nullptr;
  XUserLocalId m_UserLocalId = {};
  plUInt64 m_uiXuid = 0;
  plPlatformUser m_LocalUser;
  XTaskQueueRegistrationToken m_UserChangeToken = {};
  bool m_bUserChangeRegistered = false;
  bool m_bSignInInFlight = false;
  plDynamicArray<plPlatformOperationPtr> m_SignInWaiters;

  // Xbox services
  XblContextHandle m_hXblContext = nullptr;
  plSet<plUInt64> m_AvoidList;

  // Store
  XStoreContextHandle m_hStore = nullptr;
  XTaskQueueRegistrationToken m_LicenseToken = {};
  bool m_bLicenseRegistered = false;
  bool m_bGameLicenseActive = false;
  plSet<plString> m_OwnedAddOns;

  // System UI
  plUInt32 m_uiOpenSystemUi = 0;

  // Cloud saves. The provider is opened on the main thread after sign-in and read from the save system's I/O task.
  mutable plMutex m_CloudMutex;
  XGameSaveProviderHandle m_hGameSaves = nullptr;
};
