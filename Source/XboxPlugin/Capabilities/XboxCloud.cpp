#include <XboxPlugin/XboxPluginPCH.h>

#include <Foundation/IO/MemoryStream.h>
#include <Foundation/Utilities/ConversionUtils.h>
#include <XboxPlugin/XboxPlatformBackend.h>

// Xbox cloud saves through XGameSave. One container per slot, named "sav_<project>_<profile>_<slot>" with the uuids
// as 32 hex digits and "profile" for the independent profile document, holding one blob. The revision bookkeeping
// lives in a header in front of the envelope, the same record the other cloud backends write:
//
//   u32 magic 'PLSC' | u32 version | uuid revision | uuid parent | u8 deleted | u32 envelope size | envelope
//
// Tombstones keep the container with the deleted flag set and no envelope. XGameSave applies no compare-and-swap,
// so the revision check is read-then-write on the client; the save system's ledger keeps that honest between
// machines, and XGameSave's own sync resolves a write from two devices at once by asking the player.
//
// These calls run on the save system's I/O task. XGameSave's synchronous calls are meant for that; the provider
// handle is guarded because sign-out closes it on the main thread.

static constexpr plUInt32 s_uiCloudMagic = 0x43534C50; // 'PLSC'
static constexpr plUInt32 s_uiCloudVersion = 1;
static constexpr plUInt32 s_uiCloudHeaderSize = 4 + 4 + 16 + 16 + 1 + 4;
static constexpr plUInt32 s_uiCloudBlobLimit = 16 * 1024 * 1024; // XGameSave's per-blob maximum
static constexpr const char* s_szCloudBlob = "record";
static constexpr const char* s_szCloudProfileSlot = "profile";

static void AppendUuidHex(plStringBuilder& ref_sTarget, const plUuid& uuid)
{
  plUInt64 uiLow = 0, uiHigh = 0;
  uuid.GetValues(uiLow, uiHigh);
  ref_sTarget.AppendFormat("{0}{1}", plArgU(uiHigh, 16, true, 16), plArgU(uiLow, 16, true, 16));
}

static bool ParseUuidHex(plStringView sHex, plUuid& out_uuid)
{
  if (sHex.GetElementCount() != 32)
    return false;

  plUInt64 uiHigh = 0, uiLow = 0;
  if (plConversionUtils::ConvertHexStringToUInt64(plStringView(sHex.GetStartPointer(), sHex.GetStartPointer() + 16), uiHigh).Failed())
    return false;
  if (plConversionUtils::ConvertHexStringToUInt64(plStringView(sHex.GetStartPointer() + 16, sHex.GetEndPointer()), uiLow).Failed())
    return false;

  out_uuid = plUuid(uiLow, uiHigh);
  return true;
}

static void AppendSanitized(plStringBuilder& ref_sTarget, plStringView sText)
{
  // Container names allow letters, digits and a few separators; the project name is user text.
  for (const char* p = sText.GetStartPointer(); p < sText.GetEndPointer(); ++p)
  {
    const char c = *p;
    const bool bSafe = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
    ref_sTarget.Append(bSafe ? c : '_');
  }
}

static plSaveGameError MapGameSaveError(HRESULT hr)
{
  if (SUCCEEDED(hr))
    return plSaveGameError::Success;

  switch (hr)
  {
    case E_GS_QUOTA_EXCEEDED:
    case E_GS_UPDATE_TOO_BIG:
    case E_GS_OUT_OF_LOCAL_STORAGE:
      return plSaveGameError::LimitExceeded;
    case E_GS_BLOB_NOT_FOUND:
      return plSaveGameError::NotFound;
    case E_GS_USER_CANCELED:
      return plSaveGameError::Cancelled;
    case E_GS_INVALID_CONTAINER_NAME:
      return plSaveGameError::InvalidArgument;
    default:
      return plSaveGameError::IoError;
  }
}

