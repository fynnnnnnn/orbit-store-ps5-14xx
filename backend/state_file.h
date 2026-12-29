#ifndef ORBIT_STATE_FILE_H
#define ORBIT_STATE_FILE_H
#include <stddef.h>
#include <stdint.h>
/* Shared size ceiling for both saving and loading state.json (and its backup). */
#define ORBIT_STATE_MAX_BYTES (8u * 1024u * 1024u)
/* Replaces <directory>/state.json with data: a temporary file, fsync, rename
 * and a directory fsync, so a crash leaves the old or the new file whole.
 * Writes run one at a time and in snapshot order: generation numbers
 * snapshots in the order they were taken, and a snapshot older than the
 * newest one written is dropped, returning 0, because that file already holds
 * everything it had. Returns nonzero when this snapshot could not be saved.
 * Never takes orbit.mutex; callers may hold it, but nothing may take orbit.mutex
 * while inside (lock order: orbit.mutex, then this file's lock). */
int state_file_write(int directory, uint64_t generation, const char *data, size_t length);
/* Like state_file_write(), but throttles state.json.bak mirroring for high-frequency
 * download progress checkpoints to avoid repeated double-fsync stalls. */
int state_file_write_checkpoint(int directory, uint64_t generation, const char *data, size_t length);
/* Atomically writes <directory>/state.json.bak without touching generation state. */
int state_file_sync_backup(int directory, const char *data, size_t length);
/* Atomically restores <directory>/state.json from validated backup bytes during startup. */
int state_file_write_recovered(int directory, const char *data, size_t length);
#ifdef ORBIT_TEST
void state_file_reset_for_test(void);
#endif
#endif
