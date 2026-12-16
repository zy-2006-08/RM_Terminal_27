#pragma once

namespace rm_terminal
{

    enum class Platform
    {
        MacOS, Linux, Windows };

    constexpr Platform platform() noexcept
    {
#if defined(RM_TERMINAL_PLATFORM_MACOS)
        return Platform::MacOS;
#elif defined(RM_TERMINAL_PLATFORM_WINDOWS)
        return Platform::Windows;
#else
        return Platform::Linux;
#endif
    }

    constexpr const char* platform_name() noexcept
    {
        return platform() == Platform::MacOS      ? "macOS"
               : platform() == Platform::Windows ? "Windows"
                                                 : "Linux";
    }

} // namespace rm_terminal
