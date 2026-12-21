/// @file hci_reason.c
///
/// Codes from the Bluetooth Core spec (Vol 1, Part F), as in the SoftDevice's ble_hci.h.
#include "hci_reason.h"

const char* hci_reason_str(uint8_t code) {
    switch (code) {
        case 0x00: return "success";
        case 0x01: return "unknown command";
        case 0x02: return "unknown connection";
        case 0x05: return "authentication failure";
        case 0x06: return "PIN or key missing (bond lost on one side)";
        case 0x07: return "memory capacity exceeded";
        case 0x08: return "supervision timeout (link lost)";
        case 0x0C: return "command disallowed";
        case 0x12: return "invalid command parameters";
        case 0x13: return "remote user terminated";
        case 0x14: return "remote terminated: low resources";
        case 0x15: return "remote terminated: power off";
        case 0x16: return "local host terminated";
        case 0x1A: return "unsupported remote feature";
        case 0x1E: return "invalid LL parameters";
        case 0x1F: return "unspecified error";
        case 0x22: return "LL response timeout";
        case 0x23: return "LL procedure collision";
        case 0x24: return "LL PDU not allowed";
        case 0x28: return "instant passed";
        case 0x29: return "pairing with unit key unsupported";
        case 0x2A: return "different transaction collision";
        case 0x30: return "parameter out of mandatory range";
        case 0x3A: return "controller busy";
        case 0x3B: return "unacceptable connection parameters";
        case 0x3C: return "directed advertising timeout";
        case 0x3D: return "MIC failure (encryption error)";
        case 0x3E: return "connection failed to be established";
        default: return "unknown";
    }
}
