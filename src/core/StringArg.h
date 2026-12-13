#pragma once

#include <cstddef>
#include <string>
#include <type_traits>
#include <utility>

// Arduino's F("…") text. On the ESP32 it can be read like any other text.
class __FlashStringHelper;

namespace espmgr
{

namespace detail
{

// Whether S has a c_str() returning something a const char* can be made from, like Arduino's
// String, and isn't already taken as a std::string or a const char*.
template <typename S, typename = void> struct HasCStr : std::false_type
{
};

template <typename S>
struct HasCStr<S, std::void_t<decltype(static_cast<const char*>(std::declval<const S&>().c_str()))>>
    : std::bool_constant<!std::is_convertible_v<const S&, const char*> &&
                         !std::is_base_of_v<std::string, S>>
{
};

}  // namespace detail

// A text parameter of the public API. It takes a std::string, a const char* (nullptr is empty),
// Arduino's F("…") or anything with c_str(), such as Arduino's String, so a sketch can pass
// whichever it has; this header doesn't include Arduino.h for that. It is a std::string, so the
// library uses it as one. Only for parameters: the value is copied.
class StringArg : public std::string
{
public:
    StringArg() = default;
    StringArg(const std::string& text) : std::string(text)
    {
    }
    StringArg(std::string&& text) : std::string(std::move(text))
    {
    }
    StringArg(const char* text) : std::string(text != nullptr ? text : "")
    {
    }
    StringArg(std::nullptr_t)
    {
    }
    StringArg(const __FlashStringHelper* text) : StringArg(reinterpret_cast<const char*>(text))
    {
    }
    template <typename S, typename = std::enable_if_t<detail::HasCStr<S>::value>>
    StringArg(const S& text) : StringArg(static_cast<const char*>(text.c_str()))
    {
    }
};

}  // namespace espmgr
