/// @file durable_write.h
/// @brief Atomic AND durable file replacement.
///
/// A temp-file-plus-rename is atomic against a crash: a reader never
/// sees a torn file. It is NOT durable against power loss — the data
/// and the rename can both still be in the page cache when the power
/// goes, and the file reverts to its previous contents on the next
/// boot. For a config store that is the difference between "commit
/// succeeded" and a lie: the operator saw the commit land, the box
/// booted the one before it.
///
/// Found by the Phase 0 power-cut soak (test/power_cycle.sh in s5): a
/// commit taken seconds before `virsh destroy` was gone after the
/// reboot, and the box restored the previous revision.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_CONFD_DURABLE_WRITE_H_
#define INCLUDE_EINHEIT_CLI_CONFD_DURABLE_WRITE_H_

#include <expected>
#include <string>

#include "einheit/cli/error.h"

namespace einheit::cli::confd {

/// Why a durable write failed.
enum class DurableWriteError {
  /// The directory could not be created.
  DirFailed,
  /// The temp file could not be created or written.
  WriteFailed,
  /// The data could not be flushed to stable storage.
  SyncFailed,
  /// The rename into place failed.
  RenameFailed,
};

/// Replace `path` with `content`, atomically and durably: write a temp
/// file beside it, fsync the temp file, rename it into place, then
/// fsync the containing directory so the rename itself survives power
/// loss. Creates the parent directory if needed. On any failure the
/// temp file is removed and `path` keeps its previous contents.
///
/// Costs two fsyncs, so it belongs on state that must survive a power
/// cut (running config, commit history, saved configurations) and not
/// on throwaway state (a lock file whose whole point is to disappear).
/// @param path Destination file.
/// @param content Bytes to write.
/// @returns void on success, or a DurableWriteError.
auto WriteFileDurably(const std::string &path, const std::string &content)
    -> std::expected<void, Error<DurableWriteError>>;

/// Append one record to `path`, atomically and durably: one O_APPEND
/// write (the kernel makes a single append of no more than PIPE_BUF
/// indivisible against concurrent appenders, and the seek-then-write
/// race cannot happen at all), then fsync the file. When the append
/// creates the file, the containing directory is fsynced too, so the
/// new directory entry survives power loss along with the bytes.
///
/// This is the append-shaped sibling of WriteFileDurably and exists
/// for the same reason: a journal that a power cut can revert is a
/// journal that lies about what the operator did. Command history is
/// the first caller. `record` must not contain a newline — the caller
/// owns escaping — and the newline terminator is added here so a
/// partially-written record is always detectable as one missing its
/// terminator.
/// @param path Destination file, created if absent.
/// @param record One line WITHOUT its trailing newline.
/// @returns void on success, or a DurableWriteError.
auto AppendLineDurably(const std::string &path, const std::string &record)
    -> std::expected<void, Error<DurableWriteError>>;

}  // namespace einheit::cli::confd

#endif  // INCLUDE_EINHEIT_CLI_CONFD_DURABLE_WRITE_H_
