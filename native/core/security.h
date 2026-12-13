#pragma once
#include "actions/registry.h"
void Sec_SetOwner(HWND owner);
BOOL Sec_CheckRisk(RiskLevel risk);
BOOL Sec_Confirm(const char *name, const cJSON *args);
