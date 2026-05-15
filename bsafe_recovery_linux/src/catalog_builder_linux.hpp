#pragma once

#include "catalog_bscat.h"

#include <cstdint>

namespace bsafe::volume { class VolumeImageReader; }

namespace bsafe::catalog {

// Walk the NTFS MFT inside a backed-up volume image and produce a FileCatalog
// equivalent to what the Windows agent's BuildFileCatalog emits at backup
// time. This is the on-demand fallback used by `browse` and `get` when the
// repo's .bscat file is missing (e.g. an older agent generated the backup,
// catalog generation failed silently during backup, or the catalog file was
// not copied along with the manifest).
//
// Returns true on success with `out` populated. Returns false if the volume
// image is not NTFS, the boot sector / MFT layout is unreadable, or no valid
// MFT entries were recovered.
//
// The reader is invoked with VolumeImageReader::read_at, which transparently
// resolves manifest entries through the chunk index and pack files. Reads are
// done in 4 MiB MFT batches so a 250 GiB NTFS volume with ~250k MFT records
// completes in seconds.
bool BuildCatalogFromVolumeImage(bsafe::volume::VolumeImageReader& reader, FileCatalog& out);

// Persist a freshly-built catalog to <repoRoot>/repo/manifests/catalogs/<stem>.bscat
// using the same on-disk format the Windows agent writes. The payload is
// stored uncompressed (the Linux side does not implement XPRESS Huffman
// compression, only decompression) and the loader transparently handles the
// compressedSize == uncompressedSize case.
//
// Throws on I/O error. The write is atomic via a tmp + rename.
void SaveCatalogToRepo(const fs::path& repoRoot, const std::string& manifestStemUtf8, const FileCatalog& cat);

// Convenience used by browse/get: try LoadCatalogFromRepo first, and on miss
// build the catalog from the volume image and persist the result so the next
// call hits the fast path.
//
// `passwordSource` is used only when the repo is encrypted and `decryptionKeyIfEncrypted` is null
// (PBKDF path). When `decryptionKeyIfEncrypted` is non-null, that key is used and `passwordSource`
// may be empty. Pass empty password for unencrypted repos with null key.
//
// On success returns true and populates `out`. On failure throws with a
// detailed diagnostic (including the ComposeMissingCatalogError text when
// the on-demand build also returns no entries) so the caller can surface it
// directly to the user.
bool LoadOrBuildCatalog(const fs::path& repoRoot,
                        const fs::path& manifestPath,
                        const std::string& passwordSource,
                        const uint8_t* decryptionKeyIfEncrypted,
                        bool bestEffort,
                        FileCatalog& out);

} // namespace bsafe::catalog
