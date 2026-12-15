#include "core/UpdatesApi.h"

#include "core/JsonWriter.h"
#include "core/UpdateManager.h"

#include <cstdint>

namespace espmgr
{

UpdatesApi::UpdatesApi(WebRoutes& routes, UpdateManager& updates)
    : routes_(routes), updates_(updates)
{
    using Site = WebRoutes::Site;
    routes_.on(Site::Management, HttpMethod::Get, "/api/updates",
               [this](const HttpRequest&) { sendUpdates(); });
    routes_.on(Site::Management, HttpMethod::Post, "/api/updates/check",
               [this](const HttpRequest&) { check(); });
    routes_.on(Site::Management, HttpMethod::Post, "/api/updates/install",
               [this](const HttpRequest&) { install(); });
    // Always registered, so allowUpload() works at any time; 404 until then, as before.
    routes_.on(Site::Management, HttpMethod::Post, "/api/updates/upload",
               [this](const HttpRequest& request) { upload(request); });
}

void UpdatesApi::sendUpdates()
{
    JsonWriter json;
    updates_.writeJson(json);
    routes_.http().send(200, "application/json", json.str());
}

void UpdatesApi::refuse(const char* code, const std::string& reason, int status)
{
    JsonWriter json;
    json.beginObject().key("error").string(code);
    if (!reason.empty())
    {
        json.key("reason").string(reason);
    }
    json.endObject();
    routes_.http().send(status, "application/json", json.str());
}

void UpdatesApi::check()
{
    const UpdateStart start = updates_.check();
    if (start)
    {
        routes_.http().send(200, "application/json", "{\"ok\":true}");
    }
    else if (start.kind == UpdateStart::Kind::Refused)
    {
        refuse(toString(start.error));
    }
    else
    {
        // Not connected, or something else runs: the page tries again later.
        refuse("busy");
    }
}

void UpdatesApi::install()
{
    const UpdateStart start = updates_.install();
    switch (start.kind)
    {
    case UpdateStart::Kind::Started:
        routes_.http().send(200, "application/json", "{\"ok\":true}");
        break;
    case UpdateStart::Kind::Refused:
        refuse(toString(start.error), start.reason);
        break;
    case UpdateStart::Kind::NothingAvailable:
        refuse("none-available");
        break;
    case UpdateStart::Kind::Busy:
    case UpdateStart::Kind::NotReady:
        refuse("busy");
        break;
    }
}

void UpdatesApi::upload(const HttpRequest& request)
{
    if (!updates_.allowUpload_)
    {
        routes_.http().send(404, "text/plain", "Not found");
        return;
    }
    const UpdateManager::UploadStart answer =
        updates_.startUpload(uploadedManifest(request), request.remoteIp);
    if (answer.start)
    {
        JsonWriter json;
        json.beginObject()
            .key("port")
            .number(static_cast<int64_t>(answer.port))
            .key("token")
            .string(answer.token)
            .endObject();
        routes_.http().send(200, "application/json", json.str());
    }
    else if (answer.notNewer)
    {
        refuse("not-newer");
    }
    else if (answer.start.kind == UpdateStart::Kind::Refused)
    {
        const UpdateErrorCode code = answer.start.error;
        const bool malformed =
            code == UpdateErrorCode::ManifestInvalid || code == UpdateErrorCode::VersionInvalid;
        refuse(toString(code), answer.start.reason, malformed ? 400 : 409);
    }
    else
    {
        refuse("busy");
    }
}

std::optional<Manifest> UpdatesApi::uploadedManifest(const HttpRequest& request)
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

}  // namespace espmgr
