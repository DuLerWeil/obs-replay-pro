// Package ipcclient implements the control session used by the desktop UI.
// The byte stream is supplied by a platform-specific transport (named pipe on
// Windows); video frames must never be sent through this control channel.
package ipcclient

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"sync/atomic"

	"github.com/DuLerWeil/obs-replay-pro/core/ipc"
)

var ErrHandshakeRejected = errors.New("replay desktop: OBS rejected IPC handshake")

// Stream is the minimal contract required from a local IPC transport.
type Stream interface {
	io.Reader
	io.Writer
	io.Closer
}

// Session owns one framed control stream. A single reader should consume
// messages from a session; writes are safe to call concurrently.
type Session struct {
	stream Stream
	nextID atomic.Uint64
	writeMu chan struct{}
}

// NewSession wraps an already-connected local IPC stream.
func NewSession(stream Stream) *Session {
	lock := make(chan struct{}, 1)
	lock <- struct{}{}
	return &Session{stream: stream, writeMu: lock}
}

// Handshake exchanges hello/hello_ack before the UI treats the plugin as ready.
func (s *Session) Handshake(clientName string) error {
	if clientName == "" {
		return fmt.Errorf("%w: empty client name", ipc.ErrInvalidMessage)
	}
	payload := struct {
		Client string `json:"client"`
	}{Client: clientName}
	helloID, err := s.send(ipc.TypeHello, payload)
	if err != nil {
		return err
	}
	message, err := ipc.ReadMessage(s.stream)
	if err != nil {
		return fmt.Errorf("replay desktop: read handshake: %w", err)
	}
	if message.Type == ipc.TypeError {
		return ErrHandshakeRejected
	}
	if message.Type != ipc.TypeHelloAck {
		return fmt.Errorf("%w: expected hello_ack, got %q", ErrHandshakeRejected, message.Type)
	}
	if message.ID != helloID {
		return fmt.Errorf("%w: response ID %d does not match request ID %d", ErrHandshakeRejected, message.ID, helloID)
	}
	var ack struct {
		Accepted bool   `json:"accepted"`
		Reason   string `json:"reason,omitempty"`
	}
	if err := json.Unmarshal(message.Payload, &ack); err != nil {
		return fmt.Errorf("%w: malformed hello_ack: %v", ErrHandshakeRejected, err)
	}
	if !ack.Accepted {
		if ack.Reason != "" {
			return fmt.Errorf("%w: %s", ErrHandshakeRejected, ack.Reason)
		}
		return ErrHandshakeRejected
	}
	return nil
}

// Send writes one command or control message and returns its correlation ID.
func (s *Session) Send(typ ipc.Type, payload any) error {
	_, err := s.send(typ, payload)
	return err
}

func (s *Session) send(typ ipc.Type, payload any) (uint64, error) {
	id := s.nextID.Add(1)
	message, err := ipc.NewMessage(id, typ, payload)
	if err != nil {
		return 0, err
	}
	<-s.writeMu
	defer func() { s.writeMu <- struct{}{} }()
	if err := ipc.WriteMessage(s.stream, message); err != nil {
		return 0, err
	}
	return id, nil
}

// Receive reads and validates the next message from OBS.
func (s *Session) Receive() (ipc.Message, error) {
	return ipc.ReadMessage(s.stream)
}

// Close closes the underlying local IPC stream.
func (s *Session) Close() error {
	return s.stream.Close()
}
