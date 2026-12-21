#pragma once

// Drop-in bridge: the GUI includes "csd2csb/CsdSerializer.h" and expects
// namespace csd2csb::CsdSerializer. The 3.3 serializer keeps that exact API,
// so we simply forward the include. Both headers share the csd2csb namespace;
// only ONE of the two libraries is linked at a time (see root CMakeLists).
#include "csd2csb33/CsdSerializer.h"
