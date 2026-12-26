/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_WIRE_CALLS_H
#define MU_WIRE_CALLS_H
#include <string.h>
#include <mu_wire.gen.h>

enum { MUW_CALL_REPLY_CAPACITY = 4096 }; /* Checked against MuHostApi in mu_online_abi.c. */
int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size);

/* Preserve the legacy B3 prefix and zero-pad its optional ranked tail. */
static inline int muw_call_match_state(unsigned char out[MUW_MATCH_STATE_RX_SIZE])
{
    unsigned char response[MUW_CALL_REPLY_CAPACITY];
    unsigned int got = 0;
    const int result = mu_online_abi_command(MU_CMD_GET_MATCH_STATE, NULL, MUW_MATCH_STATE_TX_SIZE,
                                             response, sizeof response, &got);
    const unsigned int copied = result != 0 ? 0 : got < MUW_MATCH_STATE_RX_SIZE ? got : MUW_MATCH_STATE_RX_SIZE;
    memcpy(out, response, copied);
    memset(out + copied, 0, MUW_MATCH_STATE_RX_SIZE - copied);
    return result != 0 || copied < MUW_MATCH_STATE_RX_MIN_SIZE ? -1 : 0;
}

/* The ticket revision is four bytes. A short or failed reply is no ticket. */
static inline int muw_call_chat_ticket(unsigned char out[MUW_CHAT_TICKET_RX_SIZE])
{
    unsigned char response[MUW_CALL_REPLY_CAPACITY];
    unsigned int got = 0;
    const int result = mu_online_abi_command(MU_CMD_CHAT_TICKET, NULL, 0, response, sizeof response, &got);
    if (result != 0 || got != MUW_CHAT_TICKET_RX_SIZE) return -1;
    memcpy(out, response, MUW_CHAT_TICKET_RX_SIZE);
    return 0;
}

/* Character select frame. The reply is one sound id, or nothing for a hand. */
static inline int muw_call_css_frame(const unsigned char* payload, unsigned int size,
                                     unsigned char* sound, unsigned int* got)
{
    unsigned char response[MUW_CALL_REPLY_CAPACITY];
    unsigned int n = 0;
    const int result = mu_online_abi_command(MU_CMD_CSS_FRAME, payload, size, response, sizeof response, &n);
    if (got) *got = result == 0 ? n : 0;
    if (sound && result == 0 && n >= MUW_CSS_FRAME_RX_SIZE) *sound = muw_css_frame_rx_sound(response);
    return result;
}

static inline int muw_call_button_label(const unsigned char payload[MUW_BUTTON_LABEL_TX_SIZE],
                                        unsigned char* text, unsigned int text_cap, unsigned int* got)
{
    unsigned char response[MUW_CALL_REPLY_CAPACITY];
    unsigned int n = 0;
    const int result = mu_online_abi_command(MU_CMD_BUTTON_LABEL, payload, MUW_BUTTON_LABEL_TX_SIZE,
                                             response, sizeof response, &n);
    if (result != 0 || n == 0 || n >= text_cap || n > MUW_BUTTON_LABEL_RX_SIZE) {
        if (got) *got = 0;
        return -1;
    }
    memcpy(text, muw_button_label_rx_text(response), n);
    if (got) *got = n;
    return 0;
}

static inline int muw_call_zelda_as_sheik(void)
{
    unsigned char response[MUW_CALL_REPLY_CAPACITY];
    unsigned int got = 0;
    const int result = mu_online_abi_command(MU_CMD_ZELDA_AS_SHEIK, NULL, 0, response, sizeof response, &got);
    return result == 0 && got >= MUW_ZELDA_AS_SHEIK_RX_SIZE && muw_zelda_as_sheik_rx_enabled(response) != 0;
}

#endif
