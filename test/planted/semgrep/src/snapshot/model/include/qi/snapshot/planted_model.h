// Planted: a model header with a Windows header and a future, which a controller includes.
// public-headers-qinternals-types must report line 5; controller-api-no-futures lines 7 and 9.
#pragma once

#include <windows.h>

#include <future>

std::future<int> PlantedModel();
