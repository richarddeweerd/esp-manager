// Text parameters take Arduino's String as well as std::string and const char*. The native tests
// can't include Arduino.h, so `String` here is a stand-in with the same shape: c_str() and no
// conversion to const char*.

#include <EspManager.h>
#include <FakePlatform.h>
#include <unity.h>

#include <string>
#include <string_view>
#include <type_traits>

using espmgr::FakePlatform;
using espmgr::StringArg;

namespace
{

class String
{
public:
    String(const char* text) : text_(text)
    {
    }
    const char* c_str() const
    {
        return text_.c_str();
    }

private:
    std::string text_;
};

// Something with c_str() that also converts to const char* is taken as a const char*.
struct Both
{
    const char* c_str() const
    {
        return "via c_str";
    }
    operator const char*() const
    {
        return "via conversion";
    }
};

static_assert(std::is_convertible_v<String, StringArg>);
static_assert(std::is_convertible_v<std::string, StringArg>);
static_assert(std::is_convertible_v<const char*, StringArg>);
static_assert(!std::is_convertible_v<std::string_view, StringArg>);
static_assert(!std::is_convertible_v<int, StringArg>);

}  // namespace

void setUp()
{
}

void tearDown()
{
}

void test_a_string_arg_takes_each_kind_of_text()
{
    TEST_ASSERT_EQUAL_STRING("arduino", StringArg(String("arduino")).c_str());
    TEST_ASSERT_EQUAL_STRING("std", StringArg(std::string("std")).c_str());
    TEST_ASSERT_EQUAL_STRING("literal", StringArg("literal").c_str());
    const char* none = nullptr;
    TEST_ASSERT_TRUE(StringArg(none).empty());
    TEST_ASSERT_TRUE(StringArg(nullptr).empty());
    TEST_ASSERT_EQUAL_STRING("via conversion", StringArg(Both()).c_str());
    // What Arduino's F("flash") makes.
    TEST_ASSERT_EQUAL_STRING(
        "flash", StringArg(reinterpret_cast<const __FlashStringHelper*>("flash")).c_str());
}

void test_the_public_api_takes_a_string()
{
    FakePlatform fakes;
    EspManager esp(fakes.platform);
    esp.setFirmwareVersion(String("1.2.3"));
    TEST_ASSERT_EQUAL_STRING("1.2.3", esp.status().firmwareVersion.c_str());
    TEST_ASSERT_TRUE(esp.setHostname(String("kitchen-lamp")));
    TEST_ASSERT_EQUAL_STRING("kitchen-lamp", esp.hostname().c_str());
    TEST_ASSERT_TRUE(esp.setNamePrefix(String("lamp")));

    TEST_ASSERT_TRUE(esp.networks().save(String("Home"), String("correct horse")));
    TEST_ASSERT_TRUE(esp.networks().contains(String("Home")));
    TEST_ASSERT_TRUE(esp.networks().save(String("Office"), String("battery staple")));
    TEST_ASSERT_TRUE(esp.networks().move(String("Home"), 0));
    TEST_ASSERT_TRUE(esp.networks().remove(String("Office")));

    TEST_ASSERT_TRUE(esp.ui().setTitle(String("Acme Lamp")));
    TEST_ASSERT_EQUAL_STRING("Acme Lamp", esp.ui().title().c_str());

    TEST_ASSERT_TRUE(esp.portal().setSsid(String("Acme-Setup")));
    TEST_ASSERT_TRUE(esp.portal().setPassword(String("setup-password")));
    TEST_ASSERT_TRUE(espmgr::ProvisioningPortal::isValidPassword(String("setup-password")));

    esp.management().enable();
    TEST_ASSERT_TRUE(esp.management().setUser(String("owner")));
    TEST_ASSERT_TRUE(esp.management().setRealm(String("lamp")));

    TEST_ASSERT_TRUE(esp.ntp().setServer(String("time.example.com")));
    TEST_ASSERT_TRUE(esp.ntp().addFallbackServer(String("time2.example.com")));
    TEST_ASSERT_TRUE(esp.ntp().setTimezone(String("CET-1CEST,M3.5.0,M10.5.0/3")));

    TEST_ASSERT_TRUE(esp.updates().setServer(String("https://updates.example.com/lamp/")));
    TEST_ASSERT_TRUE(esp.updates().setChannel(String("beta")));
    TEST_ASSERT_TRUE(esp.updates().addHeader(String("Authorization"), String("Bearer x")));

    auto& host = esp.settings()
                     .section(String("MQTT"))
                     .addText(String("mqtt_host"), String("Server"), String("broker.local"));
    auto& port =
        esp.settings().section(String("MQTT")).addNumber(String("mqtt_port"), String("Port"), 1883);
    auto& mode = esp.settings()
                     .addSelect(String("mode"), String("Mode"), String("auto"))
                     .option(String("auto"), String("Automatic"))
                     .option(String("manual"), String("Manual"));
    esp.settings().addCheckbox(String("led"), String("LED"), true);
    esp.settings().addPassword(String("mqtt_pass"), String("Password"));
    TEST_ASSERT_TRUE(host.valid());
    TEST_ASSERT_TRUE(port.valid());
    TEST_ASSERT_TRUE(mode.valid());

    esp.begin();
    TEST_ASSERT_TRUE(esp.management().setPassword(String("management-password")));
    TEST_ASSERT_TRUE(host.check(String("mqtt.example.com")).ok());
    TEST_ASSERT_TRUE(host.set(String("mqtt.example.com")));
    TEST_ASSERT_TRUE(mode.set(String("manual")));
    TEST_ASSERT_EQUAL_STRING("mqtt.example.com", esp.settings().text(String("mqtt_host")).c_str());
    TEST_ASSERT_EQUAL(1883, esp.settings().number(String("mqtt_port")));
    TEST_ASSERT_TRUE(esp.settings().checkbox(String("led")));
    TEST_ASSERT_NOT_NULL(esp.settings().find(String("mode")));
}

void test_a_required_text_setting_refuses_an_empty_string()
{
    FakePlatform fakes;
    EspManager esp(fakes.platform);
    auto& name = esp.settings().addText(String("name"), String("Name")).required();
    esp.begin();
    TEST_ASSERT_FALSE(name.check(String("")).ok());
    TEST_ASSERT_FALSE(name.set(String("")));
    TEST_ASSERT_TRUE(name.set(String("Lamp")));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_string_arg_takes_each_kind_of_text);
    RUN_TEST(test_the_public_api_takes_a_string);
    RUN_TEST(test_a_required_text_setting_refuses_an_empty_string);
    return UNITY_END();
}