void plXboxPlatformBackend::InitializeGameSaves()
{
  if (m_hUser == nullptr || m_sScid.IsEmpty())
    return;

  XAsyncBlock* pBlock = BeginCall([this](XAsyncBlock* pBlock)
    {
      XGameSaveProviderHandle hProvider = nullptr;
      const HRESULT hr = XGameSaveInitializeProviderResult(pBlock, &hProvider);
      if (FAILED(hr))
      {
        plLog::Warning("Xbox: cloud saves unavailable (0x{0}). Is Xbox cloud storage enabled for the title in Partner Center?",
          plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
        return;
      }

      // The user may have signed out while the provider was syncing.
      if (m_hUser == nullptr)
      {
        XGameSaveCloseProvider(hProvider);
        return;
      }

      PL_LOCK(m_CloudMutex);
      m_hGameSaves = hProvider;
    });

  const HRESULT hr = XGameSaveInitializeProviderAsync(m_hUser, m_sScid.GetData(), m_bSyncSavesOnDemand, pBlock);
  if (FAILED(hr))
    FailStart(nullptr, pBlock, hr, "XGameSaveInitializeProviderAsync");
}

plString plXboxPlatformBackend::ContainerPrefix(plStringView sProject, const plUuid& profile) const
{
  plStringBuilder s = "sav_";
  AppendSanitized(s, sProject);
  s.Append("_");
  AppendUuidHex(s, profile);
  s.Append("_");
  s.ToLower();
  return s;
}

plString plXboxPlatformBackend::ContainerName(const plSaveGameCloudKey& key) const
{
  plStringBuilder s = ContainerPrefix(key.m_sProject, key.m_Profile);
  if (key.m_Slot.IsValid())
    AppendUuidHex(s, key.m_Slot);
  else
    s.Append(s_szCloudProfileSlot);
  s.ToLower();
  return s;
}

static bool CALLBACK OnContainerFound(const XGameSaveContainerInfo* pInfo, void* pContext)
{
  PL_IGNORE_UNUSED(pInfo);
  *static_cast<bool*>(pContext) = true;
  return false;
}

static bool CALLBACK OnBlobInfo(const XGameSaveBlobInfo* pInfo, void* pContext)
{
  if (plStringUtils::IsEqual(pInfo->name, s_szCloudBlob))
  {
    *static_cast<plUInt32*>(pContext) = pInfo->size;
    return false;
  }

  return true;
}

plSaveGameError plXboxPlatformBackend::ReadContainer(XGameSaveProviderHandle hProvider, const char* szContainer, plSaveGameCloudRecord& out_record) const
{
  bool bExists = false;
  XGameSaveGetContainerInfo(hProvider, szContainer, &bExists, &OnContainerFound);
  if (!bExists)
    return plSaveGameError::NotFound;

  XGameSaveContainerHandle hContainer = nullptr;
  HRESULT hr = XGameSaveCreateContainer(hProvider, szContainer, &hContainer);
  if (FAILED(hr))
    return MapGameSaveError(hr);

  plUInt32 uiBlobSize = 0;
  hr = XGameSaveEnumerateBlobInfo(hContainer, &uiBlobSize, &OnBlobInfo);
  if (SUCCEEDED(hr) && uiBlobSize == 0)
    hr = E_GS_BLOB_NOT_FOUND;

  // ReadBlobData fills an XGameSaveBlob header followed by the data it points at.
  plDynamicArray<plUInt8> buffer;
  XGameSaveBlob* pBlob = nullptr;
  if (SUCCEEDED(hr))
  {
    buffer.SetCountUninitialized(static_cast<plUInt32>(sizeof(XGameSaveBlob) + uiBlobSize + sizeof(XGameSaveBlob)));
    const char* names[] = {s_szCloudBlob};
    uint32_t uiCount = 1;
    hr = XGameSaveReadBlobData(hContainer, names, &uiCount, buffer.GetCount(), reinterpret_cast<XGameSaveBlob*>(buffer.GetData()));
    if (SUCCEEDED(hr) && uiCount == 1)
      pBlob = reinterpret_cast<XGameSaveBlob*>(buffer.GetData());
    else if (SUCCEEDED(hr))
      hr = E_GS_BLOB_NOT_FOUND;
  }

  XGameSaveCloseContainer(hContainer);

  if (FAILED(hr))
    return MapGameSaveError(hr);

  if (pBlob->info.size < s_uiCloudHeaderSize)
    return plSaveGameError::CorruptData;

  plRawMemoryStreamReader reader(pBlob->data, pBlob->info.size);

  plUInt32 uiMagic = 0, uiVersion = 0;
  reader.ReadDWordValue(&uiMagic).IgnoreResult();
  reader.ReadDWordValue(&uiVersion).IgnoreResult();
  if (uiMagic != s_uiCloudMagic || uiVersion != s_uiCloudVersion)
    return plSaveGameError::CorruptData;

  reader >> out_record.m_Revision;
  reader >> out_record.m_ParentRevision;

  plUInt8 uiDeleted = 0;
  reader.ReadBytes(&uiDeleted, 1);
  out_record.m_bDeleted = uiDeleted != 0;

  plUInt32 uiEnvelopeSize = 0;
  reader.ReadDWordValue(&uiEnvelopeSize).IgnoreResult();
  if (uiEnvelopeSize != pBlob->info.size - s_uiCloudHeaderSize)
    return plSaveGameError::CorruptData;

  out_record.m_Envelope.SetCountUninitialized(uiEnvelopeSize);
  if (uiEnvelopeSize > 0 && reader.ReadBytes(out_record.m_Envelope.GetData(), uiEnvelopeSize) != uiEnvelopeSize)
    return plSaveGameError::CorruptData;

  return plSaveGameError::Success;
}

plSaveGameError plXboxPlatformBackend::Read(const plSaveGameCloudKey& key, plSaveGameCloudRecord& out_record)
{
  PL_LOCK(m_CloudMutex);
  if (m_hGameSaves == nullptr)
    return plSaveGameError::IoError;

  const plString sName = ContainerName(key);
  return ReadContainer(m_hGameSaves, sName.GetData(), out_record);
}

plSaveGameError plXboxPlatformBackend::Publish(const plSaveGameCloudKey& key, const plSaveGameCloudRecord& record, const plUuid& expectedRemoteRevision)
{
  if (!record.m_Revision.IsValid())
    return plSaveGameError::InvalidArgument;

  PL_LOCK(m_CloudMutex);
  if (m_hGameSaves == nullptr)
    return plSaveGameError::IoError;

  const plString sName = ContainerName(key);

  plSaveGameCloudRecord remote;
  const plSaveGameError readError = ReadContainer(m_hGameSaves, sName.GetData(), remote);
  if (readError == plSaveGameError::Success)
  {
    // The same revision again is a no-op, whatever the caller expected.
    if (remote.m_Revision == record.m_Revision && remote.m_bDeleted == record.m_bDeleted && remote.m_Envelope == record.m_Envelope)
      return plSaveGameError::Success;

    if (remote.m_Revision != expectedRemoteRevision)
      return plSaveGameError::Conflict;
  }
  else if (readError == plSaveGameError::NotFound)
  {
    if (expectedRemoteRevision.IsValid())
      return plSaveGameError::Conflict;
  }
  else
  {
    return readError;
  }

  const plUInt32 uiEnvelopeSize = record.m_bDeleted ? 0 : record.m_Envelope.GetCount();
  if (static_cast<plUInt64>(uiEnvelopeSize) + s_uiCloudHeaderSize > s_uiCloudBlobLimit)
    return plSaveGameError::LimitExceeded;

  plDefaultMemoryStreamStorage storage;
  plMemoryStreamWriter writer(&storage);
  writer.WriteDWordValue(&s_uiCloudMagic).IgnoreResult();
  writer.WriteDWordValue(&s_uiCloudVersion).IgnoreResult();
  writer << record.m_Revision;
  writer << record.m_ParentRevision;
  const plUInt8 uiDeleted = record.m_bDeleted ? 1 : 0;
  writer.WriteBytes(&uiDeleted, 1).IgnoreResult();
  writer.WriteDWordValue(&uiEnvelopeSize).IgnoreResult();
  if (uiEnvelopeSize > 0)
    writer.WriteBytes(record.m_Envelope.GetData(), uiEnvelopeSize).IgnoreResult();

  plDynamicArray<plUInt8> bytes;
  bytes.Reserve(storage.GetStorageSize32());
  plUInt64 uiOffset = 0;
  while (uiOffset < storage.GetStorageSize64())
  {
    const plArrayPtr<const plUInt8> range = storage.GetContiguousMemoryRange(uiOffset);
    if (range.IsEmpty())
      break;
    bytes.PushBackRange(range);
    uiOffset += range.GetCount();
  }

  XGameSaveContainerHandle hContainer = nullptr;
  HRESULT hr = XGameSaveCreateContainer(m_hGameSaves, sName.GetData(), &hContainer);
  if (FAILED(hr))
    return MapGameSaveError(hr);

  XGameSaveUpdateHandle hUpdate = nullptr;
  hr = XGameSaveCreateUpdate(hContainer, sName.GetData(), &hUpdate);
  if (SUCCEEDED(hr))
  {
    hr = XGameSaveSubmitBlobWrite(hUpdate, s_szCloudBlob, bytes.GetData(), bytes.GetCount());
    if (SUCCEEDED(hr))
      hr = XGameSaveSubmitUpdate(hUpdate);

    XGameSaveCloseUpdate(hUpdate);
  }

  XGameSaveCloseContainer(hContainer);

  if (FAILED(hr))
  {
    plLog::Warning("Xbox: cloud write of '{0}' ({1} bytes) failed (0x{2}).", sName, bytes.GetCount(), plArgU(static_cast<plUInt32>(hr), 8, true, 16, true));
    return MapGameSaveError(hr);
  }

  return plSaveGameError::Success;
}

struct plXboxEnumerateContext
{
  plStringView m_sPrefix;
  plStringView m_sProject;
  plUuid m_Profile;
  plDynamicArray<plSaveGameCloudKey>* m_pKeys = nullptr;
};

static bool CALLBACK OnEnumerateContainer(const XGameSaveContainerInfo* pInfo, void* pContext)
{
  plXboxEnumerateContext& ctx = *static_cast<plXboxEnumerateContext*>(pContext);

  plStringView sName = pInfo->name;
  if (!sName.StartsWith_NoCase(ctx.m_sPrefix))
    return true;

  sName.Shrink(ctx.m_sPrefix.GetElementCount(), 0);

  plSaveGameCloudKey key;
  key.m_sProject = ctx.m_sProject;
  key.m_Profile = ctx.m_Profile;

  if (sName.IsEqual_NoCase(s_szCloudProfileSlot))
  {
    key.m_Slot = plUuid::MakeInvalid();
  }
  else if (!ParseUuidHex(sName, key.m_Slot))
  {
    return true;
  }

  ctx.m_pKeys->PushBack(key);
  return true;
}

plSaveGameError plXboxPlatformBackend::Enumerate(plStringView sProject, const plUuid& profile, plDynamicArray<plSaveGameCloudKey>& out_keys)
{
  PL_LOCK(m_CloudMutex);
  if (m_hGameSaves == nullptr)
    return plSaveGameError::IoError;

  const plString sPrefix = ContainerPrefix(sProject, profile);

  plXboxEnumerateContext ctx;
  ctx.m_sPrefix = sPrefix;
  ctx.m_sProject = sProject;
  ctx.m_Profile = profile;
  ctx.m_pKeys = &out_keys;

  const HRESULT hr = XGameSaveEnumerateContainerInfoByName(m_hGameSaves, sPrefix.GetData(), &ctx, &OnEnumerateContainer);
  return MapGameSaveError(hr);
}
