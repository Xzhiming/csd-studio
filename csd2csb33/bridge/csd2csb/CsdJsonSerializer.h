#pragma once

// Drop-in bridge: forward GUI's "csd2csb/CsdJsonSerializer.h" include to the
// 3.3 build. JSON export is schema-independent, but keeping a single linked
// serializer library avoids duplicate symbols in namespace csd2csb.
#include "csd2csb33/CsdJsonSerializer.h"
