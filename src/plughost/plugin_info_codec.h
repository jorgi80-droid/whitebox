#pragma once

// Plugin DB record codec (format v1, unchanged):
//   u32 structure_version (=1)
//   16 byte descriptor id (raw, no length prefix)
//   name, vendor, version, path: u32 length + raw bytes each
//   u32 flags
//   u8 format (PluginFormat)
// Native endian, no magic/checksum. Kept free of LevelDB/VST3 SDK
// headers so corrupt-record handling can be unit tested in isolation.
//
// decode_plugin_info treats the buffer as untrusted: every field must
// be present in full, the version must match, the format must be a
// known PluginFormat, and the record must consume the buffer exactly.
// On any failure it returns false and leaves *info untouched.

#include <cstring>
#include <string_view>

#include "core/byte_buffer.h"
#include "core/stream.h"
#include "plugin_manager.h"

namespace wb {

inline constexpr size_t plugin_descriptor_id_size = 16;

inline bool decode_plugin_info(ByteBuffer& buffer, PluginInfo* info) {
  if (info == nullptr)
    return false;
  PluginInfo decoded;
  decoded.descriptor_id.resize(plugin_descriptor_id_size);
  if (io_read(buffer, &decoded.structure_version) != sizeof(uint32_t))
    return false;
  if (decoded.structure_version != plugin_info_version)
    return false;
  if (io_read_bytes(buffer, (std::byte*)decoded.descriptor_id.data(),
                    plugin_descriptor_id_size) != plugin_descriptor_id_size)
    return false;
  // io_read returns 0 only on failure; a legitimately empty string
  // still consumes its 4-byte length prefix and returns 4.
  if (io_read(buffer, &decoded.name) == 0 ||
      io_read(buffer, &decoded.vendor) == 0 ||
      io_read(buffer, &decoded.version) == 0 ||
      io_read(buffer, &decoded.path) == 0)
    return false;
  if (io_read(buffer, &decoded.flags) != sizeof(uint32_t))
    return false;
  if (io_read(buffer, &decoded.format) != sizeof(PluginFormat))
    return false;
  if (decoded.format != PluginFormat::Native &&
      decoded.format != PluginFormat::VST3)
    return false;
  if (buffer.position() != buffer.size())
    return false;  // trailing garbage
  // Preserve the DB key the caller already filled in.
  std::memcpy(decoded.uid, info->uid, sizeof(decoded.uid));
  *info = std::move(decoded);
  return true;
}

inline void encode_plugin_info(
    ByteBuffer& buffer,
    std::string_view descriptor_id,
    const std::string& name,
    const std::string& vendor,
    const std::string& version,
    const std::string& path,
    uint32_t flags,
    PluginFormat format) {
  io_write(buffer, plugin_info_version);
  // Callers validate the size; pad/truncate defensively to the fixed
  // 16-byte field so a bad caller cannot corrupt the record layout.
  char descriptor[plugin_descriptor_id_size]{};
  size_t copy_size = descriptor_id.size() < plugin_descriptor_id_size
      ? descriptor_id.size()
      : plugin_descriptor_id_size;
  std::memcpy(descriptor, descriptor_id.data(), copy_size);
  io_write_bytes(buffer, (std::byte*)descriptor, plugin_descriptor_id_size);
  io_write(buffer, name);
  io_write(buffer, vendor);
  io_write(buffer, version);
  io_write(buffer, path);
  io_write(buffer, flags);
  io_write(buffer, format);
}

}  // namespace wb
