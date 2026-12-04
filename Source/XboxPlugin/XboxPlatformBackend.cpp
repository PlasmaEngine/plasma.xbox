#include <XboxPlugin/XboxPluginPCH.h>

#include <Foundation/IO/OSFile.h>
#include <Foundation/Time/Time.h>
#include <Foundation/Utilities/ConversionUtils.h>
#include <XboxPlugin/XboxPlatformBackend.h>

PL_IMPLEMENT_SINGLETON(plXboxPlatformBackend);

// HTTP status codes as XSAPI reports them (HTTP_E_STATUS_*).
static constexpr HRESULT s_hrHttpUnauthorized = static_cast<HRESULT>(0x80190191);
static constexpr HRESULT s_hrHttpForbidden = static_cast<HRESULT>(0x80190193);
static constexpr HRESULT s_hrHttpNotFound = static_cast<HRESULT>(0x80190194);
static constexpr HRESULT s_hrHttpRequestTimeout = static_cast<HRESULT>(0x80190198);
static constexpr HRESULT s_hrHttpTooManyRequests = static_cast<HRESULT>(0x801901AD);
static constexpr HRESULT s_hrHttpServiceUnavailable = static_cast<HRESULT>(0x801901F7);

plXboxPlatformBackend::plXboxPlatformBackend()
  : m_SingletonRegistrar(this)
{
}

plXboxPlatformBackend::~plXboxPlatformBackend()
{
  if (m_bInitialized)
  {
    Shutdown();
  }
}

void plXboxPlatformBackend::ReadSettings()
{
  const plVariantDictionary& settings = m_pHost->GetBackendSettings();

  if (const plVariant* pValue = settings.GetValue("TitleId"))
  {
    // Partner Center shows the title id as hex ("6B2F1A3C"); a plain number is accepted too.
    if (pValue->IsA<plString>())
    {
      plStringView sHex = pValue->Get<plString>();
      sHex.TrimWordStart("0x");
      if (plConversionUtils::ConvertHexStringToUInt32(sHex, m_uiTitleId).Failed())
      {
        plLog::Error("Xbox: TitleId '{0}' is not a hex number.", pValue->Get<plString>());
        m_uiTitleId = 0;
      }
    }
    else
    {
      m_uiTitleId = pValue->ConvertTo<plUInt32>();
    }
  }

  if (const plVariant* pValue = settings.GetValue("Scid"))
    m_sScid = pValue->ConvertTo<plString>();
  if (const plVariant* pValue = settings.GetValue("MsaAppId"))
    m_sMsaAppId = pValue->ConvertTo<plString>();
  if (const plVariant* pValue = settings.GetValue("StoreId"))
    m_sStoreId = pValue->ConvertTo<plString>();
  if (const plVariant* pValue = settings.GetValue("GameConfigFile"))
    m_sGameConfigFile = pValue->ConvertTo<plString>();
  if (const plVariant* pValue = settings.GetValue("SignInSilently"))
    m_bSignInSilently = pValue->ConvertTo<bool>();
  if (const plVariant* pValue = settings.GetValue("SyncSavesOnDemand"))
    m_bSyncSavesOnDemand = pValue->ConvertTo<bool>();
}

plString plXboxPlatformBackend::BuildInlineGameConfig() const
{
  // The minimum the runtime needs to know which title is running when no MicrosoftGame.config sits beside the
  // executable: an unpackaged development build launched straight from the build folder.
  plStringBuilder sExe = plOSFile::GetApplicationPath();
  sExe = sExe.GetFileNameAndExtension();

  plStringBuilder sStoreId;
  if (!m_sStoreId.IsEmpty())
    sStoreId.SetFormat("  <StoreId>{0}</StoreId>\n", m_sStoreId);

  plStringBuilder sConfig;
  sConfig.SetFormat(
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
    "<Game configVersion=\"1\">\n"
    "  <Identity Name=\"PlasmaTitle{0}\" Publisher=\"CN=PlasmaTitle\" Version=\"1.0.0.0\"/>\n"
    "  <ExecutableList>\n"
    "    <Executable Name=\"{1}\" Id=\"Game\"/>\n"
    "  </ExecutableList>\n"
    "  <TitleId>{2}</TitleId>\n"
    "  <MSAAppId>{3}</MSAAppId>\n"
    "{4}"
    "</Game>\n",
    plArgU(m_uiTitleId, 8, true, 16, true), sExe, plArgU(m_uiTitleId, 8, true, 16, true), m_sMsaAppId, sStoreId);
  return sConfig;
}

