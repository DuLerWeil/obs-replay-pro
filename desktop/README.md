# Replay Pro Desktop

Standalone native desktop application built with GOUI. It is deliberately a
separate Go module so the OBS C-shared core does not acquire GUI dependencies.

## Development

From this directory:

```sh
go mod tidy
go run .
```

The desktop shell now lays out the replay workspace (preview, status, timeline,
clips, and export areas) and clearly reports the disconnected state. The UI is
still read-only scaffolding until a platform transport and OBS-side server are
connected. `ipcclient.Session` implements the framed hello/hello_ack handshake
and serialized control-message writes over an injected stream. Its tests use
`net.Pipe`; they do not imply that a named-pipe transport or OBS server exists.
The transport-neutral, versioned control protocol lives in `../core/ipc`.

## Architecture boundary

- `core`: replay business logic and the existing C ABI DLL.
- `core/ipc`: versioned, bounded control-message framing.
- `desktop`: GOUI presentation and future named-pipe client.
- OBS plugin C/C++: libobs callbacks, packet ownership, FFmpeg decode/output,
  and the existing Qt dock until the standalone UI reaches feature parity.

Preview pixels must not be serialized into IPC messages. The planned preview
path is shared memory or GPU texture sharing; the named pipe carries commands,
events, and small snapshots only.
