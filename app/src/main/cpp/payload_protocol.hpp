#pragma once
#include <cstdint>

// Returned by payload_entry only after its worker thread has started.
static constexpr uint64_t PAYLOAD_STARTED = 0x534b4932;
static constexpr const char* PAYLOAD_SKINS_VERSION = "clientskins3";
static constexpr unsigned PAYLOAD_REPORT_CAPACITY = 4096;
