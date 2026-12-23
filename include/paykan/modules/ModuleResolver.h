// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The module resolver: where an imported module comes from (docs/design/pkm.md
// §8, phase A6-lite).  The driver creates one per compilation and hands it to
// Sema and the lowering.  For every canonical module name it locates the
// source and the `.pkm` candidates (§8.3), decides whether a cache entry is
// fresh or a prebuilt file usable (§8.2), loads the interface Sema needs and
// the CODE the lowering needs from the file, and writes the `.pkm` of every
// module built from source once the whole program verified.  Sema still
// parses and type-checks a module built from source; the resolver only
// decides and records.  A Sema without a resolver behaves as before.

#pragma once

#include "paykan/Status.h"
#include "paykan/pir/PIR.h"
#include "paykan/pkm/File.h"
#include "paykan/pkm/Interface.h"
#include "paykan/pkm/Manifest.h"
#include "paykan/pkm/Object.h"

#include <filesystem>
#include <functional>
#include <iosfwd>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace paykan::modules {

/// How compiled code (an OBJ section) is checked before a program links it
/// (Backend::checkModuleObject): ok, or why it cannot be linked.
using ObjectCheck = std::function<Status(const pkm::Object &)>;

/// How the frontend reads what only it understands of a module file of
/// module @p canonical (Sema::readImport): the type names its interface
/// @p iface spells, and its TMPL section @p templates (empty when it has
/// none), into what the frontend keeps of them for the import (null for
/// nothing), or why the file cannot be used.
using FrontendRead = std::function<StatusOr<std::shared_ptr<void>>(
    const pkm::Interface &iface, std::span<const uint8_t> templates,
    const std::string &canonical)>;

/// A module file's contents, decoded and checked as every importer checks
/// them (docs/design/pkm.md §8.4).
struct ModuleContents {
  pkm::Interface Iface;
  /// CODE, decoded and verified, defining what Iface says the module does.
  pir::Module Code;
  /// OBJ, when the file has compiled code.
  std::optional<pkm::Object> Object;
  /// What the FrontendRead made of the file (null without one).
  std::shared_ptr<void> Frontend;
};

/// Read @p file, a module file of @p canonical, as an importer does: its
/// IFACE (consistent: checkInterface), its CODE (decoded, naming the
/// module, verified, and defining what IFACE says the module defines:
/// checkCodeMatchesInterface), what @p readFrontend reads of it when that
/// is given, and its OBJ when it has one (read, and checked by
/// @p checkObject when that is given).  Or why the file cannot be used, as
/// the resolver's diagnostics word it ("has a bad CODE section: ...").  The
/// manifest's verdict and the dependencies are the caller's.
StatusOr<ModuleContents> readModuleContents(const pkm::File &file,
                                            const std::string &canonical,
                                            const ObjectCheck &checkObject,
                                            const FrontendRead &readFrontend);

struct ResolverOptions {
  /// The source root imports are resolved against ("" = the current
  /// directory); the cache lives under it (names::kCacheDir).
  std::string ProjectRoot;
  /// The frontend the manifests record (docs/design/pkm.md §2.2, tag 0x20):
  /// its name ("" = the default), its version, and the plugin it comes
  /// from ("" for a built-in frontend).
  std::string FrontendName;
  std::string FrontendVersion;
  std::string FrontendPlugin;
  /// Where prebuilt modules are looked for after "next to the source":
  /// the --module-path directories, then $PAYKAN_MODULE_PATH.
  std::vector<std::string> ModulePath;
  /// Read cache entries (--rebuild-modules clears it).
  bool ReadCache = true;
  /// Write cache entries (--no-module-cache clears both).
  bool WriteCache = true;
  /// --verbose: one line per import (file, verdict, reason), and one per
  /// file written.
  std::ostream *Verbose = nullptr;
  /// The compiled code the active backend makes and links (an OBJ
  /// section's backend, format, target and producer; docs/design/pkm.md
  /// §5.13): a cache entry whose code another backend compiled is stale.
  /// An empty Backend: the backend compiles no module, so any cache entry
  /// with compiled code is.  Unset: no code is generated (--check-only),
  /// and any will do.  A prebuilt file is used whoever compiled it (the
  /// backend reports one it cannot link).
  std::optional<pkm::Object> CompiledBy;
  /// How the active backend checks compiled code of the CompiledBy kind
  /// before a program links it (Backend::checkModuleObject), or unset: a
  /// file whose code fails is unusable, so a cache entry is rebuilt and a
  /// prebuilt file rejected.
  ObjectCheck CheckObject;
  /// The program runs a task where it is called (the C of --emit-c, and
  /// --list-modules, which names the objects it links): compiled code that
  /// starts or awaits a task on the async runtime does not go with it.  A
  /// module file with compiled code is then unusable when its code has to
  /// do with tasks (pir::usesTasks), or a module it imports hands tasks
  /// out (its interface names one): a cache entry is rebuilt, its code
  /// staying in the program, and a prebuilt file is rejected.
  bool SequentialTasks = false;
  /// How the frontend reads its part of a module file (FrontendRead), or
  /// unset: that part is read when the module is imported, and a file it
  /// is bad in is an error there, not unusable.
  FrontendRead ReadFrontend;
};

