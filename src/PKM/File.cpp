// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The .pkm container reader and writer (docs/design/pkm.md §1).  The reader
// follows §1.7 in order and stops at the first fault with a structured
// Error; every integer is assembled byte by byte and every bound is checked
// in uint64_t before it is used.

#include "paykan/pkm/File.h"

#include "Internal.h"
#include "paykan/support/Bytes.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>

namespace paykan::pkm {

using support::ByteReader;
using support::ByteWriter;
using support::Hash256;

namespace {

constexpr uint8_t kMagic[8] = {0x89, 'P', 'K', 'M', '\r', '\n', 0x1a, '\n'};

bool known(uint32_t kind) { return kindName(kind) != nullptr; }

/// The section bytes of @p e in @p bytes, which the table checks have made
/// safe.
std::span<const uint8_t> view(std::span<const uint8_t> bytes,
                              const SectionEntry &e) {
  return bytes.subspan(static_cast<size_t>(e.Offset),
                       static_cast<size_t>(e.Size));
}

std::optional<Error> fail(ErrorCode code, std::string msg, int section = -1,
                          uint32_t kind = 0, uint64_t offset = 0) {
  return Error{code, std::move(msg), section, kind, offset};
}

/// §1.7 steps 1-5.
std::optional<Error> readImpl(std::span<const uint8_t> bytes,
                              const ReadOptions &opts,
                              std::vector<SectionEntry> &sections,
                              uint32_t &version, Hash256 &tableHash,
                              Manifest &manifest) {
  // 1. Header.
  if (bytes.size() < kHeaderSize)
    return fail(ErrorCode::Truncated, "file is " +
                                          std::to_string(bytes.size()) +
                                          " bytes; the header needs 64");
  if (bytes.size() > kMaxFileSize)
    return fail(ErrorCode::BadHeader, "file larger than 2^40 bytes");
  if (std::memcmp(bytes.data(), kMagic, 8) != 0)
    return fail(ErrorCode::NotAPkm, "not a .pkm file (bad magic)");
  ByteReader r(bytes);
  r.skip(8);
  uint32_t headerSize = 0, count = 0, entrySize = 0;
  uint64_t tableOffset = 0;
  r.u32(version);
  r.u32(headerSize);
  r.u32(count);
  r.u32(entrySize);
  r.u64(tableOffset);
  if (!r.ok())
    return fail(ErrorCode::Truncated, "truncated header");
  if (version != kFormatVersion)
    return fail(ErrorCode::UnsupportedFormat,
                "format " + versionString(version) + "; this paykan reads " +
                    versionString(kFormatVersion));
  if (headerSize != kHeaderSize)
    return fail(ErrorCode::BadHeader,
                "header_size " + std::to_string(headerSize) + ", expected 64");
  if (count == 0 || count > kMaxSections)
    return fail(ErrorCode::BadHeader, "section_count " + std::to_string(count) +
                                          " is not in 1..1024");
  if (entrySize != kEntrySize)
    return fail(ErrorCode::BadHeader, "section_entry_size " +
                                          std::to_string(entrySize) +
                                          ", expected 64");
  if (tableOffset < kHeaderSize || tableOffset % 8 != 0)
    return fail(ErrorCode::BadHeader, "section_table_offset " +
                                          detail::hex(tableOffset) +
                                          " is below the header or unaligned");
  uint64_t tableSize = uint64_t(count) * kEntrySize;
  if (tableOffset > bytes.size() || tableSize > bytes.size() - tableOffset)
    return fail(ErrorCode::Truncated,
                "section table at " + detail::hex(tableOffset) + " (" +
                    std::to_string(tableSize) + " bytes) is past the end");
  uint64_t tableEnd = tableOffset + tableSize;

  // 2. Table hash.
  std::span<const uint8_t> stored;
  r.bytes(32, stored);
  std::copy(stored.begin(), stored.end(), tableHash.begin());
  std::span<const uint8_t> table = bytes.subspan(
      static_cast<size_t>(tableOffset), static_cast<size_t>(tableSize));
  if (support::sha256(table) != tableHash)
    return fail(ErrorCode::HashMismatch, "section table hash mismatch", -1, 0,
                tableOffset);

  // 3. Entries.
  ByteReader t(table);
  sections.clear();
  sections.reserve(count);
  size_t manifests = 0;
  for (uint32_t i = 0; i < count; ++i) {
    SectionEntry e;
    uint64_t reserved;
    std::span<const uint8_t> h;
    t.u32(e.Kind);
    t.u32(e.Flags);
    t.u64(e.Offset);
    t.u64(e.Size);
    t.bytes(32, h);
    t.u64(reserved);
    std::copy(h.begin(), h.end(), e.Hash.begin());
    int idx = static_cast<int>(i);
    auto bad = [&](std::string msg) {
      return fail(ErrorCode::BadSectionTable, std::move(msg), idx, e.Kind,
                  e.Offset);
    };
    if (e.Flags & ~kKnownFlags)
      return bad("unknown flag bits " + detail::hex(e.Flags & ~kKnownFlags));
    if (reserved != 0)
      return bad("reserved field is not zero");
    if (e.Offset % 8 != 0)
      return bad("offset is not a multiple of 8");
    if (e.Offset < tableEnd)
      return bad("offset is inside the header or section table");
    if (e.Offset > bytes.size() || e.Size > bytes.size() - e.Offset)
      return bad("section of " + std::to_string(e.Size) +
                 " bytes is past the end of the file");
    if (i > 0) {
      const SectionEntry &p = sections.back();
      if (e.Kind < p.Kind || (e.Kind == p.Kind && e.Offset <= p.Offset))
        return bad("section table is not sorted by (kind, offset)");
      if (e.Offset < p.Offset + p.Size || e.Offset <= p.Offset)
        return bad("section overlaps the previous one");
      if (e.Kind == p.Kind && !(e.Flags & kFlagInstanced))
        return fail(ErrorCode::DuplicateSection,
                    "kind appears twice and is not INSTANCED", idx, e.Kind,
                    e.Offset);
    }
    if (!known(e.Kind) && (e.Flags & kFlagRequired))
      return fail(ErrorCode::UnknownRequiredSection,
                  "unknown section kind marked REQUIRED", idx, e.Kind,
                  e.Offset);
    if (known(e.Kind) && e.Kind != static_cast<uint32_t>(Kind::Payload) &&
        (e.Flags & kFlagInstanced))
      return bad("only PAYLOAD may be INSTANCED");
    if (e.Kind == static_cast<uint32_t>(Kind::Manifest)) {
      ++manifests;
      if (e.Size > kMaxManifestSize)
        return fail(ErrorCode::BadManifest, "manifest larger than 1 MiB", idx,
                    e.Kind, e.Offset);
    }
    sections.push_back(e);
  }
  if (manifests != 1)
    return fail(
        manifests ? ErrorCode::DuplicateSection : ErrorCode::MissingManifest,
        manifests ? "more than one MANIFEST section" : "no MANIFEST section");

  // 4. Section hashes, eagerly, in table order.
  if (opts.VerifyHashes)
    for (size_t i = 0; i < sections.size(); ++i)
      if (support::sha256(view(bytes, sections[i])) != sections[i].Hash)
        return fail(ErrorCode::HashMismatch, "hash mismatch",
                    static_cast<int>(i), sections[i].Kind, sections[i].Offset);

  // 5. Manifest, and its agreement with the table (§2.5).
  size_t mi = 0;
  while (sections[mi].Kind != static_cast<uint32_t>(Kind::Manifest))
    ++mi;
  auto badManifest = [&](std::string msg) {
    return fail(ErrorCode::BadManifest, std::move(msg), static_cast<int>(mi),
                sections[mi].Kind, sections[mi].Offset);
  };
  StatusOr<Manifest> m = decodeManifest(view(bytes, sections[mi]));
  if (!m)
    return badManifest(m.status().message());
  manifest = std::move(*m);
  auto has = [&](Kind k) {
    return std::any_of(sections.begin(), sections.end(), [&](const auto &e) {
      return e.Kind == static_cast<uint32_t>(k);
    });
  };
  if (bool(manifest.Contents & kContentsHasCode) != has(Kind::Code))
    return badManifest("contents HAS_CODE disagrees with the section table");
  if (bool(manifest.Contents & kContentsHasTemplates) != has(Kind::Tmpl))
    return badManifest(
        "contents HAS_TEMPLATES disagrees with the section table");
  if (bool(manifest.Contents & kContentsHasObject) != has(Kind::Object))
    return badManifest("contents HAS_OBJECT disagrees with the section table");
  if (bool(manifest.Contents & kContentsSystem) !=
      manifest.Module.starts_with("::"))
    return badManifest("contents SYSTEM disagrees with the module name");
  return std::nullopt;
}

} // namespace

const char *kindName(uint32_t kind) {
  switch (static_cast<Kind>(kind)) {
  case Kind::Manifest:
    return "MANIFEST";
  case Kind::Iface:
    return "IFACE";
  case Kind::Tmpl:
    return "TMPL";
  case Kind::Code:
    return "CODE";
  case Kind::SymIdx:
    return "SYMIDX";
  case Kind::Debug:
    return "DEBUG";
  case Kind::Object:
    return "OBJ";
  case Kind::Payload:
    return "PAYLOAD";
  }
  return nullptr;
}

std::string Error::str() const {
  if (Section < 0)
    return Message;
  const char *name = kindName(Kind);
  return "section " + (name ? std::string(name) : detail::hex(Kind)) + " (#" +
         std::to_string(Section) + ") at offset " + detail::hex(Offset) + ": " +
         Message;
}

StatusOr<File> File::read(std::span<const uint8_t> bytes,
                          const ReadOptions &opts, Error *err) {
  File f;
  std::optional<Error> e =
      readImpl(bytes, opts, f.Sections, f.Version, f.TableHash, f.M);
  if (e) {
    if (err)
      *err = *e;
    return Status::error(e->str());
  }
  f.Bytes.assign(bytes.begin(), bytes.end());
  return f;
}

const SectionEntry *File::find(Kind kind, size_t instance) const {
  for (const SectionEntry &e : Sections)
    if (e.Kind == static_cast<uint32_t>(kind) && instance-- == 0)
      return &e;
  return nullptr;
}

std::span<const uint8_t> File::section(Kind kind, size_t instance) const {
  const SectionEntry *e = find(kind, instance);
  return e ? view(Bytes, *e) : std::span<const uint8_t>();
}

std::span<const uint8_t> File::section(size_t index) const {
  return index < Sections.size() ? view(Bytes, Sections[index])
                                 : std::span<const uint8_t>();
}

size_t File::count(Kind kind) const {
  return static_cast<size_t>(
      std::count_if(Sections.begin(), Sections.end(), [&](const auto &e) {
        return e.Kind == static_cast<uint32_t>(kind);
      }));
}

Hash256 File::hashOf(Kind kind) const {
  const SectionEntry *e = find(kind, 0);
  return e ? e->Hash : Hash256{};
}

Hash256 File::moduleHash() const {
  support::Sha256 h;
  for (Kind k : {Kind::Manifest, Kind::Iface, Kind::Tmpl, Kind::Code}) {
    Hash256 part = hashOf(k);
    h.update(part.data(), part.size());
  }
  return h.finish();
}

// --- Writer -----------------------------------------------------------------

void Writer::add(uint32_t kind, uint32_t flags, std::vector<uint8_t> bytes) {
  Pendings.push_back({kind, flags, std::move(bytes)});
}

StatusOr<std::vector<uint8_t>> Writer::finish() const {
  std::vector<const Pending *> order;
  order.reserve(Pendings.size());
  for (const Pending &p : Pendings)
    order.push_back(&p);
  // Stable: instances of one kind keep their insertion order.  (By kind,
  // never by address, so the order is deterministic.)
  // NOLINTNEXTLINE(bugprone-nondeterministic-pointer-iteration-order)
  std::stable_sort(
      order.begin(), order.end(),
      [](const Pending *a, const Pending *b) { return a->Kind < b->Kind; });
  if (order.empty() || order.size() > kMaxSections)
    return Status::error("a .pkm holds 1..1024 sections, not " +
                         std::to_string(order.size()));
  size_t manifests = 0;
  for (size_t i = 0; i < order.size(); ++i) {
    const Pending &p = *order[i];
    if (p.Flags & ~kKnownFlags)
      return Status::error("unknown section flags " +
                           detail::hex(p.Flags & ~kKnownFlags));
    if (p.Kind == static_cast<uint32_t>(Kind::Manifest)) {
      ++manifests;
      if (p.Bytes.size() > kMaxManifestSize)
        return Status::error("manifest larger than 1 MiB");
    }
    if (i > 0 && order[i - 1]->Kind == p.Kind && !(p.Flags & kFlagInstanced))
      return Status::error(
          std::string("section kind ") +
          (kindName(p.Kind) ? kindName(p.Kind) : detail::hex(p.Kind).c_str()) +
          " added twice and not INSTANCED");
  }
  if (manifests != 1)
    return Status::error(manifests ? "more than one MANIFEST section"
                                   : "no MANIFEST section");

  uint64_t tableOffset = kHeaderSize;
  uint64_t offset = tableOffset + order.size() * kEntrySize;
  ByteWriter table;
  ByteWriter body;
  for (const Pending *p : order) {
    body.align(8);
    uint64_t at = offset + body.size();
    body.bytes(p->Bytes);
    table.u32(p->Kind);
    table.u32(p->Flags);
    table.u64(at);
    table.u64(p->Bytes.size());
    detail::writeHash(table, support::sha256(p->Bytes));
    table.u64(0);
  }
  ByteWriter out;
  out.bytes(kMagic, 8);
  out.u32(kFormatVersion);
  out.u32(static_cast<uint32_t>(kHeaderSize));
  out.u32(static_cast<uint32_t>(order.size()));
  out.u32(static_cast<uint32_t>(kEntrySize));
  out.u64(tableOffset);
  detail::writeHash(out, support::sha256(table.data()));
  out.bytes(table.data());
  out.bytes(body.data());
  return out.take();
}

// --- Files ------------------------------------------------------------------

namespace {

/// Writes @p bytes to @p path, opened with std::fopen in @p mode ("wb":
/// made when it is missing, emptied when it exists, through a symbolic
/// link; "wbx": made, an error when anything is there).  "" when every byte
/// was written, else the reason the open, a write or the flush gave (`No
/// space left on device`).
std::string writeBytes(const std::filesystem::path &path,
                       std::span<const uint8_t> bytes, const char *mode) {
  errno = 0;
  std::FILE *f = std::fopen(path.string().c_str(), mode);
  if (!f)
    return std::strerror(errno ? errno : EIO);
  int error = 0;
  errno = 0;
  if (!bytes.empty() &&
      std::fwrite(bytes.data(), 1, bytes.size(), f) != bytes.size())
    error = errno ? errno : EIO;
  errno = 0;
  if (std::fflush(f) != 0 && error == 0)
    error = errno ? errno : EIO;
  errno = 0;
  if (std::fclose(f) != 0 && error == 0)
    error = errno ? errno : EIO;
  return error ? std::strerror(error) : "";
}

} // namespace

Status writeFileAtomically(const std::filesystem::path &path,
                           std::span<const uint8_t> bytes) {
  namespace fs = std::filesystem;
  std::error_code ec;
  // A rename over a directory fails with another reason on each system.
  if (fs::is_directory(fs::symlink_status(path, ec)))
    return Status::error(std::strerror(EISDIR));
  if (fs::path dir = path.parent_path();
      !dir.empty() && !fs::is_directory(dir, ec))
    return Status::error("the directory '" + dir.string() + "' does not exist");
  // Unique per process and call, so concurrent writers of one entry never
  // share a temporary (a crash leaves a stray .tmp, never a partial file),
  // and made by this open: a node already at the name fails it, never
  // written through.
  static std::atomic<unsigned> counter{0};
  std::random_device rd;
  fs::path tmp = path;
  tmp += ".tmp" + std::to_string(rd()) + "-" + std::to_string(counter++);
  if (std::string why = writeBytes(tmp, bytes, "wbx"); !why.empty()) {
    // Only a temporary this call made is removed.
    if (why != std::strerror(EEXIST))
      fs::remove(tmp, ec);
    return Status::error(why);
  }
  fs::rename(tmp, path, ec);
  if (ec) {
    std::error_code ignored;
    fs::remove(tmp, ignored);
    return Status::error("cannot rename '" + tmp.string() + "' to '" +
                         path.string() + "': " + ec.message());
  }
  return Status::ok();
}

Status writeOutputFile(const std::filesystem::path &path,
                       std::span<const uint8_t> bytes) {
  namespace fs = std::filesystem;
  std::error_code ec;
  // What is not a regular file is written in place, as a program writes the
  // file it is given: a rename would replace a symbolic link, a device or a
  // FIFO itself (`-o /dev/null` made /dev/null a regular file), and a
  // directory is an error.
  if (fs::file_status node = fs::symlink_status(path, ec);
      fs::exists(node) && !fs::is_regular_file(node)) {
    std::string why = writeBytes(path, bytes, "wb");
    return why.empty() ? Status::ok() : Status::error(why);
  }
  return writeFileAtomically(path, bytes);
}

StatusOr<std::vector<uint8_t>>
readFileBytes(const std::filesystem::path &path) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::file_status status = fs::status(path, ec);
  if (fs::is_directory(status))
    return Status::error("'" + path.string() + "' is a directory, not a file");
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return Status::error("cannot open '" + path.string() + "'");
  auto tooLarge = [&] {
    return Status::error("'" + path.string() + "' is too large (more than " +
                         std::to_string(kMaxFileBytes >> 20) + " MiB)");
  };
  // Read with istream::read, which reports a failed read in the stream's
  // state rather than by throwing.
  std::vector<uint8_t> bytes;
  if (!fs::is_regular_file(status)) {
    // A pipe or a device (`<(cat lib.pkm)`, /dev/stdin) has no size: it is
    // read to its end, or until it gives more than the limit (/dev/zero).
    std::vector<char> chunk(size_t{1} << 16);
    do {
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      if (bytes.size() + static_cast<uint64_t>(in.gcount()) > kMaxFileBytes)
        return tooLarge();
      bytes.insert(bytes.end(), chunk.data(), chunk.data() + in.gcount());
    } while (in);
    if (!in.eof())
      return Status::error("cannot read '" + path.string() + "'");
    return bytes;
  }
  // The size of the file opened (a writer may rename another over the
  // path).
  in.seekg(0, std::ios::end);
  std::streamoff size = in.tellg();
  in.seekg(0, std::ios::beg);
  if (!in || size < 0)
    return Status::error("cannot read '" + path.string() + "'");
  if (static_cast<uint64_t>(size) > kMaxFileBytes)
    return tooLarge();
  bytes.resize(static_cast<size_t>(size));
  in.read(reinterpret_cast<char *>(bytes.data()), size);
  if (in.gcount() != size)
    return Status::error("cannot read '" + path.string() + "'");
  return bytes;
}

} // namespace paykan::pkm
