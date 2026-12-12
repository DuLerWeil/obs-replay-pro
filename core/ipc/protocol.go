// Package ipc defines the transport-neutral protocol between the OBS plugin
// and the standalone Replay Pro desktop application.
package ipc

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
)

const (
	ProtocolVersion uint16 = 1
	MaxMessageSize         = 1 << 20 // 1 MiB; control messages must never carry video frames.
)

var (
	ErrMessageTooLarge = errors.New("replay ipc: message exceeds maximum size")
	ErrInvalidMessage  = errors.New("replay ipc: invalid message")
)

// Type identifies a control-plane message. Video frames are deliberately not
// part of this protocol; preview transport will use shared memory or GPU handles.
type Type string

const (
	TypeHello       Type = "hello"
	TypeHelloAck    Type = "hello_ack"
	TypeGetSnapshot Type = "get_snapshot"
	TypeSnapshot    Type = "snapshot"
	TypeCommand     Type = "command"
	TypeEvent       Type = "event"
	TypeError       Type = "error"
)

// Message is one JSON control message carried in a 4-byte little-endian frame.
type Message struct {
	Version uint16          `json:"version"`
	ID      uint64          `json:"id,omitempty"`
	Type    Type            `json:"type"`
	Payload json.RawMessage `json:"payload,omitempty"`
}

// NewMessage creates a message using the current protocol version.
func NewMessage(id uint64, typ Type, payload any) (Message, error) {
	if typ == "" {
		return Message{}, fmt.Errorf("%w: empty type", ErrInvalidMessage)
	}
	var raw json.RawMessage
	if payload != nil {
		encoded, err := json.Marshal(payload)
		if err != nil {
			return Message{}, fmt.Errorf("replay ipc: encode payload: %w", err)
		}
		raw = encoded
	}
	return Message{Version: ProtocolVersion, ID: id, Type: typ, Payload: raw}, nil
}

// WriteMessage writes a length-prefixed JSON message. It does not close w.
func WriteMessage(w io.Writer, message Message) error {
	if message.Version != ProtocolVersion || message.Type == "" {
		return ErrInvalidMessage
	}
	body, err := json.Marshal(message)
	if err != nil {
		return fmt.Errorf("replay ipc: encode message: %w", err)
	}
	if len(body) == 0 || len(body) > MaxMessageSize {
		return ErrMessageTooLarge
	}
	var header [4]byte
	binary.LittleEndian.PutUint32(header[:], uint32(len(body)))
	if err := writeAll(w, header[:]); err != nil {
		return fmt.Errorf("replay ipc: write header: %w", err)
	}
	if err := writeAll(w, body); err != nil {
		return fmt.Errorf("replay ipc: write body: %w", err)
	}
	return nil
}

// ReadMessage reads and validates one length-prefixed JSON message.
func ReadMessage(r io.Reader) (Message, error) {
	var header [4]byte
	if _, err := io.ReadFull(r, header[:]); err != nil {
		return Message{}, err
	}
	size := binary.LittleEndian.Uint32(header[:])
	if size == 0 {
		return Message{}, ErrInvalidMessage
	}
	if size > MaxMessageSize {
		return Message{}, ErrMessageTooLarge
	}
	body := make([]byte, int(size))
	if _, err := io.ReadFull(r, body); err != nil {
		return Message{}, fmt.Errorf("replay ipc: read body: %w", err)
	}
	var message Message
	if err := json.Unmarshal(body, &message); err != nil {
		return Message{}, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if message.Version != ProtocolVersion || message.Type == "" {
		return Message{}, ErrInvalidMessage
	}
	if len(message.Payload) > 0 && !json.Valid(message.Payload) {
		return Message{}, ErrInvalidMessage
	}
	return message, nil
}

func writeAll(w io.Writer, data []byte) error {
	for len(data) > 0 {
		n, err := w.Write(data)
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		data = data[n:]
	}
	return nil
}