/// The answer to resolve() (§8.1 DECIDE).
struct Resolution {
  enum class Kind {
    /// Build it from the source at Path (Sema parses and checks it, then
    /// calls built()).  Path may not be a regular file: Sema diagnoses that
    /// as before.
    Source,
    /// Loaded from the `.pkm` at Path: Iface is the interface, the CODE
    /// (decoded and verified when the file was loaded) is available
    /// through loadCode().
    Loaded,
    /// A cache or prebuilt entry depends on module Dependency, which must be
    /// resolved (and built if need be) first; then ask again.
    NeedDependency,
    /// Neither a source nor a usable prebuilt file: Message says what was
    /// tried, without the "module 'x'" prefix.
    NotFound,
    /// A prebuilt file exists but is unusable (§8.2): Message is the whole
    /// diagnostic text.
    Rejected,
  };
  Kind Outcome = Kind::NotFound;
  std::string Path;
  std::string Dependency;
  std::string Message;
  const pkm::Interface *Iface = nullptr;
};

class ModuleResolver {
public:
  ModuleResolver(ResolverOptions opts, pkm::HostIdentity host);
  ~ModuleResolver();
  ModuleResolver(const ModuleResolver &) = delete;
  ModuleResolver &operator=(const ModuleResolver &) = delete;

  /// What this toolchain is: Version.h, pir::kPIRVersion, the runtime ABI
  /// and the LP64 little-endian target.  core.build is left empty in this
  /// prototype (no build id yet).
  static pkm::HostIdentity hostIdentity();

  const ResolverOptions &options() const { return Opts; }

  /// Where module @p canonical comes from.  Memoised: once a module is
  /// Loaded, built() or failed(), the answer does not change.
  Resolution resolve(const std::string &canonical);

  /// Sema built @p canonical from its source: @p iface holds its exports
  /// (Mods, System and DisplayFile are filled here), @p deps its direct
  /// imports (canonical names, any order), @p templates its TMPL section
  /// (empty when it has no templates).  Its interface and templates hashes
  /// are known from here on, so importers' cache entries can be checked
  /// against them.
  void built(const std::string &canonical, pkm::Interface iface,
             std::vector<std::string> deps,
             std::vector<uint8_t> templates = {});
  /// Sema could not build @p canonical (not found, not a file, errors).
  void failed(const std::string &canonical);
  /// Build @p canonical from its source instead of the cache entry a
  /// NeedDependency answer came from, or that was Loaded and its importer
  /// cannot use, @p why --verbose says (its source's own imports then say
  /// where any of them fails).  False when the answer came from a prebuilt
  /// file, which has no source.
  bool buildFromSource(const std::string &canonical, const std::string &why);
  /// A module built() whose cache entry could not hold all an importer
  /// needs (its code uses an instantiation another module of this program
  /// lowered): writeCache leaves it out, so it is built from source again.
  void keepUncached(const std::string &canonical);

  /// True when @p canonical was Loaded from a `.pkm`.
  bool isLoaded(const std::string &canonical) const;
  /// The direct dependencies of a Loaded module (manifest order).
  const std::vector<std::string> &
  dependencies(const std::string &canonical) const;
  /// The PIR of a Loaded module: its CODE, decoded and verified when the
  /// file was loaded (§8.4 step 5) and handed over by the first call; a
  /// later call decodes it again.
  StatusOr<pir::Module> loadCode(const std::string &canonical);
  /// What ReadFrontend made of the file of a Loaded module, handed over by
  /// the first call (null after it, or when it made nothing).
  std::shared_ptr<void> takeFrontendData(const std::string &canonical);
  /// The compiled code of a Loaded module (its OBJ section), or null when
  /// its CODE is all of it.
  const pkm::Object *object(const std::string &canonical) const;
  /// The TMPL section of a Loaded module (empty when it has none).
  std::span<const uint8_t> templates(const std::string &canonical) const;
  /// The file a diagnostic names for a Loaded module (shownPath).
  std::string displayPath(const std::string &canonical) const;
  /// The source a Loaded cache entry of @p canonical was checked against,
  /// as a diagnostic names it (shownPath); "" for a prebuilt file.
  std::string cacheSource(const std::string &canonical) const;
  /// The module file of @p canonical as the driver can open it: the `.pkm`
  /// a Loaded module was read from, or the cache entry writeCacheEntry()
  /// wrote for a module built from source; "" for neither.
  std::string moduleFile(const std::string &canonical) const;
  /// Every file read for the imports so far, each once, in the order they
  /// were first read: the sources (of the modules built from source, and of
  /// those whose cache entry was checked against it) and the `.pkm` files
  /// (cache entries, prebuilt modules, the standard library's), which the
  /// driver never writes over.
  const std::vector<std::filesystem::path> &filesRead() const {
    return FilesRead;
  }

