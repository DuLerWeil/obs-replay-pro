package ipc

import (
	"bytes"
	"errors"
	"io"
	"testing"
)

func TestMessageRoundTrip(t *testing.T) {
	want, err := NewMessage(42, TypeCommand, struct {
		Name string `json:"name"`
	}{Name: "pause"})
	if err != nil {
		t.Fatal(err)
	}
	var wire bytes.Buffer
	if err := WriteMessage(&wire, want); err != nil {
		t.Fatal(err)
	}
	got, err := ReadMessage(&wire)
	if err != nil {
		t.Fatal(err)
	}
	if got.Version != ProtocolVersion || got.ID != want.ID || got.Type != want.Type {
		t.Fatalf("round trip mismatch: got %+v, want %+v", got, want)
	}
}

func TestReadMessageRejectsOversizedFrame(t *testing.T) {
	var header [4]byte
	header[0] = byte(MaxMessageSize + 1)
	header[1] = byte((MaxMessageSize + 1) >> 8)
	_, err := ReadMessage(bytes.NewReader(header[:]))
	if !errors.Is(err, ErrMessageTooLarge) {
		t.Fatalf("got %v, want ErrMessageTooLarge", err)
	}
}

func TestReadMessageRejectsTruncatedFrame(t *testing.T) {
	_, err := ReadMessage(bytes.NewReader([]byte{4, 0, 0, 0, '{'}))
	if !errors.Is(err, io.ErrUnexpectedEOF) {
		t.Fatalf("got %v, want io.ErrUnexpectedEOF", err)
	}
}

func TestReadMessageRejectsWrongVersion(t *testing.T) {
	wire := []byte(`{"version":99,"type":"hello"}`)
	var framed bytes.Buffer
	framed.Write([]byte{byte(len(wire)), 0, 0, 0})
	framed.Write(wire)
	_, err := ReadMessage(&framed)
	if !errors.Is(err, ErrInvalidMessage) {
		t.Fatalf("got %v, want ErrInvalidMessage", err)
	}
}
