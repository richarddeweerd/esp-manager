// UpdateAdmission (#73): which Manifests are an Offer and which Offers may be installed, the same
// for the Update Server and for uploads, in one order with the install condition last.
#include <FakeClock.h>
#include <FakeLogSink.h>
#include <FakeSystem.h>
#include <FakeUpdateDriver.h>
#include <core/Logger.h>
#include <core/UpdateAdmission.h>
#include <unity.h>

#include <functional>
#include <string>

using espmgr::FakeUpdateDriver;
using espmgr::Manifest;
using espmgr::Offer;
using espmgr::OfferSource;
using espmgr::UpdateAdmission;
using espmgr::UpdateErrorCode;
using Kind = UpdateAdmission::Verdict::Kind;

namespace
{

constexpr const char* kKey = "KEY";
constexpr const char* kHash = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

// One row: how the device and the Manifest differ from an ordinary signed 2.0.0 for 1.0.0.
struct Case
{
    const char* name;
    std::function<void(Manifest&)> manifest;
    // Runs after signing: changes that break the signature.
    std::function<void(Manifest&)> tamper;
    std::function<void(UpdateAdmission&, UpdateAdmission::Situation&, FakeUpdateDriver&,
                       espmgr::FakeSystem&)>
        device;
    OfferSource source;
    Kind kind;
    UpdateErrorCode error;
    // Whether the install condition may be asked: only once everything else allows the install.
    bool asked;
    const char* reason;
    bool downgrade;
};

void none(Manifest&)
{
}

void ordinary(UpdateAdmission&, UpdateAdmission::Situation&, FakeUpdateDriver&, espmgr::FakeSystem&)
{
}

void check(const Case& row)
{
    espmgr::FakeClock clock;
    espmgr::FakeLogSink sink;
    espmgr::Logger log(sink, clock);
    log.setLevel(espmgr::LogLevel::Verbose);
    espmgr::FakeSystem system;
    FakeUpdateDriver driver;
    driver.slot = 4000;
    UpdateAdmission admission(log, system);
    admission.publicKey = kKey;
    bool asked = false;
    admission.installCondition = [&asked](std::string&)
    {
        asked = true;
        return true;
    };
    UpdateAdmission::Situation now{driver, "1.0.0", "", "stable"};
    row.device(admission, now, driver, system);

    Manifest manifest;
    manifest.version = "2.0.0";
    manifest.size = 1000;
    manifest.sha256 = kHash;
    manifest.notes = "Better";
    row.manifest(manifest);
    manifest.manifestSignature = FakeUpdateDriver::signFor(manifest, "stable");
    row.tamper(manifest);

    UpdateAdmission::Verdict verdict = admission.judge(manifest, row.source, now);
    if (verdict)
    {
        Offer offer;
        offer.manifest = manifest;
        offer.source = row.source;
        offer.info.version = manifest.version;
        offer.info.size = manifest.size;
        offer.info.downgrade = verdict.downgrade;
        verdict = admission.admit(offer, now);
    }
    TEST_ASSERT_EQUAL_MESSAGE(row.kind, verdict.kind, row.name);
    TEST_ASSERT_EQUAL_MESSAGE(row.error, verdict.error, row.name);
    TEST_ASSERT_EQUAL_MESSAGE(row.asked, asked, row.name);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(row.reason, verdict.reason.c_str(), row.name);
    TEST_ASSERT_EQUAL_MESSAGE(row.downgrade, verdict.downgrade, row.name);
}

const auto refusing = [](const char* reason)
{
    return [reason](UpdateAdmission& a, UpdateAdmission::Situation&, FakeUpdateDriver&,
                    espmgr::FakeSystem&)
    {
        a.installCondition = [reason](std::string& why)
        {
            why = reason;
            return false;
        };
    };
};

}  // namespace

void setUp()
{
}

void tearDown()
{
}

