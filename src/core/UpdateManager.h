#pragma once

#include "core/Clock.h"
#include "core/DeviceStatus.h"
#include "core/Events.h"
#include "core/Ipv4Address.h"
#include "core/Logger.h"
#include "core/Manifest.h"
#include "core/Settings.h"
#include "core/Storage.h"
#include "core/StringArg.h"
#include "core/System.h"
#include "core/UpdateDriver.h"
#include "core/UpdateTypes.h"
#include "core/WebRoutes.h"
#include "core/WifiConnection.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace espmgr
{

class UpdatesApi;

// Firmware updates (EP17): checks the Update Server's Manifest for the device's Update Channel
// and its signature, downloads a newer image into the other OTA slot, checks its size and
// SHA-256 against the signed ones, makes it the boot image and restarts. New firmware is pending
// until it confirms itself, so a firmware that can't start properly is rolled back by the
// bootloader. With allowUpload(), the Owner can also upload a signed image and its Manifest in the
// Management Interface (ADR 0010), checked the same way. Nothing here blocks process(): the
// platform's UpdateDriver does the HTTPS work and receives an upload in the background.
//
// EspManager creates it only when the sketch first calls esp.updates() and reaches it through
// the virtual functions below, so sketches without updates don't link any of it.
class UpdateManager
{
public:
    static constexpr const char* kDefaultChannel = "stable";
    static constexpr size_t kMaxChannelLength = 32;
    static constexpr size_t kMaxUrlLength = 256;
    static constexpr size_t kMaxHeaders = 4;
    static constexpr uint32_t kDefaultCheckIntervalMs = 24UL * 60 * 60 * 1000;
    static constexpr uint32_t kMinCheckIntervalMs = 15UL * 60 * 1000;
    // The first automatic check after connecting waits this long plus up to kCheckJitterMs.
    static constexpr uint32_t kFirstCheckDelayMs = 60000;
    static constexpr uint32_t kCheckJitterMs = 30000;
    // Memory needed before a check or a download starts (setMinFreeMemory()): free heap, about
    // what one uses at its peak with the default TLS settings (63-73 KB on the rig), and a free
    // block large enough for TLS's 16 KB record buffer.
    static constexpr uint32_t kMinFreeHeap = 72 * 1024;
    static constexpr uint32_t kMinLargestBlock = 20 * 1024;
    // Free heap needed before an upload from the Management Interface, which uses no TLS.
    static constexpr uint32_t kMinFreeHeapUpload = 40 * 1024;
    // An automatic check put off for lack of memory is tried again this much later.
    static constexpr uint32_t kLowMemoryRetryMs = 60000;
    // Progress events come at most this often.
    static constexpr uint32_t kProgressIntervalMs = 250;
    // The restart after installing waits this long, so the page and listeners can react.
    static constexpr uint32_t kRestartDelayMs = 2000;
    // Pending firmware is confirmed after running this long, even without a connection.
    static constexpr uint32_t kConfirmAfterMs = 10UL * 60 * 1000;
    // Where the history record lives.
    static constexpr const char* kNamespace = "espmgr-ota";
    // A refusal's reason from the install condition is cut to this many bytes.
    static constexpr size_t kMaxReasonLength = 64;
    // The port an uploaded image is sent to, unless setUploadPort() picks another.
    static constexpr uint16_t kDefaultUploadPort = 8080;
    static constexpr uint16_t kMinUploadPort = 1024;
    // An upload's token must be used within this time, or the upload fails.
    static constexpr uint32_t kUploadStartTimeoutMs = 60000;

    // The keys of the Updates Section's Settings, and its title.
    static constexpr const char* kAutoKey = "upd-auto";
    static constexpr const char* kHoursKey = "upd-hours";
    static constexpr const char* kPolicyKey = "upd-policy";
    static constexpr const char* kChannelKey = "upd-channel";
    static constexpr const char* kSectionTitle = "Updates";

    struct Hooks
    {
        // The installed version, as given to esp.setFirmwareVersion().
        std::function<std::string()> installedVersion;
        // Whether the Provisioning Portal is open; no automatic check runs meanwhile.
        std::function<bool()> portalActive;
        // Seconds since 1970 when Network Time is synchronised, else 0.
        std::function<int64_t()> epoch;
        // Restarts the device.
        std::function<void()> restart;
    };

    UpdateManager(Clock& clock, System& system, Storage& storage, Settings& settings,
                  const WifiConnection& connection, Events& events, Logger& log, Hooks hooks);

    virtual ~UpdateManager();

    UpdateManager(const UpdateManager&) = delete;
    UpdateManager& operator=(const UpdateManager&) = delete;

    // --- Set-up, before begin() ---

    // The folder on the Update Server that holds the Manifests, such as
    // "https://updates.example.com/thermostat/". The Manifest is "<server><channel>.json"; a
    // missing "/" at the end is added. HTTPS only, at most 256 characters; a refused URL changes
    // nothing, is logged at Error and returns false.
    bool setServer(const StringArg& url);
    const std::string& server() const
    {
        return server_;
    }
    // The Update Channel, "stable" by default: 1 to 32 letters, digits, "-" or "_".
    bool setChannel(const StringArg& channel);
    // The channel in use: the Owner's, or else the Developer's.
    std::string channel() const;
    // The URL of the Manifest; empty while no server is set.
    std::string manifestUrl() const;

    // The Public Key (PEM) that Manifests must be signed with (their manifestSignature, which
    // covers the version, size, SHA-256, Update Channel, minimumVersion, downgradeFrom and
    // notes). Not copied: pass a string that lives as long as the EspManager, such as a
    // literal. Without one every install is refused, unless allowUnsigned().
    UpdateManager& setPublicKey(const char* pem);
    // Installs images without a signature check, for development; the SHA-256 is still checked.
    // Logged as a warning at begin().
    UpdateManager& allowUnsigned();
    // Lets a Manifest offer an older version, when it names the installed version in its signed
    // downgradeFrom list. Off by default: an older version is never offered.
    UpdateManager& allowDowngrade();
    // Trusts only this PEM root certificate for the Update Server, instead of the platform's
    // bundle of public ones. Not copied, like setPublicKey().
    UpdateManager& setRootCa(const char* pem);
    // Sends this header with every request, such as an Authorization token. At most 4; copied.
    // The value is never logged or shown. Returns false for a fifth or an empty name.
    bool addHeader(const StringArg& name, const StringArg& value);

    // Checks automatically: about a minute after connecting, then every interval. Off by
    // default.
    UpdateManager& setAutoCheck(bool on);
    // Whether automatic checks are on: the Owner's choice, or else the Developer's.
    bool autoCheck() const;
    // 24 hours by default, at least 15 minutes; returns false, changing nothing, below that.
    bool setCheckInterval(uint32_t ms);
    uint32_t checkInterval() const;
    // What to do when a check finds an update: Notify (the default) or Install.
    UpdateManager& setInstallPolicy(InstallPolicy policy);
    InstallPolicy installPolicy() const;
    // Installs only while `condition` returns true, for example not while a motor runs. It
    // guards every install: with the Install policy the update waits quietly until it returns
    // true (it's asked on every process() while an update waits); install() and the Owner's
    // Install update in the Management Interface are refused while it returns false, with
    // onUpdateFailed(Blocked), and the update stays available to try again later.
    UpdateManager& setInstallCondition(std::function<bool()> condition);
    // The same, with a reason: when `condition` returns false it may set `reason` to a short
    // text for the Owner, such as "heating is on", which the Management Interface shows,
    // UpdateError::reason carries and the log records (at most 64 characters; never a secret).
    UpdateManager& setInstallCondition(std::function<bool(std::string& reason)> condition);
    // Removes the install condition.
    UpdateManager& setInstallCondition(std::nullptr_t);
    // The memory a check or a download needs before it starts: free heap and the largest free
    // block, in bytes (72 KB and 20 KB by default; 0 skips that test). With less, check() and
    // install() fail with LowMemory, and an automatic check is put off a minute without
    // onUpdateFailed. An upload from the Management Interface, which uses no TLS, needs
    // kMinFreeHeapUpload instead.
    UpdateManager& setMinFreeMemory(uint32_t freeHeap, uint32_t largestBlock);
    // Restarts 2 s after installing (the default). With false, the sketch restarts when it
    // suits; the new firmware starts then.
    UpdateManager& setRestartAfterInstall(bool restart);
    // Leaves confirming new firmware to the sketch's markValid(), instead of confirming once it
    // connects or has run for 10 minutes.
    UpdateManager& confirmManually();
    // Lets the Owner install firmware from a file in the Management Interface: the .bin and the
    // Manifest that scripts/sign-firmware.py writes. Works with or without setServer(), and
    // follows the same rules as an update from the Update Server: the Manifest's signature (unless
    // allowUnsigned()), newer versions only (or a downgrade under allowDowngrade()), the install
    // condition, the size and hash, and confirmation with rollback. Off by default; call it before
    // begin().
    UpdateManager& allowUpload();
    bool uploadAllowed() const
    {
        return allowUpload_;
    }
    // The port the browser sends the image to, 8080 by default: 1024 to 65535. It's open only
    // while an upload is under way. A refused port changes nothing, is logged at Error and returns
    // false. Behind a reverse proxy, the page can't reach it.
    bool setUploadPort(uint16_t port);
    uint16_t uploadPort() const
    {
        return uploadPort_;
    }

    // Lets the Owner change automatic checks, their interval (in hours), the install policy and
    // the Update Channel: an "Updates" Section of Settings, shown in the Provisioning Portal, and
    // in the Management Interface after editableInManagement(). Call it before begin() and after
    // the setters above, whose values become the defaults; a Settings Reset goes back to them.
    UpdateManager& ownerCanEdit();
    // Makes the Updates Section editable in the Management Interface too.
    UpdateManager& editableInManagement();

    // --- Actions ---

    // Fetches the Manifest now. Says whether it started, and why not if it didn't: NotReady (no
    // server, not connected), Busy, or Refused with LowMemory (also raised through
    // onUpdateFailed). Converts to bool: true when started.
    UpdateStart check();
    // Installs the update check() found. Says whether it started, and why not if it didn't:
    // NothingAvailable, NotReady, Busy, or Refused with the reason, such as the install
    // condition (Blocked, with its reason), a missing Public Key or too little space, which is
    // also raised through onUpdateFailed. Converts to bool: true when started.
    UpdateStart install();
    // Confirms pending firmware. False if the running firmware isn't pending.
    bool markValid();

    // --- State ---

    UpdateState state() const
    {
        return state_;
    }
    // The update found by the last check; empty version if none.
    const UpdateInfo& available() const
    {
        return available_;
    }
    // 0 to 100 while downloading.
    uint8_t progress() const
    {
        return percent_;
    }
    // The most recent install attempt, kept across restarts.
    const UpdateRecord& lastResult() const
    {
        return record_;
    }
    // The last failure of a check or an install since start-up; None if there was none.
    const UpdateError& lastError() const
    {
        return lastError_;
    }
    // Whether the running firmware is pending confirmation.
    bool pending() const
    {
        return awaitingConfirm_;
    }
    // Whether a server is set and a driver is there, so updates can work at all.
    bool configured() const
    {
        return driver_ != nullptr && !server_.empty();
    }
    // Whether a download, upload or install is running; the Provisioning Portal waits for it.
    virtual bool busy() const;

private:
    friend class EspManager;
    friend class UpdatesApi;

    // --- Driven by EspManager ---

    // The platform's driver, from esp.updates(). Without one at begin(), pending firmware is
    // confirmed at once, as the platform does by itself.
    void attach(UpdateDriver& driver);
    bool attached() const
    {
        return driver_ != nullptr;
    }
    virtual void begin();
    virtual void process();
    virtual void writeStatus(UpdateStatus& status) const;
    // GET /api/updates and POST /api/updates/check, /install and /upload in the Management
    // Interface (UpdatesApi). Once; at any time, also after begin().
    virtual void addRoutes(WebRoutes& routes);
    // Applies a change to one of the Updates Section's Settings.
    virtual void settingChanged(const Setting& setting);
    // The answer to GET /api/updates.
    void writeJson(JsonWriter& json) const;

    // What a Manifest offers compared with the installed version.
    enum class Offer : uint8_t
    {
        Update,
        Downgrade,
        // The same, an older one without an agreed downgrade, or the one installed but not yet
        // started.
        NotNewer,
        // The installed version isn't SemVer.
        InstalledInvalid,
        // The Manifest's version, minimumVersion or downgradeFrom isn't valid.
        VersionsInvalid,
        // The installed version is older than minimumVersion.
        TooOld,
    };

    UpdateRequest request(const std::string& url) const;
    // Applies the version rules of ADR 0009 and 0011 to `manifest`, logging why not.
    Offer judge(const Manifest& manifest) const;
    // Whether a check or download waits a process() for its onUpdateStarting listeners.
    bool waitsForListeners() const;
    // Raises onUpdateStarting for `activity`, which then waits for its listeners.
    void announce(UpdateActivity activity);
    // Starts the check or download announce() put off, once its listeners have run.
    void startAnnounced();
    // Raises onUpdateEnded for the activity whose connection opened, if one did.
    void endActivity();
    // Opens the connection for a check; false if the driver can't start one.
    bool startCheck(UpdateMethod method);
    void finishCheck(const UpdateDriver::Status& status);
    void judgeCheck(const UpdateDriver::Status& status);
    // Whether the Manifest's manifestSignature signs its statement for the device's channel;
    // raises Unsigned or SignatureInvalid if not.
    bool signatureValid(const Manifest& manifest);
    // Whether the install condition allows an install now; if not, `reason` says why.
    bool installAllowed(std::string& reason) const;
    UpdateStart startInstall(UpdateMethod method);
    // The memory check and the download itself, after startInstall()'s other checks.
    UpdateStart startDownload();
    void processDownload(const UpdateDriver::Status& status);
    // What came of an upload request: with Started, the port and the one-time token the page
    // sends the image with; notNewer for the same or an older version (no onUpdateFailed).
    struct UploadStart
    {
        UpdateStart start;
        bool notNewer = false;
        uint16_t port = 0;
        // A secret: only for the page's answer.
        std::string token;
    };
    // POST /api/updates/upload: checks the Manifest (nothing if the page's fields were missing
    // or malformed), then has the driver wait for the image from `client`.
    UploadStart startUpload(const std::optional<Manifest>& manifest, const Ipv4Address& client);
    // 128 random bits as 32 lower-case hex digits.
    std::string makeToken();
    void finishInstall();
    void fail(UpdateErrorCode code, const std::string& version, int httpStatus = 0,
              const std::string& reason = "");
    void failInstall(UpdateErrorCode code);
    // Logs the memory the driver measured when its connection failed, if it did.
    void logDriverMemory(const UpdateDriver::Status& status);
    // Whether there's memory for a TLS connection; logs `action` and the numbers when not.
    bool memoryForTls(const char* action);
    // At begin(): turns a Pending record into Succeeded or RolledBack.
    void reportOutcome();
    void confirmNow();
    void autoCheckChanged();
    void loadRecord();
    void saveRecord();

    Clock& clock_;
    System& system_;
    Storage& storage_;
    Settings& settings_;
    const WifiConnection& connection_;
    Events& events_;
    Logger& log_;
    Hooks hooks_;
    UpdateDriver* driver_ = nullptr;

    std::string server_;
    std::string channel_ = kDefaultChannel;
    const char* publicKey_ = nullptr;
    bool allowUnsigned_ = false;
    bool allowDowngrade_ = false;
    const char* rootCa_ = nullptr;
    std::vector<std::pair<std::string, std::string>> headers_;
    bool autoCheck_ = false;
    uint32_t intervalMs_ = kDefaultCheckIntervalMs;
    InstallPolicy policy_ = InstallPolicy::Notify;
    std::function<bool(std::string&)> installCondition_;
    bool restartAfterInstall_ = true;
    bool confirmManually_ = false;
    bool allowUpload_ = false;
    uint16_t uploadPort_ = kDefaultUploadPort;

    // The Updates Section's Settings, once declared.
    CheckboxSetting* autoSetting_ = nullptr;
    NumberSetting* hoursSetting_ = nullptr;
    SelectSetting* policySetting_ = nullptr;
    TextSetting* channelSetting_ = nullptr;
    bool editableInManagement_ = false;

    bool begun_ = false;
    uint64_t begunAtMs_ = 0;
    UpdateState state_ = UpdateState::Idle;
    UpdateMethod method_ = UpdateMethod::Manual;
    UpdateMethod checkMethod_ = UpdateMethod::Manual;
    UpdateInfo available_;
    // The full Manifest behind available_, and where its image is.
    Manifest manifest_;
    std::string imageUrl_;
    // The last version onUpdateAvailable was raised for, so it's raised once per version.
    std::string announced_;
    // A check or download announced with onUpdateStarting, waiting for its listeners
    // (`announcedReady_`) before it starts; state_ is already Checking or Downloading.
    std::optional<UpdateActivity> announcedActivity_;
    bool announcedReady_ = false;
    // What state_ goes back to if an announced check doesn't start.
    UpdateState stateBeforeAnnounce_ = UpdateState::Idle;
    // The activity whose connection is open, or was until its outcome; onUpdateEnded is due.
    std::optional<UpdateActivity> activity_;
    // An automatic install was tried for this check's result; the next check clears it.
    bool autoInstallTried_ = false;
    uint8_t percent_ = 0;
    uint64_t lastProgressMs_ = 0;
    bool progressSent_ = false;
    uint64_t restartAtMs_ = 0;
    bool wasConnected_ = false;
    // 0: no automatic check scheduled yet.
    uint64_t nextCheckMs_ = 0;
    uint32_t minFreeHeap_ = kMinFreeHeap;
    uint32_t minLargestBlock_ = kMinLargestBlock;
    bool awaitingConfirm_ = false;
    // Installed without restarting yet; a check doesn't offer it again.
    std::string installedPending_;
    UpdateRecord record_;
    UpdateError lastError_;
    // The Management Interface's routes, from addRoutes().
    std::unique_ptr<UpdatesApi> api_;
    // When the driver started waiting for an uploaded image.
    uint64_t uploadStartedMs_ = 0;
    // What the Update Server offered before an upload took its place; restored if the upload
    // fails.
    UpdateState stateBeforeUpload_ = UpdateState::Idle;
    UpdateInfo availableBeforeUpload_;
    Manifest manifestBeforeUpload_;
    std::string imageUrlBeforeUpload_;
};

}  // namespace espmgr
