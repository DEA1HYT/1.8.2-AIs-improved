// Lets std::mutex work with the old MSVCP140.dll in the game folder; without this the DLL crashes.
#define _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR

#ifndef PCH_H
#define PCH_H

#include "framework.h"
#include "../SDK/Includes.h"
using namespace SDK;
#include "../Four_E_Zero_H/Four_E_Zero_H/Public/Utils.h"
#include <numeric>
#include <algorithm>

#endif
