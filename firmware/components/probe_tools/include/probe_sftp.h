#pragma once

#include "probe_tools.h"

// Callbacks transfer up to size bytes. Return zero on EOF, negative on failure.
typedef int (*probe_sftp_io_fn)(void *context, void *data, size_t size);

// Owns one SFTP v3 session on an already authenticated byte stream.
int probe_sftp_serve(const probe_workspace_t *workspace, probe_sftp_io_fn read,
                    probe_sftp_io_fn write, void *context);
