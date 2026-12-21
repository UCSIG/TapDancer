/// @file command.h
///
/// @author UCSIG
/// @date September 19, 2024
#ifndef H_COMMAND
#define H_COMMAND

#include "settings.h"

/* -------------------------------- SETTINGS -------------------------------- */
/// [OPT] Number of times to retry sending a packet.
#define PACKET_RESEND_COUNT    10

/// [OPT] Delay between packet resends.
#define PACKET_RESEND_DELAY_MS 7

/* -------------------------------- FUNCTIONS ------------------------------- */
/// Initialize the command system with the given settings pointer.
void cmd_init(struct settings* settings_in);

/// Push the configurations to the other connected apps once a burst of
/// config changes is over, and the connection list to all apps when centrals
/// connect or disconnect. Call from the main loop.
void cmd_process_sync(void);

/// @return true if a deferred operation is pending.
bool cmd_task_pending(void);

/// Perform all pending deferred operations. Call from the main loop while no
/// button is held, so the blocking flash write never delays a key press.
/// @return true if an operation was performed, false if none was pending.
bool cmd_process_task(void);

/// Handle one complete request frame and send its response.
void cmd_handle_frame(const uint8_t* frame, size_t len);

/// Feed one byte of the USB serial stream; complete frames are handled.
void cmd_digest(uint8_t byte);

/// Push a key click event (PUSH_KEY_CLICK). A click is a press followed by a release.
void cmd_send_keyclick(enum buttons button, enum click_type click);

/// Push a key press/release event (PUSH_KEY_PRESS).
void cmd_send_keypress(enum buttons button, bool pressed);

/// Push the current configuration index (PUSH_CFG_IDX).
void cmd_send_config(uint8_t config);

#endif // H_COMMAND