void test_every_case_for_both_sources()
{
    using C = UpdateErrorCode;
    const auto version = [](const char* v) { return [v](Manifest& m) { m.version = v; }; };
    const Case cases[] = {
        {"newer", none, none, ordinary, OfferSource::Server, Kind::Accepted, C::None, true, "",
         false},
        {"no manifestSignature", none, [](Manifest& m) { m.manifestSignature.clear(); }, ordinary,
         OfferSource::Server, Kind::Refused, C::Unsigned, false, "", false},
        {"signed for another channel", none, none,
         [](UpdateAdmission&, UpdateAdmission::Situation& s, FakeUpdateDriver&, espmgr::FakeSystem&)
         { s.channel = "beta"; }, OfferSource::Server, Kind::Refused, C::SignatureInvalid, false,
         "", false},
        {"tampered version", none, version("3.0.0"), ordinary, OfferSource::Upload, Kind::Refused,
         C::SignatureInvalid, false, "", false},
        // The signature comes first: nothing in the Manifest counts before it.
        {"tampered and too old", [](Manifest& m) { m.minimumVersion = "1.5.0"; }, version("3.0.0"),
         ordinary, OfferSource::Server, Kind::Refused, C::SignatureInvalid, false, "", false},
        {"installed version isn't SemVer", none, none,
         [](UpdateAdmission&, UpdateAdmission::Situation& s, FakeUpdateDriver&, espmgr::FakeSystem&)
         { s.installed = "build 7"; }, OfferSource::Upload, Kind::Refused, C::VersionInvalid, false,
         "", false},
        {"offered version isn't SemVer", version("2.0"), none, ordinary, OfferSource::Server,
         Kind::Refused, C::VersionInvalid, false, "", false},
        {"bad minimumVersion", [](Manifest& m) { m.minimumVersion = "one"; }, none, ordinary,
         OfferSource::Upload, Kind::Refused, C::VersionInvalid, false, "", false},
        {"same version", version("1.0.0"), none, ordinary, OfferSource::Server, Kind::NotNewer,
         C::None, false, "", false},
        {"older upload", version("0.9.0"), none, ordinary, OfferSource::Upload, Kind::NotNewer,
         C::None, false, "", false},
        {"installed, not yet started", none, none,
         [](UpdateAdmission&, UpdateAdmission::Situation& s, FakeUpdateDriver&, espmgr::FakeSystem&)
         { s.pending = "2.0.0"; }, OfferSource::Server, Kind::NotNewer, C::None, false, "", false},
        {"agreed downgrade",
         [](Manifest& m)
         {
             m.version = "0.9.0";
             m.downgradeFrom = "1.0.0";
         },
         none,
         [](UpdateAdmission& a, UpdateAdmission::Situation&, FakeUpdateDriver&, espmgr::FakeSystem&)
         { a.allowDowngrade = true; }, OfferSource::Upload, Kind::Accepted, C::None, true, "",
         true},
        {"downgrade without allowDowngrade()",
         [](Manifest& m)
         {
             m.version = "0.9.0";
             m.downgradeFrom = "1.0.0";
         },
         none, ordinary, OfferSource::Server, Kind::NotNewer, C::None, false, "", false},
        {"too old", [](Manifest& m) { m.minimumVersion = "1.5.0"; }, none, ordinary,
         OfferSource::Upload, Kind::Refused, C::TooOld, false, "", false},
        {"no Public Key", none, none,
         [](UpdateAdmission& a, UpdateAdmission::Situation&, FakeUpdateDriver&, espmgr::FakeSystem&)
         { a.publicKey = nullptr; }, OfferSource::Upload, Kind::Refused, C::Unsigned, false, "",
         false},
        {"no Public Key, allowUnsigned()", none, none,
         [](UpdateAdmission& a, UpdateAdmission::Situation&, FakeUpdateDriver&, espmgr::FakeSystem&)
         {
             a.publicKey = nullptr;
             a.allowUnsigned = true;
         },
         OfferSource::Server, Kind::Accepted, C::None, true, "", false},
        {"no second slot", none, none,
         [](UpdateAdmission&, UpdateAdmission::Situation&, FakeUpdateDriver& d, espmgr::FakeSystem&)
         { d.slot = 0; }, OfferSource::Server, Kind::Refused, C::NoOtaPartition, false, "", false},
        {"doesn't fit", [](Manifest& m) { m.size = 4001; }, none, ordinary, OfferSource::Upload,
         Kind::Refused, C::NoSpace, false, "", false},
        {"upload short of memory", none, none,
         [](UpdateAdmission&, UpdateAdmission::Situation&, FakeUpdateDriver&, espmgr::FakeSystem& s)
         { s.heap = UpdateAdmission::kMinFreeHeapUpload - 1; }, OfferSource::Upload, Kind::Refused,
         C::LowMemory, false, "", false},
        // A download's memory is checked when it starts, after onUpdateStarting's listeners.
        {"server offer, little memory", none, none,
         [](UpdateAdmission&, UpdateAdmission::Situation&, FakeUpdateDriver&, espmgr::FakeSystem& s)
         { s.heap = UpdateAdmission::kMinFreeHeapUpload - 1; }, OfferSource::Server, Kind::Accepted,
         C::None, true, "", false},
        {"install condition", none, none, refusing("heating is on"), OfferSource::Server,
         Kind::Refused, C::Blocked, false, "heating is on", false},
        {"install condition, upload", none, none, refusing(""), OfferSource::Upload, Kind::Refused,
         C::Blocked, false, "", false},
    };
    for (const Case& row : cases)
    {
        check(row);
    }
}

// The condition is asked last: an update refused for another reason never reaches it.
void test_the_install_condition_comes_last()
{
    espmgr::FakeClock clock;
    espmgr::FakeLogSink sink;
    espmgr::Logger log(sink, clock);
    espmgr::FakeSystem system;
    FakeUpdateDriver driver;
    driver.slot = 10;
    UpdateAdmission admission(log, system);
    admission.allowUnsigned = true;
    int asked = 0;
    admission.installCondition = [&asked](std::string&)
    {
        ++asked;
        return false;
    };
    const UpdateAdmission::Situation now{driver, "1.0.0", "", "stable"};
    Offer offer;
    offer.manifest.size = 1000;
    offer.info.version = "2.0.0";
    TEST_ASSERT_EQUAL(UpdateErrorCode::NoSpace, admission.admit(offer, now).error);
    TEST_ASSERT_EQUAL(0, asked);
    driver.slot = 4000;
    TEST_ASSERT_EQUAL(UpdateErrorCode::Blocked, admission.admit(offer, now).error);
    TEST_ASSERT_EQUAL(1, asked);
}

void test_a_long_reason_is_cut()
{
    espmgr::FakeClock clock;
    espmgr::FakeLogSink sink;
    espmgr::Logger log(sink, clock);
    espmgr::FakeSystem system;
    FakeUpdateDriver driver;
    UpdateAdmission admission(log, system);
    admission.allowUnsigned = true;
    admission.installCondition = [](std::string& why)
    {
        why = std::string(100, 'x');
        return false;
    };
    Offer offer;
    offer.manifest.size = 1000;
    const UpdateAdmission::Verdict verdict =
        admission.admit(offer, UpdateAdmission::Situation{driver, "1.0.0", "", "stable"});
    TEST_ASSERT_EQUAL(UpdateAdmission::kMaxReasonLength, verdict.reason.size());
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_every_case_for_both_sources);
    RUN_TEST(test_the_install_condition_comes_last);
    RUN_TEST(test_a_long_reason_is_cut);
    return UNITY_END();
}