  /// The modules built from source whose code is what a module file of
  /// theirs holds, whether or not the cache is written (each but those
  /// keepUncached() left out): the lowering trims each as its file will
  /// hold it, and the driver writes their cache entries once the program
  /// verified.  With builtInterface(), the interface of each.
  std::vector<std::string> builtModules() const;
  /// Whether @p canonical is one of builtModules().
  bool isBuiltModule(const std::string &canonical) const;
  const pkm::Interface *builtInterface(const std::string &canonical) const;

  /// Write the cache entry of @p canonical, one of builtModules(), when the
  /// cache is written: @p code is its CODE, @p object its compiled code
  /// (null when CODE is all of it).
  /// It is written through a temporary file and a rename
  /// (pkm::writeFileAtomically): a symbolic link or a FIFO at the entry's
  /// path is replaced, never written through.  A failure to write is
  /// reported on Verbose and otherwise ignored (the cache is only a cache).
  void writeCacheEntry(const std::string &canonical, const pir::Module &code,
                       const pkm::Object *object);

  /// --emit-pkm: the file of module @p canonical (the main module) at
  /// @p out, from its exports, its direct imports, its source, its CODE,
  /// its TMPL section (empty when it has no templates) and its compiled
  /// code (null when CODE is all of it): MANIFEST, IFACE, TMPL, CODE, OBJ
  /// and SYMIDX.  Written as an output file (pkm::writeOutputFile): a link
  /// or a device at @p out is written through.
  Status writeModuleFile(const std::filesystem::path &out,
                         const std::string &canonical, pkm::Interface iface,
                         std::vector<std::string> deps,
                         const std::filesystem::path &source,
                         const pir::Module &code,
                         std::span<const uint8_t> templates = {},
                         const pkm::Object *object = nullptr);

  /// @p path relative to the project root when it lies under it, as given
  /// otherwise: what a module file records (module_utils::relativeToRoot).
  std::string relativeToRoot(const std::filesystem::path &path) const;
  /// @p path as diagnostics and --verbose name it, a path that works from
  /// the directory the compiler runs in (module_utils::displayPath, as
  /// Sema's diagnostics do).
  std::string shownPath(const std::filesystem::path &path) const;

private:
  struct Entry;
  struct Pending;
  struct Candidate;

  Resolution resolveSource(const std::string &canonical,
                           const std::filesystem::path &source);
  /// @p canonical built from @p source, @p why --verbose says.
  Resolution fromSource(const std::string &canonical,
                        const std::filesystem::path &source,
                        const std::string &why);
  Resolution resolvePrebuilt(const std::string &canonical,
                             const std::filesystem::path &source);
  /// The module files resolvePrebuilt() looks at for @p canonical, whose
  /// source would be @p source, in order.
  std::vector<std::filesystem::path>
  prebuiltCandidates(const std::string &canonical,
                     const std::filesystem::path &source) const;
  /// Whether @p canonical has a source or a module file where resolve()
  /// looks for it.
  bool exists(const std::string &canonical) const;
  /// Loads the file at @p path for @p canonical under @p policy: the
  /// verdict, the dependencies, then its contents (readModuleContents); the
  /// outcome is Loaded, NeedDependency, or a Source / Rejected / NotFound
  /// answer with the reason in Message.
  Resolution load(const std::string &canonical,
                  const std::filesystem::path &path, pkm::Policy policy,
                  std::span<const uint8_t> sourceBytes);
  /// Whether the types @p iface describes as other modules' are what
  /// those modules describe (an importer that reaches one only through
  /// this module builds it from this copy).
  Status checkImportedTypes(const pkm::Interface &iface) const;
  /// Whether the externs of @p code, a module's CODE, match the code of
  /// the modules they name that were loaded (pir::verifyLinks).
  Status checkLinks(const pir::Module &code) const;
  StatusOr<std::vector<uint8_t>>
  encodeFile(const std::string &canonical, const pkm::Interface &iface,
             const std::vector<std::string> &deps,
             std::span<const uint8_t> sourceBytes, const pir::Module &module,
             std::span<const uint8_t> templates,
             const pkm::Object *object) const;
  std::filesystem::path cachePath(const std::string &canonical) const;
  void log(const std::string &line) const;
  /// Adds @p path to filesRead() unless it is there.
  void noteRead(const std::filesystem::path &path);

  ResolverOptions Opts;
  pkm::HostIdentity Host;
  std::map<std::string, std::unique_ptr<Entry>> Entries;
  /// Files read for a module whose dependencies are still being resolved.
  std::map<std::string, std::unique_ptr<Pending>> Pendings;
  /// Modules whose resolution is waiting on a dependency (a cycle through
  /// hand-edited cache entries falls back to building from source).
  std::set<std::string> Awaiting;
  /// What filesRead() returns.
  std::vector<std::filesystem::path> FilesRead;
};

} // namespace paykan::modules
