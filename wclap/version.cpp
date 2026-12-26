// In place of src/version.cpp.in, for the parts of it that the info dialog shows.

#include "version.h"

const char* Stochas::Build::FullVersionStr = PROJECT_VERSION " (WebCLAP)";
const char* Stochas::Build::BuildDate = __DATE__;
const char* Stochas::Build::BuildTime = __TIME__;
