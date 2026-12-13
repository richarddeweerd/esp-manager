#include "core/UpdateManager.h"

#include "core/Base64.h"
#include "core/JsonWriter.h"
#include "core/SemVer.h"
#include "core/Sha256.h"

#include <cstdio>

namespace espmgr
{

namespace
{

constexpr const char* kTag = "update";

bool printableWithoutSpaces(const std::string& text)
{
    for (const char c : text)
    {
        if (c <= ' ' || c == 0x7f)
        {
            return false;
        }
    }
    return true;
}

}  // namespace

static bool validChannel(const std::string& channel)
{
    bool ok = !channel.empty() && channel.size() <= UpdateManager::kMaxChannelLength;
    for (const char c : channel)
    {
        ok = ok && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_');
    }
    return ok;
}

UpdateManager::UpdateManager(Clock& clock, System& system, Storage& storage, Settings& settings,
                             const WifiConnection& connection, Events& events, Logger& log,
                             Hooks hooks)
    : clock_(clock), system_(system), storage_(storage), settings_(settings),
      connection_(connection), events_(events), log_(log), hooks_(std::move(hooks))
{
}

bool UpdateManager::setServer(const std::string& url)
{
    const bool https = url.rfind("https://", 0) == 0 && url.size() > 8 && url[8] != '/';
    if (!https || url.size() > kMaxUrlLength || !printableWithoutSpaces(url))
    {
        log_.error(kTag,
                   "refusing Update Server \"%s\": it must be an https:// URL of at most "
                   "256 characters",
                   withoutQuery(url).c_str());
        return false;
    }
    server_ = url;
    if (server_.back() != '/')
    {
        server_ += '/';
    }
    return true;
}

bool UpdateManager::setChannel(const std::string& channel)
{
    if (!validChannel(channel))
    {
        log_.error(kTag, "refusing Update Channel \"%s\": use 1 to 32 letters, digits, - or _",
                   channel.c_str());
        return false;
    }
    channel_ = channel;
    return true;
}

std::string UpdateManager::manifestUrl() const
{
    return server_.empty() ? std::string() : server_ + channel() + ".json";
}

std::string UpdateManager::channel() const
{
    if (channelSetting_ != nullptr && validChannel(channelSetting_->value()))
    {
        return channelSetting_->value();
    }
    return channel_;
}

bool UpdateManager::autoCheck() const
{
    return autoSetting_ != nullptr ? autoSetting_->value() : autoCheck_;
}

uint32_t UpdateManager::checkInterval() const
{
    if (hoursSetting_ != nullptr && hoursSetting_->value() > 0)
    {
        return static_cast<uint32_t>(hoursSetting_->value()) * 60UL * 60 * 1000;
    }
    return intervalMs_;
}

InstallPolicy UpdateManager::installPolicy() const
{
    if (policySetting_ != nullptr)
    {
        return policySetting_->value() == "install" ? InstallPolicy::Install
                                                    : InstallPolicy::Notify;
    }
    return policy_;
}

UpdateManager& UpdateManager::ownerCanEdit()
{
    if (autoSetting_ != nullptr)
    {
        return *this;
    }
    SettingsSection& section = settings_.section(kSectionTitle);
    autoSetting_ = &section.addCheckbox(kAutoKey, "Check for updates automatically", autoCheck_);
    const uint32_t hours = intervalMs_ / (60UL * 60 * 1000);
    hoursSetting_ = &section
                         .addNumber(kHoursKey, "Check every (hours)",
                                    static_cast<int32_t>(hours < 1 ? 1 : hours))
                         .range(1, 720);
    policySetting_ = &section
                          .addSelect(kPolicyKey, "When an update is found",
                                     policy_ == InstallPolicy::Install ? "install" : "notify")
                          .option("notify", "Only tell me")
                          .option("install", "Install it");
    channelSetting_ = &section.addText(kChannelKey, "Update channel", channel_)
                           .maxLength(kMaxChannelLength)
                           .validate(
                               [](const std::string& value)
                               {
                                   return validChannel(value)
                                              ? std::string()
                                              : std::string("Use letters, digits, - or _.");
                               });
    if (editableInManagement_)
    {
        editableInManagement_ = false;
        editableInManagement();
    }
    return *this;
}

UpdateManager& UpdateManager::editableInManagement()
{
    editableInManagement_ = true;
    if (autoSetting_ != nullptr)
    {
        autoSetting_->editableInManagement();
        hoursSetting_->editableInManagement();
        policySetting_->editableInManagement();
        channelSetting_->editableInManagement();
    }
    return *this;
}

void UpdateManager::settingChanged(const Setting& setting)
{
    if (&setting == autoSetting_ || &setting == hoursSetting_)
    {
        autoCheckChanged();
    }
}

void UpdateManager::autoCheckChanged()
{
    if (!autoCheck())
    {
        nextCheckMs_ = 0;
    }
    else if (nextCheckMs_ == 0 && wasConnected_)
    {
        nextCheckMs_ = clock_.nowMs() + kFirstCheckDelayMs + clock_.random(kCheckJitterMs);
    }
}

UpdateManager& UpdateManager::setPublicKey(const char* pem)
{
    publicKey_ = (pem != nullptr && pem[0] != '\0') ? pem : nullptr;
    return *this;
}

UpdateManager& UpdateManager::allowUnsigned()
{
    allowUnsigned_ = true;
    return *this;
}

UpdateManager& UpdateManager::allowDowngrade()
{
    allowDowngrade_ = true;
    return *this;
}

UpdateManager& UpdateManager::setRootCa(const char* pem)
{
    rootCa_ = (pem != nullptr && pem[0] != '\0') ? pem : nullptr;
    return *this;
}

bool UpdateManager::addHeader(const std::string& name, const std::string& value)
{
    bool ok = !name.empty() && printableWithoutSpaces(name) && name.find(':') == std::string::npos;
    for (const char c : value)
    {
        ok = ok && c != '\r' && c != '\n' && c != '\0';
    }
    if (!ok || headers_.size() >= kMaxHeaders)
    {
        // The value may be a secret, so only the name is logged.
        log_.error(kTag, "refusing header \"%s\"", name.c_str());
        return false;
    }
    headers_.emplace_back(name, value);
    return true;
}

UpdateManager& UpdateManager::setAutoCheck(bool on)
{
    autoCheck_ = on;
    autoCheckChanged();
    return *this;
}

bool UpdateManager::setCheckInterval(uint32_t ms)
{
    if (ms < kMinCheckIntervalMs)
    {
        log_.error(kTag, "refusing check interval of %lu ms: at least 15 minutes",
                   static_cast<unsigned long>(ms));
        return false;
    }
    intervalMs_ = ms;
    return true;
}

UpdateManager& UpdateManager::setInstallPolicy(InstallPolicy policy)
{
    policy_ = policy;
    return *this;
}

UpdateManager& UpdateManager::setInstallCondition(std::function<bool()> condition)
{
    if (!condition)
    {
        installCondition_ = nullptr;
        return *this;
    }
    installCondition_ = [condition = std::move(condition)](std::string&) { return condition(); };
    return *this;
}

UpdateManager&
UpdateManager::setInstallCondition(std::function<bool(std::string& reason)> condition)
{
    installCondition_ = std::move(condition);
    return *this;
}

UpdateManager& UpdateManager::setInstallCondition(std::nullptr_t)
{
    installCondition_ = nullptr;
    return *this;
}

UpdateManager& UpdateManager::setMinFreeMemory(uint32_t freeHeap, uint32_t largestBlock)
{
    minFreeHeap_ = freeHeap;
    minLargestBlock_ = largestBlock;
    return *this;
}

UpdateManager& UpdateManager::setRestartAfterInstall(bool restart)
{
    restartAfterInstall_ = restart;
    return *this;
}

UpdateManager& UpdateManager::confirmManually()
{
    confirmManually_ = true;
    return *this;
}

UpdateManager& UpdateManager::allowUpload()
{
    allowUpload_ = true;
    return *this;
}

bool UpdateManager::setUploadPort(uint16_t port)
{
    if (port < kMinUploadPort)
    {
        log_.error(kTag, "refusing upload port %u: use 1024 to 65535", static_cast<unsigned>(port));
        return false;
    }
    uploadPort_ = port;
    return true;
}

bool UpdateManager::busy() const
{
    return state_ == UpdateState::Downloading || state_ == UpdateState::Receiving ||
           state_ == UpdateState::Verifying || state_ == UpdateState::Installing ||
           state_ == UpdateState::Restarting;
}

bool UpdateManager::check()
{
    if (!begun_)
    {
        return false;
    }
    if (!configured())
    {
        log_.error(kTag, "can't check for updates: no Update Server set");
        return false;
    }
    if (connection_.state() != ConnectionState::Connected || state_ == UpdateState::Checking ||
        busy())
    {
        return false;
    }
    if (waitsForListeners())
    {
        checkMethod_ = UpdateMethod::Manual;
        announce(UpdateActivity::Check);
        return true;
    }
    if (!memoryForTls("can't check for updates"))
    {
        fail(UpdateErrorCode::LowMemory, "");
        return false;
    }
    startCheck(UpdateMethod::Manual);
    return true;
}

bool UpdateManager::install()
{
    return begun_ && startInstall(UpdateMethod::Manual);
}

bool UpdateManager::markValid()
{
    if (!awaitingConfirm_)
    {
        return false;
    }
    confirmNow();
    return true;
}

void UpdateManager::attach(UpdateDriver& driver)
{
    driver_ = &driver;
}

void UpdateManager::begin()
{
    begun_ = true;
    begunAtMs_ = clock_.nowMs();
    loadRecord();
    if (driver_ != nullptr && allowUnsigned_ && publicKey_ == nullptr)
    {
        log_.warn(kTag, "unsigned firmware updates are allowed; set a Public Key for production");
    }
    // Every new image starts pending, also one installed some other way, such as ArduinoOTA.
    awaitingConfirm_ = system_.firmwarePending();
    reportOutcome();
    if (awaitingConfirm_ && driver_ == nullptr)
    {
        // Updates aren't used, so keep the platform's usual behaviour: accept it at once.
        confirmNow();
    }
}

void UpdateManager::reportOutcome()
{
    if (record_.outcome != UpdateOutcome::Pending)
    {
        return;
    }
    const std::string installed = hooks_.installedVersion ? hooks_.installedVersion() : "";
    if (installed == record_.toVersion)
    {
        if (!awaitingConfirm_)
        {
            record_.outcome = UpdateOutcome::Succeeded;
            saveRecord();
        }
        return;
    }
    // The bootloader went back to the previous firmware.
    log_.warn(kTag, "firmware %s was rolled back; running %s", record_.toVersion.c_str(),
              installed.c_str());
    record_.outcome = UpdateOutcome::RolledBack;
    record_.error = UpdateErrorCode::RolledBack;
    saveRecord();
    fail(UpdateErrorCode::RolledBack, record_.toVersion);
}

void UpdateManager::writeStatus(UpdateStatus& status) const
{
    status.configured = configured();
    status.upload = driver_ != nullptr && allowUpload_;
    status.state = state_;
    status.channel = channel();
    status.available = available_.version;
    status.downgrade = available_.downgrade;
    status.progress = percent_;
    status.pending = awaitingConfirm_;
    status.last = record_;
}

void UpdateManager::writeJson(JsonWriter& json) const
{
    json.beginObject()
        .key("installed")
        .string(hooks_.installedVersion ? hooks_.installedVersion() : "")
        .key("channel")
        .string(channel())
        .key("state")
        .string(toString(state_))
        .key("progress")
        .number(percent_)
        .key("available")
        .beginObject()
        .key("version")
        .string(available_.version)
        .key("notes")
        .string(available_.notes)
        .key("size")
        .number(static_cast<int64_t>(available_.size))
        .key("downgrade")
        .boolean(available_.downgrade)
        .endObject()
        .key("autoCheck")
        .boolean(autoCheck())
        .key("intervalHours")
        .number(static_cast<int64_t>(checkInterval() / (60UL * 60 * 1000)))
        .key("policy")
        .string(installPolicy() == InstallPolicy::Install ? "install" : "notify")
        .key("upload")
        .boolean(allowUpload_)
        .key("pending")
        .boolean(awaitingConfirm_)
        .key("lastError")
        .beginObject()
        .key("code")
        .string(toString(lastError_.code))
        .key("httpStatus")
        .number(lastError_.httpStatus)
        .key("version")
        .string(lastError_.version)
        .key("reason")
        .string(lastError_.reason)
        .endObject()
        .key("last");
    espmgr::writeJson(json, record_);
    json.endObject();
}

void UpdateManager::addRoutes(ManagementInterface& management)
{
    management.addRoute(HttpMethod::Get, "/api/updates", false, "updates",
                        [this](const HttpRequest&, HttpServer& http)
                        {
                            JsonWriter json;
                            writeJson(json);
                            http.send(200, "application/json", json.str());
                        });
    management.addRoute(HttpMethod::Post, "/api/updates/check", true, "update check",
                        [this](const HttpRequest&, HttpServer& http)
                        {
                            const uint32_t before = failures_;
                            if (check())
                            {
                                http.send(200, "application/json", "{\"ok\":true}");
                                return;
                            }
                            // Refused for memory, it says so; otherwise something else runs.
                            JsonWriter json;
                            json.beginObject()
                                .key("error")
                                .string(failures_ != before ? toString(lastError_.code) : "busy")
                                .endObject();
                            http.send(409, "application/json", json.str());
                        });
    management.addRoute(HttpMethod::Post, "/api/updates/install", true, "update install",
                        [this](const HttpRequest&, HttpServer& http)
                        {
                            const bool available = state_ == UpdateState::Available;
                            const uint32_t before = failures_;
                            if (install())
                            {
                                http.send(200, "application/json", "{\"ok\":true}");
                                return;
                            }
                            // A refusal before downloading, such as the install condition's,
                            // says why; otherwise there was nothing to install, or something
                            // else runs.
                            JsonWriter json;
                            json.beginObject().key("error");
                            if (available && failures_ != before &&
                                state_ == UpdateState::Available)
                            {
                                json.string(toString(lastError_.code));
                                if (lastError_.code == UpdateErrorCode::Blocked)
                                {
                                    json.key("reason").string(lastError_.reason);
                                }
                            }
                            else
                            {
                                json.string(available || busy() ? "busy" : "none-available");
                            }
                            json.endObject();
                            http.send(409, "application/json", json.str());
                        });
    if (allowUpload_)
    {
        management.addRoute(HttpMethod::Post, "/api/updates/upload", true, "update upload",
                            [this](const HttpRequest& request, HttpServer& http)
                            { handleUpload(request, http); });
    }
}

void UpdateManager::process()
{
    if (!begun_ || driver_ == nullptr)
    {
        return;
    }
    const uint64_t now = clock_.nowMs();
    const bool connected = connection_.state() == ConnectionState::Connected;
    if (connected && !wasConnected_ && autoCheck() && nextCheckMs_ == 0)
    {
        nextCheckMs_ = now + kFirstCheckDelayMs + clock_.random(kCheckJitterMs);
    }
    wasConnected_ = connected;

    if (awaitingConfirm_ && !confirmManually_ && (connected || now - begunAtMs_ >= kConfirmAfterMs))
    {
        confirmNow();
    }

    if (announcedActivity_ && announcedReady_)
    {
        startAnnounced();
    }

    switch (state_)
    {
    case UpdateState::Checking:
    {
        if (announcedActivity_)
        {
            break;
        }
        const UpdateDriver::Status status = driver_->status();
        if (status.state == UpdateDriver::JobState::Done ||
            status.state == UpdateDriver::JobState::Failed)
        {
            finishCheck(status);
        }
        break;
    }
    case UpdateState::Downloading:
        if (!announcedActivity_)
        {
            processDownload(driver_->status());
        }
        break;
    case UpdateState::Receiving:
    {
        const UpdateDriver::Status status = driver_->status();
        if (status.state == UpdateDriver::JobState::Running && status.bytes == 0 &&
            now - uploadStartedMs_ >= kUploadStartTimeoutMs)
        {
            driver_->abort();
            log_.warn(kTag, "the upload didn't start within %lu s",
                      static_cast<unsigned long>(kUploadStartTimeoutMs / 1000));
            failInstall(UpdateErrorCode::DownloadFailed);
            break;
        }
        processDownload(status);
        break;
    }
    case UpdateState::Verifying:
        finishInstall();
        break;
    case UpdateState::Restarting:
        if (restartAtMs_ != 0 && now >= restartAtMs_)
        {
            restartAtMs_ = 0;
            if (hooks_.restart)
            {
                hooks_.restart();
            }
        }
        break;
    case UpdateState::Available:
        // While the install condition says no, an automatic install waits quietly; startInstall()
        // returns without an error and it's tried again on the next process().
        if (installPolicy() == InstallPolicy::Install && !autoInstallTried_ && connected)
        {
            std::string reason;
            if (installAllowed(reason))
            {
                autoInstallTried_ = true;
                startInstall(UpdateMethod::Automatic);
            }
        }
        break;
    case UpdateState::Idle:
    case UpdateState::Installing:
        break;
    }

    const bool canCheck = state_ == UpdateState::Idle || state_ == UpdateState::Available;
    if (autoCheck() && configured() && connected && canCheck && nextCheckMs_ != 0 &&
        now >= nextCheckMs_ && !(hooks_.portalActive && hooks_.portalActive()))
    {
        if (waitsForListeners())
        {
            // The memory check comes once the listeners have had their chance to free some.
            checkMethod_ = UpdateMethod::Automatic;
            nextCheckMs_ = now + checkInterval();
            announce(UpdateActivity::Check);
        }
        else if (memoryForTls("automatic update check put off a minute"))
        {
            startCheck(UpdateMethod::Automatic);
        }
        else
        {
            nextCheckMs_ = now + kLowMemoryRetryMs;
        }
    }
}

UpdateRequest UpdateManager::request(const std::string& url) const
{
    UpdateRequest request;
    request.url = url;
    request.headers = headers_;
    request.rootCa = rootCa_;
    return request;
}

bool UpdateManager::waitsForListeners() const
{
    return events_.updateStarting.size() > 0;
}

void UpdateManager::announce(UpdateActivity activity)
{
    announcedActivity_ = activity;
    announcedReady_ = false;
    stateBeforeAnnounce_ = state_;
    if (activity == UpdateActivity::Check)
    {
        state_ = UpdateState::Checking;
    }
    else
    {
        state_ = UpdateState::Downloading;
        percent_ = 0;
    }
    activity_ = activity;
    events_.raiseUpdateStarting(activity, [this] { announcedReady_ = true; });
}

void UpdateManager::startAnnounced()
{
    const UpdateActivity activity = *announcedActivity_;
    announcedActivity_.reset();
    announcedReady_ = false;
    const bool connected = connection_.state() == ConnectionState::Connected;
    if (activity == UpdateActivity::Check)
    {
        state_ = stateBeforeAnnounce_;
        if (!connected)
        {
            log_.info(kTag, "update check dropped: the connection was lost");
            endActivity();
            return;
        }
        if (!memoryForTls("can't check for updates"))
        {
            fail(UpdateErrorCode::LowMemory, "");
            endActivity();
            return;
        }
        if (!startCheck(checkMethod_))
        {
            endActivity();
        }
        return;
    }
    state_ = UpdateState::Available;
    if (!connected)
    {
        log_.warn(kTag, "download stopped: the connection was lost");
        failInstall(UpdateErrorCode::DownloadFailed);
        return;
    }
    if (!startDownload())
    {
        endActivity();
    }
}

void UpdateManager::endActivity()
{
    if (activity_)
    {
        const UpdateActivity activity = *activity_;
        activity_.reset();
        events_.raiseUpdateEnded(activity);
    }
}

bool UpdateManager::startCheck(UpdateMethod method)
{
    if (!driver_->fetch(request(manifestUrl()), Manifest::kMaxSize))
    {
        return false;
    }
    if (!activity_)
    {
        activity_ = UpdateActivity::Check;
        events_.raiseUpdateStarting(UpdateActivity::Check);
    }
    log_.info(kTag, "checking %s", withoutQuery(manifestUrl()).c_str());
    checkMethod_ = method;
    state_ = UpdateState::Checking;
    autoInstallTried_ = false;
    // Any check, also a manual one, moves the next automatic one.
    if (autoCheck())
    {
        nextCheckMs_ = clock_.nowMs() + checkInterval();
    }
    return true;
}

void UpdateManager::finishCheck(const UpdateDriver::Status& status)
{
    judgeCheck(status);
    endActivity();
}

void UpdateManager::judgeCheck(const UpdateDriver::Status& status)
{
    // Unless the Manifest offers an update, what was available before is gone.
    const UpdateInfo previous = available_;
    available_ = UpdateInfo();
    state_ = UpdateState::Idle;
    if (status.state == UpdateDriver::JobState::Failed)
    {
        const UpdateErrorCode code = status.error == UpdateErrorCode::None
                                         ? UpdateErrorCode::ServerUnreachable
                                         : status.error;
        if (!previous.version.empty())
        {
            available_ = previous;
            state_ = UpdateState::Available;
        }
        fail(code, "", status.httpStatus);
        logDriverMemory(status);
        return;
    }
    std::optional<Manifest> manifest = Manifest::parse(driver_->body());
    if (!manifest)
    {
        fail(UpdateErrorCode::ManifestInvalid, "");
        return;
    }
    // Nothing in the Manifest counts before its signature is checked.
    if (publicKey_ != nullptr && !signatureValid(*manifest))
    {
        return;
    }
    const Offer offer = judge(*manifest);
    switch (offer)
    {
    case Offer::InstalledInvalid:
    case Offer::VersionsInvalid:
        fail(UpdateErrorCode::VersionInvalid, manifest->version);
        return;
    case Offer::TooOld:
        fail(UpdateErrorCode::TooOld, manifest->version);
        return;
    case Offer::NotNewer:
        log_.info(kTag, "up to date (%s, offered %s)",
                  hooks_.installedVersion ? hooks_.installedVersion().c_str() : "",
                  manifest->version.c_str());
        return;
    case Offer::Update:
    case Offer::Downgrade:
        break;
    }
    const bool downgrade = offer == Offer::Downgrade;
    const std::string imageUrl = resolveUrl(manifestUrl(), manifest->url);
    if (imageUrl.empty())
    {
        log_.error(kTag, "the Manifest's url isn't an https:// URL");
        fail(UpdateErrorCode::ManifestInvalid, manifest->version);
        return;
    }
    manifest_ = *manifest;
    imageUrl_ = imageUrl;
    available_.version = manifest_.version;
    available_.notes = manifest_.notes;
    available_.size = manifest_.size;
    available_.downgrade = downgrade;
    state_ = UpdateState::Available;
    log_.info(kTag, "%s available: %s -> %s", downgrade ? "downgrade" : "update",
              hooks_.installedVersion ? hooks_.installedVersion().c_str() : "",
              available_.version.c_str());
    if (announced_ != available_.version)
    {
        announced_ = available_.version;
        events_.raiseUpdateAvailable(available_);
    }
}

UpdateManager::Offer UpdateManager::judge(const Manifest& manifest) const
{
    const std::string installedText = hooks_.installedVersion ? hooks_.installedVersion() : "";
    const std::optional<SemVer> installed = SemVer::parse(installedText);
    if (!installed)
    {
        log_.error(kTag,
                   "the firmware version \"%s\" isn't a SemVer version; set it with "
                   "esp.setFirmwareVersion()",
                   installedText.c_str());
        return Offer::InstalledInvalid;
    }
    const std::optional<SemVer> offered = SemVer::parse(manifest.version);
    std::optional<SemVer> minimum;
    if (!manifest.minimumVersion.empty())
    {
        minimum = SemVer::parse(manifest.minimumVersion);
    }
    const std::optional<std::vector<std::string>> downgradeFrom = manifest.downgradeVersions();
    if (!offered || (!manifest.minimumVersion.empty() && !minimum) || !downgradeFrom)
    {
        log_.error(kTag,
                   "the Manifest's version \"%s\", minimumVersion or downgradeFrom isn't valid",
                   manifest.version.c_str());
        return Offer::VersionsInvalid;
    }
    const int order = SemVer::compare(*offered, *installed);
    bool downgrade = false;
    if (order < 0)
    {
        // Only a downgrade both sides agreed to, from this very version.
        bool named = false;
        for (const std::string& version : *downgradeFrom)
        {
            named = named || version == installedText;
        }
        if (named && !allowDowngrade_)
        {
            log_.info(kTag, "the Manifest offers a downgrade to %s; allowDowngrade() isn't set",
                      manifest.version.c_str());
        }
        downgrade = named && allowDowngrade_;
    }
    if ((order <= 0 && !downgrade) || manifest.version == installedPending_)
    {
        return Offer::NotNewer;
    }
    if (minimum && SemVer::compare(*installed, *minimum) < 0)
    {
        log_.warn(kTag, "%s can't update to %s, which needs at least %s", installedText.c_str(),
                  manifest.version.c_str(), manifest.minimumVersion.c_str());
        return Offer::TooOld;
    }
    return downgrade ? Offer::Downgrade : Offer::Update;
}

bool UpdateManager::signatureValid(const Manifest& manifest)
{
    if (manifest.manifestSignature.empty())
    {
        log_.error(kTag, "refusing the Manifest: it has no manifestSignature (sign it with "
                         "scripts/sign-firmware.py from EspManager 0.7.0 or later)");
        fail(UpdateErrorCode::Unsigned, "");
        return false;
    }
    const std::optional<std::vector<uint8_t>> signature = decodeBase64(manifest.manifestSignature);
    const Sha256Digest digest = sha256(signedStatement(manifest, channel()));
    if (!signature || !driver_->verifySignature(publicKey_, digest, *signature))
    {
        log_.error(kTag,
                   "refusing the Manifest: its signature doesn't match the Public Key for "
                   "channel %s",
                   channel().c_str());
        fail(UpdateErrorCode::SignatureInvalid, "");
        return false;
    }
    return true;
}

bool UpdateManager::installAllowed(std::string& reason) const
{
    reason.clear();
    if (!installCondition_ || installCondition_(reason))
    {
        reason.clear();
        return true;
    }
    if (reason.size() > kMaxReasonLength)
    {
        reason.resize(kMaxReasonLength);
    }
    return false;
}

bool UpdateManager::startInstall(UpdateMethod method)
{
    if (state_ != UpdateState::Available || connection_.state() != ConnectionState::Connected)
    {
        return false;
    }
    // The install condition guards every install, also one the Owner or the sketch asks for.
    // A refusal isn't an install attempt: the history record keeps the last real one.
    std::string reason;
    if (!installAllowed(reason))
    {
        if (method == UpdateMethod::Manual)
        {
            if (reason.empty())
            {
                log_.warn(kTag, "refusing to install %s: the install condition doesn't allow it",
                          available_.version.c_str());
            }
            else
            {
                log_.warn(kTag, "refusing to install %s: %s", available_.version.c_str(),
                          reason.c_str());
            }
            fail(UpdateErrorCode::Blocked, available_.version, 0, reason);
        }
        return false;
    }
    method_ = method;
    if (publicKey_ == nullptr && !allowUnsigned_)
    {
        log_.error(kTag, "refusing to install: no Public Key set (setPublicKey())");
        failInstall(UpdateErrorCode::Unsigned);
        return false;
    }
    const size_t slot = driver_->slotSize();
    if (slot == 0)
    {
        log_.error(kTag, "refusing to install: the partition table has no second OTA slot");
        failInstall(UpdateErrorCode::NoOtaPartition);
        return false;
    }
    if (available_.size > slot)
    {
        log_.error(kTag, "refusing to install: %lu bytes don't fit the %lu-byte OTA slot",
                   static_cast<unsigned long>(available_.size), static_cast<unsigned long>(slot));
        failInstall(UpdateErrorCode::NoSpace);
        return false;
    }
    if (waitsForListeners())
    {
        announce(UpdateActivity::Download);
        return true;
    }
    return startDownload();
}

bool UpdateManager::startDownload()
{
    if (!memoryForTls("refusing to install"))
    {
        failInstall(UpdateErrorCode::LowMemory);
        return false;
    }
    if (!driver_->download(request(imageUrl_), available_.size))
    {
        return false;
    }
    if (!activity_)
    {
        activity_ = UpdateActivity::Download;
        events_.raiseUpdateStarting(UpdateActivity::Download);
    }
    log_.info(kTag, "downloading %s from %s", available_.version.c_str(),
              withoutQuery(imageUrl_).c_str());
    state_ = UpdateState::Downloading;
    percent_ = 0;
    progressSent_ = false;
    lastProgressMs_ = clock_.nowMs();
    events_.raiseUpdateStarted(available_);
    return true;
}

void UpdateManager::processDownload(const UpdateDriver::Status& status)
{
    if (status.state == UpdateDriver::JobState::Running &&
        connection_.state() != ConnectionState::Connected)
    {
        driver_->abort();
        log_.warn(kTag, "%s stopped: the connection was lost",
                  state_ == UpdateState::Receiving ? "upload" : "download");
        failInstall(UpdateErrorCode::DownloadFailed);
        return;
    }
    if (status.state == UpdateDriver::JobState::Failed ||
        status.state == UpdateDriver::JobState::Idle)
    {
        failInstall(status.error == UpdateErrorCode::None ? UpdateErrorCode::DownloadFailed
                                                          : status.error);
        logDriverMemory(status);
        return;
    }
    const uint64_t now = clock_.nowMs();
    const bool done = status.state == UpdateDriver::JobState::Done;
    uint8_t percent = 100;
    if (!done && available_.size > 0)
    {
        const uint64_t scaled = static_cast<uint64_t>(status.bytes) * 100 / available_.size;
        percent = static_cast<uint8_t>(scaled > 99 ? 99 : scaled);
    }
    if (percent != percent_ || (done && !progressSent_))
    {
        percent_ = percent;
        if (done || now - lastProgressMs_ >= kProgressIntervalMs)
        {
            lastProgressMs_ = now;
            progressSent_ = done;
            events_.raiseUpdateProgress(UpdateProgress{percent_});
        }
    }
    if (done)
    {
        state_ = UpdateState::Verifying;
    }
}

void UpdateManager::finishInstall()
{
    const UpdateDriver::Status status = driver_->status();
    if (status.bytes != available_.size)
    {
        log_.error(kTag, "got %lu bytes, the Manifest says %lu",
                   static_cast<unsigned long>(status.bytes),
                   static_cast<unsigned long>(available_.size));
        failInstall(UpdateErrorCode::SizeMismatch);
        return;
    }
    // The Manifest's signature, checked before downloading, covers this hash.
    if (toHex(driver_->sha256()) != manifest_.sha256)
    {
        log_.error(kTag, "the image's SHA-256 doesn't match the Manifest");
        failInstall(UpdateErrorCode::HashMismatch);
        return;
    }
    if (publicKey_ == nullptr)
    {
        log_.warn(kTag, "installing an unsigned image");
    }
    state_ = UpdateState::Installing;
    if (!driver_->activate())
    {
        log_.error(kTag, "couldn't make the new image the boot image");
        failInstall(UpdateErrorCode::WriteFailed);
        return;
    }
    record_ = UpdateRecord();
    record_.outcome = UpdateOutcome::Pending;
    record_.fromVersion = hooks_.installedVersion ? hooks_.installedVersion() : "";
    record_.toVersion = available_.version;
    record_.method = method_;
    record_.epoch = hooks_.epoch ? hooks_.epoch() : 0;
    record_.downgrade = available_.downgrade;
    saveRecord();
    log_.info(kTag, "installed %s", available_.version.c_str());
    events_.raiseUpdateCompleted(available_);
    endActivity();
    installedPending_ = available_.version;
    if (restartAfterInstall_)
    {
        state_ = UpdateState::Restarting;
        restartAtMs_ = clock_.nowMs() + kRestartDelayMs;
    }
    else
    {
        state_ = UpdateState::Idle;
        available_ = UpdateInfo();
    }
}

std::optional<Manifest> UpdateManager::uploadedManifest(const HttpRequest& request)
{
    Manifest manifest;
    manifest.version = request.arg("version").value_or("");
    manifest.sha256 = request.arg("sha256").value_or("");
    manifest.manifestSignature = request.arg("manifestSignature").value_or("");
    manifest.minimumVersion = request.arg("minimumVersion").value_or("");
    manifest.downgradeFrom = request.arg("downgradeFrom").value_or("");
    manifest.notes = request.arg("notes").value_or("");
    const std::string size = request.arg("size").value_or("");

    bool ok = !manifest.version.empty() && manifest.version.size() <= 64 &&
              manifest.minimumVersion.size() <= 64 && manifest.downgradeFrom.size() <= 600 &&
              manifest.manifestSignature.size() <= 256 &&
              manifest.notes.size() <= Manifest::kMaxNotes && manifest.sha256.size() == 64 &&
              !size.empty() && size.size() <= 10;
    for (const char c : manifest.sha256)
    {
        ok = ok && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }
    uint64_t bytes = 0;
    for (const char c : size)
    {
        ok = ok && c >= '0' && c <= '9';
        bytes = bytes * 10 + static_cast<uint64_t>(c - '0');
    }
    if (!ok || bytes == 0 || bytes > UINT32_MAX)
    {
        return std::nullopt;
    }
    manifest.size = static_cast<size_t>(bytes);
    return manifest;
}

std::string UpdateManager::makeToken()
{
    std::string token;
    for (int i = 0; i < 8; ++i)
    {
        char word[5];
        std::snprintf(word, sizeof(word), "%04x", static_cast<unsigned>(clock_.random(0x10000)));
        token += word;
    }
    return token;
}

void UpdateManager::handleUpload(const HttpRequest& request, HttpServer& http)
{
    const auto refuse = [&http](int status, const char* code, const std::string& reason = "")
    {
        JsonWriter json;
        json.beginObject().key("error").string(code);
        if (!reason.empty())
        {
            json.key("reason").string(reason);
        }
        json.endObject();
        http.send(status, "application/json", json.str());
    };
    const auto refuseWith = [this, &refuse](UpdateErrorCode code, const std::string& version)
    {
        fail(code, version);
        refuse(409, toString(code));
    };

    if (state_ == UpdateState::Checking || busy())
    {
        refuse(409, "busy");
        return;
    }
    const std::optional<Manifest> manifest = uploadedManifest(request);
    if (!manifest)
    {
        log_.error(kTag, "refusing the upload: its Manifest fields are missing or malformed");
        fail(UpdateErrorCode::ManifestInvalid, "");
        refuse(400, toString(UpdateErrorCode::ManifestInvalid));
        return;
    }
    // Nothing in the Manifest counts before its signature is checked.
    if (publicKey_ == nullptr && !allowUnsigned_)
    {
        log_.error(kTag, "refusing the upload: no Public Key set (setPublicKey())");
        refuseWith(UpdateErrorCode::Unsigned, manifest->version);
        return;
    }
    if (publicKey_ != nullptr && !signatureValid(*manifest))
    {
        refuse(409, toString(lastError_.code));
        return;
    }
    const Offer offer = judge(*manifest);
    if (offer == Offer::InstalledInvalid || offer == Offer::VersionsInvalid)
    {
        fail(UpdateErrorCode::VersionInvalid, manifest->version);
        refuse(400, toString(UpdateErrorCode::VersionInvalid));
        return;
    }
    if (offer == Offer::NotNewer)
    {
        // Like a check that finds nothing newer: no onUpdateFailed.
        log_.warn(kTag, "refusing the upload of %s: it isn't newer than %s",
                  manifest->version.c_str(),
                  hooks_.installedVersion ? hooks_.installedVersion().c_str() : "");
        refuse(409, "not-newer");
        return;
    }
    if (offer == Offer::TooOld)
    {
        refuseWith(UpdateErrorCode::TooOld, manifest->version);
        return;
    }
    std::string reason;
    if (!installAllowed(reason))
    {
        log_.warn(kTag, "refusing the upload of %s: %s", manifest->version.c_str(),
                  reason.empty() ? "the install condition doesn't allow it" : reason.c_str());
        fail(UpdateErrorCode::Blocked, manifest->version, 0, reason);
        refuse(409, toString(UpdateErrorCode::Blocked), reason);
        return;
    }
    const size_t slot = driver_->slotSize();
    if (slot == 0)
    {
        log_.error(kTag, "refusing the upload: the partition table has no second OTA slot");
        refuseWith(UpdateErrorCode::NoOtaPartition, manifest->version);
        return;
    }
    if (manifest->size > slot)
    {
        log_.error(kTag, "refusing the upload: %lu bytes don't fit the %lu-byte OTA slot",
                   static_cast<unsigned long>(manifest->size), static_cast<unsigned long>(slot));
        refuseWith(UpdateErrorCode::NoSpace, manifest->version);
        return;
    }
    if (system_.freeHeap() < kMinFreeHeapUpload)
    {
        log_.error(kTag, "refusing the upload: only %lu bytes of heap free",
                   static_cast<unsigned long>(system_.freeHeap()));
        refuseWith(UpdateErrorCode::LowMemory, manifest->version);
        return;
    }

    // The token is a secret: it goes to the driver and into this one answer, nowhere else.
    const std::string token = makeToken();
    if (!driver_->receive(uploadPort_, token, request.remoteIp, manifest->size))
    {
        refuse(409, "busy");
        return;
    }
    stateBeforeUpload_ = state_;
    availableBeforeUpload_ = available_;
    manifestBeforeUpload_ = manifest_;
    imageUrlBeforeUpload_ = imageUrl_;
    manifest_ = *manifest;
    imageUrl_.clear();
    available_.version = manifest_.version;
    available_.notes = manifest_.notes;
    available_.size = manifest_.size;
    available_.downgrade = offer == Offer::Downgrade;
    method_ = UpdateMethod::Upload;
    state_ = UpdateState::Receiving;
    percent_ = 0;
    progressSent_ = false;
    uploadStartedMs_ = clock_.nowMs();
    lastProgressMs_ = uploadStartedMs_;
    log_.info(kTag, "waiting for the upload of %s (%lu bytes) on port %u",
              available_.version.c_str(), static_cast<unsigned long>(available_.size),
              static_cast<unsigned>(uploadPort_));
    events_.raiseUpdateStarted(available_);

    JsonWriter json;
    json.beginObject()
        .key("port")
        .number(static_cast<int64_t>(uploadPort_))
        .key("token")
        .string(token)
        .endObject();
    http.send(200, "application/json", json.str());
}

void UpdateManager::fail(UpdateErrorCode code, const std::string& version, int httpStatus,
                         const std::string& reason)
{
    ++failures_;
    lastError_.code = code;
    lastError_.httpStatus = httpStatus;
    lastError_.version = version;
    lastError_.reason = reason;
    if (code == UpdateErrorCode::HttpStatus)
    {
        log_.warn(kTag, "update failed: HTTP %d", httpStatus);
    }
    else
    {
        log_.warn(kTag, "update failed: %s", toString(code));
    }
    events_.raiseUpdateFailed(lastError_);
}

void UpdateManager::logDriverMemory(const UpdateDriver::Status& status)
{
    if (status.freeHeap == 0)
    {
        return;
    }
    log_.warn(kTag, "memory when the connection failed: %lu bytes free, largest block %lu",
              static_cast<unsigned long>(status.freeHeap),
              static_cast<unsigned long>(status.largestBlock));
}

bool UpdateManager::memoryForTls(const char* action)
{
    const uint32_t free = system_.freeHeap();
    const uint32_t largest = system_.largestFreeBlock();
    if (free >= minFreeHeap_ && largest >= minLargestBlock_)
    {
        return true;
    }
    log_.warn(kTag, "%s: %lu bytes of heap free, largest block %lu (needs %lu and %lu)", action,
              static_cast<unsigned long>(free), static_cast<unsigned long>(largest),
              static_cast<unsigned long>(minFreeHeap_),
              static_cast<unsigned long>(minLargestBlock_));
    return false;
}

void UpdateManager::failInstall(UpdateErrorCode code)
{
    record_ = UpdateRecord();
    record_.outcome = UpdateOutcome::Failed;
    record_.fromVersion = hooks_.installedVersion ? hooks_.installedVersion() : "";
    record_.toVersion = available_.version;
    record_.method = method_;
    record_.error = code;
    record_.epoch = hooks_.epoch ? hooks_.epoch() : 0;
    record_.downgrade = available_.downgrade;
    saveRecord();
    const std::string version = available_.version;
    if (method_ == UpdateMethod::Upload)
    {
        // Back to what the Update Server offered before, if anything.
        state_ = stateBeforeUpload_;
        available_ = availableBeforeUpload_;
        manifest_ = manifestBeforeUpload_;
        imageUrl_ = imageUrlBeforeUpload_;
    }
    else
    {
        state_ = UpdateState::Available;
    }
    percent_ = 0;
    fail(code, version);
    endActivity();
}

void UpdateManager::confirmNow()
{
    system_.confirmFirmware();
    awaitingConfirm_ = false;
    const std::string installed = hooks_.installedVersion ? hooks_.installedVersion() : "";
    log_.info(kTag, "firmware %s confirmed", installed.c_str());
    if (record_.outcome == UpdateOutcome::Pending && record_.toVersion == installed)
    {
        record_.outcome = UpdateOutcome::Succeeded;
        saveRecord();
    }
}

void UpdateManager::loadRecord()
{
    record_ = UpdateRecord();
    const std::optional<uint32_t> outcome = storage_.getU32(kNamespace, "outcome");
    if (!outcome || *outcome > static_cast<uint32_t>(UpdateOutcome::RolledBack))
    {
        return;
    }
    record_.outcome = static_cast<UpdateOutcome>(*outcome);
    record_.fromVersion = storage_.getString(kNamespace, "from").value_or("");
    record_.toVersion = storage_.getString(kNamespace, "to").value_or("");
    const uint32_t method = storage_.getU32(kNamespace, "method").value_or(0);
    record_.method = method <= static_cast<uint32_t>(UpdateMethod::Upload)
                         ? static_cast<UpdateMethod>(method)
                         : UpdateMethod::Manual;
    const uint32_t error = storage_.getU32(kNamespace, "error").value_or(0);
    record_.error = error <= static_cast<uint32_t>(UpdateErrorCode::RolledBack)
                        ? static_cast<UpdateErrorCode>(error)
                        : UpdateErrorCode::None;
    record_.epoch = storage_.getU32(kNamespace, "epoch").value_or(0);
    // Not stored by 0.6.0.
    record_.downgrade = storage_.getU32(kNamespace, "downgrade").value_or(0) == 1;
}

void UpdateManager::saveRecord()
{
    const bool stored =
        storage_.putU32(kNamespace, "outcome", static_cast<uint32_t>(record_.outcome)) &&
        storage_.putString(kNamespace, "from", record_.fromVersion) &&
        storage_.putString(kNamespace, "to", record_.toVersion) &&
        storage_.putU32(kNamespace, "method", static_cast<uint32_t>(record_.method)) &&
        storage_.putU32(kNamespace, "error", static_cast<uint32_t>(record_.error)) &&
        storage_.putU32(kNamespace, "epoch", static_cast<uint32_t>(record_.epoch)) &&
        storage_.putU32(kNamespace, "downgrade", record_.downgrade ? 1 : 0);
    if (!stored)
    {
        log_.error(kTag, "couldn't store the update record");
    }
}

}  // namespace espmgr
