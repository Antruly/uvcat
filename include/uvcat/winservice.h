#pragma once
// Windows service CLI entry points (install / uninstall / SCM run).
// Declared only on Windows; the implementations live in src/winservice.cpp.
#ifdef _WIN32

namespace uvcat {

/// True when argv contains --service-run / --service-install / --service-uninstall.
bool win_service_cli_requested(int argc, char** argv);

/// Dispatch the service CLI mode and return the process exit code.
/// Must be called before parse_config() / stdout setup.
int win_service_cli_main(int argc, char** argv);

}  // namespace uvcat

#endif  // _WIN32
