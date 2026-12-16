#pragma once

#include "core/HttpServer.h"
#include "core/Manifest.h"
#include "core/UpdateTypes.h"
#include "core/WebRoutes.h"

#include <optional>

namespace espmgr
{

class UpdateManager;

// The Management Interface's Updates tab (F17.9, F17.12): GET /api/updates and POST
// /api/updates/check, /install and /upload. It turns requests into UpdateManager's actions and
// their UpdateStart into answers; the site's policy (WebRoutes) has checked the password and
// the pages' header before these run. Made by UpdateManager, so sketches without updates don't
// carry it.
class UpdatesApi
{
public:
    UpdatesApi(WebRoutes& routes, UpdateManager& updates);

    UpdatesApi(const UpdatesApi&) = delete;
    UpdatesApi& operator=(const UpdatesApi&) = delete;

    // The Manifest the page sent as form fields; nothing if a field is missing or malformed.
    static std::optional<Manifest> uploadedManifest(const HttpRequest& request);

private:
    void sendUpdates();
    void check();
    void install();
    void upload(const HttpRequest& request);
    // 409 (or `status`) with {"error": code} and, when not empty, the reason.
    void refuse(const char* code, const std::string& reason = "", int status = 409);

    WebRoutes& routes_;
    UpdateManager& updates_;
};

}  // namespace espmgr