plResult plXboxPlatformBackend::Initialize(plPlatformBackendHost& ref_host)
{
  m_pHost = &ref_host;
  ReadSettings();

  // Where the title identity comes from: an explicit file, the MicrosoftGame.config of a packaged or loose-file
  // build, or the TitleId/MsaAppId settings for a build run straight from the output folder.
  plStringBuilder sConfigBesideExe = plOSFile::GetApplicationDirectory();
  sConfigBesideExe.AppendPath("MicrosoftGame.config");

  plString sInlineConfig;
  XGameRuntimeOptions options = {};
  options.gameConfigSource = XGameRuntimeGameConfigSource::Default;

  if (!m_sGameConfigFile.IsEmpty())
  {
    options.gameConfigSource = XGameRuntimeGameConfigSource::File;
    options.gameConfig = m_sGameConfigFile.GetData();
  }
  else if (!plOSFile::ExistsFile(sConfigBesideExe) && m_uiTitleId != 0 && !m_sMsaAppId.IsEmpty())
  {
    sInlineConfig = BuildInlineGameConfig();
    options.gameConfigSource = XGameRuntimeGameConfigSource::Inline;
    options.gameConfig = sInlineConfig.GetData();
  }

  HRESULT hr = XGameRuntimeInitializeWithOptions(&options);
  if (FAILED(hr))
  {
    plLog::Error("Xbox: XGameRuntimeInitialize failed (0x{0}). Gaming Services may not be installed on this PC, or the game config is invalid.", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
    return PL_FAILURE;
  }
  m_bRuntimeInitialized = true;

  // The runtime's own answer wins over the setting: it is what the services will check against.
  plUInt32 uiRuntimeTitleId = 0;
  if (SUCCEEDED(XGameGetXboxTitleId(&uiRuntimeTitleId)) && uiRuntimeTitleId != 0)
  {
    if (m_uiTitleId != 0 && m_uiTitleId != uiRuntimeTitleId)
      plLog::Warning("Xbox: TitleId setting {0} differs from the game config's {1}; using the game config.", plArgU(m_uiTitleId, 8, true, 16, true), plArgU(uiRuntimeTitleId, 8, true, 16, true));
    m_uiTitleId = uiRuntimeTitleId;
  }

  // Work runs on the thread pool; completions wait for Tick, so every callback lands on the main thread.
  hr = XTaskQueueCreate(XTaskQueueDispatchMode::ThreadPool, XTaskQueueDispatchMode::Manual, &m_hQueue);
  if (FAILED(hr))
  {
    plLog::Error("Xbox: XTaskQueueCreate failed (0x{0}).", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
    XGameRuntimeUninitialize();
    m_bRuntimeInitialized = false;
    return PL_FAILURE;
  }

  if (m_sScid.IsEmpty())
  {
    plLog::Warning("Xbox: no Scid in PlatformServices.ddl; achievements, stats, leaderboards, friends, presence and cloud saves are unavailable.");
  }
  else
  {
    XblInitArgs args = {};
    args.queue = m_hQueue;
    args.scid = m_sScid.GetData();
    hr = XblInitialize(&args);
    if (FAILED(hr))
    {
      plLog::Error("Xbox: XblInitialize failed (0x{0}); Xbox services are unavailable.", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
    }
    else
    {
      m_bXblInitialized = true;
    }
  }

  // Licences belong to the device's store account, not to the Xbox user, so the store context needs no user.
  hr = XStoreCreateContext(nullptr, &m_hStore);
  if (FAILED(hr))
  {
    plLog::Warning("Xbox: XStoreCreateContext failed (0x{0}); licences and DLC are unknown.", plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
    m_hStore = nullptr;
  }
  else
  {
    m_bLicenseRegistered = SUCCEEDED(XStoreRegisterGameLicenseChanged(m_hStore, m_hQueue, this, &plXboxPlatformBackend::OnGameLicenseChanged, &m_LicenseToken));
    RefreshLicences(nullptr);
  }

  m_bUserChangeRegistered = SUCCEEDED(XUserRegisterForChangeEvent(m_hQueue, this, &plXboxPlatformBackend::OnUserChanged, &m_UserChangeToken));

  m_bInitialized = true;

  // The default user is added without UI at startup; SignIn() shows the account picker when that fails.
  if (m_bSignInSilently)
  {
    AddUser(false, nullptr);
  }

  plLog::Info("Xbox: initialised, title id {0}, game config {1}.", plArgU(m_uiTitleId, 8, true, 16, true),
    options.gameConfigSource == XGameRuntimeGameConfigSource::Inline ? "inline" : (options.gameConfigSource == XGameRuntimeGameConfigSource::File ? m_sGameConfigFile.GetView() : "MicrosoftGame.config"));
  return PL_SUCCESS;
}

void plXboxPlatformBackend::Shutdown()
{
  if (!m_bInitialized)
    return;

  CancelLiveCalls();

  for (const plPlatformOperationPtr& pOp : m_SignInWaiters)
    pOp->Complete(plPlatformError::Cancelled);
  m_SignInWaiters.Clear();

  if (m_bUserChangeRegistered)
  {
    XUserUnregisterForChangeEvent(m_UserChangeToken, true);
    m_bUserChangeRegistered = false;
  }

  if (m_bLicenseRegistered)
  {
    XStoreUnregisterGameLicenseChanged(m_hStore, m_LicenseToken, true);
    m_bLicenseRegistered = false;
  }

  ReleaseUser(false);

  if (m_hStore != nullptr)
  {
    XStoreCloseContextHandle(m_hStore);
    m_hStore = nullptr;
  }

  if (m_bXblInitialized)
  {
    // No completion callback, so the wait does not depend on Tick draining the queue.
    XAsyncBlock cleanup = {};
    cleanup.queue = m_hQueue;
    if (SUCCEEDED(XblCleanupAsync(&cleanup)))
    {
      XAsyncGetStatus(&cleanup, true);
    }
    m_bXblInitialized = false;
  }

  if (m_hQueue != nullptr)
  {
    XTaskQueueTerminate(m_hQueue, false, nullptr, nullptr);
    while (XTaskQueueDispatch(m_hQueue, XTaskQueuePort::Completion, 0))
    {
    }
    XTaskQueueCloseHandle(m_hQueue);
    m_hQueue = nullptr;
  }

  if (m_bRuntimeInitialized)
  {
    XGameRuntimeUninitialize();
    m_bRuntimeInitialized = false;
  }

  m_OwnedAddOns.Clear();
  m_AvoidList.Clear();
  m_bGameLicenseActive = false;
  m_uiOpenSystemUi = 0;
  m_bInitialized = false;
  m_pHost = nullptr;
}

void plXboxPlatformBackend::Tick()
{
  if (!m_bInitialized)
    return;

  // Drain every completion that is ready; each one may queue further work, which completes on a later frame.
  while (XTaskQueueDispatch(m_hQueue, XTaskQueuePort::Completion, 0))
  {
  }
}

plBitflags<plPlatformCapability> plXboxPlatformBackend::GetCapabilities() const
{
  plBitflags<plPlatformCapability> caps;
  caps.Add(plPlatformCapability::Entitlements);
  caps.Add(plPlatformCapability::Overlay);

  if (m_bXblInitialized)
  {
    caps.Add(plPlatformCapability::Achievements);
    caps.Add(plPlatformCapability::Stats);
    caps.Add(plPlatformCapability::Leaderboards);
    caps.Add(plPlatformCapability::Friends);
    caps.Add(plPlatformCapability::Presence);
    caps.Add(plPlatformCapability::CloudStorage);
  }

  return caps;
}

plPlatformOnlineState plXboxPlatformBackend::GetOnlineState() const
{
  if (!m_bInitialized || m_hUser == nullptr)
    return plPlatformOnlineState::Offline;

  return m_bSignInInFlight ? plPlatformOnlineState::Connecting : plPlatformOnlineState::Online;
}

//////////////////////////////////////////////////////////////////////////
// Async plumbing

void CALLBACK plXboxPlatformBackend::OnAsyncComplete(XAsyncBlock* pBlock)
{
  plXboxCall* pCall = static_cast<plXboxCall*>(pBlock->context);
  plXboxPlatformBackend* pBackend = pCall->m_pBackend;

  pCall->OnComplete(pBlock);

  pBackend->m_LiveCalls.Remove(pCall);
  PL_DEFAULT_DELETE(pCall);
}

void plXboxPlatformBackend::AbandonCall(XAsyncBlock* pBlock)
{
  plXboxCall* pCall = static_cast<plXboxCall*>(pBlock->context);
  m_LiveCalls.Remove(pCall);
  PL_DEFAULT_DELETE(pCall);
}

void plXboxPlatformBackend::CancelLiveCalls()
{
  for (plXboxCall* pCall : m_LiveCalls)
  {
    XAsyncCancel(&pCall->m_Block);
  }

  // Cancelled calls still complete through the queue; their callbacks see E_ABORT and finish their operations as
  // Cancelled. Bounded, so a provider that never answers cannot hang shutdown.
  const plTime tEnd = plTime::Now() + plTime::MakeFromSeconds(2);
  while (!m_LiveCalls.IsEmpty() && plTime::Now() < tEnd)
  {
    XTaskQueueDispatch(m_hQueue, XTaskQueuePort::Completion, 10);
  }

  if (!m_LiveCalls.IsEmpty())
  {
    plLog::Warning("Xbox: {0} GDK calls did not finish during shutdown.", m_LiveCalls.GetCount());
  }
}

plPlatformOperationPtr plXboxPlatformBackend::RequireUser(plStringView sKind, bool bServices) const
{
  if (m_hUser == nullptr)
    return plPlatformOperation::CreateFinished(sKind, plPlatformError::NotSignedIn);

  if (bServices && m_hXblContext == nullptr)
    return plPlatformOperation::CreateFinished(sKind, m_bXblInitialized ? plPlatformError::BackendFailure : plPlatformError::Unsupported);

  return nullptr;
}

void plXboxPlatformBackend::FailStart(const plPlatformOperationPtr& pOp, XAsyncBlock* pBlock, HRESULT hr, plStringView sWhat)
{
  plLog::Warning("Xbox: {0} could not start (0x{1}).", sWhat, plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
  AbandonCall(pBlock);
  if (pOp != nullptr)
    pOp->Complete(MapHResult(hr));
}

void plXboxPlatformBackend::Emit(const plPlatformEvent& event)
{
  if (m_pHost != nullptr)
  {
    m_pHost->Emit(event);
  }
}

//////////////////////////////////////////////////////////////////////////
// Helpers

plPlatformUserId plXboxPlatformBackend::MakeUserId(plUInt64 uiXuid)
{
  plStringBuilder sNative;
  sNative.SetFormat("{0}", uiXuid);
  return plPlatformUserId::Make("xbox", sNative);
}

plUInt64 plXboxPlatformBackend::ParseUserId(const plPlatformUserId& user)
{
  if (!user.IsValid() || !user.GetBackend().IsEqual("xbox"))
    return 0;

  plInt64 iValue = 0;
  if (plConversionUtils::StringToInt64(user.GetNativeId(), iValue).Failed() || iValue <= 0)
    return 0;

  return static_cast<plUInt64>(iValue);
}

plPlatformError plXboxPlatformBackend::MapHResult(HRESULT hr)
{
  if (SUCCEEDED(hr))
    return plPlatformError::Success;

  switch (hr)
  {
    case E_ABORT:
    case E_GS_USER_CANCELED:
      return plPlatformError::Cancelled;
    case E_INVALIDARG:
    case E_POINTER:
      return plPlatformError::InvalidArgument;
    case E_GAMEUSER_NO_DEFAULT_USER:
    case E_GAMEUSER_SIGNED_OUT:
    case E_GAMEUSER_RESOLVE_USER_ISSUE_REQUIRED:
    case E_GAMEUSER_USER_NOT_FOUND:
      return plPlatformError::NotSignedIn;
    case s_hrHttpUnauthorized:
    case s_hrHttpForbidden:
    case E_GS_NO_ACCESS:
      return plPlatformError::PermissionDenied;
    case s_hrHttpNotFound:
    case E_GS_BLOB_NOT_FOUND:
      return plPlatformError::NotFound;
    case s_hrHttpRequestTimeout:
    case __HRESULT_FROM_WIN32(ERROR_TIMEOUT):
      return plPlatformError::Timeout;
    case s_hrHttpTooManyRequests:
      return plPlatformError::RateLimited;
    case s_hrHttpServiceUnavailable:
    case __HRESULT_FROM_WIN32(ERROR_NO_NETWORK):
    case __HRESULT_FROM_WIN32(ERROR_NETWORK_UNREACHABLE):
      return plPlatformError::Offline;
    case E_PENDING:
      return plPlatformError::Busy;
    default:
      return plPlatformError::BackendFailure;
  }
}
