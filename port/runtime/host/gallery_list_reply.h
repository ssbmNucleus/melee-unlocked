// The gallery list (mod browser sub 10) and the viewer's card and pack (sub 12).
// Host writers use these so the byte positions stay the ones in mu_wire.toml.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../abi/mu_wire.gen.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace host {

inline void gallery_list_text(unsigned char* dest, size_t width, const std::string& text) {
  std::memset(dest, 0, width);
  if (width > 0) std::memcpy(dest, text.data(), std::min(text.size(), width - 1));
}

inline void write_gallery_list_head(std::vector<uint8_t>& reply, unsigned status, unsigned cards,
                                    unsigned start, unsigned generation, unsigned flags,
                                    const std::string& filter, const std::string& message,
                                    const std::string& title) {
  reply.assign(MUW_MOD_BROWSER_GALLERY_LIST_RX_ROWS, 0);
  unsigned char* out = reply.data();
  muw_mod_browser_gallery_list_rx_set_status(out, status);
  muw_mod_browser_gallery_list_rx_set_cards(out, cards);
  muw_mod_browser_gallery_list_rx_set_start(out, start);
  muw_mod_browser_gallery_list_rx_set_generation(out, generation);
  muw_mod_browser_gallery_list_rx_set_flags(out, flags);
  gallery_list_text(muw_mod_browser_gallery_list_rx_filter_mut(out),
                    MUW_MOD_BROWSER_GALLERY_LIST_RX_FILTER_BYTES, filter);
  gallery_list_text(muw_mod_browser_gallery_list_rx_message_mut(out),
                    MUW_MOD_BROWSER_GALLERY_LIST_RX_MESSAGE_BYTES, message);
  gallery_list_text(muw_mod_browser_gallery_list_rx_title_mut(out),
                    MUW_MOD_BROWSER_GALLERY_LIST_RX_TITLE_BYTES, title);
}

inline void write_gallery_list_row(std::vector<uint8_t>& reply, const std::string& name,
                                   const std::string& right, unsigned state) {
  const size_t head = MUW_MOD_BROWSER_GALLERY_LIST_RX_ROWS;
  const size_t stride = MUW_MOD_BROWSER_GALLERY_LIST_RX_ROWS_STRIDE;
  const unsigned index = (unsigned)((reply.size() - head) / stride);
  reply.resize(head + (index + 1) * stride, 0);
  unsigned char* out = reply.data();
  gallery_list_text(muw_mod_browser_gallery_list_rx_rows_name_mut(out, index),
                    MUW_MOD_BROWSER_GALLERY_LIST_RX_ROWS_NAME_BYTES, name);
  gallery_list_text(muw_mod_browser_gallery_list_rx_rows_right_mut(out, index),
                    MUW_MOD_BROWSER_GALLERY_LIST_RX_ROWS_RIGHT_BYTES, right);
  muw_mod_browser_gallery_list_rx_set_rows_state(out, index, state);
}

inline void write_gallery_detail(std::vector<uint8_t>& reply, unsigned status, unsigned picture,
                                 unsigned generation, const std::string& name, const std::string& kind,
                                 const std::string& author, const std::string& downloads,
                                 const std::string& line, const std::string& about, unsigned file_id,
                                 unsigned confirm) {
  reply.assign(MUW_MOD_BROWSER_GALLERY_DETAIL_RX_SIZE, 0);
  unsigned char* out = reply.data();
  muw_mod_browser_gallery_detail_rx_set_status(out, status);
  muw_mod_browser_gallery_detail_rx_set_picture(out, picture);
  muw_mod_browser_gallery_detail_rx_set_generation(out, generation);
  gallery_list_text(muw_mod_browser_gallery_detail_rx_name_mut(out), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_NAME_BYTES, name);
  gallery_list_text(muw_mod_browser_gallery_detail_rx_kind_mut(out), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_KIND_BYTES, kind);
  gallery_list_text(muw_mod_browser_gallery_detail_rx_author_mut(out), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_AUTHOR_BYTES, author);
  gallery_list_text(muw_mod_browser_gallery_detail_rx_downloads_mut(out), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_DOWNLOADS_BYTES, downloads);
  gallery_list_text(muw_mod_browser_gallery_detail_rx_line_mut(out), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_LINE_BYTES, line);
  gallery_list_text(muw_mod_browser_gallery_detail_rx_about_mut(out), MUW_MOD_BROWSER_GALLERY_DETAIL_RX_ABOUT_BYTES, about);
  muw_mod_browser_gallery_detail_rx_set_file_id(out, file_id);
  muw_mod_browser_gallery_detail_rx_set_confirm(out, confirm);
}

inline void write_gallery_pack(std::vector<uint8_t>& reply, unsigned picture, unsigned generation,
                               const std::string& name, const std::string& author,
                               const std::string& downloads, const std::string& count,
                               const std::string& about) {
  reply.assign(MUW_MOD_BROWSER_GALLERY_PACK_RX_SIZE, 0);
  unsigned char* out = reply.data();
  muw_mod_browser_gallery_pack_rx_set_status(out, 1);
  muw_mod_browser_gallery_pack_rx_set_picture(out, picture);
  muw_mod_browser_gallery_pack_rx_set_generation(out, generation);
  gallery_list_text(muw_mod_browser_gallery_pack_rx_name_mut(out), MUW_MOD_BROWSER_GALLERY_PACK_RX_NAME_BYTES, name);
  gallery_list_text(muw_mod_browser_gallery_pack_rx_author_mut(out), MUW_MOD_BROWSER_GALLERY_PACK_RX_AUTHOR_BYTES, author);
  gallery_list_text(muw_mod_browser_gallery_pack_rx_downloads_mut(out), MUW_MOD_BROWSER_GALLERY_PACK_RX_DOWNLOADS_BYTES, downloads);
  gallery_list_text(muw_mod_browser_gallery_pack_rx_count_mut(out), MUW_MOD_BROWSER_GALLERY_PACK_RX_COUNT_BYTES, count);
  gallery_list_text(muw_mod_browser_gallery_pack_rx_about_mut(out), MUW_MOD_BROWSER_GALLERY_PACK_RX_ABOUT_BYTES, about);
}

}
