// Clip Library
// Copyright (c) 2026 Thomas Mathews
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#include "clip.h"
#include "clip_external.h"
#include "clip_lock_impl.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef HAVE_PNG_H
  // PNG encoder/decoder shared with the X11 backend
  #include "clip_x11_png.h"
#endif

namespace clip {

namespace {

const int kBaseForCustomFormats = 100;

// MIME types used for text, in order of preference to read them.
const char* const kTextMimeTypes[] = {
  "text/plain;charset=utf-8",
  "UTF8_STRING",
  "text/plain",
  "STRING",
  "TEXT",
};

const char* const kPngMimeType = "image/png";

using Buffer = std::vector<char>;

// Content of the clipboard when this process owns it.
struct Content {
  std::map<format, std::shared_ptr<Buffer>> data;
#if CLIP_ENABLE_IMAGE
  image img;
#endif

  bool empty() const
  {
#if CLIP_ENABLE_IMAGE
    if (img.is_valid())
      return false;
#endif
    return data.empty();
  }
};

std::recursive_mutex g_mutex;
external::transport* g_transport = nullptr;
std::vector<std::string> g_custom_formats;
// Content being edited in the current lock, and the last published
// content (shared with the provider, which can be called after the
// lock is released).
Content g_local;
std::shared_ptr<Content> g_published;
// True if g_local was modified in the current lock (it's published
// when the lock is released).
bool g_dirty = false;

std::vector<std::string> mime_types_for_format(format f)
{
  std::vector<std::string> result;
  if (f == text_format()) {
    for (const char* mime : kTextMimeTypes)
      result.push_back(mime);
  }
#if CLIP_ENABLE_IMAGE && defined(HAVE_PNG_H)
  else if (f == image_format()) {
    result.push_back(kPngMimeType);
  }
#endif
  else if (f >= kBaseForCustomFormats &&
           f - kBaseForCustomFormats < format(g_custom_formats.size())) {
    result.push_back(g_custom_formats[f - kBaseForCustomFormats]);
  }
  return result;
}

bool provide(const std::shared_ptr<Content>& content,
             const std::string& mime,
             Buffer& output)
{
  if (!content)
    return false;

  for (const auto& kv : content->data) {
    const auto mimes = mime_types_for_format(kv.first);
    if (std::find(mimes.begin(), mimes.end(), mime) != mimes.end()) {
      output = *kv.second;
      return true;
    }
  }

#if CLIP_ENABLE_IMAGE && defined(HAVE_PNG_H)
  if (mime == kPngMimeType && content->img.is_valid()) {
    std::vector<uint8_t> png;
    if (!x11::write_png(content->img, png))
      return false;
    output.assign(png.begin(), png.end());
    return true;
  }
#endif

  return false;
}

void publish()
{
  auto content = std::make_shared<Content>();
  content->data = g_local.data;
#if CLIP_ENABLE_IMAGE
  // Don't copy empty images: copying an invalid clip::image creates a
  // zero-sized but "valid" image.
  if (g_local.img.is_valid())
    content->img = g_local.img;
#endif
  g_published = content;

  if (!g_transport)
    return;

  std::vector<std::string> mimes;
  for (const auto& kv : content->data) {
    for (const auto& mime : mime_types_for_format(kv.first))
      mimes.push_back(mime);
  }
#if CLIP_ENABLE_IMAGE && defined(HAVE_PNG_H)
  if (content->img.is_valid())
    mimes.push_back(kPngMimeType);
#endif

  g_transport->set_selection(
    mimes,
    [content](const std::string& mime, Buffer& output) { return provide(content, mime, output); });
}

// Finds the first MIME type of the given format offered by the
// clipboard.
bool find_offered_mime(format f, std::string& found)
{
  if (!g_transport)
    return false;
  const auto offered = g_transport->mime_types();
  for (const auto& mime : mime_types_for_format(f)) {
    if (std::find(offered.begin(), offered.end(), mime) != offered.end()) {
      found = mime;
      return true;
    }
  }
  return false;
}

// Reads the clipboard content in the given format (from the
// transport, or from the in-process content without a transport).
bool read_format(format f, Buffer& output)
{
  if (!g_transport) {
    if (!g_published)
      return false;
    auto it = g_published->data.find(f);
    if (it == g_published->data.end())
      return false;
    output = *it->second;
    return true;
  }

  std::string mime;
  if (!find_offered_mime(f, mime))
    return false;
  return g_transport->read(mime, output);
}

} // anonymous namespace

namespace external {

void set_transport(transport* transport)
{
  std::lock_guard<std::recursive_mutex> guard(g_mutex);
  g_transport = transport;
}

transport* get_transport()
{
  return g_transport;
}

} // namespace external

lock::impl::impl(void*) : m_locked(false)
{
  g_mutex.lock();
  m_locked = true;
}

lock::impl::~impl()
{
  if (g_dirty) {
    g_dirty = false;
    publish();
  }
  if (m_locked)
    g_mutex.unlock();
}

bool lock::impl::clear()
{
  g_local = Content();
  g_dirty = true;
  return true;
}

bool lock::impl::is_convertible(format f) const
{
  if (!g_transport) {
#if CLIP_ENABLE_IMAGE
    if (f == image_format())
      return g_published && g_published->img.is_valid();
#endif
    return g_published && g_published->data.find(f) != g_published->data.end();
  }
  std::string mime;
  return find_offered_mime(f, mime);
}

bool lock::impl::set_data(format f, const char* buf, size_t len)
{
  if (mime_types_for_format(f).empty())
    return false;

  auto data = std::make_shared<Buffer>(buf, buf + len);
  // Don't include the null char of text in the clipboard
  if (f == text_format() && !data->empty() && data->back() == 0)
    data->pop_back();
  g_local.data[f] = data;
  g_dirty = true;
  return true;
}

bool lock::impl::get_data(format f, char* buf, size_t len) const
{
  assert(buf);
  if (!buf)
    return false;

  Buffer data;
  if (!read_format(f, data))
    return false;

  const size_t n = std::min(len, data.size());
  std::copy(data.begin(), data.begin() + n, buf);
  if (f == text_format() && n < len)
    buf[n] = 0; // Include a null character
  return true;
}

size_t lock::impl::get_data_length(format f) const
{
  Buffer data;
  if (!read_format(f, data))
    return 0;
  size_t len = data.size();
  if (f == text_format() && len > 0)
    ++len; // Add an extra byte for the null char
  return len;
}

#if CLIP_ENABLE_IMAGE

bool lock::impl::set_image(const image& img)
{
  g_local.img = img;
  g_dirty = true;
  return true;
}

bool lock::impl::get_image(image& output_img) const
{
  // Without transport the image never leaves the process
  if (!g_transport) {
    if (!g_published || !g_published->img.is_valid())
      return false;
    output_img = g_published->img;
    return true;
  }

#ifdef HAVE_PNG_H
  Buffer data;
  if (!read_format(image_format(), data) || data.empty())
    return false;
  return x11::read_png((const uint8_t*)data.data(), data.size(), &output_img, nullptr);
#else
  return false;
#endif
}

bool lock::impl::get_image_spec(image_spec& spec) const
{
  image img;
  if (!get_image(img))
    return false;
  spec = img.spec();
  return true;
}

#endif // CLIP_ENABLE_IMAGE

format register_format(const std::string& name)
{
  std::lock_guard<std::recursive_mutex> guard(g_mutex);
  auto it = std::find(g_custom_formats.begin(), g_custom_formats.end(), name);
  if (it != g_custom_formats.end())
    return format(it - g_custom_formats.begin()) + kBaseForCustomFormats;
  g_custom_formats.push_back(name);
  return format(g_custom_formats.size() - 1) + kBaseForCustomFormats;
}

} // namespace clip
