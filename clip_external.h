// Clip Library
// Copyright (c) 2026 Thomas Mathews
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#ifndef CLIP_EXTERNAL_H_INCLUDED
#define CLIP_EXTERNAL_H_INCLUDED
#pragma once

#include "clip.h"

#include <functional>
#include <string>
#include <vector>

// The "external" backend (CLIP_EXTERNAL=ON) doesn't talk to any
// windowing system by itself. The host application, which already has
// a connection to the windowing system (e.g. a Wayland toolkit, where
// only the client with the keyboard focus can set the clipboard),
// provides a transport that moves bytes in/out of the system
// clipboard identified by MIME types. clip keeps doing the format
// conversions (text, images as PNG, custom formats).

namespace clip {
namespace external {

// Returns the data for the given MIME type, called when another
// application (or this one) requests our clipboard content.
using provider = std::function<bool(const std::string& mime_type, std::vector<char>& output)>;

class transport {
public:
  virtual ~transport() {}

  // Takes the ownership of the clipboard offering the given MIME
  // types. The data is requested to the provider when needed. An
  // empty list of MIME types clears the clipboard.
  virtual bool set_selection(const std::vector<std::string>& mime_types, provider provider) = 0;

  // Returns the MIME types of the current clipboard content.
  virtual std::vector<std::string> mime_types() = 0;

  // Reads the current clipboard content in the given MIME type.
  virtual bool read(const std::string& mime_type, std::vector<char>& output) = 0;
};

// Sets the transport to use (nullptr to keep the clipboard inside the
// process). The transport is not owned by clip.
CLIP_EXTERN void set_transport(transport* transport);
CLIP_EXTERN transport* get_transport();

} // namespace external
} // namespace clip

#endif
